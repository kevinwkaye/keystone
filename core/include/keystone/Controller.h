#pragma once
// Keystone controller: everything between the engine and the outside world that isn't
// audio or hardware. Song presets and the setlist, footswitch jobs, Keep, captures and
// the link protocol the phone speaks. Portable: the same code runs on the Pi and the laptop.
//
// Thread safety: call every method from one control thread (the host's message thread).

#include "Engine.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ks
{
namespace kon { class KonsoleRig; }
class Controller
{
public:
    static constexpr int kMaxSongs = 15;     // songs; their parts don't count
    static constexpr int kMaxEntries = 40;   // songs and parts together
#ifndef KEYSTONE_VERSION
#define KEYSTONE_VERSION "0.0.0"
#endif
    static constexpr const char* kVersion = KEYSTONE_VERSION;   // from CMakeLists.txt

    // dataDir holds setlist.json and settings.json; capturesDir holds .nam files.
    Controller (Engine& engine, std::string dataDir, std::string capturesDir);
    ~Controller();

    void load();   // setlist, settings and the saved capture
    void saveGlobals() const { saveSettings(); }   // after the app changes a global setting itself

    // ---- footswitches: raw presses from any source, plus tick() regularly ----
    void footswitchPress (int sw, double nowSeconds);
    void footswitchRelease (int sw, double nowSeconds);
    // a footswitch's own combo message (pair 0 is A+B, 1 is C+D), down or up
    void footswitchCombo (int pair, bool down, double nowSeconds);
    void tick (double nowSeconds);

    // ---- the phone link (JSON lines) ----
    // Handles one message. Replies go to `reply` (this client); changes everyone should
    // see are queued and collected with takeBroadcasts().
    void handleMessage (const std::string& line, const std::function<void (const std::string&)>& reply);
    std::string schemaJson() const;        // parameter list and modules, sent on hello
    std::string stateJson() const;         // full state: values, songs, flags
    std::string meterJson (float cpuLoad, int bufferSize, double sampleRate, double latencyMs) const;
    std::vector<std::string> takeBroadcasts();

    // ---- host hooks ----
    std::function<void (const std::string& entryJson)> onKeep;      // host writes the Keeper entry
    std::function<void (int number, const std::string& note)> onKeepNote;
    std::function<void (int sw)> onLearnFootswitch;                   // 0..3, 4 expression, 5 A+B combo, 6 C+D combo
    std::function<void (int step)> onCalibrate;                       // 0 heel, 1 toe, 2 reset, 3 reverse
    std::function<std::string()> footswitchStatus;                   // device status line
    std::function<std::string()> audioStatus;                        // device status line
    // Keystone's own Wi-Fi: the host starts or stops it (Windows hotspot or Wi-Fi Direct,
    // the Pi's access point) and says how it's going
    std::function<void (bool on, const std::string& ssid, const std::string& pass)> onWifi;
    std::function<std::string()> wifiStatus;
    std::function<void (const std::string& line)> onProjector;   // {"t":"proj",...} from the phone (0.6.0)
    void startWifi();   // after load(), with the saved setting
    std::function<bool()> keeperLiveTag;
    std::function<void (bool)> setKeeperLiveTag;
    std::function<int()> lastKeepNumber;
    std::function<void (const std::string&)> onLog;
    std::function<void()> onRestartAudio;
    // restart ("reboot") or shut down ("off") the computer Keystone runs on (0.6.21, the Pi only)
    std::function<void (const std::string& what)> onPower;
    std::function<void (bool start)> onBufferFind;   // Find the best buffer, or stop
    std::function<std::string()> bufferFinder;        // its progress as JSON, empty when idle
    std::function<void()> onAsioPanel;   // opens the ASIO driver's own settings on the laptop
    // Update firmware: the phone sends the new release a piece at a time; once it has
    // arrived whole the host hands it to its updater. Returns "" when the update is under
    // way, otherwise what went wrong in plain words. Not set: this device can't update itself.
    std::function<std::string (const std::string& file, const std::string& version)> onFirmware;
    std::string updatesDir() const;

    // The listening pack: a stretch of a take's dry bass played through every song and part,
    // one .wav each in Recordings\Listening\<take>, beside the dry bass and the take as played.
    // Runs on its own thread; progress shows in the meter message ("listen").
    bool startListening (const std::string& take, double fromSeconds, double seconds, std::string& error);
    bool listening() const;
    std::vector<std::pair<double, std::string>> takeMarks (const std::string& take) const;
    void waitForListening();   // tests

    // the daily backup of the setlist, Kuddle presets and settings (Backups\<day>, 30 days kept)
    bool backup (const std::string& day);
    static std::string today();

    // songs
    int songCount() const;
    int currentSong() const;
    std::string songName (int i) const;
    void selectSong (int i);
    void stepSong (int delta);   // forwards or back through songs and parts, no wrap
    bool edited() const;
    bool isPart (int i) const;
    int songNumber (int i) const;   // 1-based, parts share their song's number
    int songsOnly() const;          // songs, parts not counted

    // banks: what taps A to C and the pedal do. 0 Grit, 1 Groove, 2 Glow
    int bank() const;
    void setBank (int b);

    // rigs: 0 Keystone (band), 1 Kuddle (home). Each keeps its own list and settings.
    int rig() const;
    void setRig (int r, bool announce = true);

    // ---- Kaleidoscope: one plugin pedal at a time, just for fun ----
    // Sits on top of whichever rig is playing (both rest while it's up), never comes back
    // on by itself after a restart, and Gig lock keeps it shut. The host does the plugins:
    bool kaleidoscope() const;
    void setKaleidoscope (bool on, bool announce = true);
    std::string kalLoaded() const;                        // the loaded pedal's id, or ""
    std::function<std::vector<std::string>()> kalInstalled;   // ids of the pedals on this machine
    // load a pedal by id ("" unloads); false and a reason in plain words if it can't
    std::function<bool (const std::string& id, std::string& error)> onKalLoad;
    std::function<std::string()> kalParams;               // the loaded pedal's controls and values (JSON array)
    std::function<void (int index, float value01)> onKalSet;
    std::function<void (bool on)> onKalMode;              // Kaleidoscope up or down: the host routes the pedals
    // ---- Konsole (0.7.0): the guitar rig, on its own like Kaleidoscope ----
    bool konsole() const;
    void setKonsole (bool on, bool announce = true);
    kon::KonsoleRig& konsoleRig();
    std::function<void (bool on)> onKonMode;              // Konsole up or down: the host rests the projector
    void kalChanged (const std::string& changesJson);     // the host: controls moved by the plugin itself
    void kalLost (const std::string& why);                // the host had to drop the pedal

    // Keystone's feet: 0 Stomp mode (banks), 1 Song mode (A previous song, B next part,
    // C next song, on press). C and D pressed together swap them.
    int footMode() const;
    void setFootMode (int m);
    void jumpSong (int dir);   // whole songs, skipping parts
    void tapTempo (double nowSeconds);   // the phone's Tap, sets the song's tempo
    std::string songLabel (int i) const;   // "Circus, Verse" for a part
    std::string takesJson() const;           // the recorder's takes, for the phone
    std::string firmwareMessage (const std::string& line);
    // Send files (0.5.9): captures, spaces and videos from the phone, a piece at a time,
    // filed by type into Captures, Spaces and Visuals. Allowed while you play.
    std::string fileMessage (const std::string& line);
    std::string visualsDir() const;   // Visuals, next to Captures: the projector's videos
    std::string defaultMessage (const std::string& line);
    float myDefault (int param) const;
    std::map<std::string, float> myDefaultsFor (int rig) const;
    static std::vector<uint8_t> fromBase64 (const std::string& in);
    static std::string toBase64 (const std::vector<uint8_t>& in);
    std::string listenMessage (const std::string& line);

    // the rehearsal recorder: marks land in the take being recorded
    void mark (const std::string& what);
    class Recorder& recorder();

    // for tests
    void setValue (P p, float v, bool broadcast = true);
    float value (P p) const { return engine.getParam (p); }
    bool tunerOn() const;
    bool watchLive() const;
    bool watchConnected() const;   // heard from a watch in the last two seconds

    // ---- the pedal's floor screen and lights ----
    bool effectOn (int bank, int sw) const;   // what tap A to C (sw 0..2) switches in that bank, on
    bool droneOn() const;                     // tap D's drone is holding a note
    // a hold job running only while its switch is down (0.6.19)
    enum class Held { None, Brake, Runaway, SpeckleHold, WatchLive, Squeeze };
    Held heldJob() const;
    bool tapping() const;                     // A+B armed tap tempo: B is the tap
    int tapsSinceArmed() const;
    double lastTapAt() const;                 // on the footswitch clock
    // a two-switch hold on its way: how far (0..1) and what it does when full; -1 if none
    struct ComboHold { float progress = -1; std::string target; };
    ComboHold comboHold (double now) const;
    // The Drive capture's name for the floor screen: the short name set for it, otherwise
    // its own name. Short names are kept per capture file in settings.json and set with
    // {"t":"captureShort","file":"x.nam","name":"SVT"} (an empty name clears it).
    std::string captureShortName() const;
    void setCaptureShort (const std::string& file, const std::string& name);
    bool loopMode() const;
    void watchWristForTests (float w, float x, float y, float z) { const float q[4] = { w, x, y, z }; watchWrist (q); }
    void notify (const std::string& text) { queueToast (text); }
    std::string lastToast() const { return toast; }

    struct Song;   // one entry of a list: a song, a part or a Kuddle preset

private:
    struct State;
    std::unique_ptr<State> s;
    Engine& engine;
    std::string dataDir, capturesDir;
    std::string toast;

    void onFootswitch (int sw, int event);
    // the watch: hold C in Grit and the wrist works the pedal's job, glides back on release
    void watchStart();
    void watchEnd();
    void watchApply (float t);
    void watchWrist (const float* q);
    void watchTick();
    void driveTick();   // Movement and Morph (0.6.25): move the controls they own
    std::string moveMessage (const std::string& line);
    std::string morphMessage (const std::string& line);
    void loopAction (const std::string& op);   // Kuddle's looper (0.6.26): rec, play, catch, d, undo, clear
    std::string loopPath (bool kuddleNow) const;
    void saveLoop (bool force);
    void loadLoop();
    void loadPedal (const std::string& id);   // Kaleidoscope: "" puts it away
    std::string kalParamsJson() const;
    void handleMessageInner (const std::string& line, const std::function<void (const std::string&)>& reply);
    void applySong (int i, bool keepGoing = false);   // keepGoing: a part of the same song
    void saveSetlist() const;
    void useBandSetlist (bool backup);   // the band's songs, built in
    void saveSettings() const;
    void queue (const std::string& msg);
    void queueState();
    void queueToast (const std::string& text);
    void keep();
    std::vector<std::string> listCaptures() const;
    bool useCapture (const std::string& file, std::string& error);
    std::string spacesDir() const;   // Spaces, next to Captures
    std::vector<std::string> listSpaces() const;
    bool useSpace (const std::string& file, std::string& error);
    void setlistOp (const std::string& op, int i, int to, const std::string& name);
    std::map<std::string, float> soundNow (std::map<std::string, float> into) const;   // what you're playing, as a song's values
    bool sameSong (int a, int b) const;   // both in one song (it or its parts)
    int headOf (int i) const;             // the song an entry belongs to (itself, or the song above a part)
    void syncPairs();                     // which two-switch combos the footswitch logic listens for
};
} // namespace ks
