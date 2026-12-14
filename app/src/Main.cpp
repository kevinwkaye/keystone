// Keystone headless app.
//
// No window: on the Pi it runs as a service from boot (on the laptop it starts with Windows
// and runs with the lid closed). It plays the bass through the audio interface, listens to
// the footswitches and expression pedal over USB MIDI, drives the projector, and talks to
// the phone and watch over the local network. On Windows a tray icon shows its status for
// anyone with a screen. Logs go to Documents/Keystone/keystone.log.

#include "AudioHost.h"
#include "FloorPanel.h"
#include "PixelLink.h"
#include "Health.h"
#include "Keeper.h"
#include "LinkServer.h"
#include "WatchApk.h"
#include "PedalControl.h"

#include "keystone/Controller.h"
#include "keystone/Engine.h"
#include "keystone/Pedals.h"

#include <juce_events/juce_events.h>

#if KEYSTONE_TRAY
#include <juce_gui_extra/juce_gui_extra.h>
#include "StatusWindow.h"
#endif
#include "SystemHealth.h"
#include "Projector.h"
#include "kon/KonsoleRig.h"
#include "ServicePin.h"
#include "PowerKeyInput.h"
#include "keystone/PowerKey.h"
#include "SystemdWatchdog.h"
#include "Report.h"
#include "keystone/ServiceButton.h"
#include <cstdlib>
#include <deque>
#include <string>

#if JUCE_WINDOWS
#include <windows.h>
#endif

using namespace juce;

class KeystoneApp;
static KeystoneApp* theApp = nullptr;

// Keystone is a live instrument: ask Windows not to slow it down to save power (it runs
// with no window, which Windows 11 otherwise treats as a background job and moves to the
// slow cores) and to give it a high priority.
static void raiseProcessPriority()
{
#if JUCE_WINDOWS
    SetPriorityClass (GetCurrentProcess(), HIGH_PRIORITY_CLASS);
   #ifdef PROCESS_POWER_THROTTLING_CURRENT_VERSION
    PROCESS_POWER_THROTTLING_STATE state {};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = 0;   // never throttle
    const bool ok = SetProcessInformation (GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof (state)) != 0;
    Logger::writeToLog (String ("Priority: high, power saving ") + (ok ? "switched off for Keystone" : "could not be switched off"));
   #else
    Logger::writeToLog ("Priority: high");
   #endif
#endif
}
static void midiSink (const MidiMessage& m);

#if JUCE_LINUX
 #include <sched.h>
 #include <sys/mman.h>
#endif

// The Pi (0.6.21): Keystone's memory locked so nothing it needs mid-song can be paged out, and
// every thread it starts kept off the last core, which the audio thread has to itself
// (AudioHost makes that thread real-time and moves it there). The projector's player was
// already kept off that core.
static void reserveAudioCore()
{
#if JUCE_LINUX
    const bool locked = mlockall (MCL_CURRENT | MCL_FUTURE) == 0;
    const int cpus = SystemStats::getNumCpus();
    bool moved = false;
    if (cpus >= 4)
    {
        cpu_set_t set;
        CPU_ZERO (&set);
        for (int c = 0; c < cpus - 1; ++c) CPU_SET (c, &set);
        moved = sched_setaffinity (0, sizeof set, &set) == 0;
    }
    Logger::writeToLog (String ("Audio core: memory ") + (locked ? "locked" : "not locked")
                        + (moved ? ", core " + String (cpus - 1) + " kept for the audio" : ", no core kept for the audio"));
#endif
}

// Gig watchdog: start Keystone again in a few seconds and end this one. At most three times
// in ten minutes, so a fault that comes straight back doesn't go round for ever. On the Pi,
// systemd starts it again, so it only needs to end.
static void relaunchAndExit (const String& why)
{
    Logger::writeToLog ("WATCHDOG: " + why + ". Starting Keystone again.");
    const auto file = File::getSpecialLocation (File::userDocumentsDirectory).getChildFile ("Keystone").getChildFile ("restarts.txt");
    const auto now = Time::currentTimeMillis();
    StringArray recent;
    for (auto& l : StringArray::fromLines (file.loadFileAsString()))
        if (l.trim().isNotEmpty() && l.getLargeIntValue() > now - 10 * 60 * 1000) recent.add (l.trim());
    if (recent.size() >= 3)
    {
        Logger::writeToLog ("WATCHDOG: three restarts in ten minutes, so Keystone stays stopped. Look above for what went wrong.");
        std::_Exit (3);
    }
    recent.add (String (now));
    file.replaceWithText (recent.joinIntoString ("\n"));
   #if JUCE_WINDOWS
    // a hidden PowerShell waits for this copy to go, then starts a new one in the tray
    const auto exe = File::getSpecialLocation (File::currentExecutableFile).getFullPathName();
    const String cmd = "powershell.exe -NoProfile -WindowStyle Hidden -Command \"Start-Sleep -Seconds 3; Start-Process -FilePath '"
                       + exe.replace ("'", "''") + "' -ArgumentList '--background','--restarted'\"";
    std::wstring line (cmd.toWideCharPointer());
    STARTUPINFOW si {};
    si.cb = sizeof (si);
    PROCESS_INFORMATION pi {};
    if (CreateProcessW (nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi))
    {
        CloseHandle (pi.hThread);
        CloseHandle (pi.hProcess);
    }
    else Logger::writeToLog ("WATCHDOG: couldn't start the new copy (" + String ((int) GetLastError()) + ")");
    TerminateProcess (GetCurrentProcess(), 3);
   #endif
    std::_Exit (3);
}

// If Keystone ever crashes, the log says where, and the watchdog starts it again.
static void crashHandler (void*)
{
    Logger::writeToLog ("CRASH. Stack:\n" + SystemStats::getStackBacktrace());
    relaunchAndExit ("Keystone crashed");
}

// Notices if the main thread stops answering, so a freeze shows in the log. After 20 s it
// starts Keystone again: the phone, footswitches and pedal all go through that thread.
// On the Pi it also tells systemd Keystone is alive while the main thread answers, and systemd
// starts Keystone again if that stops for 30 s (the whole program wedged, this thread too).
class Watchdog : public Thread
{
public:
    Watchdog() : Thread ("Keystone watchdog") {}
    std::atomic<int64_t> lastBeat { Time::currentTimeMillis() };
    SystemdWatchdog systemd;
    void run() override
    {
        bool reported = false;
        if (systemd.begin()) Logger::writeToLog ("Watchdog: systemd starts Keystone again if it stops answering for "
                                                 + String (SystemdWatchdog::timeoutSec) + " s. Pi hardware watchdog: "
                                                 + SystemdWatchdog::hardwareState());
        while (! threadShouldExit())
        {
            const auto stalledBefore = Time::currentTimeMillis() - lastBeat.load();
            if (stalledBefore < 20000) systemd.alive();
            wait (1000);
            const auto stalled = Time::currentTimeMillis() - lastBeat.load();
            if (stalled > 5000 && ! reported) { Logger::writeToLog ("WARNING: the main thread hasn't answered for " + String (stalled / 1000) + " s"); reported = true; }
            if (stalled > 20000) relaunchAndExit ("the main thread hasn't answered for 20 s");
            if (stalled < 2000 && reported) { Logger::writeToLog ("Main thread answering again"); reported = false; }
        }
    }
};

// ---------------------------------------------------------------------------------------
// Runs engine.idle() off the audio and message threads: tuner, drone analysis, freeing
// old captures.
class Housekeeping : public Thread
{
public:
    explicit Housekeeping (ks::Engine& e) : Thread ("Keystone housekeeping"), engine (e) {}
    void run() override
    {
        while (! threadShouldExit())
        {
            engine.idle();
            wait (10);
        }
    }
    ks::Engine& engine;
};

#if KEYSTONE_TRAY
// A small Hev in the tray, with the status on hover and a menu.
class Tray : public SystemTrayIconComponent
{
public:
    std::function<String()> tooltip;
    std::function<void (int)> onMenu;
    std::function<void()> onShow;

    Tray()
    {
        Image img (Image::ARGB, 32, 32, true);
        Graphics g (img);
        g.setColour (Colour (0xff4b57ff));
        g.fillEllipse (2, 3, 28, 27);
        g.setColour (Colours::white);
        g.fillEllipse (9, 10, 6, 6);
        g.fillEllipse (17, 10, 6, 6);
        g.setColour (Colour (0xff0b0b12));
        g.fillEllipse (11, 12, 3, 3);
        g.fillEllipse (19, 12, 3, 3);
        setIconImage (img, img);
        setIconTooltip ("Keystone");
    }
    void mouseEnter (const MouseEvent&) override { if (tooltip) setIconTooltip (tooltip()); }
    void mouseDown (const MouseEvent& e) override
    {
        if (tooltip) setIconTooltip (tooltip());
        if (! e.mods.isPopupMenu()) { if (onShow) onShow(); return; }
        PopupMenu m;
        m.addItem (4, "Show Keystone");
        m.addSectionHeader (tooltip ? tooltip().upToFirstOccurrenceOf ("\n", false, false) : "Keystone");
        m.addItem (1, "Open the Keystone folder");
        m.addItem (2, "Open the Keepers folder");
        m.addItem (3, "Export Keepers for Claude");
        m.addSeparator();
        m.addItem (9, "Quit Keystone");
        m.showMenuAsync (PopupMenu::Options(), [this] (int r) { if (r != 0 && onMenu) onMenu (r); });
    }
};
#endif

// ---------------------------------------------------------------------------------------
class KeystoneApp : public JUCEApplicationBase, private Timer
{
public:
    const String getApplicationName() override { return "Keystone"; }
    const String getApplicationVersion() override { return ks::Controller::kVersion; }
    bool moreThanOneInstanceAllowed() override { return false; }
    void anotherInstanceStarted (const String&) override { showWindow(); }   // opened again from the Start menu
    void suspended() override {}
    void resumed() override {}
    void systemRequestedQuit() override { quit(); }
    void unhandledException (const std::exception* e, const String& file, int line) override
    {
        Logger::writeToLog ("Unhandled exception " + String (e ? e->what() : "") + " at " + file + ":" + String (line));
    }

    void initialise (const String& commandLine) override
    {
        theApp = this;
        home = File::getSpecialLocation (File::userDocumentsDirectory).getChildFile ("Keystone");
        captures = home.getChildFile ("Captures");
        captures.createDirectory();
        const auto readme = captures.getChildFile ("Put your NAM captures here.txt");
        if (! readme.existsAsFile())
            readme.replaceWithText ("Drop .nam capture files (NAM A1 or A2) in this folder.\r\n"
                                    "Keystone loads the one you pick on the phone (Tone, Drive, Source), or the first one here.\r\n"
                                    "With no capture, the Drive stage uses its modelled fallback.\r\n");
        const auto spaces = home.getChildFile ("Spaces");
        spaces.createDirectory();
        const auto spaceReadme = spaces.getChildFile ("Put your impulse responses here.txt");
        if (! spaceReadme.existsAsFile())
            spaceReadme.replaceWithText ("Drop .wav impulse responses (16, 24 or 32-bit, mono or stereo, any sample rate) in this folder.\r\n"
                                         "Pick one on the phone (Tone, Reverb, type Impulse). Keystone plays the first 2 seconds, folded to mono.\r\n");
        logger = std::make_unique<FileLogger> (home.getChildFile ("keystone.log"), "Keystone " + getApplicationVersion() + " started", 512 * 1024);

        Logger::setCurrentLogger (logger.get());
       #ifdef KEYSTONE_AVX2
        const String build = "AVX2 build";
       #else
        const String build = "standard build";
       #endif
        Logger::writeToLog ("Processor: " + SystemStats::getCpuModel() + ", " + String (SystemStats::getNumPhysicalCpus()) + " cores, "
                            + String (SystemStats::getCpuSpeedInMegahertz()) + " MHz, AVX " + (SystemStats::hasAVX() ? "yes" : "no")
                            + ", AVX2 " + (SystemStats::hasAVX2() ? "yes" : "no") + ", FMA " + (SystemStats::hasFMA3() ? "yes" : "no")
                            + ". Keystone " + build + ".");
        raiseProcessPriority();
        reserveAudioCore();
        SystemStats::setApplicationCrashHandler (crashHandler);
        std::set_terminate ([] { Logger::writeToLog ("TERMINATE: an unhandled error stopped Keystone. Stack:\n" + SystemStats::getStackBacktrace()); relaunchAndExit ("an unhandled error"); });
        if (commandLine.contains ("--restarted")) Logger::writeToLog ("Started again by the watchdog");
        watchdog.startThread();

#if JUCE_WINDOWS
        // keep the laptop awake with the lid closed (raiseProcessPriority has set the priority)
        SetThreadExecutionState (ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_AWAYMODE_REQUIRED);
#endif

        // command line: --device "part of a name" --buffer 128 --list-devices
        StringArray args;
        args.addTokens (commandLine, true);
        String wantDevice;
        int wantBuffer = 0;
        for (int i = 0; i < args.size(); ++i)
        {
            if (args[i] == "--device" && i + 1 < args.size()) wantDevice = args[++i].unquoted();
            else if (args[i] == "--buffer" && i + 1 < args.size()) wantBuffer = args[++i].getIntValue();
        }

        // Kaleidoscope: the pedals installed beside Keystone, and any you drop in Documents\Keystone\Pedals
        rack = std::make_unique<PedalRack>();
        {
            const auto mine = home.getChildFile ("Pedals");
            mine.createDirectory();
            Array<File> dirs { mine, File::getSpecialLocation (File::currentExecutableFile).getSiblingFile ("Pedals") };
            rack->setFolders (dirs, mine.getChildFile ("Settings"));
            Logger::writeToLog ("Kaleidoscope: " + String ((int) rack->installed().size()) + " pedals installed");
            // Konsole's two pedal slots (0.7.4): the same pedals, set up for a guitar, with
            // settings of their own so Kaleidoscope's bass settings never reach them
            for (int i = 0; i < ks::kon::kMaxPedals; ++i)
            {
                konRacks[(size_t) i] = std::make_unique<PedalRack>();
                konRacks[(size_t) i]->setGuitar (true);
                konRacks[(size_t) i]->setFolders (dirs, mine.getChildFile ("Konsole settings"));
                konHosts[(size_t) i].rack = konRacks[(size_t) i].get();
                engine.konsole().setPedalHost (i, &konHosts[(size_t) i]);
            }
        }
        pedals.load();
        controller = std::make_unique<ks::Controller> (engine, home.getFullPathName().toStdString(), captures.getFullPathName().toStdString());
        wireController();
        controller->load();
        controller->startWifi();   // Keystone's own network, if it's switched on
#if JUCE_LINUX
        // the floor screen shows Hev and KEYSTONE while the rest starts (0.6.16)
        if (screen.start (home.getChildFile ("screen-upside-down").existsAsFile())) screen.show (ks::floor::View {});
        Logger::writeToLog (screen.ready() ? "Floor screen: on SPI0" : "Floor screen: no /dev/spidev0.0, so no screen");
        splashUntil = Time::getMillisecondCounterHiRes() * 0.001 + 2.5;
#endif

        audio = std::make_unique<AudioHost> (engine, keeper, rack.get());
        for (auto& r : konRacks) audio->konsoleRacks.push_back (r.get());
        if (args.contains ("--list-devices")) Logger::writeToLog ("Audio devices:\n" + audio->deviceList());
        audio->onBufferStepLearnt = [this] (int step)
        {
            engine.setParam (ks::P::OutBufferStep, (float) step);
            if (controller) controller->saveGlobals();
        };
        audio->onBufferFound = [this] (int step)
        {
            engine.setParam (ks::P::OutBufferStep, (float) step);
            // Auto, through the controller so the phone's Setup page follows
            if (controller) controller->handleMessage (R"({"t":"set","id":"output.buffer","v":0})", [] (const std::string&) {});
            if (controller) controller->saveGlobals();
        };
        audio->start (wantDevice, wantBuffer);

        midi = std::make_unique<DirectMidiInput>();
        midi->setSink (&midiSink);
        midi->setWanted (pedals.footDevice);

        housekeeping = std::make_unique<Housekeeping> (engine);
        housekeeping->startThread (Thread::Priority::low);

        controller->onRestartAudio = [this] { Logger::writeToLog ("Audio: restart asked for"); audio->restart(); };
       #if JUCE_LINUX
        if (File ("/etc/systemd/system/keystone-power.path").existsAsFile())
            controller->onPower = [this] (const std::string& what)
            {
                Logger::writeToLog (what == "reboot" ? "Power: restarting the Pi" : "Power: shutting the Pi down");
                // the lights say goodbye (0.6.22), which also gives the toast time to reach the
                // phone before the network goes
                goodbyeAt = Time::getMillisecondCounterHiRes() * 0.001;
                const String w (what);
                Timer::callAfterDelay ((int) (ks::lights::kGoodbyeFor * 1000) + 100, [this, w] { askPower (w); });
            };
       #endif
        controller->onBufferFind = [this] (bool start)
        {
            // the link thread asks; the finder lives on the message thread with the audio
            MessageManager::callAsync ([this, start] { if (audio) { if (start) audio->findBestBuffer(); else audio->stopFindingBuffer(); } });
        };
        controller->bufferFinder = [this] { return audio ? audio->finderJson().toStdString() : std::string(); };
        controller->onAsioPanel = [this] { MessageManager::callAsync ([this] { audio->showDriverPanel(); }); };
        link.onMessage = [this] (int client, const String& line)
        {
            try
            {
                if (line.contains ("\"t\":\"report\""))
                {
                    if (line.contains ("\"op\":\"make\"")) Logger::writeToLog ("Report: phone " + String (client) + " asked for one");
                    link.send (client, reports.handle (line));
                    return;
                }
                if (line.contains ("\"watchHello\""))
                {
                    const auto wv = JSON::parse (line).getProperty ("v", var()).toString();
                    link.markWatch (client, wv);
                    // 0.6.6: an older watch fetches the watch app from Keystone and installs it itself
                    if (watchApk.shouldOffer (ks::Controller::kVersion, wv))
                    {
                        Logger::writeToLog ("Watch update: offering " + String (ks::Controller::kVersion) + " to the watch on " + wv);
                        link.send (client, watchApk.offerJson (ks::Controller::kVersion));
                    }
                }
                controller->handleMessage (line.toStdString(), [this, client] (const std::string& r) { link.send (client, String::fromUTF8 (r.c_str())); });
                flush();
            }
            catch (const std::exception& e) { Logger::writeToLog ("Link: error handling a message: " + String (e.what())); }
        };
        link.onConnect = [] (int client) { Logger::writeToLog ("Link: phone " + String (client) + " ready"); };
        link.onDisconnect = [] (int client) { Logger::writeToLog ("Link: phone " + String (client) + " left"); };
        watchApk.log = [] (const String& s) { Logger::writeToLog (s); };
        // Send report: a black box for fault finding, shared from the phone
        history.file = home.getChildFile ("Reports").getChildFile ("health-history.jsonl");
        reports.home = home;
        reports.history = &history;
        reports.extraFiles.add (PedalSettings::file());
        reports.healthNow = [this] { const ScopedLock sl (healthLock); return healthJsonCopy; };
        reports.log = [] (const String& s) { Logger::writeToLog (s); };
        reports.onDone = [this] (const String& json) { MessageManager::callAsync ([this, json] { link.broadcast (json); }); };
        link.start();

#if KEYSTONE_TRAY
        tray = std::make_unique<Tray>();
        tray->tooltip = [this] { return statusText(); };
        tray->onShow = [this] { showWindow(); };
        if (! args.contains ("--background")) showWindow();   // started at sign-in: stay in the tray
        tray->onMenu = [this] (int item)
        {
            if (item == 1) home.startAsProcess();
            else if (item == 2) Keeper::folder().startAsProcess();
            else if (item == 3) { auto z = keeper.exportZip(); if (z.existsAsFile()) z.revealToUser(); }
            else if (item == 4) showWindow();
            else if (item == 9) quit();
        };
#endif
        startTimer (10);
        Logger::writeToLog ("Ready. " + statusText().replace ("\n", ". "));
    }

    void shutdown() override
    {
        watchdog.systemd.stopping();
        stopTimer();
        lights.off();
        screen.stop();
        reports.stop();   // a report half made is thrown away
        stopWifi();
        watchdog.stopThread (2000);
        link.stop();
        watchApk.stop();
        if (audio) audio->stop();
        if (rack) rack->shutdown();   // keeps the pedal's settings for next time
        for (int i = 0; i < ks::kon::kMaxPedals; ++i) engine.konsole().setPedalHost (i, nullptr);
        for (auto& r : konRacks) if (r) r->shutdown();
        if (housekeeping) housekeeping->stopThread (2000);
        projector.reset();
        midi.reset();
#if KEYSTONE_TRAY
        window.reset();
        tray.reset();
#endif
        audio.reset();
        rack.reset();
        for (auto& r : konRacks) r.reset();
        controller.reset();
        theApp = nullptr;
        history.flush();
        Logger::writeToLog ("Keystone stopped");
        Logger::setCurrentLogger (nullptr);
        logger.reset();
#if JUCE_WINDOWS
        SetThreadExecutionState (ES_CONTINUOUS);
#endif
    }

    // ---- MIDI, from the MIDI thread ----
    void handleMidi (const MidiMessage& m)
    {
        // Footswitches may send controllers or notes; a note counts as controller 128 + note
        // and a program change as 256 + program: one message for the whole press (0.6.28)
        int cc, val;
        if (m.isController()) { cc = m.getControllerNumber(); val = m.getControllerValue(); }
        else if (m.isNoteOnOrOff()) { cc = 128 + m.getNoteNumber(); val = m.isNoteOn() ? 127 : 0; }
        else if (m.isProgramChange()) { cc = 256 + m.getProgramChangeNumber(); val = 127; }
        else
        {
            // anything else (SysEx, pitch bend, aftertouch...) goes in the log too, so a report shows
            // whether a footswitch's own combo sends something Keystone doesn't read (0.7.10).
            // Clock, active sensing and the like are left out: they'd flood the log
            if (m.isMidiClock() || m.isActiveSense() || m.isMidiStart() || m.isMidiStop() || m.isMidiContinue() || m.isSongPositionPointer()) return;
            static std::atomic<int> otherLogged { 0 };
            if (otherLogged.fetch_add (1) >= 300) return;   // a device streaming something can't fill the log
            const double at = Time::getMillisecondCounterHiRes();
            const double gap = at - lastRawFs.exchange (at);
            const String desc = m.getDescription().substring (0, 120), hex = String::toHexString (m.getRawData(), jmin (m.getRawDataSize(), 24));
            MessageManager::callAsync ([desc, hex, gap]
            {
                Logger::writeToLog ("Footswitch in (not read): " + desc + " [" + hex + "]" + (gap < 10000.0 ? ", " + String (roundToInt (gap)) + " ms after the last" : String()));
            });
            return;
        }
        const bool oneShot = cc >= 256;
        const int ch = m.getChannel();

        // every footswitch message goes in the log with the gap since the last one, so a report
        // shows exactly what the footswitch sends when two switches go down together (0.6.28)
        if (cc != pedals.expCC)
        {
            const double at = Time::getMillisecondCounterHiRes();
            const double gap = at - lastRawFs.exchange (at);
            MessageManager::callAsync ([ch, cc, val, gap]
            {
                const String what = cc < 128 ? "CC " + String (cc) : cc < 256 ? "note " + String (cc - 128) : "program change " + String (cc - 256);
                Logger::writeToLog ("Footswitch in: channel " + String (ch) + ", " + what + ", value " + String (val)
                                    + (gap < 10000.0 ? ", " + String (roundToInt (gap)) + " ms after the last" : String()));
            });
        }

        // Learn: the next controller moved takes the job
        const int learning = learnTarget.load();
        // learning a combo: a single switch going out first (some footswitches send it before
        // they decide it's a combo) is skipped, and Learn waits for the combo's own message
        bool singleSwitch = cc == pedals.expCC;
        for (int sw = 0; sw < 4; ++sw) singleSwitch = singleSwitch || cc == pedals.fsCC[(size_t) sw];
        if (learning >= 0 && ((learning == 4 && cc < 128) || (learning < 4 && val >= 64) || (learning >= 5 && val >= 64 && ! singleSwitch)))
        {
            learnTarget.store (-1);
            MessageManager::callAsync ([this, learning, ch, cc]
            {
                String said;
                if (learning == 4) { pedals.expChannel = ch; pedals.expCC = cc; said = "EXPRESSION LEARNT"; }
                else if (learning >= 5)
                {
                    const int p = learning - 5;
                    pedals.comboChannel[(size_t) p] = ch; pedals.comboCC[(size_t) p] = cc;
                    if (pedals.comboCC[(size_t) (1 - p)] == cc) pedals.comboCC[(size_t) (1 - p)] = -1;
                    said = p == 0 ? "E LEARNT" : "F LEARNT";
                }
                else
                {
                    pedals.fsChannel[(size_t) learning] = ch; pedals.fsCC[(size_t) learning] = cc; pedals.fsToggle &= ~(1 << learning);
                    for (int p = 0; p < 2; ++p) if (pedals.comboCC[(size_t) p] == cc) pedals.comboCC[(size_t) p] = -1;
                    said = String ("FOOTSWITCH ") + String::charToString ((juce_wchar) ('A' + learning)) + " LEARNT";
                }
                pedals.save();
                controller->notify (said.toStdString());
                flush();
            });
            return;
        }

        // Kaleidoscope with a pedal loaded: the footswitch and expression belong to the pedal,
        // exactly as if Ableton were sending it the MIDI
        if (rack && rack->takesPedals())
        {
            // Through a host the pedals only answer on their own footswitch channel (16 out
            // of the box) while the Chocolate always sends on 1. Keystone already knows which
            // switch this is, so it hands it over on the channel the pedal listens on. A pedal
            // that reads the footswitch device itself ignores this copy, so nothing happens twice.
            // a learnt combo message goes over as both of its switches, so the pedal's own
            // two-switch combos work as they would with the switches themselves
            for (int p = 0; p < 2; ++p)
            {
                if (pedals.comboCC[(size_t) p] < 0 || cc != pedals.comboCC[(size_t) p]) continue;
                const bool on = oneShot || (m.isController() && val >= 64) || m.isNoteOn();
                for (int sw = p * 2; sw < p * 2 + 2; ++sw)
                {
                    const int fc = jlimit (1, 16, pedals.fsChannel[(size_t) sw]), num = pedals.fsCC[(size_t) sw];
                    if (num < 128) rack->pushMidi (MidiMessage::controllerEvent (fc, num, on ? 127 : 0));
                    else if (num >= 256) { if (on) rack->pushMidi (MidiMessage::programChange (fc, num - 256)); }
                    else if (on) rack->pushMidi (MidiMessage::noteOn (fc, num - 128, (uint8) 127));
                    else rack->pushMidi (MidiMessage::noteOff (fc, num - 128));
                }
                // Keystone hears it too, so holding A and B for a second always gets you back
                // round to Keystone, even with a pedal loaded (0.6.10)
                const double now = Time::getMillisecondCounterHiRes() * 0.001;
                MessageManager::callAsync ([this, p, on, now, oneShot]
                {
                    controller->footswitchCombo (p, on, now);
                    if (oneShot) controller->footswitchCombo (p, false, now + 0.05);
                    flush();
                });
                if (oneShot)
                    for (int sw = p * 2; sw < p * 2 + 2; ++sw)
                    {
                        const int fc = jlimit (1, 16, pedals.fsChannel[(size_t) sw]), num = pedals.fsCC[(size_t) sw];
                        if (num < 128) rack->pushMidi (MidiMessage::controllerEvent (fc, num, 0));
                        else if (num < 256) rack->pushMidi (MidiMessage::noteOff (fc, num - 128));
                    }
                return;
            }
            int fwdCh = ch;
            for (int sw = 0; sw < 4; ++sw)
                if (cc == pedals.fsCC[(size_t) sw]) { fwdCh = pedals.fsChannel[(size_t) sw]; break; }
            if (cc == pedals.expCC && cc < 128) fwdCh = pedals.expChannel;
            fwdCh = jlimit (1, 16, fwdCh);
            if (m.isController()) rack->pushMidi (MidiMessage::controllerEvent (fwdCh, cc, val));
            else if (oneShot) rack->pushMidi (MidiMessage::programChange (fwdCh, cc - 256));
            else if (m.isNoteOn()) rack->pushMidi (MidiMessage::noteOn (fwdCh, cc - 128, (uint8) val));
            else rack->pushMidi (MidiMessage::noteOff (fwdCh, cc - 128));
            if (cc == pedals.expCC && cc < 128) lastExpRaw.store (val);   // calibration still sees it
            // Keystone listens to A to D too, so holding E (A and B) for a second leaves a loaded
            // pedal even when the footswitch sends the two switches on their own, as the Chocolate
            // does out of the box (0.7.11). The controller ignores everything else while a pedal
            // has the switches
            for (int sw = 0; sw < 4; ++sw)
            {
                if (cc != pedals.fsCC[(size_t) sw]) continue;
                const double now = Time::getMillisecondCounterHiRes() * 0.001;
                const bool latch = ((pedals.fsToggle >> sw) & 1) || oneShot, down = latch || val >= 64;
                MessageManager::callAsync ([this, sw, down, latch, now]
                {
                    if (down) controller->footswitchPress (sw, now);
                    if (! down || latch) controller->footswitchRelease (sw, now);
                    flush();
                });
                break;
            }
            // the first footswitch and pedal message each pedal gets goes in the log (0.6.21), so a
            // report shows what the pedal is being sent
            const bool isExp = cc == pedals.expCC && cc < 128;
            if (! (isExp ? kalExpLogged : kalFsLogged).exchange (true))
                MessageManager::callAsync ([isExp, fwdCh, cc, val]
                {
                    Logger::writeToLog (String ("Kaleidoscope: first ") + (isExp ? "expression" : "footswitch") + " message handed to the pedal: channel "
                                        + String (fwdCh) + ", " + (cc < 128 ? "CC " + String (cc) : "note " + String (cc - 128)) + ", value " + String (val));
                });
            return;
        }
        // Expression, after heel and toe calibration: the job of the bank in use (dirt, wah or
        // volume, Bloom), with soft takeover in the engine
        if (cc == pedals.expCC && cc < 128)
        {
            lastExpRaw.store (val);
            lastExpTime.store (Time::getMillisecondCounterHiRes() * 0.001);
            engine.setPedal (pedals.expressionValue (val));
            return;
        }
        // The footswitch's own combos (Chocolate Plus E and F), once learnt: both switches at once
        for (int p = 0; p < 2; ++p)
        {
            if (pedals.comboCC[(size_t) p] < 0 || cc != pedals.comboCC[(size_t) p]) continue;
            const double now = Time::getMillisecondCounterHiRes() * 0.001;
            const bool down = val >= 64;
            MessageManager::callAsync ([this, p, down, now, oneShot]
            {
                if (down) { lastFsTime = now; lastFsName = p == 0 ? "E press" : "F press"; }
                controller->footswitchCombo (p, down, now);
                if (oneShot) controller->footswitchCombo (p, false, now + 0.05);
                flush();
            });
            return;
        }
        // Footswitches: plain press and release. Read directly, any channel counts.
        for (int sw = 0; sw < 4; ++sw)
        {
            if (cc != pedals.fsCC[(size_t) sw]) continue;
            const double now = Time::getMillisecondCounterHiRes() * 0.001;
            if (((pedals.fsToggle >> sw) & 1) || oneShot)
            {
                // a latching switch or a program change: every message is one tap, let go at
                // once so its partner can still join it as E or F (0.6.28)
                MessageManager::callAsync ([this, sw, now]
                {
                    lastFsTime = now; lastFsName = String::charToString ((juce_wchar) ('A' + sw)) + " press";
                    controller->footswitchPress (sw, now);
                    controller->footswitchRelease (sw, now);
                    flush();
                });
                return;
            }
            const bool down = val >= 64;
            MessageManager::callAsync ([this, sw, down, now]
            {
                if (down) { lastFsTime = now; lastFsName = String::charToString ((juce_wchar) ('A' + sw)) + " press"; }
                if (down) controller->footswitchPress (sw, now);
                else controller->footswitchRelease (sw, now);
                flush();
            });
            return;
        }
        // Keeper on a learnt switch of its own
        if (pedals.keeperCC >= 0 && cc == pedals.keeperCC && val >= 64)
            MessageManager::callAsync ([this] { controller->handleMessage ("{\"t\":\"keep\"}", [] (const std::string&) {}); flush(); });
    }

private:
    void wireController()
    {
        // first, so anything load() finds (a damaged file restored from its backup) is logged
        controller->onLog = [] (const std::string& msg) { Logger::writeToLog (String (msg)); };
        controller->onKeep = [this] (const std::string& entryJson)
        {
            auto v = JSON::parse (String (entryJson));
            if (auto* obj = v.getDynamicObject())
            {
                DynamicObject::Ptr e (obj);
                e->setProperty ("date", Time::getCurrentTime().toISO8601 (true));
                e->setProperty ("context", pedals.keeperLive ? "Live" : "Studio");
                e->setProperty ("host", "Keystone app");
                if (audio) e->setProperty ("audioDevice", audio->status());
                keeper.keep (e);
            }
        };
        controller->onKeepNote = [this] (int number, const std::string& note) { keeper.addNote (number > 0 ? number : keeper.lastNumber(), String (note)); };
        controller->lastKeepNumber = [this] { return keeper.lastNumber(); };
        controller->keeperLiveTag = [this] { return pedals.keeperLive; };
        controller->setKeeperLiveTag = [this] (bool live) { pedals.keeperLive = live; pedals.save(); };
        controller->onLearnFootswitch = [this] (int sw)
        {
            sw = juce::jlimit (0, 6, sw);
            learnTarget.store (sw);
            controller->notify ((sw == 4 ? String ("MOVE THE PEDAL") : sw == 5 ? String ("PRESS E (A AND B)") : sw == 6 ? String ("PRESS F (C AND D)")
                                 : String ("PRESS FOOTSWITCH ") + String::charToString ((juce_wchar) ('A' + sw))).toStdString());
        };
        controller->onCalibrate = [this] (int step)
        {
            if (step == 0) { pedals.heel = lastExpRaw.load(); controller->notify ("HEEL SET"); }
            else if (step == 1) { pedals.toe = lastExpRaw.load(); controller->notify ("TOE SET"); }
            else if (step == 3)
            {
                pedals.reversed = ! pedals.reversed;
                controller->notify (pedals.reversed ? "PEDAL REVERSED" : "PEDAL NORMAL");
                // move the pedal job straight away if the pedal has been used, so the flip is heard now
                if (lastExpTime.load() > 0) engine.setPedal (pedals.expressionValue (lastExpRaw.load()));
            }
            else { pedals.heel = 0; pedals.toe = 127; pedals.reversed = false; pedals.resetFootswitches(); pedals.expCC = 11; controller->notify ("PEDALS RESET"); }
            pedals.save();
        };
        // Kaleidoscope
        controller->kalInstalled = [this] { return rack ? rack->installed() : std::vector<std::string>(); };
        controller->onKalLoad = [this] (const std::string& id, std::string& error)
        {
            if (! rack) { error = "No pedals here"; return false; }
            const bool ok = rack->load (id, error);
            Logger::writeToLog ("Kaleidoscope: " + (id.empty() ? String ("pedal put away") : (ok ? "loaded " : "couldn't load ") + String (id)
                                + (ok ? String() : ": " + String (error))));
            return ok;
        };
        controller->kalParams = [this] { return rack ? rack->paramsJson() : std::string ("[]"); };
        controller->onKalSet = [this] (int i, float v) { if (rack) rack->setParam (i, v); };
        controller->onKalMode = [this] (bool on) { if (rack) rack->setMode (on); };
        // Konsole's Kaleidoscope pedals (0.7.4)
        {
            auto& kr = controller->konsoleRig();
            kr.pedalsInstalled = [this] { return rack ? rack->installed() : std::vector<std::string>(); };
            kr.loadPedal = [this] (int slot, const std::string& id, const std::vector<std::string>& names, std::vector<float>* cur, std::string& error)
            {
                if (slot < 0 || slot >= ks::kon::kMaxPedals || ! konRacks[(size_t) slot]) { error = "No pedals here"; return false; }
                auto& r = *konRacks[(size_t) slot];
                if (id == r.loadedId() && ! id.empty()) { if (cur) *cur = r.controlValues(); return true; }
                const bool ok = r.load (id, error, names);
                if (ok && cur) *cur = r.controlValues();
                if (! id.empty() || ok) Logger::writeToLog ("Konsole pedal " + String (slot + 1) + ": " + (id.empty() ? String ("put away") : (ok ? "loaded " : "couldn't load ") + String (id) + (ok ? String() : ": " + String (error))));
                return ok;
            };
            kr.pedalParams = [this] (int slot) { return slot >= 0 && slot < ks::kon::kMaxPedals && konRacks[(size_t) slot] ? konRacks[(size_t) slot]->paramsJson() : std::string ("[]"); };
            kr.pedalParam = [this] (int slot, int i, float v) { if (slot >= 0 && slot < ks::kon::kMaxPedals && konRacks[(size_t) slot]) konRacks[(size_t) slot]->setParam (i, v); };
        }
        // Konsole (0.7.0): the projector rests while the guitar rig is up
        controller->onKonMode = [this] (bool on)
        {
            if (projector) projector->setResting (on);
            Logger::writeToLog (on ? "Konsole up: the projector rests" : "Konsole down");
        };
        rack->onChanged = [this] (const std::string& c) { controller->kalChanged (c); flush(); };
        rack->onLost = [this] (const std::string& why) { controller->kalLost (why); flush(); };
        controller->footswitchStatus = [this] { return midi ? midi->status().toStdString() : std::string(); };
        controller->audioStatus = [this] { return audio ? audio->status().toStdString() : std::string(); };
        // Keystone's own Wi-Fi. Laptop: a hidden PowerShell runs it for as long as Keystone
        // does. Pi: wifi.json for the keystone-wifi service (pi/keystone-wifi.sh), which runs
        // the access point as root.
        controller->onWifi = [this] (bool on, const std::string& ssid, const std::string& pass)
        {
           #if JUCE_WINDOWS
            stopWifi();
            if (! on) { home.getChildFile ("wifi-status.txt").replaceWithText ("Off"); return; }
            const auto script = File::getSpecialLocation (File::currentExecutableFile).getSiblingFile ("Tools").getChildFile ("Keystone Wi-Fi.ps1");
            if (! script.existsAsFile()) { home.getChildFile ("wifi-status.txt").replaceWithText ("Off: the Wi-Fi script is missing, reinstall Keystone"); return; }
            wifiProcess = std::make_unique<ChildProcess>();
            StringArray cmd { "powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-WindowStyle", "Hidden", "-File", script.getFullPathName(),
                              "-Ssid", String (ssid), "-Pass", String (pass), "-StatusFile", home.getChildFile ("wifi-status.txt").getFullPathName(),
                              "-ParentPid", String ((int) GetCurrentProcessId()) };
            if (! wifiProcess->start (cmd, 0)) { wifiProcess.reset(); home.getChildFile ("wifi-status.txt").replaceWithText ("Off: couldn't start PowerShell"); }
            else Logger::writeToLog ("Wi-Fi: starting " + String (ssid));
           #else
            DynamicObject::Ptr w (new DynamicObject());
            w->setProperty ("on", on);
            w->setProperty ("ssid", String (ssid));
            w->setProperty ("pass", String (pass));
            home.getChildFile ("wifi.json").replaceWithText (JSON::toString (var (w.get())));
           #endif
        };
        controller->wifiStatus = [this] { return home.getChildFile ("wifi-status.txt").loadFileAsString().trim().toStdString(); };

        // the projector (0.6.0): the loop on the amp, from Visuals, on the Pi's HDMI port
        projector = std::make_unique<Projector> (home.getChildFile ("Visuals"),
                                                 File::getSpecialLocation (File::currentExecutableFile).getSiblingFile ("Visuals"),
                                                 home.getChildFile ("projector.json"));
        projector->log = [] (const String& s) { Logger::writeToLog (s); };
        projector->askForPlayer = [this]
        {
            // the Pi's Wi-Fi helper runs as root when wifi.json changes, and keeps the Pi's
            // helpers up to date first: writing it again unchanged leaves the network alone
            const auto f = home.getChildFile ("wifi.json");
            if (f.existsAsFile()) f.replaceWithText (f.loadFileAsString());
        };
        // the reactive layer (0.6.1): what the bass and the effects are doing, read from the
        // projector's thread about 30 times a second (meters and params are atomics)
        projector->feed = [this]
        {
            ks::visuals::Feed f;
            const auto m = engine.meters();
            f.level = m.listenLevel;
            f.high = m.listenHigh;
            f.onsets = m.onsets;
            f.onsetStrength = m.onsetStrength;
            f.notePc = m.notePc;
            f.noteClarity = m.noteClarity;
            f.key = (int) std::lround (engine.getParam (ks::P::SongKey)) - 1;
            f.bitrot = engine.getParam (ks::P::BitrotOn) > 0.5f && m.rig == 0;
            f.bitrotAmount = m.bitrotActive ? m.bitrot : 0.4f;
            f.hold = engine.getParam (ks::P::GrOn) > 0.5f && engine.getParam (ks::P::GrHold) > 0.5f && m.rig == 0;
            f.drone = m.droneLayers > 0;
            f.space = (engine.getParam (ks::P::DlOn) > 0.5f || engine.getParam (ks::P::RvOn) > 0.5f) && m.rig == 0;
            f.runaway = engine.runawayAmount();
            return f;
        };
        projector->listening = [this] (bool on) { engine.setListening (on); };
        controller->onProjector = [this] (const std::string& line) { projector->handleMessage (line); };
        projector->start();

       #if JUCE_WINDOWS || JUCE_LINUX
        // Update firmware. Laptop: hand the installer to the "Keystone Update" task (Tools\Update.ps1),
        // which installs it with administrator rights and puts the old version back if the
        // new one doesn't start. Pi: pi/keystone-update.sh, the same with two install slots
        controller->onFirmware = [this] (const std::string& file, const std::string& version) -> std::string
        {
            const File installer (String::fromUTF8 (file.c_str()));
           #if JUCE_WINDOWS
            if (! installer.hasFileExtension ("exe")) return "That update is for the Pi, not the laptop";
           #else
            if (! installer.getFileName().endsWith ("-linux-arm64.tar.gz")) return "That update is for the laptop, not the Pi";
           #endif
            auto* r = new DynamicObject();
            r->setProperty ("installer", installer.getFullPathName());
            r->setProperty ("version", String (version));
            r->setProperty ("from", String (ks::Controller::kVersion));
            if (! installer.getSiblingFile ("request.json").replaceWithText (JSON::toString (var (r))))
                return "Couldn't save the update request";
           #if JUCE_LINUX
            // Pi: keystone-update.path sees request.json and runs the updater (A/B slots)
            Logger::writeToLog ("Update firmware: asked the Pi's updater for " + installer.getFileName());
            return {};
           #else
            ChildProcess task;
            if (! task.start (StringArray { "schtasks.exe", "/run", "/tn", "Keystone Update" }, ChildProcess::wantStdOut | ChildProcess::wantStdErr))
                return "Couldn't start the updater";
            const String said = task.readAllProcessOutput().trim();
            task.waitForProcessToFinish (10000);
            if (task.getExitCode() != 0)
            {
                Logger::writeToLog ("Update firmware: schtasks said " + said);
                installer.getSiblingFile ("request.json").deleteFile();
                // the installer stays in Documents\Keystone\Updates, ready to run by hand
                return "The laptop's updater needs setting up once: on the laptop, open Documents\\Keystone\\Updates and run "
                       + installer.getFileName().toStdString() + ". After that, updates install from the phone by themselves";
            }
            Logger::writeToLog ("Update firmware: handed " + installer.getFileName() + " to the updater");
            return {};
           #endif
        };
       #endif
    }

public:
    Health health()
    {
        Health h;
        const double now = Time::getMillisecondCounterHiRes() * 0.001;
        const auto m = engine.meters();
        h.version = ks::Controller::kVersion;
        h.song = String (controller->songName (controller->currentSong()));
        h.songNumber = controller->currentSong() + 1;
        h.uptimeSec = now - startedAt;
        h.audioOk = audio && audio->running() && audio->onAudioInterface();
        h.audioText = audio ? audio->status() : String();
        h.inDb = Decibels::gainToDecibels (m.inPeak, -100.0f);
        h.inChannel = audio ? audio->inputChannel() : 1;
        h.inputDead = h.audioOk && m.inPeak < 1.0e-6f;
        h.fsOk = midi && midi->connected();
        h.fsText = midi ? midi->status().fromFirstOccurrenceOf ("Connected: ", false, false) : String();
        if (h.fsText.isEmpty() && midi) h.fsText = midi->status();
        h.fsAgoSec = lastFsTime < 0 ? -1 : now - lastFsTime;
        h.fsLast = lastFsName;
        h.expPos = m.pedal < 0 ? 0.0f : m.pedal;
        const double et = lastExpTime.load();
        h.expAgoSec = et < 0 ? -1 : now - et;
        h.expCalibrated = pedals.heel != 0 || pedals.toe != 127 || pedals.reversed;
        h.expReversed = pedals.reversed;
        h.outDb = Decibels::gainToDecibels (m.outPeak, -100.0f);
        h.limDb = m.limiterReduction;
        h.cpu = audio ? audio->cpuLoad() : 0.0f;
        h.dropouts = audio ? audio->dropouts() : 0;
        dropHistory.push_back ({ now, h.dropouts });
        while (! dropHistory.empty() && now - dropHistory.front().first > 60) dropHistory.pop_front();
        h.dropoutsRecent = dropHistory.empty() ? 0 : h.dropouts - dropHistory.front().second;
        h.light = m.light;
        // the machine itself, read every 5 s (vcgencmd is a separate program on the Pi)
        if (now - sysReadAt >= 5.0 || sysReadAt < 0) { sys = SystemHealth::read (home); hardwareWatchdog = SystemdWatchdog::hardwareState(); sysReadAt = now; }
        h.tempC = sys.tempC; h.fanRpm = sys.fanRpm;
        h.hasPower = sys.hasPower; h.underVoltNow = sys.underVoltNow; h.underVoltEver = sys.underVoltEver;
        h.throttledNow = sys.throttledNow; h.throttledEver = sys.throttledEver;
        h.freeMb = sys.freeMb; h.memUsedMb = sys.memUsedMb; h.memTotalMb = sys.memTotalMb;
        h.reconnects = audio ? audio->reconnects() : 0;
        h.projJson = projector ? projector->statusJson() : String();
        if (servicePin.here())
        {
            h.svcOn = true;
            h.svcOk = servicePin.available() && serviceButton.healthOk (now);
            h.svcFitted = servicePin.available() && serviceButton.fitted() == ks::ServiceButton::Fitted::Fitted;
            h.svcText = servicePin.available() ? String (serviceButton.healthText (now)) : servicePin.problem;
        }
       #if JUCE_LINUX
        h.wdOn = true;
        h.wdKeystone = watchdog.systemd.on();
        h.wdHardware = hardwareWatchdog;
       #endif
        h.phones = link.clientCount();
        h.phoneAddresses = link.clientAddresses().joinIntoString (", ");
        h.laptopAddresses = link.addresses();
        h.watchVersion = link.watchVersion();
        h.watchAddress = link.watchAddress();
        h.watchUpdate = watchApk.shouldOffer (ks::Controller::kVersion, h.watchVersion);
        return h;
    }

private:
    void showWindow()
    {
#if KEYSTONE_TRAY
        if (window == nullptr)
        {
            auto* view = new status::View();
            view->getHealth = [this] { return cachedHealth; };
            view->onRestart = [this] { audio->restart(); };
            view->onOpenFolder = [this] { home.startAsProcess(); };
            view->onHide = [this] { if (window) window->setVisible (false); };
            window = std::make_unique<status::Window> (view);
        }
        window->setVisible (true);
        window->toFront (true);
#endif
    }

    void flush()
    {
        for (auto& b : controller->takeBroadcasts()) link.broadcast (String::fromUTF8 (b.c_str()));
    }

    String statusText() const
    {
        return "Keystone " + String (ks::Controller::kVersion) + "\n"
               + (audio ? audio->status() : String()) + "\n"
               + "Footswitches: " + (midi ? midi->status() : String()) + "\n"
               + "Phones connected: " + String (link.clientCount()) + " (" + link.addresses() + ")\n"
               + "Song: " + String (controller->songName (controller->currentSong()));
    }

    void timerCallback() override
    {
        watchdog.lastBeat.store (Time::currentTimeMillis());
        try { tickSafely(); }
        catch (const std::exception& e) { Logger::writeToLog ("Error in the main loop: " + String (e.what())); }
    }

    void tickSafely()
    {
        const double now = Time::getMillisecondCounterHiRes() * 0.001;
        if (++heartbeatTick >= 6000)   // once a minute
        {
            heartbeatTick = 0;
            Logger::writeToLog ("Still running. Phones connected: " + String (link.clientCount()) + ". " + (audio ? audio->status() : String())
                                + ". CPU " + String (audio ? audio->cpuLoad() * 100.0f : 0.0f, 1) + "%. Bass input peak "
                                + String (Decibels::gainToDecibels (engine.meters().inPeak, -100.0f), 0) + " dB. Dropouts so far "
                                + String (audio ? audio->dropouts() : 0) + (engine.meters().light ? ". Effects in light mode" : ""));
        }
        controller->tick (now);
        // the service button on the back, 20 times a second (0.6.2)
        if (++serviceTick >= 5) { serviceTick = 0; tickServiceButton (now); tickPowerKey (now); }
        flush();
        // the pedal's lights about 50 times a second (Song mode's fade and the tuner want it
        // smooth), the floor screen about 25
        if (++lightsTick >= 2)
        {
            lightsTick = 0;
            updateFloor (now);
        }
        // health once a second: the status window and the phone's Health page
        if (++healthTick >= 100)
        {
            healthTick = 0;
            cachedHealth = health();
            checkFloorHealth (now);
            const auto healthJson = cachedHealth.toJson();
            if (link.clientCount() > 0) link.broadcast (healthJson, true);
            { const ScopedLock sl (healthLock); healthJsonCopy = healthJson; }
            if (++historyTick >= 5) { historyTick = 0; history.add (healthJson); }   // the report's black box
        }
        // meters about 25 times a second
        if (++meterTick >= 4)
        {
            meterTick = 0;
            if (link.clientCount() > 0)
                link.broadcast (String::fromUTF8 (controller->meterJson (audio->cpuLoad(), audio->bufferSize(), audio->sampleRate(), audio->latencyMs()).c_str()), true, true);
        }
        // pedal settings saved by another Flip Fella plugin reload within a couple of seconds
        if (++settingsTick >= 200)
        {
            settingsTick = 0;
            const auto t = PedalSettings::file().getLastModificationTime();
            if (t != lastPedalFileTime) { lastPedalFileTime = t; pedals.load(); midi->setWanted (pedals.footDevice); }
#if JUCE_WINDOWS
            SetThreadExecutionState (ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_AWAYMODE_REQUIRED);
#endif
        }
    }

    // ---- the pedal's lights and floor screen ----
    void raiseAlert (const String& top, const String& bottom, const String& note, bool warning, double now)
    {
        alert = { top, bottom, note, warning, now + 5.0 };
        Logger::writeToLog ("Floor screen alert: " + top + " " + bottom + ". " + note);
    }

    static float piTemperature()
    {
       #if JUCE_LINUX
        return File ("/sys/class/thermal/thermal_zone0/temp").loadFileAsString().trim().getIntValue() / 1000.0f;
       #else
        return 0;
       #endif
    }

    static bool hdmiConnected()
    {
       #if JUCE_LINUX
        for (auto& d : File ("/sys/class/drm").findChildFiles (File::findDirectories, false, "*HDMI*"))
            if (d.getChildFile ("status").loadFileAsString().trim() == "connected") return true;
       #endif
        return false;
    }

    // once a second, with the health: the Audio light, the projector and the alerts
    void checkFloorHealth (double now)
    {
        const auto& h = cachedHealth;
        const float temp = piTemperature();
        const bool hot = temp >= 80.0f;
        // Audio light: red with no audio or a dropout in the last minute, amber when the Pi is
        // busy or hot or the bass input is digital silence
        audioLight = (! h.audioOk || h.dropoutsRecent > 0) ? 2 : (h.cpu > 0.8f || temp >= 75.0f || h.inputDead) ? 1 : 0;
        projectorOn = hdmiConnected();
        const bool started = h.uptimeSec > 10;   // the odd dropout while the audio starts doesn't count
        if (audioWasOk && ! h.audioOk) raiseAlert ("AUDIO", "LOST", "PLUG THE INTERFACE BACK IN", false, now);
        else if (started && h.audioOk && h.dropouts > lastDropouts) raiseAlert ("AUDIO", "DROPOUT", "KEYSTONE KEPT GOING", true, now);
        if (hot && ! piWasHot) raiseAlert ("PI", "HOT", "KEYSTONE IS FINE FOR NOW", true, now);
        lastDropouts = h.dropouts;
        audioWasOk = h.audioOk;
        piWasHot = hot;
    }

    void updateFloor (double now)
    {
        const auto m = engine.meters();
        const int cur = controller->currentSong();
        if (cur != lastSong)
        {
            // the phrase counter starts with the part; in Song mode the lights wipe across (0.6.21)
            if (lastSong >= 0 && controller->footMode() == 1 && controller->rig() == 0 && ! controller->kaleidoscope())
            {
                wipeAt = now;
                wipePart = controller->isPart (cur);
            }
            lastSong = cur; partStartedAt = now; lastActive = now;
        }

        // the watch going
        const bool watchOn = controller->watchConnected();
        if (watchWas && ! watchOn) raiseAlert ("WATCH", "LOST", watchWasLive ? "BITROT GLIDES BACK" : "CHECK THE WATCH", false, now);
        watchWas = watchOn;
        watchWasLive = controller->watchLive();

        // ---- lights ----
        ks::lights::Input in;
        const bool kal = controller->kaleidoscope();
        if (controller->kalLoaded() != kalLoggedId && rack && rack->running() && rack->loadedId() == controller->kalLoaded())
        {
            // a pedal loaded: how it's set, for reports (0.6.21)
            kalLoggedId = controller->kalLoaded();
            kalExpLogged = false; kalFsLogged = false;
            String line;
            for (const char* n : { "Section", "Model", "Setting", "Treadle", "Expression moves", "Bypass", "Input", "Low Anchor", "Level" })
            {
                const auto t = rack->paramText (n);
                if (! t.empty()) line << n << " " << String (t) << ", ";
            }
            Logger::writeToLog ("Kaleidoscope: " + String (kalLoggedId) + " loaded. " + line + "footswitch channel " + String (pedals.fsChannel[0])
                                + ", pedal channel " + String (pedals.expChannel) + " CC " + String (pedals.expCC));
        }
        else if (controller->kalLoaded().empty()) kalLoggedId.clear();
        const auto* kalInfo = kal ? ks::findPedal (controller->kalLoaded()) : nullptr;
        const uint32_t kalColour = kalInfo != nullptr ? (uint32_t) std::strtoul (kalInfo->colour + 1, nullptr, 16) : 0xC8C8C8;
        in.eyes.rig = kal ? 2 : controller->rig();
        in.eyes.kal = { (uint8_t) (kalColour >> 16), (uint8_t) (kalColour >> 8), (uint8_t) kalColour };
        in.eyes.footMode = controller->footMode();
        in.eyes.bank = controller->bank();
        in.eyes.tuner = m.tunerOn;
        in.eyes.noteHeard = m.tunerMidi >= 0;
        in.eyes.cents = m.tunerCents;
        in.eyes.bpm = engine.getParam (ks::P::Tempo);
        in.eyes.now = now;
        // hold jobs (0.6.19)
        const int held = (int) controller->heldJob();
        if (held != heldWas) { heldWas = held; heldSince = now; }
        in.eyes.held = held;
        in.eyes.heldSince = heldSince;
        const bool keystoneRig = ! kal && controller->rig() == 0;
        in.gloss = keystoneRig && engine.getParam (ks::P::GlossOn) > 0.5f;
        in.slap = keystoneRig && engine.getParam (ks::P::CompSlap) > 0.5f;
        in.driveVoice = (int) std::lround (engine.getParam (ks::P::DriveVoice));
        in.tapping = controller->tapping();
        in.lastTap = controller->lastTapAt();
        const auto combo = controller->comboHold (now);
        in.combo = combo.progress;
        in.phone = link.phoneCount() > 0;
        in.watch = watchOn;
        in.watchLive = controller->watchLive();
        in.projector = projectorOn;
        in.audio = audioLight;
        const double et = lastExpTime.load();
        in.pedalShow = in.watchLive || (et > 0 && now - et < 3.0);
        const float jobs[5] = { m.dirt, m.wah, m.volume, m.bloom, m.bitrot };
        in.pedal = in.eyes.rig == 1 ? m.melt : jobs[std::clamp (m.pedalTarget, 0, 4)];
        in.partStartedAt = partStartedAt;
        for (int b = 0; b < 3; ++b) for (int sw = 0; sw < 3; ++sw) in.fx[b][sw] = controller->effectOn (b, sw);
        in.drone = controller->droneOn();
        in.speckleHold = engine.getParam (ks::P::GrHold) > 0.5f;
        in.nextPart = cur + 1 < controller->songCount() && controller->isPart (cur + 1);
        const ks::P kud[4] = { ks::P::KMuteOn, ks::P::KWahOn, ks::P::KRoomOn, ks::P::KTapeOn };
        for (int i = 0; i < 4; ++i) in.kuddle[i] = engine.getParam (kud[i]) > 0.5f;
        // 0.6.21: the input meter, the note ripple, Song mode's wipe, sleep and the goodbye
        const double dt = std::clamp (now - lastLightsAt, 0.0, 0.5);
        lastLightsAt = now;
        const float inDb = Decibels::gainToDecibels (m.inPeak, -100.0f);
        inputHoldDb = std::max (inDb, inputHoldDb - (float) (30.0 * dt));
        in.inputMeter = engine.getParam (ks::P::LightMeter) > 0.5f;
        in.inputDb = inputHoldDb;
        if (m.onsets != lastOnsets)
        {
            lastOnsets = m.onsets;
            lastOnsetAt = now;
            onsetStrength = std::clamp ((m.onsetStrength - 1.0f) * 0.5f + 0.3f, 0.2f, 1.0f);
            lastActive = now;
        }
        in.ripple = engine.getParam (ks::P::LightRipple) > 0.5f;
        in.lastOnset = lastOnsetAt;
        in.onsetStrength = onsetStrength;
        in.wipeAt = wipeAt;
        in.wipePart = wipePart;
        // asleep after a few minutes with nothing played or pressed; anything wakes it straight away
        if (lastActive <= 0) lastActive = now;
        if (inDb > -40.0f || m.tunerOn || in.tapping || in.combo >= 0 || in.pedalShow || held != 0) lastActive = now;
        if (lastFsTime > lastActive) lastActive = lastFsTime;
        static const double sleepAfter[4] = { 0, 120, 300, 600 };
        const int sl = std::clamp ((int) std::lround (engine.getParam (ks::P::LightSleep)), 0, 3);
        const bool asleep = sl > 0 && now - lastActive > sleepAfter[sl];
        sleepLevel = asleep ? std::min (1.0f, sleepLevel + (float) (dt / 3.0)) : std::max (0.0f, sleepLevel - (float) (dt / 0.25));
        in.sleep = sleepLevel;
        in.goodbyeAt = goodbyeAt;
        lights.show (ks::lights::frame (in), now);
        if (lights.connected() != lightsWere)
        {
            lightsWere = lights.connected();
            Logger::writeToLog (lightsWere ? "Pedal lights: Pixel Trinkey on " + String (lights.device()) : "Pedal lights: Pixel Trinkey gone");
        }

        // ---- floor screen, every other time ----
        if (! screen.ready() || (++screenTick & 1)) return;
        ks::floor::View v;
        auto name = [this] (int i) { auto n = controller->songName (i); if (! n.empty() && n[0] == '/') n.erase (0, 1); return n; };
        if (now < splashUntil)
        {
            v.screen = ks::floor::Screen::Splash;
            if (controller->value (ks::P::RoomOn) > 0.5f)
                v.splashNote = "ROOM EQ: " + String (ks::formatValue (ks::P::RoomPick, controller->value (ks::P::RoomPick))).toUpperCase().toStdString();
        }
        else if (now < alert.until)
        {
            v.screen = ks::floor::Screen::Alert;
            v.alertTop = alert.top.toStdString();
            v.alertBottom = alert.bottom.toStdString();
            v.alertNote = alert.note.toStdString();
            v.alertWarning = alert.warning;
            v.alertSeconds = (int) std::ceil (alert.until - now);
        }
        else if (m.tunerOn)
        {
            static const char* notes[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
            v.screen = ks::floor::Screen::Tuner;
            if (m.tunerMidi >= 0) v.note = notes[m.tunerMidi % 12];
            v.cents = std::round (m.tunerCents);
            v.muted = engine.getParam (ks::P::TunerMute) > 0.5f;
        }
        else if (in.tapping)
        {
            v.screen = ks::floor::Screen::TapTempo;
            v.bpm = engine.getParam (ks::P::Tempo);
            v.taps = controller->tapsSinceArmed();
        }
        else if (controller->konsole())
        {
            v.screen = ks::floor::Screen::Konsole;
            const auto f = controller->konsoleRig().floor();
            v.konPreset = f.preset; v.konMode = f.mode; v.konScene = f.scene; v.konNames = f.names; v.konOn = f.on; v.konHold = f.holding;
            v.preset = f.preset;   // Loop mode shows it when there's no loop yet (0.7.3)
            v.loopState = f.loopState; v.loopPos = f.loopPos; v.loopSeconds = f.loopSecs; v.loopLayers = f.loopLayers; v.loopD = f.loopD;
            v.loopDWord = f.dJob; v.loopCatch = f.catchWord;
            v.bpm = (float) f.bpm;
        }
        else if (kal)
        {
            v.screen = ks::floor::Screen::Kaleidoscope;
            if (kalInfo != nullptr)
            {
                v.kalName = kalInfo->name; v.kalFrom = kalInfo->from;
                // what the switches and the pedal do; a pedal whose switches change with one of its
                // controls (Divebomb's Section) is read once a second (0.6.21)
                if (rack && now - kalAltCheckedAt > 1.0)
                {
                    kalAltCheckedAt = now;
                    if (*kalInfo->altParam != 0) kalAlt = String (rack->paramText (kalInfo->altParam)).equalsIgnoreCase (kalInfo->altValue);
                    // the pedal's own Expression Target, as set on the phone
                    String target (rack->paramText ("Expression Target"));
                    if (target.isEmpty()) target = String (rack->paramText ("Expression target"));
                    kalExpLive = target.startsWithIgnoreCase ("Auto") ? String() : target.toUpperCase();
                }
                const bool alt = *kalInfo->altParam != 0 && kalAlt;
                const auto& sw = alt ? kalInfo->altSw : kalInfo->sw;
                for (size_t i = 0; i < 4; ++i) { v.kalTap[i] = sw[i].label; v.kalHold[i] = sw[i].holdShort; }
                v.kalExp = kalExpLive.isNotEmpty() ? kalExpLive.toStdString() : std::string (alt ? kalInfo->altExp : kalInfo->exp);
                v.kalCombo = kalInfo->comboShort;
            }
            else if (! controller->kalLoaded().empty()) v.kalName = controller->kalLoaded();
            v.kalColour = kalColour;
        }
        else if (controller->rig() == 1)
        {
            v.screen = ks::floor::Screen::Kuddle;
            v.preset = name (cur);
            if (controller->loopMode())   // Kuddle's Loop mode (0.6.29)
            {
                const auto li = engine.loopInfo();
                static const char* dWords[] = { "HALF", "REVERSE", "TAPE STOP" };
                static const char* bars[] = { "1 BAR", "2 BARS", "4 BARS" };
                v.kudLoop = true;
                v.loopState = li.state; v.loopPos = li.position; v.loopSeconds = li.seconds; v.loopLayers = li.layers; v.loopD = li.dOn;
                v.loopDWord = dWords[std::clamp ((int) std::lround (controller->value (ks::P::KLoopD)), 0, 2)];
                v.loopCatch = bars[std::clamp ((int) std::lround (controller->value (ks::P::KLoopCatch)), 0, 2)];
            }
        }
        else if (controller->footMode() == 1)
        {
            v.screen = ks::floor::Screen::Song;
            int head = cur;
            while (head > 0 && controller->isPart (head)) --head;
            v.song = name (head);
            if (controller->isPart (cur)) v.part = name (cur);
            else if (cur + 1 < controller->songCount() && controller->isPart (cur + 1)) v.part = "Start";
            if (cur + 1 < controller->songCount())
            {
                v.nextIsSong = ! controller->isPart (cur + 1);
                v.next = name (cur + 1);
            }
            v.songNumber = controller->songNumber (cur);
            v.songCount = controller->songsOnly();
            v.bpm = engine.getParam (ks::P::Tempo);
        }
        else
        {
            v.screen = ks::floor::Screen::Stomp;
            v.bank = controller->bank();
            v.capture = controller->captureShortName();
            for (int b = 0; b < 3; ++b) for (int sw = 0; sw < 3; ++sw) v.fx[b][sw] = in.fx[b][sw];
            v.drone = in.drone;
            v.speckleHold = in.speckleHold;
            v.driveVoice = in.driveVoice;
            v.flipWord = engine.getParam (ks::P::PreBlendB) > 0.5f ? "CUT" : "GROWL";
            v.watchReady = watchOn;
        }
        // hold jobs on every screen that shows them (0.6.19)
        v.held = (ks::floor::Held) held;
        v.blink = std::fmod (now - heldSince, 0.8) < 0.4;
        v.gloss = in.gloss;
        v.slap = in.slap;
        if (v.screen == ks::floor::Screen::Song) v.drone = in.drone;
        if (combo.progress >= 0)
        {
            v.combo = std::round (combo.progress * 20.0f) / 20.0f;   // a step at a time, so the screen isn't redrawn every tick
            v.comboTarget = combo.target;
        }
        if (held == 0) v.blink = false;
        screen.show (v);
    }

    // the service button: jobs happen on letting go (see keystone/ServiceButton.h)
    void tickServiceButton (double now)
    {
        const int v = servicePin.read (now);
        if (v < 0)
        {
            if (servicePin.problem != serviceProblemLogged && servicePin.here())
            {
                serviceProblemLogged = servicePin.problem;
                Logger::writeToLog ("Service button: " + servicePin.problem);
            }
            return;
        }
        if (serviceProblemLogged.isNotEmpty() || ! serviceLoggedReady) { serviceProblemLogged = {}; serviceLoggedReady = true; Logger::writeToLog ("Service button: reading GPIO 3"); }
        using SB = ks::ServiceButton;
        const auto action = serviceButton.update (v == 1, now);
        const auto stage = serviceButton.currentStage();
        if (stage != serviceStage)
        {
            if (stage == SB::Stage::Shutdown) controller->notify ("LET GO TO SHUT DOWN");
            else if (stage == SB::Stage::WifiReset) controller->notify ("LET GO TO RESET THE WI-FI");
            else if (stage == SB::Stage::Stuck && serviceButton.fitted() == SB::Fitted::Fitted)
            {
                controller->notify ("SERVICE BUTTON STUCK: IGNORED");
                Logger::writeToLog ("Service button: reads pressed for over 20 s, ignoring it until it lets go (check its wires)");
            }
            serviceStage = stage;
        }
        if (action == SB::Action::Shutdown) shutDownFromButton ("Service button");
        else if (action == SB::Action::WifiReset) wifiResetFromButton ("Service button");
    }

    void shutDownFromButton (const String& which)
    {
        if (goodbyeAt >= 0) return;   // already on its way
        Logger::writeToLog (which + ": shutting the Pi down");
        controller->notify ("SHUTTING DOWN");
        // the lights say goodbye first (0.6.22), then the Pi goes off
        goodbyeAt = Time::getMillisecondCounterHiRes() * 0.001;
        Timer::callAfterDelay ((int) (ks::lights::kGoodbyeFor * 1000) + 100, [this] { askPower ("off"); });
    }

    void wifiResetFromButton (const String& which)
    {
        // Keystone's own network off: the Pi goes back onto the networks it knows, your hotspot
        Logger::writeToLog (which + ": Wi-Fi reset, Keystone's network off");
        controller->handleMessage (R"({"t":"wifi","on":false})", [] (const std::string&) {});
        controller->notify ("BACK ON YOUR HOTSPOT");
    }

    // the power button on J2 (0.6.23): hold 2 s to shut down, three quick taps for the Wi-Fi.
    // Turning the Pi on is the Pi's own hardware.
    void tickPowerKey (double now)
    {
        for (const auto& e : powerKeyInput.poll (now))
        {
            if (e.down) { powerKey.press (now); lastFsTime = now; }
            else if (powerKey.release (now) == ks::PowerKey::Action::WifiReset) wifiResetFromButton ("Power button");
        }
        if (powerKeyInput.found() != powerKeyWasFound)
        {
            powerKeyWasFound = powerKeyInput.found();
            Logger::writeToLog (powerKeyWasFound ? "Power button: listening (hold 2 s to shut down, three taps for the Wi-Fi)"
                                                 : "Power button: " + powerKeyInput.problem);
        }
        const auto stage = powerKey.stage (now);
        if (stage != powerKeyStage)
        {
            if (stage == ks::PowerKey::Stage::Holding) controller->notify ("KEEP HOLDING TO SHUT DOWN");
            powerKeyStage = stage;
        }
        if (powerKey.tick (now) == ks::PowerKey::Action::Shutdown) shutDownFromButton ("Power button");
    }

    // keystone-power.path sees power.json and shuts the Pi down or restarts it as root
    // (pi/keystone-power.sh). Everything's saved first.
    void askPower (const String& what)
    {
        flush();
        screen.stop (true);   // dark and asleep before the Pi goes (0.6.23)
       #if JUCE_LINUX
        DynamicObject::Ptr p (new DynamicObject());
        p->setProperty ("do", what);
        p->setProperty ("at", Time::currentTimeMillis());
        home.getChildFile ("power.json").replaceWithText (JSON::toString (var (p.get())));
       #else
        ignoreUnused (what);
       #endif
    }

    void stopWifi()
    {
        if (wifiProcess) { wifiProcess->kill(); wifiProcess.reset(); }
    }

    File home, captures;
    std::unique_ptr<FileLogger> logger;
    ks::Engine engine;
    Keeper keeper;
    PedalSettings pedals;
    std::unique_ptr<ks::Controller> controller;
    std::unique_ptr<ChildProcess> wifiProcess;   // the laptop's own network (Tools\Keystone Wi-Fi.ps1)
    std::unique_ptr<PedalRack> rack;   // Kaleidoscope's pedal (declared before the audio, so it outlives it)
    // Konsole's pedal slots (0.7.4): Konsole plays them from inside the engine, through these
    struct KonHost : ks::kon::PedalHost
    {
        PedalRack* rack = nullptr;
        void process (const char* pedal, float* io, int n, double bpm, const float* controls, int count) override
        {
            if (rack != nullptr) rack->processInsert (pedal, io, n, bpm, controls, count);
        }
    };
    std::array<std::unique_ptr<PedalRack>, ks::kon::kMaxPedals> konRacks;
    std::array<KonHost, ks::kon::kMaxPedals> konHosts;
    std::unique_ptr<AudioHost> audio;
    std::unique_ptr<DirectMidiInput> midi;
    std::unique_ptr<Housekeeping> housekeeping;
    LinkServer link;
    // the watch app in Keystone's own package, for the watch to update itself (0.6.6)
    WatchApk watchApk { File::getSpecialLocation (File::currentExecutableFile).getSiblingFile ("Watch").getChildFile ("Keystone-Watch.apk") };
#if KEYSTONE_TRAY
    std::unique_ptr<Tray> tray;
#endif
    std::atomic<int> learnTarget { -1 }, lastExpRaw { 0 };
    int meterTick = 0, settingsTick = 0, heartbeatTick = 0, healthTick = 95, lightsTick = 0;
    PixelLink lights;    // the pedal's lights (a Pixel Trinkey on USB)
    FloorPanel screen;   // the floor screen in the lid, on the EYESPI Beret
    // what the lights and screen follow
    double splashUntil = 0, partStartedAt = 0;
    int heldWas = 0; double heldSince = 0;   // the hold job running, and since when (0.6.19)
    int lastSong = -1, audioLight = 0, lastDropouts = 0, screenTick = 0;
    bool projectorOn = false, watchWas = false, watchWasLive = false, audioWasOk = false, piWasHot = false, lightsWere = false;
    struct Alert { String top, bottom, note; bool warning = false; double until = 0; } alert;
    double startedAt = Time::getMillisecondCounterHiRes() * 0.001;
    double lastFsTime = -1;
    // the lights' extras (0.6.21)
    double lastLightsAt = 0, lastOnsetAt = -10, wipeAt = -10, lastActive = 0, goodbyeAt = -1, kalAltCheckedAt = -10;
    int lastOnsets = 0;
    float inputHoldDb = -100, onsetStrength = 0, sleepLevel = 0;
    bool wipePart = false, kalAlt = false;
    std::string kalLoggedId;
    String kalExpLive;
    std::atomic<bool> kalExpLogged { false }, kalFsLogged { false };
    SystemHealth sys;
    std::unique_ptr<Projector> projector;
    double sysReadAt = -1;
    String hardwareWatchdog;
    String lastFsName;
    std::atomic<double> lastRawFs { -1.0e9 };   // when the last footswitch message came in, ms
    std::atomic<double> lastExpTime { -1.0 };
    std::deque<std::pair<double, int>> dropHistory;
    Health cachedHealth;
#if KEYSTONE_TRAY
    std::unique_ptr<status::Window> window;
#endif
    Watchdog watchdog;
    Time lastPedalFileTime;
    ServicePin servicePin;
    ks::ServiceButton serviceButton;
    PowerKeyInput powerKeyInput;
    ks::PowerKey powerKey;
    ks::PowerKey::Stage powerKeyStage = ks::PowerKey::Stage::Idle;
    bool powerKeyWasFound = false;
    ks::ServiceButton::Stage serviceStage = ks::ServiceButton::Stage::Idle;
    int serviceTick = 0;
    String serviceProblemLogged;
    bool serviceLoggedReady = false;
    // Send report: the health black box and the report maker (last, so it stops first)
    HealthHistory history;
    CriticalSection healthLock;
    String healthJsonCopy;
    int historyTick = 0;
    ReportMaker reports;
};

static void midiSink (const MidiMessage& m)
{
    if (theApp != nullptr) theApp->handleMidi (m);
}

START_JUCE_APPLICATION (KeystoneApp)
