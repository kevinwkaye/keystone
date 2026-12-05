#include "AudioHost.h"

#if JUCE_LINUX
 #include <pthread.h>
 #include <sched.h>
 #include <unistd.h>
#endif

using namespace juce;

AudioHost::AudioHost (ks::Engine& e, Keeper& k, PedalRack* pedals) : engine (e), keeper (k), rack (pedals)
{
    engine.setHostRecords (true);   // takes record the output after Kaleidoscope's pedal joins it
}

AudioHost::~AudioHost() { stop(); }

bool AudioHost::nameMatches (const String& name, const String& preferred)
{
    if (preferred.isNotEmpty()) return name.containsIgnoreCase (preferred);
    // the UM2 appears as "USB Audio CODEC" on Windows and "UMC" or "UM2" on Linux
    for (auto* want : { "UM2", "USB Audio CODEC", "Behringer", "U-PHORIA" })
        if (name.containsIgnoreCase (want)) return true;
    return false;
}

void AudioHost::start (const String& preferredDevice, int preferredBuffer)
{
    wantDevice = preferredDevice;
    wantBuffer = preferredBuffer;
    if (! tryOpen()) Logger::writeToLog ("Audio: no device yet (" + lastError + "), retrying every 3 seconds");
    startTimer (3000);
}

void AudioHost::stop()
{
    stopTimer();
    deviceManager.removeAudioCallback (this);
    deviceManager.closeAudioDevice();
}

String AudioHost::deviceList()
{
    String s;
    for (auto* type : deviceManager.getAvailableDeviceTypes())
    {
        type->scanForDevices();
        s << type->getTypeName() << "\n  inputs: " << type->getDeviceNames (true).joinIntoString (", ")
          << "\n  outputs: " << type->getDeviceNames (false).joinIntoString (", ") << "\n";
    }
    return s;
}

bool AudioHost::tryOpen()
{
    deviceManager.removeAudioCallback (this);
    deviceManager.closeAudioDevice();

#if JUCE_WINDOWS
    // Exclusive talks to the interface directly; Shared goes through Windows' own mixer,
    // which copes better with some USB interfaces that drop data in exclusive mode
    // ASIO goes through an ASIO driver (ASIO4ALL, or the interface's own), which many USB
    // interfaces need for clean low latency on Windows
    const int mode = (int) std::lround (engine.getParam (ks::P::OutMode));
    const StringArray typeOrder = mode == 2 ? StringArray { "ASIO", "Windows Audio (Exclusive Mode)", "Windows Audio (Low Latency Mode)", "Windows Audio" }
                                : mode == 1 ? StringArray { "Windows Audio (Low Latency Mode)", "Windows Audio", "Windows Audio (Exclusive Mode)" }
                                            : StringArray { "Windows Audio (Exclusive Mode)", "Windows Audio (Low Latency Mode)", "Windows Audio" };
#elif JUCE_LINUX
    const StringArray typeOrder { "ALSA", "JACK" };
#else
    const StringArray typeOrder { "CoreAudio" };
#endif
    auto& types = deviceManager.getAvailableDeviceTypes();
    for (const auto& typeName : typeOrder)
    {
        AudioIODeviceType* type = nullptr;
        for (auto* t : types) if (t->getTypeName() == typeName) type = t;
        if (type == nullptr) continue;
        type->scanForDevices();
        const auto ins = type->getDeviceNames (true), outs = type->getDeviceNames (false);
        String in, out;
        for (const auto& n : ins) if (in.isEmpty() && nameMatches (n, wantDevice)) in = n;
        for (const auto& n : outs) if (out.isEmpty() && nameMatches (n, wantDevice)) out = n;
        bool found = in.isNotEmpty() && out.isNotEmpty();
        const bool asio = typeName == "ASIO";
        if (asio)
        {
            // one ASIO driver does input and output: the interface's own if it has one,
            // else a universal one (ASIO4ALL, FlexASIO)
            in.clear();
            for (auto* want : { "UM2", "USB Audio CODEC", "Behringer", "ASIO4ALL", "FlexASIO" })
                for (const auto& n : outs) if (in.isEmpty() && n.containsIgnoreCase (want)) in = n;
            if (in.isEmpty() && outs.size() > 0) in = outs[0];
            out = in;
            found = in.isNotEmpty();
        }
        if (in.isEmpty() && ins.size() > 0) in = ins[std::max (0, type->getDefaultDeviceIndex (true))];
        if (out.isEmpty() && outs.size() > 0) out = outs[std::max (0, type->getDefaultDeviceIndex (false))];
        if (in.isEmpty() || out.isEmpty()) { lastError = "no input or output device"; continue; }

        deviceManager.setCurrentAudioDeviceType (typeName, true);
        AudioDeviceManager::AudioDeviceSetup setup;
        deviceManager.getAudioDeviceSetup (setup);
        setup.inputDeviceName = in;
        setup.outputDeviceName = out;
        setup.useDefaultInputChannels = false;
        setup.useDefaultOutputChannels = false;
        setup.inputChannels.clear();
        setup.inputChannels.setRange (0, 2, true);
        setup.outputChannels.clear();
        setup.outputChannels.setRange (0, 2, true);
        setup.sampleRate = 48000.0;
        const int wantSamples = wantBuffer > 0 ? wantBuffer : (int) std::lround (targetBufferMs() * 0.001 * 48000.0);
        setup.bufferSize = wantSamples;
        auto err = deviceManager.setAudioDeviceSetup (setup, true);
        auto* dev = deviceManager.getCurrentAudioDevice();
        if (err.isNotEmpty() || dev == nullptr)
        {
            // try 44.1 kHz, which every class-compliant interface offers
            setup.sampleRate = 44100.0;
            err = deviceManager.setAudioDeviceSetup (setup, true);
            dev = deviceManager.getCurrentAudioDevice();
        }
        if (err.isNotEmpty() || dev == nullptr) { lastError = typeName + ": " + err; continue; }
        if (asio)
        {
            // a universal driver lists every device's channels: use the interface's pair
            const auto inNames = dev->getInputChannelNames(), outNames = dev->getOutputChannelNames();
            Logger::writeToLog ("Audio: ASIO inputs: " + inNames.joinIntoString (", ") + ". Outputs: " + outNames.joinIntoString (", "));
            auto pick = [] (const StringArray& names)
            {
                BigInteger bits;
                for (int i = 0; i < names.size(); ++i)
                    if (nameMatches (names[i], {}) && bits.countNumberOfSetBits() < 2) bits.setBit (i);
                if (bits.isZero()) bits.setRange (0, std::min (2, names.size()), true);
                return bits;
            };
            setup.inputChannels = pick (inNames);
            setup.outputChannels = pick (outNames);
            err = deviceManager.setAudioDeviceSetup (setup, true);
            dev = deviceManager.getCurrentAudioDevice();
            if (err.isNotEmpty() || dev == nullptr) { lastError = typeName + ": " + err; continue; }
        }

        // the size asked for, or the nearest the device offers at or above it
        int best = dev->getCurrentBufferSizeSamples();
        {
            String sizes;
            for (int b : dev->getAvailableBufferSizes()) sizes << b << " ";
            Logger::writeToLog ("Audio: buffer sizes offered: " + sizes.trim());
        }
        if (wantBuffer <= 0)
        {
            const int want = (int) std::lround (targetBufferMs() * 0.001 * dev->getCurrentSampleRate());
            int pick = 0;
           #if JUCE_LINUX
            // whole USB packets only (48 samples at 48 kHz), so the buffer never slips against them
            const int packet = (int) std::lround (dev->getCurrentSampleRate() / 1000.0);
            if (std::fabs (dev->getCurrentSampleRate() / 1000.0 - packet) < 1.0e-6)
                for (int b : dev->getAvailableBufferSizes())
                    if (b % packet == 0 && b >= std::max (packet, want) && (pick == 0 || b < pick)) pick = b;
           #endif
            if (pick == 0)
                for (int b : dev->getAvailableBufferSizes())
                    if (b >= std::max (64, want) && (pick == 0 || b < pick)) pick = b;
            if (pick == 0) for (int b : dev->getAvailableBufferSizes()) pick = std::max (pick, b);
            if (pick > 0 && pick != best)
            {
                setup.bufferSize = pick;
                if (deviceManager.setAudioDeviceSetup (setup, true).isEmpty()) best = pick;
            }
        }
        dev = deviceManager.getCurrentAudioDevice();
        if (dev == nullptr) { lastError = typeName + ": device closed"; continue; }
        openedBuffer = dev->getCurrentBufferSizeSamples();
        silentInputBlocks.store (0);
        xrunsBase.store (std::max (0, dev->getXRunCount()));
        lastLate = lateCallbacks.load();
        lastXrun = 0;
        dropTicks = 0;
        deviceManager.addAudioCallback (this);
        {
            const ScopedLock l (statusLock);
            openType = typeName;
            openName = in == out ? in : in + " / " + out;
            lastError.clear();
        }
        onInterface.store (found);
        if (! found)
            Logger::writeToLog ("Audio: the audio interface isn't plugged in, so Keystone is using the computer's own sound for now."
                                " It switches over as soon as the interface appears.");
        Logger::writeToLog ("Audio: " + openType + ", " + openName + ", " + String (dev->getCurrentSampleRate()) + " Hz, "
                            + String (dev->getCurrentBufferSizeSamples()) + " samples, round trip about "
                            + String (latency.load(), 1) + " ms");
        return true;
    }
    return false;
}

void AudioHost::audioDeviceAboutToStart (AudioIODevice* dev)
{
    const double sr = dev->getCurrentSampleRate();
    const int bs = dev->getCurrentBufferSizeSamples();
    monoIn.assign ((size_t) std::max (bs, 4096), 0.0f);
    monoOut.assign ((size_t) std::max (bs, 4096), 0.0f);
    engine.prepare (sr, std::max (16, std::min (bs, 256)));
    keeper.prepare (sr);
    if (rack != nullptr) rack->prepare (sr, std::max (bs, 16));
    for (auto* r : konsoleRacks) if (r != nullptr) r->prepare (sr, std::max (16, std::min (bs, 256)));   // the engine's block size
    currentBuffer.store (bs);
    currentRate.store (sr);
    // round trip: device's own input and output latency plus the engine's alignment
    const int lat = dev->getInputLatencyInSamples() + dev->getOutputLatencyInSamples() + engine.latencySamples();
    latency.store (lat * 1000.0 / sr);
    callbackBudgetMs = bs * 1000.0 / sr;
    isRunning.store (true);
}

int AudioHost::dropouts() const
{
    int n = badlyLateCallbacks.load();
    if (auto* dev = const_cast<AudioDeviceManager&> (deviceManager).getCurrentAudioDevice())
        n += std::max (0, dev->getXRunCount());
    return n;
}

void AudioHost::audioDeviceStopped() { isRunning.store (false); }

void AudioHost::audioDeviceError (const String& message)
{
    {
        const ScopedLock l (statusLock);
        lastError = message;
    }
    reconnectCount.fetch_add (1);
    needsReopen.store (true);
}

void AudioHost::audioDeviceIOCallbackWithContext (const float* const* in, int numIn, float* const* out, int numOut, int n,
                                                  const AudioIODeviceCallbackContext&)
{
    const double startMs = Time::getMillisecondCounterHiRes();
    const ScopedNoDenormals noDenormals;   // Kaleidoscope's pedals and anything else on this thread
    // the Pi (0.6.21): JUCE runs ALSA's thread at an ordinary priority, so the screen, the
    // lights, the projector or a plugin's own threads could push a block late. The first
    // callback on a new audio thread makes it real-time (FIFO 80) and gives it the last core,
    // which Keystone keeps clear (Main.cpp). Once per thread; the result is logged later.
#if JUCE_LINUX
    {
        const auto self = pthread_self();
        if (! rtThreadSet || ! pthread_equal (self, rtThread))
        {
            rtThread = self; rtThreadSet = true;
            sched_param sp {};
            sp.sched_priority = 80;
            const bool fifo = pthread_setschedparam (self, SCHED_FIFO, &sp) == 0;
            bool pinned = false;
            const int cpus = (int) sysconf (_SC_NPROCESSORS_ONLN);
            if (cpus >= 4)
            {
                cpu_set_t set;
                CPU_ZERO (&set);
                CPU_SET (cpus - 1, &set);
                pinned = pthread_setaffinity_np (self, sizeof set, &set) == 0;
            }
            rtState.store (fifo ? (pinned ? 1 : 2) : 3);
        }
    }
#endif
    callbacks.fetch_add (1, std::memory_order_relaxed);
    if ((size_t) n > monoIn.size())
    {
        for (int c = 0; c < numOut; ++c) if (out[c] != nullptr) FloatVectorOperations::clear (out[c], n);
        return;
    }
    // which input carries the bass: forced, or Auto (the louder one, held for a second)
    const int choice = (int) std::lround (engine.getParam (ks::P::OutInput));
    const int avail = numIn;
    int use = 0;
    if (avail >= 2)
    {
        for (int c = 0; c < 2; ++c)
        {
            float m = 0;
            if (in[c] != nullptr) for (int i = 0; i < n; ++i) m = std::max (m, std::abs (in[c][i]));
            chanLevel[c] = std::max (m, chanLevel[c] * 0.995f);
        }
        // which input carries the bass is easy to lose track of: log it when it changes
        if (choice == 1) chosen = 0;
        else if (choice == 2) chosen = 1;
        else
        {
            const int other = 1 - chosen;
            if (chanLevel[other] > chanLevel[chosen] * 2.0f && chanLevel[other] > 1.0e-3f) louderFor += n;
            else louderFor = 0;
            if (louderFor > (int) currentRate.load()) { chosen = other; louderFor = 0; }
        }
        use = chosen;
    }
    if (avail > 0 && in[use] != nullptr) FloatVectorOperations::copy (monoIn.data(), in[use], n);
    else FloatVectorOperations::clear (monoIn.data(), n);
    // a live interface input always has a little noise; exact digital silence on every
    // input means the input stream has stopped
    bool allZero = true;
    for (int c = 0; c < numIn && allZero; ++c)
        if (in[c] != nullptr)
            for (int i = 0; i < n; ++i) if (in[c][i] != 0.0f) { allZero = false; break; }
    if (allZero && numIn > 0) silentInputBlocks.fetch_add (1); else silentInputBlocks.store (0);

    engine.process (monoIn.data(), monoOut.data(), n);
    // Kaleidoscope: the pedal hears the clean bass and joins the output (Keystone is resting)
    if (rack != nullptr && rack->running()) rack->process (monoIn.data(), monoOut.data(), n, engine.tunerMuting(), engine.getParam (ks::P::Tempo));

    engine.record (monoIn.data(), monoOut.data(), n);   // the take: dry bass and what goes to the amp

    // mono out on every output channel, so either output feeds the amp
    for (int c = 0; c < numOut; ++c)
        if (out[c] != nullptr) FloatVectorOperations::copy (out[c], monoOut.data(), n);

    keeper.pushInput (monoIn.data(), monoIn.data(), n);
    keeper.pushOutput (monoOut.data(), monoOut.data(), n);
    chosenChannel.store (use);
    // a callback that took longer than its own buffer is a dropout in the making
    // Over two buffers is a block the interface can't have covered: ALSA keeps four periods, so a
    // block a little late is absorbed and heard as nothing. Only those count as dropouts (0.6.21);
    // plain late blocks still steer the Auto buffer and the log.
    const double took = Time::getMillisecondCounterHiRes() - startMs;
    if (took > callbackBudgetMs) lateCallbacks.fetch_add (1);
    if (took > 2.0 * callbackBudgetMs) badlyLateCallbacks.fetch_add (1);
}

juce::String AudioHost::settingNow() const
{
    return String (engine.getParam (ks::P::OutBuffer)) + "/" + String (engine.getParam (ks::P::OutBufferStep)) + "/" + String (engine.getParam (ks::P::OutMode));
}

// Buffer sizes the setting and the finder step through. On Linux (the Pi) every size is a whole
// number of the UM2's 1 ms USB packets: 3 ms came out as 160 samples, which slips against the
// 48-sample packets and chops the sound regularly without ALSA ever reporting a dropout (0.5.6).
#if JUCE_LINUX
static const int kFindMs[4] = { 2, 4, 6, 10 };
#else
static const int kFindMs[4] = { 3, 4, 6, 10 };
#endif
static constexpr int kFindTicks = 6;   // one tick (3 s) to settle, then 15 s counted

void AudioHost::findBestBuffer()
{
    if (finding) return;
    auto* dev = deviceManager.getCurrentAudioDevice();
    findWasMs = dev != nullptr && currentRate.load() > 0 ? (int) std::lround (1000.0 * dev->getCurrentBufferSizeSamples() / currentRate.load()) : targetBufferMs();
    for (auto& r : findResult) r = -1;
    findCpu = 0; foundMs = 0; findDoneAt = 0;
    finding = true;
    findStep = 0;
    Logger::writeToLog ("Audio: finding the best buffer, starting at " + String (kFindMs[0]) + " ms");
    findStartStep();
}

void AudioHost::findStartStep()
{
    findTicks = 0;
    findCpuStep = 0;
    if (! tryOpen()) Logger::writeToLog ("Audio: buffer finder couldn't open " + String (kFindMs[findStep]) + " ms");
}

void AudioHost::stopFindingBuffer()
{
    if (! finding) return;
    finding = false;
    Logger::writeToLog ("Audio: buffer finder stopped, back to the size before");
    tryOpen();
}

void AudioHost::findFinish (int step)
{
    finding = false;
    foundMs = kFindMs[step];
    findDoneAt = Time::getMillisecondCounterHiRes() * 0.001;
    if (onBufferFound) onBufferFound (step);   // Auto, with this step learnt
    openedForSetting = settingNow();
    tryOpen();
    Logger::writeToLog ("Audio: buffer finder chose " + String (foundMs) + " ms");
}

juce::String AudioHost::finderJson() const
{
    DynamicObject::Ptr o = new DynamicObject();
    Array<var> tried;
    Array<var> steps;
    for (int i = 0; i < 4; ++i) { tried.add (findResult[i]); steps.add (kFindMs[i]); }
    o->setProperty ("tried", tried);
    o->setProperty ("steps", steps);   // the sizes this device steps through (2 ms first on the Pi)
    o->setProperty ("was", findWasMs);
    if (finding)
    {
        o->setProperty ("on", true);
        o->setProperty ("ms", kFindMs[findStep]);
        o->setProperty ("step", findStep);
        o->setProperty ("progress", (findStep + std::min (1.0, findTicks / (double) kFindTicks)) / 4.0);
        return JSON::toString (var (o.get()), true);
    }
    if (foundMs > 0 && Time::getMillisecondCounterHiRes() * 0.001 - findDoneAt < 120.0)
    {
        o->setProperty ("on", false);
        o->setProperty ("done", foundMs);
        o->setProperty ("lat", std::round (latency.load() * 10.0) / 10.0);
        o->setProperty ("cpu", std::round (findCpu * 100.0f));
        return JSON::toString (var (o.get()), true);
    }
    return {};
}

void AudioHost::timerCallback()
{
    engine.setCpuLoad (cpuLoad());
    // the buffer finder: count dropouts at this size, move on or settle
    if (finding)
    {
        auto* d = deviceManager.getCurrentAudioDevice();
        const int late = lateCallbacks.load(), xr = d != nullptr ? std::max (0, d->getXRunCount()) : 0;
        if (++findTicks == 1) { findLate0 = late; findXr0 = xr; return; }   // let it settle first
        findCpuStep = std::max (findCpuStep, cpuLoad());
        const int drops = (late - findLate0) + std::max (0, xr - findXr0);
        if (drops >= 2 || d == nullptr || ! isRunning.load())
        {
            findResult[findStep] = std::max (drops, 1);
            Logger::writeToLog ("Audio: buffer finder: " + String (kFindMs[findStep]) + " ms dropped out (" + String (drops) + ")");
            if (findStep < 3) { ++findStep; findStartStep(); }
            else findFinish (3);   // nothing ran clean: the safest size
            return;
        }
        if (findTicks >= kFindTicks)
        {
            findResult[findStep] = 0;
            findCpu = findCpuStep;
            findFinish (findStep);
        }
        return;
    }
    if (needsReopen.exchange (false) || deviceManager.getCurrentAudioDevice() == nullptr)
    {
        if (deviceManager.getCurrentAudioDevice() == nullptr && wasOpen) reconnectCount.fetch_add (1);
        wasOpen = false;
        if (tryOpen()) Logger::writeToLog ("Audio: device open again");
        return;
    }
    auto* dev = deviceManager.getCurrentAudioDevice();
    wasOpen = dev != nullptr;
    if (const int rt = rtState.load(); rt != 0 && rt != rtLogged)
    {
        rtLogged = rt;
        Logger::writeToLog (rt == 1 ? "Audio thread: real-time, on a core of its own"
                          : rt == 2 ? "Audio thread: real-time (no core of its own)"
                                    : "Audio thread: couldn't be made real-time, running at an ordinary priority");
    }
    // watchdog: the device says it's running but no audio has come through for 6 s (two
    // checks in a row): the driver has hung, so open it again
    {
        const int64_t c = callbacks.load();
        stalledTicks = (dev != nullptr && isRunning.load() && c == lastCallbacks) ? stalledTicks + 1 : 0;
        lastCallbacks = c;
        if (stalledTicks >= 2)
        {
            Logger::writeToLog ("WATCHDOG: no audio for 6 s although the device says it's running, opening it again");
            stalledTicks = 0;
            reconnectCount.fetch_add (1);
            if (tryOpen()) Logger::writeToLog ("Audio: device open again");
            return;
        }
    }
    // the input stream stopped (digital silence for 2 s): open the device again
    if (dev != nullptr && isRunning.load() && openedBuffer > 0
        && silentInputBlocks.load() * (double) openedBuffer > 2.0 * currentRate.load())
    {
        Logger::writeToLog ("Audio: the interface's input went silent (the stream stopped), opening it again");
        silentInputBlocks.store (0);
        reconnectCount.fetch_add (1);
        if (tryOpen()) Logger::writeToLog ("Audio: device open again");
        return;
    }
    // dropouts: log the two kinds separately every 30 s, and in Auto step the buffer up
    if (dev != nullptr && isRunning.load() && ++dropTicks >= 10)
    {
        dropTicks = 0;
        const int late = lateCallbacks.load() - lastLate;
        const int xr = std::max (0, dev->getXRunCount() - xrunsBase.load()) - lastXrun;
        lastLate += late;
        lastXrun += xr;
        if (late + xr > 0)
            Logger::writeToLog ("Audio: in the last 30 s, " + String (xr) + " dropouts reported by the interface, "
                                + String (late) + " blocks where Keystone ran late (buffer " + String (openedBuffer) + " samples, "
                                + String (badlyLateCallbacks.load()) + " over two buffers so far)");
        const int choice = (int) std::lround (engine.getParam (ks::P::OutBuffer));
        const int step = std::clamp ((int) std::lround (engine.getParam (ks::P::OutBufferStep)), 0, 3);
        // only when Keystone itself ran late: dropouts the interface reports come from its
        // USB connection, and a bigger buffer only adds delay without curing them
        if (choice == 0 && late >= 6 && step < 3 && wantBuffer <= 0 && ! finding)
        {
            Logger::writeToLog ("Audio: too many dropouts, moving the buffer up a step");
            if (onBufferStepLearnt) onBufferStepLearnt (step + 1);
            openedForSetting = settingNow();
            if (tryOpen()) Logger::writeToLog ("Audio: device open again");
            return;
        }
    }
    // the buffer setting was changed on the phone
    {
        const auto setting = settingNow();
        if (openedForSetting.isEmpty()) openedForSetting = setting;
        else if (setting != openedForSetting)
        {
            openedForSetting = setting;
            Logger::writeToLog ("Audio: buffer or mode setting changed");
            if (tryOpen()) Logger::writeToLog ("Audio: device open again");
            return;
        }
    }
    // running on the computer's own sound: keep looking for the interface and move to it
    if (! onInterface.load() && interfacePresent())
    {
        Logger::writeToLog ("Audio: the audio interface has appeared, switching to it");
        if (tryOpen()) Logger::writeToLog ("Audio: now on the audio interface");
    }
}

void AudioHost::showDriverPanel()
{
    auto* dev = deviceManager.getCurrentAudioDevice();
    if (dev == nullptr || ! dev->hasControlPanel()) { Logger::writeToLog ("Audio: this driver has no settings panel"); return; }
    Logger::writeToLog ("Audio: opening the driver's panel");
    dev->showControlPanel();
    restart();   // reopen so a new buffer size takes effect
}

// Auto: the buffer Keystone has learnt works on this computer (starts at the smallest); or
// the size chosen on the phone (Tone, Output, Setup).
int AudioHost::targetBufferMs() const
{
    if (finding) return kFindMs[findStep];
    const int choice = (int) std::lround (engine.getParam (ks::P::OutBuffer));
    if (choice >= 1 && choice <= 4) return kFindMs[choice - 1];
    const int step = std::clamp ((int) std::lround (engine.getParam (ks::P::OutBufferStep)), 0, 3);
    return kFindMs[step];
}

bool AudioHost::interfacePresent()
{
    auto* type = deviceManager.getCurrentDeviceTypeObject();
    if (type == nullptr) return false;
    type->scanForDevices();
    bool in = false, out = false;
    for (const auto& n : type->getDeviceNames (true)) in = in || nameMatches (n, wantDevice);
    for (const auto& n : type->getDeviceNames (false)) out = out || nameMatches (n, wantDevice);
    return in && out;
}

String AudioHost::status() const
{
    const ScopedLock l (statusLock);
    if (isRunning.load())
        return (onInterface.load() ? String() : String ("NOT THE AUDIO INTERFACE (plug it in): ")) + openName + ", " + String (currentRate.load() / 1000.0, 1) + " kHz, " + String (currentBuffer.load()) + " samples, "
               + String (latency.load(), 1) + " ms" + (openType.contains ("Exclusive") ? ", exclusive" : "");
    return lastError.isNotEmpty() ? "No audio: " + lastError : "Looking for the audio interface";
}
