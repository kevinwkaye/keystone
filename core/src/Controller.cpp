#include "keystone/Controller.h"
#include "kon/KonsoleRig.h"
#include "keystone/Pedals.h"

#include "Analysis.h"
#include "Dsp.h"
#include "Footswitch.h"

#include <nlohmann/json.hpp>
#include "Recorder.h"
#include "Sha256.h"

#include <algorithm>
#include <random>
#include <regex>
#include <thread>
#include <mutex>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <cstdio>
#include <cstring>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using json = nlohmann::json;

static std::string toUpper (std::string t)
{
    for (auto& c : t) c = (char) std::toupper ((unsigned char) c);
    return t;
}
static std::string lowerCase (std::string t)
{
    for (auto& c : t) c = (char) std::tolower ((unsigned char) c);
    return t;
}

namespace ks
{
// Never throw on odd characters: a device or file name that isn't valid UTF-8 is replaced,
// not allowed to take the link down.
static std::string dumps (const json& j) { return j.dump (-1, ' ', false, json::error_handler_t::replace); }

// seconds on a clock that never jumps (the watch, tap tempo, the Song mode undo)
static double steadyNow() { return std::chrono::duration<double> (std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Paths travel as UTF-8 everywhere; Windows' narrow paths would use the ANSI code page.
static fs::path toPath (const std::string& utf8) { return fs::path (std::u8string (utf8.begin(), utf8.end())); }
// a Kuddle preset's loop on the card (0.6.27)
static std::filesystem::path loopFileFor (const std::string& dataDir, const std::string& preset)
{
    std::string name;
    for (char c : preset) name += std::isalnum ((unsigned char) c) || c == ' ' || c == '-' ? c : '_';
    return toPath (dataDir) / "Loops" / (name + ".wav");
}

static std::string fromPath (const fs::path& p) { const auto u = p.u8string(); return std::string (u.begin(), u.end()); }

struct Controller::Song
{
    std::string name;
    bool part = false;                      // a part of the song above it
    std::map<std::string, float> values;   // non-global parameters only
    json moves = json::object();   // Movement (0.6.25): {"delay.mix": {k, a, b, bars, shape, when, follow, reach}}
    json morph = json::object();   // Morph (0.6.25): {"heel": {id: v}, "toe": {id: v}}
};

struct Controller::State
{
    // Konsole (0.7.0)
    bool kon = false;
    std::unique_ptr<kon::KonsoleRig> konRig;
    std::array<double, 3> konLoopDownAt { -10.0, -10.0, -10.0 };   // Konsole's Loop mode: when A, B, C last acted on a press
    // the watch: last wrist message, and the hold of C that puts it live
    double watchSeen = -1;
    bool watchLive = false, watchGliding = false, watchWasActive = false, watchHaveRef = false;
    int watchJob = 0;
    float watchFrom = 0, watchNow = 0, watchGlideFrom = 0;   // from: where it glides back to
    float watchT = 0;                  // how far the arm has moved, 0 to 1 of the sweep
    bool watchWasOn = false, watchHelloed = false;
    bool watchSplit = false;           // Rev, Sweep, Rev and sweep: Rev up, the filter down
    float watchRevFrom = 0, watchCutFrom = 1;
    double watchGlideAt = 0;
    float watchRef[4] = { 1, 0, 0, 0 };
    // Keystone's own Wi-Fi network
    bool wifiOn = true;
    std::string wifiSsid = "Keystone", wifiPass;
    // your own defaults, effect by effect (Save as my default); the factory's for the rest
    std::map<std::string, float> myDefaults;
    struct DefaultChange { std::string module; std::map<std::string, float> before, after; } lastDefault;
    // the listening pack being made
    std::thread listenThread;
    std::atomic<int> listenDone { 0 }, listenTotal { 0 };
    std::atomic<bool> listenBusy { false }, listenFinished { false };
    std::string listenFolder, listenError;
    std::mutex listenLock;
    double backupCheckedAt = -1;
    std::string lastBackupDay;
    // an update arriving from the phone
    struct Firmware { std::unique_ptr<std::ofstream> file; std::string path, version, sha; int64_t size = 0, got = 0; int seq = 0; } fw;
    struct Incoming { std::unique_ptr<std::ofstream> file; std::string part, final, name, kind; int64_t size = 0, got = 0; int seq = 0; } in;
    std::vector<Song> songs;
    int current = 0;
    FootswitchLogic logic;
    std::vector<std::string> outbox;
    std::string captureFile, spaceFile;
    std::map<std::string, std::string> captureShort;   // capture file to its floor-screen name
    double lastDTap = -10;
    int bank = 0;
    bool speckleHeld = false;   // hold B in Glow: Speckle's Hold only while B is down (0.6.11)
    // the two rigs: songs and current are the playing rig's list, other the resting one's
    int rig = 0;
    std::unique_ptr<Recorder> recorder;     // rehearsal takes, in Recordings beside the setlist
    int footMode = 0;                       // Keystone's feet: 0 Stomp, 1 Song
    double lastTap = 0;                     // tap tempo
    std::array<double, 4> tapGaps {};
    int tapCount = 0;
    // Stomps act on the press (0.7.17): what each switch's press changed, to put back if it
    // turns out to be a hold or half of a two-switch press
    std::array<bool, 4> pressActed {};
    std::array<std::vector<std::pair<P, float>>, 4> pressWas;
    int pressSong = -1;
    int undoSong = -1;                      // Song mode: where a C press came from, in case it was half of C+D
    double undoAt = -10;
    std::vector<Song> other;
    int otherCurrent = 0;
    bool droneHeld = false;
    bool dTapCaptured = false;
    // tap tempo from the feet (0.6.1): A and B pressed together arm it in Stomp mode, then
    // each press of B is a tap; two seconds after the last one it hands B back
    bool tapArmed = false;
    double tapArmedAt = -10;
    double footNow = 0;         // the footswitch clock at the last press or release
    int tapsArmed = 0;          // taps since A+B armed it, for the floor's dots
    double tapAtFoot = -10;     // the last tap, on the footswitch clock
    // Kaleidoscope
    bool kal = false, gigLock = false;
    int kalPick = 0;              // the pedal highlighted on the floor screen
    std::string kalId;            // the pedal loaded, or ""
    // Movement and Morph (0.6.25): the controls they move, each with the song's own value under it.
    // Those don't count as edits, and saving keeps the value under them.
    std::map<int, float> driven;
    double moveStart = 0, lastDrive = 0;
    std::map<std::string, float> moveSmooth;
    float usualDb = -18.0f, digNow = 0.0f, morphLast = -2.0f;
    // Room EQ (0.6.25): each room's bands, by room.pick
    json rooms = json::array();
    // Kuddle's looper (0.6.26): Loop mode on the feet, and which loop is safely on the card
    bool kudLoop = false;
    double loopSwapAt = -10, loopSavedAt = 0;
    int loopSaved = 0;
};

static bool isGlobal (int i) { return (paramTable()[i].flags & Global) != 0; }
static bool isKuddle (int i) { return (paramTable()[i].flags & Kuddle) != 0; }
// a control Movement and Morph can glide: a number, not a switch or a choice
static bool glides (int i)
{
    const auto& p = paramTable()[i];
    return (p.kind == Kind::Flip || p.kind == Kind::Slider) && ! (p.flags & (Global | Hidden)) && i != (int) P::Tempo;
}
static float between (int i, float a, float b, float x)
{
    const auto& p = paramTable()[i];
    if ((p.flags & Log) && a > 0.0f && b > 0.0f) return a * std::pow (b / a, x);   // frequencies and times glide evenly by ear
    return a + (b - a) * x;
}
static const P kRoomBands[] = { P::RoomLowCut, P::RoomBass, P::RoomMud, P::RoomMudHz, P::RoomBite, P::RoomTop };

// Kuddle's loops on the card: 32-bit float mono .wav, one per preset (0.6.26)
static bool writeLoopWav (const std::filesystem::path& file, const std::vector<float>& x, int rate)
{
    std::error_code ec;
    std::filesystem::create_directories (file.parent_path(), ec);
    const auto tmp = file.string() + ".part";
    {
        std::ofstream f (tmp, std::ios::binary);
        if (! f) return false;
        auto u32 = [&] (uint32_t v) { f.write (reinterpret_cast<const char*> (&v), 4); };
        auto u16 = [&] (uint16_t v) { f.write (reinterpret_cast<const char*> (&v), 2); };
        const uint32_t bytes = (uint32_t) (x.size() * 4);
        f.write ("RIFF", 4); u32 (36 + bytes); f.write ("WAVE", 4);
        f.write ("fmt ", 4); u32 (16); u16 (3); u16 (1); u32 ((uint32_t) rate); u32 ((uint32_t) rate * 4); u16 (4); u16 (32);
        f.write ("data", 4); u32 (bytes);
        f.write (reinterpret_cast<const char*> (x.data()), bytes);
        if (! f) return false;
    }
    std::filesystem::rename (tmp, file, ec);
    return ! ec;
}
static std::vector<float> readLoopWav (const std::filesystem::path& file)
{
    std::vector<float> out;
    std::ifstream f (file, std::ios::binary);
    if (! f) return out;
    char id[4]; uint32_t size = 0;
    f.read (id, 4); f.read (reinterpret_cast<char*> (&size), 4); f.read (id, 4);
    if (std::string (id, 4) != "WAVE") return out;
    uint16_t format = 0, bits = 0, chans = 0;
    while (f.read (id, 4) && f.read (reinterpret_cast<char*> (&size), 4))
    {
        const std::string chunk (id, 4);
        if (chunk == "fmt ")
        {
            std::vector<char> b (size);
            f.read (b.data(), size);
            if (size >= 16) { std::memcpy (&format, b.data(), 2); std::memcpy (&chans, b.data() + 2, 2); std::memcpy (&bits, b.data() + 14, 2); }
        }
        else if (chunk == "data")
        {
            if (format != 3 || bits != 32 || chans != 1) return out;
            out.resize (size / 4);
            f.read (reinterpret_cast<char*> (out.data()), (std::streamsize) (out.size() * 4));
            return out;
        }
        else f.seekg (size + (size & 1), std::ios::cur);
    }
    return out;
}

// what Morph moves in this song: [id, heel, toe] for each control that differs
static json morphList (const json& morph)
{
    json out = json::array();
    if (! morph.contains ("heel") || ! morph.contains ("toe")) return out;
    const auto& heel = morph["heel"];
    const auto& toe = morph["toe"];
    for (auto it = heel.begin(); it != heel.end(); ++it)
        if (toe.contains (it.key()) && std::fabs (toe[it.key()].get<float>() - it.value().get<float>()) > 1.0e-6f)
            out.push_back (json::array ({ it.key(), it.value(), toe[it.key()] }));
    return out;
}


// a Keystone song's values: everything but the globals and Kuddle's
static std::map<std::string, float> defaults()
{
    std::map<std::string, float> m;
    for (int i = 0; i < kNumParams; ++i)
        if (! isGlobal (i) && ! isKuddle (i)) m[paramTable()[i].id] = paramTable()[i].def;
    return m;
}

// a Kuddle preset's values (the Melt position is the pedal's, not saved)
static std::map<std::string, float> kuddleDefaults()
{
    std::map<std::string, float> m;
    for (int i = 0; i < kNumParams; ++i)
        if (isKuddle (i) && (P) i != P::KMelt) m[paramTable()[i].id] = paramTable()[i].def;
    return m;
}

static std::map<std::string, float> defaultsFor (int rig) { return rig == 1 ? kuddleDefaults() : defaults(); }

// Kuddle's starters, as in the plugin: Voodoo (the defaults), Khruangbin, Dub
static std::vector<std::pair<std::string, std::map<std::string, float>>> kuddleStarters()
{
    auto make = [] (std::initializer_list<std::pair<const char*, float>> changes)
    {
        auto v = kuddleDefaults();
        for (const auto& [id, x] : changes) v[std::string ("kuddle.") + id] = x;
        return v;
    };
    return {
        { "Voodoo", make ({}) },
        { "Khruangbin", make ({ { "foam", 0.65f }, { "thump", 0.7f }, { "wahOn", 0 }, { "diDrive", 0.2f }, { "diAir", 0.1f },
                                { "optoSqueeze", 0.55f }, { "optoBlend", 0.9f }, { "tapePush", 0.45f }, { "tapeWow", 0.2f }, { "tapeBump", 0.6f },
                                { "bass", 3 }, { "mids", -1 }, { "midsHz", 500 }, { "treble", 2400 },
                                { "roomOn", 1 }, { "roomType", 0 }, { "roomMix", 0.18f }, { "roomSize", 0.25f } }) },
        { "Dub", make ({ { "foam", 0.75f }, { "thump", 0.8f }, { "wahOn", 0 }, { "diDrive", 0.25f }, { "diAir", 0 }, { "optoSqueeze", 0.6f },
                         { "tapePush", 0.55f }, { "tapeBump", 0.8f }, { "bass", 5 }, { "bassHz", 70 }, { "mids", -3 }, { "midsHz", 700 }, { "treble", 1600 },
                         { "roomOn", 1 }, { "roomType", 1 }, { "roomMix", 0.25f }, { "roomDecay", 1.4f } }) },
    };
}

static const char* listFile (int rig) { return rig == 1 ? "kuddle.json" : "setlist.json"; }


// ---------------------------------------------------------------------------------------
// The band's setlist, from Kevin's notes on how he works the pedals (Nov 2026). A starting
// point to tune at rehearsal: every entry is the defaults plus a few changes.
// ---------------------------------------------------------------------------------------
using Overrides = std::vector<std::pair<const char*, float>>;

static const Overrides kClean = { { "drive.on", 0 }, { "drive.voice", 0 }, { "fs.aCycle", 1 } };
// the Blumes capture on the Drive voice
static const Overrides kBlumes = { { "drive.on", 1 }, { "drive.voice", 1 }, { "fs.aCycle", 3 } };
// the Blumes with the preamp pushed: more valve gain and grit, and more Cut so it carries
static const Overrides kPushed = { { "drive.on", 1 }, { "drive.voice", 1 }, { "fs.aCycle", 3 },
                                   { "preamp.gain", 0.65f }, { "preamp.blend", 0.2f } };
// Speckle as sparkle: Haze, an octave up, sitting back
static const Overrides kSparkle = { { "grains.on", 1 }, { "grains.effect", 3 }, { "grains.pitch", 1 }, { "grains.mix", 0.35f } };

static std::vector<std::pair<std::string, std::map<std::string, float>>> bandEntries()
{
    std::vector<std::pair<std::string, std::map<std::string, float>>> out;
    auto add = [&] (const std::string& name, std::initializer_list<const Overrides*> sets, const Overrides& extra = {})
    {
        auto v = defaults();
        for (const auto* set : sets) for (const auto& [id, x] : *set) v[id] = x;
        for (const auto& [id, x] : extra) v[id] = x;
        out.emplace_back (name, v);
    };
    const float grit = 0, groove = 1, glow = 2;
    // a part's name starts with "/" here, so the list can say which entries are parts
    add ("The Comedian and the Boxer", { &kClean }, { { "bank.start", groove } });                 // tap A: filter for the solo
    add ("When the Circus Comes to Town", { &kPushed }, { { "bank.start", grit } });               // heavy start
    add ("/Verse", { &kClean }, { { "bank.start", glow }, { "reverb.on", 1 }, { "reverb.type", 2 }, { "reverb.mix", 0.25f },
                                  { "reverb.decay", 2.8f }, { "bloom.tails", 1 } });
    add ("/Chorus", { &kBlumes }, { { "bank.start", grit } });
    add ("/Clean", { &kClean }, { { "bank.start", grit } });
    add ("/Bridge", { &kClean, &kSparkle }, { { "bank.start", glow }, { "bitrot.on", 1 } });
    add ("/Ending", { &kPushed }, { { "bank.start", grit } });
    add ("DWHALTS", { &kClean }, { { "bank.start", grit }, { "drive.voice", 1 }, { "fs.aCycle", 3 } });   // tap A: Drive in the choruses
    add ("I'm Not a Robot", { &kClean }, { { "bank.start", groove } });                             // tap A: filter for the middle 8
    add ("Maps", { &kClean }, { { "bank.start", grit } });
    add ("Notes", { &kClean }, { { "bank.start", grit } });
    add ("They'll Believe Me", { &kClean }, { { "bank.start", grit } });
    add ("Influencer", { &kBlumes }, { { "bank.start", grit } });                                   // tap A: clean for the verses
    add ("Sluts", { &kBlumes }, { { "bank.start", grit }, { "bitrot.on", 1 }, { "preamp.gain", 0.55f } });
    add ("/Middle 32", { &kClean, &kSparkle }, { { "bank.start", glow }, { "grains.mix", 0.55f }, { "grains.activity", 0.7f },
                                                 { "reverb.on", 1 }, { "reverb.type", 5 }, { "reverb.decay", 8 }, { "reverb.mix", 0.45f },
                                                 { "delay.on", 1 }, { "delay.type", 2 }, { "delay.feedback", 0.6f }, { "delay.mix", 0.35f },
                                                 { "bloom.tails", 1 } });
    add ("/Back in", { &kBlumes }, { { "bank.start", grit }, { "bitrot.on", 1 }, { "preamp.gain", 0.55f } });
    add ("Action Films", { &kClean, &kSparkle }, { { "bank.start", glow }, { "delay.on", 1 }, { "delay.mix", 0.25f },
                                                   { "reverb.on", 1 }, { "reverb.type", 1 }, { "reverb.mix", 0.25f }, { "bloom.tails", 1 } });
    add ("/Chorus", { &kPushed }, { { "bank.start", grit } });
    add ("/Down", { &kClean, &kSparkle }, { { "bank.start", glow }, { "delay.on", 1 }, { "delay.mix", 0.25f },
                                            { "reverb.on", 1 }, { "reverb.type", 1 }, { "reverb.mix", 0.25f }, { "bloom.tails", 1 } });
    add ("/Ending", { &kPushed }, { { "bank.start", grit }, { "bitrot.on", 1 }, { "reverb.on", 1 }, { "reverb.type", 1 }, { "reverb.mix", 0.2f } });
    return out;
}

Controller::Controller (Engine& e, std::string data, std::string caps)
    : s (std::make_unique<State>()), engine (e), dataDir (std::move (data)), capturesDir (std::move (caps))
{
    s->logic.onEvent = [this] (int sw, FootswitchLogic::Event ev) { onFootswitch (sw, (int) ev); };
    s->recorder = std::make_unique<Recorder> (fromPath (toPath (dataDir) / "Recordings"));
    engine.setRecorder (s->recorder.get());
    s->konRig = std::make_unique<kon::KonsoleRig> (engine.konsole(), dataDir, capturesDir);
    s->konRig->toast = [this] (const std::string& t) { queueToast (t); };
    s->konRig->mark = [this] (const std::string& w) { mark (w); };
    s->konRig->log = [this] (const std::string& w) { if (onLog) onLog (w); };
    s->konRig->writeLoop = [] (const std::string& f, const std::vector<float>& a, int rate) { return writeLoopWav (toPath (f), a, rate); };
    s->konRig->readLoop = [] (const std::string& f) { return readLoopWav (toPath (f)); };
}

Controller::~Controller()
{
    if (s->listenThread.joinable()) s->listenThread.join();
    engine.setRecorder (nullptr);
}

void Controller::mark (const std::string& what) { s->recorder->mark (what); }
Recorder& Controller::recorder() { return *s->recorder; }

// ---------------------------------------------------------------------------------------
// Persistence
// ---------------------------------------------------------------------------------------
static json readJson (const fs::path& p)
{
    std::ifstream f (p);
    if (! f) return json();
    try { return json::parse (f); }
    catch (...) { return json(); }
}

// A file that's there but won't read (a power cut at the wrong moment): keep it as .broken
// and use the newest daily backup instead
static json readJsonOrBackup (const fs::path& dataDir, const char* name, const std::function<void (const std::string&)>& log)
{
    const auto p = dataDir / name;
    auto j = readJson (p);
    std::error_code ec;
    if (! j.is_null() || ! fs::exists (p, ec)) return j;
    fs::copy_file (p, fs::path (p.string() + ".broken"), fs::copy_options::overwrite_existing, ec);
    std::vector<fs::path> days;
    for (const auto& e : fs::directory_iterator (dataDir / "Backups", ec)) if (e.is_directory (ec)) days.push_back (e.path());
    std::sort (days.rbegin(), days.rend());
    for (const auto& d : days)
    {
        auto b = readJson (d / name);
        if (b.is_null()) continue;
        if (log) log (std::string (name) + " couldn't be read (kept as " + name + ".broken): using the backup from " + fromPath (d.filename()));
        return b;
    }
    if (log) log (std::string (name) + " couldn't be read and there's no backup (kept as " + name + ".broken)");
    return j;
}

static void writeJsonAtomic (const fs::path& p, const json& j)
{
    // written to a .tmp, flushed to the card, then renamed over the old file and the folder
    // flushed too, so pulling the power straight after a save can't lose it or leave an empty
    // file that start-up would swap for an older daily backup (0.6.19)
    std::error_code ec;
    fs::create_directories (p.parent_path(), ec);
    const auto tmp = p.string() + ".tmp";
    const std::string text = j.dump (2);
    {
        std::FILE* f = std::fopen (tmp.c_str(), "wb");
        if (f == nullptr) return;
        const bool ok = std::fwrite (text.data(), 1, text.size(), f) == text.size() && std::fflush (f) == 0;
#ifndef _WIN32
        if (ok) ::fsync (::fileno (f));
#endif
        std::fclose (f);
        if (! ok) { fs::remove (tmp, ec); return; }
    }
    fs::rename (tmp, p, ec);
    if (ec) { fs::remove (p, ec); fs::rename (tmp, p, ec); }
#ifndef _WIN32
    const int dir = ::open (p.parent_path().c_str(), O_RDONLY);
    if (dir >= 0) { ::fsync (dir); ::close (dir); }
#endif
}

// Puts a saved song's or preset's values into the engine
static void applyValues (Engine& engine, const std::map<std::string, float>& values)
{
    for (const auto& [id, v] : values)
    {
        const int p = findParam (id.c_str());
        if (p >= 0) engine.setParam ((P) p, v);
    }
}

// The defaults that moved in 0.6.19 (setlist version 11): Edge breaks up when you dig in
// (it sounded like off), and Bitrot's sub stays out from under the kick drum
static const std::pair<const char*, std::pair<float, float>> kMoved0619[] = {
    { "drive.edge.gain", { 3.0f, 4.0f } }, { "drive.edge.mode", { 1.0f, 0.0f } },
    { "bitrot.sub", { 0.6f, 0.35f } }, { "bitrot.floorHz", { 1.0f, 2.0f } } };



// A saved list: the setlist (Keystone's songs and parts) or Kuddle's presets. Values not
// in the file, or from older versions that have since gone, get today's defaults.
static std::vector<Controller::Song> readList (const json& j, const std::map<std::string, float>& base, const char* fallback, int max, bool parts)
{
    std::vector<Controller::Song> out;
    if (! j.is_object() || ! j.contains ("songs") || ! j["songs"].is_array()) return out;
    const int version = j.value ("version", 1);
    for (const auto& js : j["songs"])
    {
        Controller::Song song { js.value ("name", std::string (fallback)), parts && ! out.empty() && js.value ("part", false), base };
        if (js.contains ("values") && js["values"].is_object())
            for (auto it = js["values"].begin(); it != js["values"].end(); ++it)
                if (it.value().is_number() && song.values.count (it.key())) song.values[it.key()] = it.value().get<float>();
        if (js.contains ("moves") && js["moves"].is_object()) song.moves = js["moves"];
        if (js.contains ("morph") && js["morph"].is_object()) song.morph = js["morph"];
        // setlist version 7 (0.4.0): quieter Bitrot, a shorter drone trail, a Blumes that cuts
        // through. Only values still on the old defaults move; ones you'd changed stay.
        if (parts && version < 7)
        {
            auto was = [&] (const char* id, float x) { return std::fabs (song.values[id] - x) < 1.0e-3f; };
            if (was ("bitrot.vol", 0.7f)) song.values["bitrot.vol"] = 0.4f;
            if (was ("drone.release", 4.0f)) song.values["drone.release"] = 2.0f;
            if (was ("drive.drive.presence", 2.0f)) song.values["drive.drive.presence"] = 4.0f;
            if (was ("drive.drive.lowcut", 70.0f)) song.values["drive.drive.lowcut"] = 110.0f;
            if (was ("drive.drive.level", 0.0f)) song.values["drive.drive.level"] = 1.5f;
            if (was ("preamp.blend", 0.5f) && was ("preamp.gain", 0.6f)) song.values["preamp.blend"] = 0.65f;
        }
        // setlist version 9 (0.4.9): Growl is the valve on its own and growls, Cut is the
        // modern voice on its own and bites, and Bitrot goes before the preamp. Only values
        // still on the old defaults move; ones you'd changed stay.
        if (parts && version < 9)
        {
            auto was = [&] (const char* id, float x) { return std::fabs (song.values[id] - x) < 1.0e-3f; };
            if (was ("preamp.blend", 0.65f) && was ("preamp.gain", 0.6f)) { song.values["preamp.blend"] = 0.2f; song.values["preamp.gain"] = 0.65f; if (was ("preamp.drive", 0.45f)) song.values["preamp.drive"] = 0.6f; }
            if (was ("preamp.blend", 0.3f)) song.values["preamp.blend"] = 0.0f;
            if (was ("preamp.gain", 0.35f)) song.values["preamp.gain"] = 0.45f;
            if (was ("preamp.blendB", 0.85f)) song.values["preamp.blendB"] = 1.0f;
            if (was ("preamp.mid", 0.5f)) song.values["preamp.mid"] = 0.9f;
            if (was ("preamp.drive", 0.25f)) song.values["preamp.drive"] = 0.6f;
            if (was ("preamp.midFreq", 1000.0f)) song.values["preamp.midFreq"] = 1100.0f;
            if (was ("bitrot.place", 2.0f)) song.values["bitrot.place"] = 1.0f;
            // halls, rooms and plates no longer shimmer unless you ask (the Shimmer type still does)
            if (was ("reverb.shimmer", 0.3f) && ! was ("reverb.type", 8.0f)) song.values["reverb.shimmer"] = 0.0f;
        }
        // setlist version 11 (0.6.19): only values still on the old defaults move; ones you'd changed stay
        if (parts && version < 11)
            for (const auto& [id, ab] : kMoved0619)
                if (std::fabs (song.values[id] - ab.first) < 1.0e-3f) song.values[id] = ab.second;

        // setlist version 10 (0.6.7): Gloss is a pad now, and pads sit clean after the
        // preamp. Songs still on the old Into drive default move; ones you'd changed stay.
        if (parts && version < 10 && std::fabs (song.values["gloss.place"]) < 1.0e-3f) song.values["gloss.place"] = 2.0f;
        // setlist version 8 (0.4.2): each song has a tempo. It starts from the delay time,
        // which was the beat before, so synced delays and Speckle keep their timing.
        if (parts && version < 8) song.values["tempo.bpm"] = std::round (clampf (60000.0f / std::max (1.0f, song.values["delay.time"]), 40.0f, 240.0f) * 10.0f) / 10.0f;
        out.push_back (std::move (song));
        if ((int) out.size() >= max) break;
    }
    return out;
}

void Controller::load()
{
    s->konRig->load();   // Konsole's presets (0.7.0)
    // Keystone's setlist; the band's songs on a first run
    const auto sl = readJsonOrBackup (toPath (dataDir), listFile (0), onLog);
    s->songs = readList (sl, defaults(), "Song", kMaxEntries, true);
    if (s->songs.empty()) useBandSetlist (false);
    else s->current = std::clamp (sl.value ("current", 0), 0, (int) s->songs.size() - 1);

    // Kuddle's presets; the starters on a first run. Kuddle's sound is loaded too, so a
    // switch is instant.
    const auto kj = readJsonOrBackup (toPath (dataDir), listFile (1), onLog);
    s->other = readList (kj, kuddleDefaults(), "Preset", kMaxSongs, false);
    if (s->other.empty()) for (auto& [n, v] : kuddleStarters()) s->other.push_back ({ n, false, v });
    s->otherCurrent = std::clamp (kj.is_object() ? kj.value ("current", 0) : 0, 0, (int) s->other.size() - 1);
    applyValues (engine, s->other[(size_t) s->otherCurrent].values);

    // global settings
    int startRig = 0;
    const auto st = readJsonOrBackup (toPath (dataDir), "settings.json", onLog);
    if (st.is_object())
    {
        if (st.contains ("globals") && st["globals"].is_object())
            for (auto it = st["globals"].begin(); it != st["globals"].end(); ++it)
            {
                const int i = findParam (it.key().c_str());
                if (i >= 0 && isGlobal (i) && it.value().is_number()) engine.setParam ((P) i, it.value().get<float>());
            }
        s->captureFile = st.value ("capture", std::string());
        if (st.contains ("rooms") && st["rooms"].is_array()) s->rooms = st["rooms"];
        s->captureShort.clear();
        if (st.contains ("captureShort") && st["captureShort"].is_object())
            for (auto it = st["captureShort"].begin(); it != st["captureShort"].end(); ++it)
                if (it.value().is_string()) s->captureShort[it.key()] = it.value().get<std::string>();
        startRig = st.value ("rig", 0) == 1 ? 1 : 0;
        s->footMode = st.value ("footMode", 0) == 1 ? 1 : 0;
        s->gigLock = st.value ("gigLock", false);
        s->spaceFile = st.value ("space", std::string());
        if (st.contains ("wifi") && st["wifi"].is_object())
        {
            s->wifiOn = st["wifi"].value ("on", true);
            s->wifiSsid = st["wifi"].value ("ssid", std::string ("Keystone"));
            s->wifiPass = st["wifi"].value ("pass", std::string());
        }
        s->myDefaults.clear();
        if (st.contains ("myDefaults") && st["myDefaults"].is_object())
            for (auto it = st["myDefaults"].begin(); it != st["myDefaults"].end(); ++it)
            {
                const int i = findParam (it.key().c_str());
                if (i >= 0 && ! isGlobal (i) && it.value().is_number()) s->myDefaults[it.key()] = it.value().get<float>();
            }
        // your own defaults saved before 0.6.19 move the same way as the songs, once
        if (st.value ("defaultsVersion", 0) < 11)
            for (const auto& [id, ab] : kMoved0619)
            {
                auto f = s->myDefaults.find (id);
                if (f != s->myDefaults.end() && std::fabs (f->second - ab.first) < 1.0e-3f) f->second = ab.second;
            }
        // setlist version 12 (0.7.10): songs still on Keystone's own default follow the default
        // you saved, once. Defaults saved before 0.6.19 never reached the songs (Kevin's drone at
        // 13% and Gloss at 32% stayed at 40% and 70% in every song); a value you'd set for a
        // song yourself stays
        if (sl.is_object() && sl.value ("version", 0) < 12 && ! s->myDefaults.empty())
        {
            int moved = 0;
            for (auto& song : s->songs)
                for (const auto& [id, mine] : s->myDefaults)
                {
                    const int i = findParam (id.c_str());
                    if (i < 0) continue;
                    const float factory = paramTable()[i].def;
                    auto f = song.values.find (id);
                    if (f != song.values.end() && std::fabs (f->second - factory) < 1.0e-4f && std::fabs (mine - factory) > 1.0e-4f)
                    { f->second = mine; ++moved; }
                }
            if (moved > 0)
            {
                saveSetlist();
                if (onLog) onLog ("Songs now follow your saved defaults: " + std::to_string (moved) + " settings moved");
            }
        }
    }
    s->recorder->setEnabled (value (P::RecOn) > 0.5f);

    // the capture: the saved one, else the first in the folder
    std::string err;
    auto caps = listCaptures();
    bool loaded = false;
    if (! s->captureFile.empty() && std::find (caps.begin(), caps.end(), s->captureFile) != caps.end())
        loaded = useCapture (s->captureFile, err);
    if (! loaded && ! caps.empty()) loaded = useCapture (caps.front(), err);

    // the impulse for the Impulse reverb: the saved one, else the first in the folder
    auto spaces = listSpaces();
    bool spaceOk = false;
    if (! s->spaceFile.empty() && std::find (spaces.begin(), spaces.end(), s->spaceFile) != spaces.end())
        spaceOk = useSpace (s->spaceFile, err);
    if (! spaceOk && ! spaces.empty()) useSpace (spaces.front(), err);
    applySong (s->current);
    mark ("Song: " + songLabel (s->current));   // the context for the first take
    if (startRig == 1) setRig (1, false);   // the last rig used
    syncPairs();
    loadLoop();   // Kuddle's preset's loop, ready for when Kuddle plays

    // the updater waits for this to say the new version started
    const auto now = std::chrono::duration_cast<std::chrono::seconds> (std::chrono::system_clock::now().time_since_epoch()).count();
    std::ofstream (toPath (dataDir) / "started.json") << json { { "version", kVersion }, { "at", now } }.dump();
}

void Controller::useBandSetlist (bool backup)
{
    if (backup)
    {
        // keep what was there, next to the setlist, in case it mattered
        std::error_code ec;
        fs::copy_file (toPath (dataDir) / "setlist.json", toPath (dataDir) / "setlist before the band setlist.json",
                       fs::copy_options::overwrite_existing, ec);
    }
    s->songs.clear();
    for (auto& [name, v] : bandEntries())
    {
        Song song;
        song.part = name[0] == '/';
        song.name = song.part ? name.substr (1) : name;
        song.values = v;
        s->songs.push_back (song);
    }
    s->current = 0;
    saveSetlist();
}

void Controller::saveSetlist() const
{
    json j;
    j["version"] = 12;
    j["current"] = s->current;
    j["songs"] = json::array();
    for (const auto& song : s->songs)
    {
        json js;
        js["name"] = song.name;
        if (song.part) js["part"] = true;
        js["values"] = song.values;
        if (! song.moves.empty()) js["moves"] = song.moves;
        if (! song.morph.empty()) js["morph"] = song.morph;
        j["songs"].push_back (js);
    }
    writeJsonAtomic (toPath (dataDir) / listFile (s->rig), j);
}

void Controller::saveSettings() const
{
    json j;
    json g;
    for (int i = 0; i < kNumParams; ++i)
        if (isGlobal (i)) g[paramTable()[i].id] = engine.getParam ((P) i);
    j["globals"] = g;
    j["capture"] = s->captureFile;
    j["captureShort"] = s->captureShort;
    j["space"] = s->spaceFile;
    j["rig"] = s->rig;
    j["footMode"] = s->footMode;
    j["gigLock"] = s->gigLock;
    j["myDefaults"] = s->myDefaults;
    j["rooms"] = s->rooms;
    j["defaultsVersion"] = 12;
    j["wifi"] = { { "on", s->wifiOn }, { "ssid", s->wifiSsid }, { "pass", s->wifiPass } };
    writeJsonAtomic (toPath (dataDir) / "settings.json", j);
}

// ---------------------------------------------------------------------------------------
// Songs
// ---------------------------------------------------------------------------------------
int Controller::songCount() const { return (int) s->songs.size(); }
int Controller::currentSong() const { return s->current; }
std::string Controller::songName (int i) const { return i >= 0 && i < songCount() ? s->songs[(size_t) i].name : std::string(); }

// the song an entry belongs to: itself, or for a part the song above it
int Controller::headOf (int i) const
{
    while (i > 0 && isPart (i)) --i;
    return i;
}

// "Circus, Verse" for a part, "Circus" for a song
std::string Controller::songLabel (int i) const
{
    return isPart (i) ? songName (headOf (i)) + ", " + songName (i) : songName (i);
}

bool Controller::isPart (int i) const { return i > 0 && i < songCount() && s->songs[(size_t) i].part; }

int Controller::songNumber (int i) const
{
    int n = 0;
    for (int k = 0; k <= i && k < songCount(); ++k) if (! s->songs[(size_t) k].part) ++n;
    return n;
}

int Controller::songsOnly() const { return songNumber (songCount() - 1); }

int Controller::bank() const { return s->bank; }
int Controller::rig() const { return s->rig; }

void Controller::setRig (int r, bool announce)
{
    engine.setRunaway (false);   // never left running
    engine.setBrake (false);
    r = r == 1 ? 1 : 0;
    if (s->kal) setKaleidoscope (false, false);   // picking a rig puts Kaleidoscope away
    if (s->kon) setKonsole (false, false);          // and Konsole
    if (r == s->rig) { if (announce) { queueState(); queueToast (r == 1 ? "KUDDLE" : "KEYSTONE"); } return; }
    if (s->rig == 1) saveLoop (true);         // Kuddle's loop is safe before Kuddle rests
    saveSetlist();                           // the resting rig's list as it was
    std::swap (s->songs, s->other);
    std::swap (s->current, s->otherCurrent);
    s->rig = r;
    engine.setRig (r);
    engine.setSqueeze (false);
    syncPairs();
    if (r == 1) { engine.action (Action::DroneClear); s->droneHeld = false; }   // a held drone trails off
    if (r == 0) engine.setPedalBank (s->bank);
    saveSettings();
    if (announce) { queueState(); queueToast (r == 1 ? "KUDDLE" : "KEYSTONE"); }
    mark (r == 1 ? "Kuddle: " + songName (s->current) : "Keystone: " + songLabel (s->current));
}

void Controller::setBank (int b)
{
    engine.setRunaway (false);   // never left running
    engine.setBrake (false);
    s->bank = std::clamp (b, 0, 2);
    engine.setPedalBank (s->bank);
    static const char* names[] = { "GRIT", "GROOVE", "GLOW" };
    queueState();
    queueToast (names[s->bank]);
    mark (std::string ("Bank: ") + names[s->bank]);
}

void Controller::applySong (int i, bool keepGoing)
{
    if (s->songs.empty()) return;
    i = std::clamp (i, 0, songCount() - 1);
    const bool newKudPreset = s->rig == 1 && i != s->current;
    if (newKudPreset) saveLoop (true);   // the loop goes with the preset it was made in
    s->current = i;
    if (newKudPreset) loadLoop();
    // Movement starts again from the top of the new part, Morph from its heel sound
    s->driven.clear();
    s->moveSmooth.clear();
    s->moveStart = steadyNow();
    s->morphLast = -2.0f;
    // a part of the same song: delay and reverb switched off keep their tails, so the
    // request goes in before the new settings
    if (keepGoing) engine.action (Action::Spill);
    applyValues (engine, s->songs[(size_t) i].values);
    if (s->rig == 1) return;   // Kuddle: no banks, no drone
    s->watchLive = s->watchGliding = s->watchSplit = false;   // a new song starts on its saved sound
    s->watchT = 0;
    engine.setWatchBitrot (false, 0.0f, 1.0f);
    engine.resetPedalJobs();
    s->bank = std::clamp ((int) std::lround (engine.getParam (P::BankStart)), 0, 2);
    engine.setPedalBank (s->bank);
    if (! keepGoing) engine.action (Action::DroneClear);   // a held drone trails off between songs
}

void Controller::selectSong (int i)
{
    if (s->songs.empty()) return;
    i = std::clamp (i, 0, songCount() - 1);
    if (s->rig == 0) mark ("Song: " + songLabel (i));
    const bool keepGoing = i != s->current && songNumber (i) == songNumber (s->current);
    applySong (i, keepGoing);
    saveSetlist();
    queueState();
    queueToast (isPart (i) ? songName (i) : songName (s->current));
}

// whole songs: to the first part of the song before or after this one
void Controller::jumpSong (int dir)
{
    const int n = songCount();
    if (n == 0) return;
    int i = headOf (s->current);
    if (dir > 0) { do ++i; while (i < n && isPart (i)); }
    else { --i; while (i > 0 && isPart (i)) --i; }
    if (i < 0 || i >= n) { queueToast (dir > 0 ? "LAST SONG" : "FIRST SONG"); return; }
    selectSong (i);
}

// Tap tempo: the average of the last few gaps, to a tenth of a BPM; a pause of two seconds
// starts afresh. A free delay follows the tap as well.
void Controller::tapTempo (double now)
{
    const double gap = s->lastTap > 0 ? (now - s->lastTap) * 1000.0 : 1.0e9;
    s->lastTap = now;
    if (gap > 2000.0) { s->tapCount = 0; return; }
    if (gap < 250.0) return;
    s->tapGaps[(size_t) (s->tapCount++ % 4)] = gap;
    const int k = std::min (s->tapCount, 4);
    double sum = 0;
    for (int i = 0; i < k; ++i) sum += s->tapGaps[(size_t) i];
    const double ms = sum / k;
    setValue (P::Tempo, (float) (std::round (600000.0 / ms) / 10.0));
    if (std::lround (value (P::DlSync)) == 0) setValue (P::DlTime, (float) ms);
}

int Controller::footMode() const { return s->footMode; }

// A and B are separate presses in Keystone's Song mode, a combo (held: swap rig) otherwise
void Controller::syncPairs() { s->logic.pairEnabled = { s->rig == 1 || s->kal || s->kon || s->footMode == 0, true }; }

void Controller::setFootMode (int m)
{
    engine.setRunaway (false);   // never left running
    engine.setBrake (false);
    s->footMode = m == 1 ? 1 : 0;
    syncPairs();
    saveSettings();
    queueState();
    queueToast (s->footMode == 1 ? "SONG MODE" : "STOMP MODE");
    mark (s->footMode == 1 ? "Song mode" : "Stomp mode");
}

void Controller::stepSong (int delta)
{
    const int n = songCount();
    if (n == 0) return;
    const int to = std::clamp (s->current + delta, 0, n - 1);
    if (to == s->current) { queueToast (delta > 0 ? "LAST SONG" : "FIRST SONG"); return; }
    selectSong (to);
}

bool Controller::edited() const
{
    if (s->songs.empty()) return false;
    for (const auto& [id, v] : s->songs[(size_t) s->current].values)
    {
        const int p = findParam (id.c_str());
        if (p >= 0 && s->driven.count (p)) continue;   // moving by itself: not an edit
        if (p >= 0 && std::fabs (engine.getParam ((P) p) - v) > 1.0e-4f) return true;
    }
    return false;
}

void Controller::setValue (P p, float v, bool broadcast)
{
    engine.setParam (p, v);
    if (auto d = s->driven.find ((int) p); d != s->driven.end()) d->second = engine.getParam (p);   // moving: this is now the value under it
    // Room EQ: the bands belong to the room picked; picking a room brings its own bands back
    if (std::find (std::begin (kRoomBands), std::end (kRoomBands), p) != std::end (kRoomBands))
    {
        const int r = std::clamp ((int) std::lround (engine.getParam (P::RoomPick)), 0, 3);
        while (s->rooms.size() < 4) s->rooms.push_back (json::object());
        s->rooms[(size_t) r][info (p).id] = engine.getParam (p);
    }
    if (p == P::RoomPick)
    {
        const int r = std::clamp ((int) std::lround (engine.getParam (P::RoomPick)), 0, 3);
        while (s->rooms.size() < 4) s->rooms.push_back (json::object());
        const auto& room = s->rooms[(size_t) r];
        for (auto b : kRoomBands)
        {
            const char* id = info (b).id;
            engine.setParam (b, room.contains (id) && room[id].is_number() ? room[id].get<float>() : info (b).def);
            if (broadcast) queue (dumps (json { { "t", "val" }, { "id", id }, { "v", engine.getParam (b) }, { "edited", edited() } }));
        }
    }
    if (p == P::RecOn) s->recorder->setEnabled (v > 0.5f);
    if (isGlobal ((int) p)) saveSettings();
    if (broadcast)
    {
        json j { { "t", "val" }, { "id", info (p).id }, { "v", engine.getParam (p) }, { "edited", edited() } };
        queue (dumps (j));
    }
}

// the sound you're playing now, as a song's values: every setting the song you're on keeps,
// plus any the other entry keeps that yours doesn't
std::map<std::string, float> Controller::soundNow (std::map<std::string, float> into) const
{
    if (! s->songs.empty())
        for (const auto& kv : s->songs[(size_t) s->current].values) into[kv.first] = kv.second;
    for (auto& [id, v] : into)
    {
        const int p = findParam (id.c_str());
        if (p < 0) continue;
        const auto d = s->driven.find (p);
        v = d != s->driven.end() ? d->second : engine.getParam ((P) p);   // a moving control saves the value under it
    }
    return into;
}

bool Controller::sameSong (int a, int b) const { return headOf (a) == headOf (b); }

void Controller::setlistOp (const std::string& op, int i, int to, const std::string& name)
{
    auto& songs = s->songs;
    const int n = (int) songs.size();
    auto valid = [&] (int k) { return k >= 0 && k < n; };
    auto full = [&] (bool newSong)
    {
        if (n >= kMaxEntries) { queueToast (std::to_string (kMaxEntries) + " songs and parts is the limit"); return true; }
        if (newSong && songsOnly() >= kMaxSongs) { queueToast (std::to_string (kMaxSongs) + " songs is the limit"); return true; }
        return false;
    };
    auto groupEnd = [&] (int k) { while (k + 1 < n && songs[(size_t) k + 1].part) ++k; return k; };
    if (op == "add")
    {
        if (full (true)) return;
        Song ns { name.empty() ? (s->rig == 1 ? "Preset " : "Song ") + std::to_string (songsOnly() + 1) : name, false, myDefaultsFor (s->rig) };
        songs.push_back (ns);
        applySong (n);
    }
    else if (op == "copy" && valid (i))
    {
        if (full (! songs[(size_t) i].part)) return;
        Song c = songs[(size_t) i];
        c.name += " copy";
        songs.insert (songs.begin() + i + 1, c);
        if (s->current > i) ++s->current;
    }
    else if (op == "addPart" && valid (i) && s->rig == 0)
    {
        // a new part at the end of i's song, starting from i's saved settings
        if (full (false)) return;
        const int end = groupEnd (i), head = headOf (i);
        Song c = songs[(size_t) i];
        c.part = true;
        c.name = name.empty() ? "Part " + std::to_string (end - head + 2) : name;
        songs.insert (songs.begin() + end + 1, c);
        if (s->current > end) ++s->current;
    }
    else if (op == "part" && valid (i) && i > 0 && s->rig == 0)
    {
        // make a song a part of the one above, or a part its own song again
        if (! songs[(size_t) i].part) songs[(size_t) i].part = true;
        else { if (songsOnly() >= kMaxSongs) { queueToast (std::to_string (kMaxSongs) + " songs is the limit"); return; } songs[(size_t) i].part = false; }
    }
    else if (op == "rename" && valid (i) && ! name.empty())
    {
        const auto was = songs[(size_t) i].name;
        songs[(size_t) i].name = name.substr (0, 48);
        if (s->rig == 1)   // a Kuddle preset's loop goes with its new name (0.6.29)
        {
            std::error_code ec;
            const auto from = loopFileFor (dataDir, was), to = loopFileFor (dataDir, songs[(size_t) i].name);
            if (from != to && std::filesystem::exists (from, ec)) { std::filesystem::remove (to, ec); std::filesystem::rename (from, to, ec); }
        }
    }
    else if (op == "delete" && valid (i))
    {
        if (n <= 1) { queueToast ("Keep at least one song"); return; }
        if (s->rig == 1)   // and its loop goes with it, unless another preset shares the name
        {
            const auto gone = songs[(size_t) i].name;
            if (std::count_if (songs.begin(), songs.end(), [&] (const Song& x) { return x.name == gone; }) == 1)
            { std::error_code ec; std::filesystem::remove (loopFileFor (dataDir, gone), ec); }
        }
        songs.erase (songs.begin() + i);
        songs.front().part = false;
        if (s->current == i) applySong (std::min (i, n - 2));
        else if (s->current > i) --s->current;
    }
    else if (op == "move" && valid (i) && valid (to) && i != to)
    {
        Song m = songs[(size_t) i];
        songs.erase (songs.begin() + i);
        songs.insert (songs.begin() + to, m);
        if (s->current == i) s->current = to;
        else if (i < s->current && to >= s->current) --s->current;
        else if (i > s->current && to <= s->current) ++s->current;
        songs.front().part = false;
    }
    else if (op == "save")
    {
        auto& vals = songs[(size_t) s->current].values;
        for (auto& [id, v] : vals)
        {
            const int p = findParam (id.c_str());
            if (p >= 0) v = engine.getParam ((P) p);
        }
        queueToast ("SAVED");
    }
    else if (op == "band" && s->rig == 0)
    {
        useBandSetlist (true);
        applySong (0);
        queueToast ("BAND SETLIST");
    }
    else if (op == "revert")
    {
        applySong (s->current);
    }
    // Play's Save sheet: what you're playing now, put somewhere other than the song you're on.
    // Each one moves you onto where it went, and the song you started on keeps its old sound.
    else if (op == "saveTo" && valid (i))
    {
        songs[(size_t) i].values = soundNow (songs[(size_t) i].values);
        applySong (i, i != s->current && sameSong (i, s->current));
        queueToast ("SAVED");
    }
    else if (op == "saveNewSong")
    {
        if (full (true)) return;
        const auto nm = name.empty() ? (s->rig == 1 ? "Preset " : "Song ") + std::to_string (songsOnly() + 1) : name.substr (0, 48);
        songs.push_back ({ nm, false, soundNow ({}) });
        applySong (n);
        queueToast ("SAVED");
    }
    else if (op == "saveNewPart" && valid (i) && s->rig == 0)
    {
        if (full (false)) return;
        const int end = groupEnd (i), head = headOf (i);
        const auto nm = name.empty() ? "Part " + std::to_string (end - head + 2) : name.substr (0, 48);
        songs.insert (songs.begin() + end + 1, Song { nm, true, soundNow ({}) });
        applySong (end + 1, true);
        queueToast ("SAVED");
    }
    else return;
    saveSetlist();
    queueState();
}

// ---------------------------------------------------------------------------------------
// Footswitches. Keystone's Stomp mode has three banks; the bank sets what A to C and the
// pedal do (changing bank never changes the sound):
//   Grit:   tap A Edge/Drive, B Bitrot, C Growl/Cut flip. Hold B Gloss, hold C the tuner
//           (the watch goes live instead when one is connected). Pedal: dirt blend, or
//           Bitrot's own job when Bitrot is on and its Pedal does isn't Blend
//   Groove: tap A auto filter, B Dimension, C wah. Hold C the vinyl brake. Pedal: wah, or
//           volume with the wah off
//   Glow:   tap A Speckle, B delay, C reverb. Hold B Speckle's Hold (only while held), hold C
//           the runaway. Pedal: Bloom
// Every bank: tap D drone, hold A next bank, hold D slap. A and B together arm tap tempo
// (then tap B); held for a second they go round Keystone, Kuddle and Kaleidoscope. C and D
// together swap Stomp and Song mode. Song mode, on press: A last song, B next part, C next
// song, D as in Stomp. Kuddle and Kaleidoscope have their own maps, below.
// ---------------------------------------------------------------------------------------
void Controller::footswitchPress (int sw, double now) { s->footNow = now; s->logic.press (sw, now); }
void Controller::footswitchRelease (int sw, double now) { s->footNow = now; s->logic.release (sw, now); }
void Controller::footswitchCombo (int pair, bool down, double now) { s->footNow = now; if (down) s->logic.comboPress (pair, now); else s->logic.comboRelease (pair, now); }
void Controller::tick (double now)
{
    s->logic.tick (now);
    if (s->tapArmed && steadyNow() - s->tapArmedAt > 2.0)
    {
        s->tapArmed = false;
        char t[32];
        std::snprintf (t, sizeof (t), "%d BPM", (int) std::lround (value (P::Tempo)));
        queueToast (t);
        queueState();
    }
    // once a watch has been used, Bitrot stays fully wet, so a Wi-Fi blip can't swing the level
    engine.setWatchConnected (s->watchSeen > 0);
    engine.setWatchMoving (s->watchLive || s->watchGliding);
    {
        // the watch arriving and going, for the log
        const bool on = watchConnected();
        if (on != s->watchWasOn)
        {
            if (! on && onLog) onLog (s->watchLive ? "Watch: lost while live (C held)" : "Watch: lost");
            if (on && onLog && ! s->watchHelloed) onLog ("Watch: connected");
            s->watchWasOn = on;
        }
    }
    watchTick();
    driveTick();
    if (s->rig == 1 && steadyNow() - s->loopSavedAt > 5.0) saveLoop (false);   // a new loop reaches the card within seconds
    if (s->listenFinished.exchange (false))
    {
        std::string folder, err;
        { const std::lock_guard<std::mutex> l (s->listenLock); folder = s->listenFolder; err = s->listenError; }
        queue (dumps (json { { "t", "listenDone" }, { "ok", err.empty() }, { "why", err }, { "folder", folder } }));
        queueToast (err.empty() ? "LISTENING PACK READY" : "LISTENING PACK FAILED");
    }
    // the daily backup: checked once a minute, made once a day
    if (now - s->backupCheckedAt > 60.0 || s->backupCheckedAt < 0)
    {
        s->backupCheckedAt = now;
        backup (today());
    }
}

std::string Controller::today()
{
    const auto t = std::chrono::system_clock::to_time_t (std::chrono::system_clock::now());
    std::tm tm {};
   #ifdef _WIN32
    localtime_s (&tm, &t);
   #else
    localtime_r (&t, &tm);
   #endif
    char buf[16];
    std::strftime (buf, sizeof (buf), "%Y-%m-%d", &tm);
    return buf;
}

// A copy of the setlist, Kuddle's presets and the settings in Backups\<day>, once a day,
// keeping the last 30 days. Returns true when it made one.
bool Controller::backup (const std::string& day)
{
    if (day == s->lastBackupDay) return false;
    std::error_code ec;
    const auto root = toPath (dataDir) / "Backups";
    const auto dir = root / toPath (day);
    s->lastBackupDay = day;
    if (fs::exists (dir, ec)) return false;
    bool any = false;
    for (const char* f : { "setlist.json", "kuddle.json", "settings.json" })
    {
        const auto from = toPath (dataDir) / f;
        if (! fs::exists (from, ec)) continue;
        if (! any) fs::create_directories (dir, ec);
        fs::copy_file (from, dir / f, fs::copy_options::overwrite_existing, ec);
        any = any || ! ec;
    }
    if (! any) return false;
    // the oldest go once there are more than 30
    std::vector<fs::path> days;
    for (const auto& e : fs::directory_iterator (root, ec)) if (e.is_directory (ec)) days.push_back (e.path());
    std::sort (days.begin(), days.end());
    for (size_t i = 0; i + 30 < days.size(); ++i) fs::remove_all (days[i], ec);
    if (onLog) onLog ("Backed up the setlist, Kuddle presets and settings (Backups, " + day + ")");
    return true;
}


// ---------------------------------------------------------------------------------------
// Kaleidoscope
// ---------------------------------------------------------------------------------------
bool Controller::kaleidoscope() const { return s->kal; }
std::string Controller::kalLoaded() const { return s->kalId; }

void Controller::setKaleidoscope (bool on, bool announce)
{
    if (on == s->kal) { if (announce) queueState(); return; }
    if (on && s->gigLock) { queueToast ("GIG LOCK IS ON"); queueState(); return; }
    if (on && s->kon) setKonsole (false, false);
    engine.setRunaway (false);
    engine.setBrake (false);
    engine.setSqueeze (false);
    if (on)
    {
        engine.action (Action::DroneClear);   // a held drone trails off with the rest
        s->droneHeld = false;
    }
    else if (! s->kalId.empty())
    {
        // put the pedal away so it costs nothing while the band rig plays
        std::string err;
        if (onKalLoad) onKalLoad ("", err);
        s->kalId.clear();
    }
    s->kal = on;
    syncPairs();
    engine.setRig (on ? 2 : s->rig);
    if (! on && s->rig == 0) engine.setPedalBank (s->bank);
    if (onKalMode) onKalMode (on);
    if (announce) { queueState(); queueToast (on ? "KALEIDOSCOPE" : (s->rig == 1 ? "KUDDLE" : "KEYSTONE")); }
    mark (on ? std::string ("Kaleidoscope") : (s->rig == 1 ? "Kuddle: " + songName (s->current) : "Keystone: " + songLabel (s->current)));
}

void Controller::loadPedal (const std::string& id)
{
    if (! s->kal) { queueToast ("SWITCH TO KALEIDOSCOPE FIRST"); return; }
    if (id == s->kalId) { queueState(); return; }
    std::string err;
    if (! onKalLoad) { queueToast ("PEDALS NEED THE KEYSTONE APP"); return; }
    if (! onKalLoad (id, err))
    {
        queueToast (err.empty() ? std::string ("COULDN'T LOAD IT") : toUpper (err));
        if (onLog) onLog ("Kaleidoscope: couldn't load " + id + ": " + err);
        s->kalId.clear();
        queueState();
        return;
    }
    s->kalId = id;
    if (! id.empty())
    {
        const auto ids = kalInstalled ? kalInstalled() : std::vector<std::string>();
        for (size_t i = 0; i < ids.size(); ++i) if (ids[i] == id) s->kalPick = (int) i;
    }
    const auto* info = findPedal (id);
    queueState();
    queue (dumps (json { { "t", "kalParams" }, { "id", s->kalId }, { "params", json::parse (kalParamsJson()) } }));
    queueToast (id.empty() ? std::string ("PEDAL PUT AWAY") : toUpper (info != nullptr ? info->name : id));
    mark (id.empty() ? std::string ("Kaleidoscope: no pedal") : "Kaleidoscope: " + std::string (info != nullptr ? info->name : id));
}

// ---------------------------------------------------------------------------------------
// Konsole (0.7.0): the guitar rig, on its own. Loading it puts Keystone and Kuddle to sleep
// and the host rests the projector, so Konsole has the Pi to itself.
// ---------------------------------------------------------------------------------------
bool Controller::konsole() const { return s->kon; }
kon::KonsoleRig& Controller::konsoleRig() { return *s->konRig; }

void Controller::setKonsole (bool on, bool announce)
{
    if (on == s->kon) { if (announce) { queueState(); queue (s->konRig->stateJson()); } return; }
    if (on && s->gigLock) { queueToast ("GIG LOCK IS ON"); queueState(); return; }
    engine.setRunaway (false);
    engine.setBrake (false);
    engine.setSqueeze (false);
    if (on)
    {
        if (s->kal) setKaleidoscope (false, false);
        engine.action (Action::DroneClear);
        s->droneHeld = false;
        if (s->rig == 1) saveLoop (true);
    }
    s->kon = on;
    s->tapArmed = false;
    syncPairs();
    engine.setRig (on ? 3 : s->rig);
    s->konRig->activate (on);
    if (! on && s->rig == 0) engine.setPedalBank (s->bank);
    if (onKonMode) onKonMode (on);
    if (announce) { queueState(); queueToast (on ? "KONSOLE" : (s->rig == 1 ? "KUDDLE" : "KEYSTONE")); }
    queue (s->konRig->stateJson());
    mark (on ? std::string ("Konsole: ") + s->konRig->floor().preset : (s->rig == 1 ? "Kuddle: " + songName (s->current) : "Keystone: " + songLabel (s->current)));
}

std::string Controller::kalParamsJson() const
{
    if (s->kalId.empty() || ! kalParams) return "[]";
    auto p = json::parse (kalParams(), nullptr, false);
    return p.is_array() ? p.dump() : std::string ("[]");
}

void Controller::kalChanged (const std::string& changesJson)
{
    auto c = json::parse (changesJson, nullptr, false);
    if (! c.is_array() || c.empty()) return;
    queue (dumps (json { { "t", "kalValues" }, { "id", s->kalId }, { "v", c } }));
}

void Controller::kalLost (const std::string& why)
{
    if (s->kalId.empty()) return;
    s->kalId.clear();
    queueToast (toUpper (why));
    queueState();
    queue (dumps (json { { "t", "kalParams" }, { "id", "" }, { "params", json::array() } }));
}

bool Controller::tunerOn() const { return engine.meters().tunerOn; }

// ---------------------------------------------------------------------------------------
// The watch. It streams its orientation (game rotation vector, a quaternion) over the link
// about 50 times a second. Hold C in Grit and it goes live: nothing changes until your
// arm moves, then the job sweeps up from where it was. Reach: the further your forearm moves
// away from there, in any direction, the further towards the toe, like a theremin. Twist:
// turning the forearm, both ways. Let go of C and the job glides back to where it was.
// ---------------------------------------------------------------------------------------
bool Controller::watchConnected() const { return s->watchSeen > 0 && steadyNow() - s->watchSeen < 2.0; }

// ---------------------------------------------------------------------------------------
// For the pedal's floor screen and lights
// ---------------------------------------------------------------------------------------
bool Controller::effectOn (int bank, int sw) const
{
    // the same jobs as tap A to C in onFootswitch
    static const P jobs[3][3] = { { P::DriveOn, P::BitrotOn, P::PreFlip },
                                  { P::FiltOn, P::DimOn, P::WahOn },
                                  { P::GrOn, P::DlOn, P::RvOn } };
    if (bank < 0 || bank > 2 || sw < 0 || sw > 2) return false;
    return value (jobs[bank][sw]) > 0.5f;
}

bool Controller::droneOn() const
{
    // as tap D sees it: a held drone that has died away on its own counts as off
    if (! s->droneHeld) return false;
    return engine.meters().droneLayers > 0 || steadyNow() - s->lastDTap < 2.0;
}

Controller::Held Controller::heldJob() const
{
    if (s->rig == 1) return engine.squeezing() ? Held::Squeeze : Held::None;
    if (s->kal || s->footMode != 0) return Held::None;
    if (engine.braking()) return Held::Brake;
    if (engine.runawayHeldNow()) return Held::Runaway;
    if (s->speckleHeld) return Held::SpeckleHold;
    if (s->watchLive) return Held::WatchLive;
    return Held::None;
}

bool Controller::tapping() const { return s->tapArmed; }
int Controller::tapsSinceArmed() const { return s->tapsArmed; }
double Controller::lastTapAt() const { return s->tapAtFoot; }

Controller::ComboHold Controller::comboHold (double now) const
{
    ComboHold h;
    if (tunerOn()) return h;
    const double ab = s->logic.comboHeldFor (0, now), cd = s->logic.comboHeldFor (1, now);
    const float k = (float) FootswitchLogic::kComboHoldSeconds;
    if (ab >= 0 && (s->kal || s->kon || s->rig == 1 || s->footMode == 0))
    {
        h.progress = std::clamp ((float) ab / k, 0.0f, 1.0f);
        h.target = s->kon ? "KEYSTONE" : s->kal ? "KONSOLE" : s->rig == 0 ? "KUDDLE" : s->gigLock ? "KEYSTONE" : "KALEIDOSCOPE";
    }
    else if (cd >= 0 && s->rig == 1 && ! s->kal)
    {
        h.progress = std::clamp ((float) cd / k, 0.0f, 1.0f);
        h.target = "KEEP";
    }
    return h;
}

std::string Controller::captureShortName() const
{
    const auto it = s->captureShort.find (s->captureFile);
    if (it != s->captureShort.end() && ! it->second.empty()) return it->second;
    auto name = engine.captureName();
    if (name.size() > 4 && name.compare (name.size() - 4, 4, ".nam") == 0) name.resize (name.size() - 4);
    return name;
}

void Controller::setCaptureShort (const std::string& file, const std::string& name)
{
    if (file.empty()) return;
    std::string n = name;
    while (! n.empty() && n.back() == ' ') n.pop_back();
    while (! n.empty() && n.front() == ' ') n.erase (n.begin());
    if (n.size() > 24) n.resize (24);
    if (n.empty()) s->captureShort.erase (file);
    else s->captureShort[file] = n;
    saveSettings();
}
bool Controller::watchLive() const { return s->watchLive; }

void Controller::watchStart()
{
    const int t = engine.target();
    const auto job = (PedalJob) t;
    s->watchJob = t;
    s->watchWasActive = engine.jobActive (job);
    float from = engine.jobValue (job);
    const int cfg = (int) std::lround (value (P::BitrotPedal));
    s->watchSplit = job == PedalJob::Bitrot && cfg >= 1 && cfg <= 3;
    if (s->watchSplit)
    {
        // Rev, Sweep and Rev and sweep: from where they are, the filter closes as the arm moves
        // (and Rev's resonance rises); untouched, that's the filter open
        s->watchRevFrom = s->watchWasActive ? from : 0.0f;
        s->watchCutFrom = s->watchWasActive ? from : 1.0f;
    }
    else if (! s->watchWasActive)
    {
        // the value that sounds like the saved sound, near enough
        if (job == PedalJob::Bitrot) from = cfg == 4 ? value (P::BitrotCorrupt) : cfg == 5 ? 0.5f : 0.0f;
        else if (job == PedalJob::Dirt) from = 1.0f;
        else if (job == PedalJob::Wah) from = 0.5f;
    }
    // pressing C changes nothing: the sound stays put until your arm moves, then sweeps
    // from there over the full movement; letting go glides back to it
    s->watchFrom = s->watchNow = from;
    s->watchT = 0;
    s->watchLive = true;
    s->watchGliding = false;
    s->watchHaveRef = false;   // the next wrist message sets where your arm starts
    queueToast ("WATCH LIVE");
    mark ("Watch live");
}

// puts the arm's movement (0 to 1 of the sweep) on the sound
void Controller::watchApply (float t)
{
    s->watchT = t;
    if (s->watchSplit)
    {
        const float rev = s->watchRevFrom + (1.0f - s->watchRevFrom) * t, cut = s->watchCutFrom * (1.0f - t);
        engine.setWatchBitrot (true, rev, cut);
        s->watchNow = (int) std::lround (value (P::BitrotPedal)) == 2 ? cut : rev;   // what the watch shows
        return;
    }
    s->watchNow = std::clamp (s->watchFrom + (1.0f - s->watchFrom) * t, 0.0f, 1.0f);
    engine.setJob ((PedalJob) s->watchJob, s->watchNow);
}

void Controller::watchEnd()
{
    if (! s->watchLive) return;
    s->watchLive = false;
    s->watchGliding = true;
    s->watchGlideFrom = s->watchT;
    s->watchGlideAt = steadyNow();
}

void Controller::watchWrist (const float* q)
{
    s->watchSeen = steadyNow();
    if (! s->watchLive) return;
    float n = std::sqrt (q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (! (n > 0.5f)) return;
    const float w = q[0] / n, x = q[1] / n, y = q[2] / n, z = q[3] / n;
    if (! s->watchHaveRef)
    {
        s->watchRef[0] = w; s->watchRef[1] = x; s->watchRef[2] = y; s->watchRef[3] = z;
        s->watchHaveRef = true;
        return;
    }
    const float rw = s->watchRef[0], rx = s->watchRef[1], ry = s->watchRef[2], rz = s->watchRef[3];
    float deg = 0;
    if ((int) std::lround (value (P::WatchMotion)) == 0)
    {
        // Reach: the angle between the forearm (the watch's 12 o'clock axis) now and at the start
        auto axis = [] (float qw, float qx, float qy, float qz, float* o)
        {
            o[0] = 2 * (qx * qy - qw * qz); o[1] = 1 - 2 * (qx * qx + qz * qz); o[2] = 2 * (qy * qz + qw * qx);
        };
        float a[3], b[3];
        axis (rw, rx, ry, rz, a); axis (w, x, y, z, b);
        const float d = std::clamp (a[0] * b[0] + a[1] * b[1] + a[2] * b[2], -1.0f, 1.0f);
        deg = std::acos (d) * 57.29578f;
    }
    else
    {
        // Twist: the turn about the forearm since the start (swing-twist), both ways
        const float qw = rw * w + rx * x + ry * y + rz * z;     // conj(ref) * now
        const float qy = rw * y - ry * w + rz * x - rx * z;
        float tw = 2.0f * std::atan2 (qy, qw);
        if (tw > kPi) tw -= 2 * kPi;
        if (tw < -kPi) tw += 2 * kPi;
        deg = tw * 57.29578f * (value (P::WatchReverse) > 0.5f ? -1.0f : 1.0f);
    }
    // a few degrees of dead zone, so a still arm (and the sensor's jitter) leaves it alone
    const float dead = 3.0f;
    deg = deg > dead ? deg - dead : deg < -dead ? deg + dead : 0.0f;
    const float t = std::clamp (deg / std::max (10.0f, value (P::WatchRange)), 0.0f, 1.0f);   // one way only
    if (t == 0.0f && s->watchT == 0.0f) return;   // not moved yet: hands off
    watchApply (t);
}

void Controller::watchTick()
{
    if (! s->watchGliding) return;
    const float secs = std::max (0.05f, value (P::WatchGlide));
    const float t = (float) std::min (1.0, (steadyNow() - s->watchGlideAt) / secs);
    const float e = t * t * (3 - 2 * t);
    if (t >= 1.0f || s->watchGlideFrom == 0.0f)
    {
        // back where it was: the job as the pedal left it, or the saved sound
        s->watchGliding = false;
        s->watchT = 0;
        if (s->watchSplit) { engine.setWatchBitrot (false, 0.0f, 1.0f); s->watchSplit = false; return; }
        const auto job = (PedalJob) s->watchJob;
        if (s->watchWasActive) engine.setJob (job, s->watchFrom);
        else engine.releaseJob (job);
        return;
    }
    watchApply (s->watchGlideFrom * (1.0f - e));
}

void Controller::onFootswitch (int sw, int ev)
{
    using E = FootswitchLogic::Event;
    const bool tuning = tunerOn();
    auto toggle = [&] (P p) { setValue (p, value (p) > 0.5f ? 0.0f : 1.0f); };
    auto now = steadyNow;
    // Stomp mode and Kuddle: the effect switches as your foot goes down, not as it lifts. If the
    // press becomes a hold or half of E or F, what it changed goes back first. Tap D in Keystone
    // (the drone) still waits for the lift: it catches a note, so there's nothing to put back
    if (sw >= 0 && sw < 4 && ! s->kon && ! s->kal)
    {
        auto& acted = s->pressActed;
        auto putBack = [&] (int k)
        {
            if (! acted[(size_t) k]) return;
            acted[(size_t) k] = false;
            if (s->pressSong != s->current) return;   // the song moved on: those values aren't its
            for (auto& [p, v] : s->pressWas[(size_t) k]) if (value (p) != v) setValue (p, v);
        };
        const bool stomps = s->rig == 1 ? ! s->kudLoop : s->footMode == 0 && sw < 3;
        if (ev == E::Down)
        {
            acted[(size_t) sw] = false;
            const bool tapB = s->rig == 0 && s->tapArmed && sw == 1;
            if (stomps && ! tuning && ! tapB && value (P::FsAct) < 0.5f)
            {
                static const P bank[3][3] = { { P::DriveOn, P::BitrotOn, P::PreFlip }, { P::FiltOn, P::DimOn, P::WahOn }, { P::GrOn, P::DlOn, P::RvOn } };
                static const P kud[4] = { P::KMuteOn, P::KWahOn, P::KRoomOn, P::KTapeOn };
                auto& was = s->pressWas[(size_t) sw];
                was.clear();
                const P p = s->rig == 1 ? kud[sw] : bank[std::clamp (s->bank, 0, 2)][sw];
                if (p == P::DriveOn) was.push_back ({ P::DriveVoice, value (P::DriveVoice) });
                was.push_back ({ p, value (p) });
                if (s->rig == 0) s->tapArmed = false;   // any other switch ends tapping
                onFootswitch (sw, (int) E::Tap);
                acted[(size_t) sw] = true;
                s->pressSong = s->current;
                return;
            }
        }
        else if (ev == E::Tap && acted[(size_t) sw]) { acted[(size_t) sw] = false; return; }   // done on the press
        else if (ev == E::HoldStart) putBack (sw);
        else if (ev == E::ComboAB || ev == E::ComboCD) { putBack (sw); putBack (sw + 1); }
    }
    if (s->kon)
    {
        // Konsole (0.7.0): tap A to D a scene (or a block in Stomp mode); tap C and D together
        // swaps Scenes and Stomp; tap A and B together arms tap tempo, then B taps. Hold A
        // the previous preset, hold B the next, hold C the tuner, hold D Hold (freeze,
        // infinite, hold) while it's down. Hold A and B: round to Keystone.
        auto& k = *s->konRig;
        if (ev == E::ComboHoldAB) { if (! tuning) { k.disarmTap(); setRig (0); } return; }
        if (ev == E::HoldStart && sw == 2) { engine.action (Action::TunerToggle); queueState(); return; }
        if (tuning) { if (ev == E::Tap) { engine.action (Action::TunerOff); queueState(); } return; }
        if ((ev == E::ComboCD || ev == E::ComboAB) && k.mode() == 2)
        {
            // the first switch of the pair already acted on its press (C caught, A started
            // recording): a pair landing inside the window meant the pair, so take that back
            const int first = ev == E::ComboCD ? 2 : 0;
            if (s->footNow - s->konLoopDownAt[(size_t) first] < FootswitchLogic::kComboWindow) engine.konsole().loop (ks::Looper::Undo);
            s->konLoopDownAt.fill (-10.0);
            if (ev == E::ComboAB) return;   // no tap tempo in Loop mode
        }
        if (ev == E::ComboCD) { k.toggleMode(); queue (k.stateJson()); return; }
        if (k.mode() == 2)
        {
            // Loop mode (0.7.3), as in Kuddle: A record and overdub, B play and stop, C Catch, on
            // the press. Tap D half speed, reverse or tape stop. Hold A undo, hold D clear.
            if (ev == E::Down && sw <= 2) { s->konLoopDownAt[(size_t) sw] = s->footNow; k.loopAction (sw == 0 ? "rec" : sw == 1 ? "play" : "catch"); queue (k.stateJson()); }
            else if (ev == E::Tap && sw == 3) { k.loopAction ("d"); queue (k.stateJson()); }
            else if (ev == E::HoldStart && sw == 0) { k.loopAction ("undo"); queue (k.stateJson()); }
            else if (ev == E::HoldStart && sw == 3) { k.loopAction ("clear"); queue (k.stateJson()); }
            return;
        }
        if (ev == E::ComboAB) { k.armTap(); queue (k.stateJson()); return; }
        if (ev == E::HoldStart && sw == 0) { k.stepPreset (-1); queue (k.stateJson()); return; }
        if (ev == E::HoldStart && sw == 1 && ! k.tapArmed()) { k.stepPreset (1); queue (k.stateJson()); return; }
        if (ev == E::HoldStart && sw == 3) { k.hold (true); queue (k.stateJson()); return; }
        if (ev == E::HoldEnd && sw == 3) { k.hold (false); queue (k.stateJson()); return; }
        if (ev == E::Tap) { k.tapSwitch (sw); queue (k.stateJson()); }
        return;
    }
    if (s->kal)
    {
        // Kaleidoscope, picking a pedal (once one is loaded the host hands it the footswitches):
        // tap A back, B on, D load the one showing; hold C the tuner; hold A and B to leave
        if (ev == E::ComboHoldAB) { if (! tuning) setKonsole (true); return; }   // on round to Konsole (0.7.0)
        // a pedal loaded: the switches are its own, Keystone only listens for hold E to leave
        // (0.7.11: a footswitch sending A and B on their own had no way out without the phone)
        if (! s->kalId.empty()) return;
        if (ev == E::HoldStart && sw == 2) { engine.action (Action::TunerToggle); queueState(); return; }
        if (ev != E::Tap) return;
        if (tuning) { engine.action (Action::TunerOff); queueState(); return; }
        const auto ids = kalInstalled ? kalInstalled() : std::vector<std::string>();
        if (ids.empty()) { queueToast ("NO PEDALS INSTALLED"); return; }
        const int n = (int) ids.size();
        if (sw == 0 || sw == 1)
        {
            s->kalPick = ((s->kalPick + (sw == 0 ? -1 : 1)) % n + n) % n;
            const auto* info = findPedal (ids[(size_t) s->kalPick]);
            queueToast (info != nullptr ? toUpper (info->name) : toUpper (ids[(size_t) s->kalPick]));
            queueState();
        }
        else if (sw == 3) loadPedal (ids[(size_t) std::clamp (s->kalPick, 0, n - 1)]);
        return;
    }
    // hold A and B for a second: the next rig round, Keystone, Kuddle, Kaleidoscope (0.6.10).
    // Stomp mode in Keystone, any time in Kuddle. With gig lock on, Kuddle goes back to Keystone.
    if (ev == E::ComboHoldAB)
    {
        s->tapArmed = false;
        if (tuning) return;
        if (s->rig == 0) setRig (1);
        else if (s->gigLock) setRig (0);
        else setKaleidoscope (true);
        return;
    }
    if (s->rig == 1)
    {
        // Kuddle: tap A Mute, B Auto wah, C Room, D Tape. Hold A previous preset, B next,
        // C tuner, D squeeze while held. Hold C and D: Keep.
        // Tap C and D together: Loop mode (0.6.26), the same move as Song mode in Keystone. A
        // hold of C and D that follows is Keep, so the swap it made on the way is put back.
        if (ev == E::ComboCD) { s->kudLoop = ! s->kudLoop; s->loopSwapAt = now(); queueToast (s->kudLoop ? "LOOP MODE" : "KUDDLE"); queueState(); return; }
        if (ev == E::ComboHoldCD) { if (now() - s->loopSwapAt < 1.6) s->kudLoop = ! s->kudLoop; keep(); queueState(); return; }
        if (s->kudLoop)
        {
            // A record and overdub, B play and stop, C Catch: on the press, so they land where your
            // foot does. Tap D half speed, reverse or tape stop. Hold A undo, hold D clear.
            if (tuning) { if (ev == E::Tap) { engine.action (Action::TunerOff); queueState(); } return; }
            if (ev == E::Down && sw <= 2) loopAction (sw == 0 ? "rec" : sw == 1 ? "play" : "catch");
            else if (ev == E::Tap && sw == 3) loopAction ("d");
            else if (ev == E::HoldStart && sw == 0) loopAction ("undo");
            else if (ev == E::HoldStart && sw == 3) loopAction ("clear");
            return;
        }
        if (ev == E::Tap)
        {
            if (tuning) { engine.action (Action::TunerOff); queueState(); return; }
            static const P taps[] = { P::KMuteOn, P::KWahOn, P::KRoomOn, P::KTapeOn };
            if (sw >= 0 && sw < 4) toggle (taps[sw]);
        }
        else if (ev == E::HoldStart)
        {
            if (sw == 2) { engine.action (Action::TunerToggle); queueState(); }
            else if (tuning) return;
            else if (sw == 0) stepSong (-1);
            else if (sw == 1) stepSong (1);
            else if (sw == 3) { engine.setSqueeze (true); queueToast ("SQUEEZE"); }
        }
        else if (ev == E::HoldEnd && sw == 3) engine.setSqueeze (false);
        return;
    }
    // Keystone: C and D pressed together swap Stomp and Song mode, the moment both are down
    if (ev == E::ComboCD)
    {
        // C goes first in Song mode (next song, on press): if D followed it into the combo, undo it
        if (s->footMode == 1 && s->undoSong >= 0 && now() - s->undoAt < 0.3 && s->undoSong != s->current) selectSong (s->undoSong);
        s->undoSong = -1;
        setFootMode (1 - s->footMode);
        return;
    }
    if (ev == E::ComboAB)
    {
        // Stomp mode: arm tap tempo, then tap B on the beat (Song mode has no A+B combo)
        if (s->footMode == 0 && ! tuning)
        {
            s->tapArmed = true;
            s->tapArmedAt = now();
            s->tapsArmed = 0;
            queueToast ("TAP TEMPO");
            queueState();
        }
        return;
    }
    if (ev == E::ComboHoldCD) return;
    if (s->tapArmed)
    {
        // while tapping, B is the tap (on the press, so it lands where your foot does) and its
        // own tap and hold jobs wait; any other switch ends tapping and does its job as usual
        if (sw == 1)
        {
            if (ev == E::Down) { tapTempo (now()); s->tapArmedAt = now(); ++s->tapsArmed; s->tapAtFoot = s->footNow; queueState(); }
            return;
        }
        if (ev == E::Down) { s->tapArmed = false; queueState(); }
    }
    if (s->footMode == 1)
    {
        // Song mode acts on press, so changes land on the beat: A previous song, B next
        // part, C next song. Tap D is still the drone, hold D slap. Nothing else holds.
        if (ev == E::Down && sw <= 2)
        {
            if (tuning) { engine.action (Action::TunerOff); queueState(); return; }
            if (sw == 0) jumpSong (-1);
            else if (sw == 1)
            {
                if (s->current + 1 < songCount() && isPart (s->current + 1)) selectSong (s->current + 1);
                else queueToast ("LAST PART");
            }
            else { s->undoSong = s->current; s->undoAt = now(); jumpSong (1); }
            return;
        }
        if (sw <= 2) return;   // their release and holds do nothing in Song mode
        if (ev == E::HoldStart) { if (! tuning) toggle (P::CompSlap); return; }
        if (ev != E::Tap) return;
    }
    if (ev == E::Tap)
    {
        if (tuning) { engine.action (Action::TunerOff); queueState(); return; }   // any tap leaves the tuner
        if (sw == 3)
        {
            // tap to hold the note you're playing, tap again to let it trail off; a held drone
            // that has died away on its own (Sustain under full) counts as off
            const double t = now();
            if (s->droneHeld && t - s->lastDTap > 2.0 && engine.meters().droneLayers == 0) s->droneHeld = false;
            if (s->droneHeld)
            {
                engine.action (Action::DroneClear);
                queueToast ("DRONE OFF");
                s->droneHeld = false;
            }
            else
            {
                engine.action (Action::DroneCapture);
                queueToast ("DRONE");
                s->droneHeld = true;
            }
            s->lastDTap = t;
            return;
        }
        if (sw < 0 || sw > 2) return;
        if (s->bank == 0)
        {
            if (sw == 0)
            {
                // per song: Edge and Drive, Off Edge Drive, Off and Edge, or Off and Drive
                const bool on = value (P::DriveOn) > 0.5f;
                const int voice = (int) std::lround (value (P::DriveVoice));
                const int cycle = (int) std::lround (value (P::FsACycle));
                if (cycle >= 2)
                {
                    if (on) setValue (P::DriveOn, 0);
                    else { setValue (P::DriveVoice, cycle == 2 ? 0.0f : 1.0f); setValue (P::DriveOn, 1); }
                }
                else if (! on) { setValue (P::DriveVoice, 0); setValue (P::DriveOn, 1); }
                else if (voice == 0) setValue (P::DriveVoice, 1);
                else if (cycle == 1) { setValue (P::DriveOn, 0); setValue (P::DriveVoice, 0); }
                else setValue (P::DriveVoice, 0);
            }
            else if (sw == 1) toggle (P::BitrotOn);
            else toggle (P::PreFlip);
        }
        else if (s->bank == 1)
        {
            if (sw == 0) toggle (P::FiltOn);
            else if (sw == 1) toggle (P::DimOn);
            else toggle (P::WahOn);
        }
        else
        {
            if (sw == 0) toggle (P::GrOn);
            else if (sw == 1) toggle (P::DlOn);
            else toggle (P::RvOn);
        }
        return;
    }
    if (ev == E::HoldEnd && sw == 2) { engine.setRunaway (false); engine.setBrake (false); watchEnd(); return; }
    if (ev == E::HoldEnd && sw == 1 && s->speckleHeld)
    {
        // let go of B: Speckle's Hold lets go too, so it can never be left on by accident
        s->speckleHeld = false;
        setValue (P::GrHold, 0);
        queueToast ("HOLD OFF");
        return;
    }
    if (ev == E::HoldStart)
    {
        switch (sw)
        {
            case 0: if (! tuning) setBank ((s->bank + 1) % 3); break;
            case 1:
                // hold B (0.6.1): Grit the pad, Glow Speckle's Hold while held, Groove nothing yet.
                // Songs and parts only move in Song mode now.
                if (tuning) break;
                if (s->bank == 0)
                {
                    toggle (P::GlossOn);
                    queueToast (value (P::GlossOn) > 0.5f ? "GLOSS ON" : "GLOSS OFF");
                }
                else if (s->bank == 2)
                {
                    // momentary (0.6.11): it holds while B is down and lets go with it
                    s->speckleHeld = true;
                    setValue (P::GrHold, 1);
                    queueToast ("SPECKLE HOLD");
                }
                break;
            case 2:
                // Glow: runaway while held (Grotto's footswitch B). Groove: the vinyl brake
                // (Lathe's). Grit: the tuner
                if (s->bank == 1 && ! tuning)
                {
                    engine.setBrake (true);
                    queueToast ("BRAKE");
                    mark ("Vinyl brake");
                }
                else if (s->bank == 2 && ! tuning)
                {
                    engine.setRunaway (true);
                    const bool any = value (P::DlOn) > 0.5f || value (P::RvOn) > 0.5f;
                    queueToast (any ? "RUNAWAY" : "RUNAWAY NEEDS DELAY OR REVERB ON");
                    mark ("Runaway");
                }
                // Grit with the watch on: the wrist works the pedal while held (the tuner
                // is on the watch)
                else if (s->bank == 0 && ! tuning && watchConnected()) watchStart();
                else { engine.action (Action::TunerToggle); queueState(); }
                break;
            case 3: if (! tuning) toggle (P::CompSlap); break;
            default: break;
        }
    }
}

// ---------------------------------------------------------------------------------------
// Keep
// ---------------------------------------------------------------------------------------
void Controller::keep()
{
    mark ("Keep");
    json e;
    e["plugin"] = "Keystone";
    e["version"] = kVersion;
    e["rig"] = s->rig == 1 ? "Kuddle" : "Keystone";
    e["footMode"] = s->footMode == 1 ? "Song" : "Stomp";
    e["preset"] = songName (s->current);
    e["song"] = songNumber (s->current);
    e["part"] = isPart (s->current);
    e["edited"] = edited();
    json params, text;
    for (int i = 0; i < kNumParams; ++i)
    {
        params[paramTable()[i].id] = engine.getParam ((P) i);
        text[paramTable()[i].id] = formatValue ((P) i, engine.getParam ((P) i));
    }
    e["parameters"] = params;
    e["parameterText"] = text;
    {
        const auto m = engine.meters();
        static const char* banks[] = { "Grit", "Groove", "Glow" };
        static const char* jobs[] = { "Dirt blend", "Wah", "Volume", "Bloom sweep", "Bitrot" };
        e["bank"] = banks[s->bank];
        e["expression"] = { { "assignment", jobs[m.pedalTarget] }, { "position", m.pedal },
                            { "dirt", m.dirtActive ? json (m.dirt) : json() }, { "wah", m.wahActive ? json (m.wah) : json() },
                            { "volume", m.volumeActive ? json (m.volume) : json() }, { "bloom", m.bloomActive ? json (m.bloom) : json() },
                            { "bitrot", m.bitrotActive ? json (m.bitrot) : json() } };
        if (m.pedalTarget == (int) PedalJob::Bitrot) e["expression"]["bitrotConfig"] = formatValue (P::BitrotPedal, engine.getParam (P::BitrotPedal));
    }
    e["tempo"] = nullptr;
    e["capture"] = engine.captureName();
    e["droneLayers"] = engine.meters().droneLayers;
    if (onKeep) onKeep (dumps (e));
    queueToast ("KEPT");
}

// ---------------------------------------------------------------------------------------
// Captures
// ---------------------------------------------------------------------------------------
// the file names in a folder with one extension (any case), sorted
static std::vector<std::string> filesWithExtension (const fs::path& dir, const std::string& ext)
{
    std::vector<std::string> out;
    std::error_code ec;
    if (! fs::is_directory (dir, ec)) return out;
    for (const auto& entry : fs::directory_iterator (dir, ec))
        if (entry.is_regular_file (ec) && lowerCase (fromPath (entry.path().extension())) == ext)
            out.push_back (fromPath (entry.path().filename()));
    std::sort (out.begin(), out.end());
    return out;
}

std::vector<std::string> Controller::listCaptures() const { return filesWithExtension (toPath (capturesDir), ".nam"); }
std::string Controller::spacesDir() const { return fromPath (toPath (capturesDir).parent_path() / "Spaces"); }
std::vector<std::string> Controller::listSpaces() const { return filesWithExtension (toPath (spacesDir()), ".wav"); }

bool Controller::useSpace (const std::string& file, std::string& error)
{
    if (file.empty()) { std::string e; engine.loadSpace ("", e); s->spaceFile.clear(); saveSettings(); return true; }
    if (file.find ("..") != std::string::npos || file.find_first_of ("/\\") != std::string::npos) { error = "Bad file name"; return false; }
    if (! engine.loadSpace (fromPath (toPath (spacesDir()) / toPath (file)), error)) return false;
    s->spaceFile = file;
    saveSettings();
    return true;
}

bool Controller::useCapture (const std::string& file, std::string& error)
{
    if (file.empty()) { engine.clearCapture(); s->captureFile.clear(); saveSettings(); return true; }
    if (file.find ("..") != std::string::npos || file.find_first_of ("/\\") != std::string::npos) { error = "Bad file name"; return false; }
    if (! engine.loadCapture (fromPath (toPath (capturesDir) / toPath (file)), error)) return false;
    s->captureFile = file;
    saveSettings();
    return true;
}

// ---------------------------------------------------------------------------------------
// Link
// ---------------------------------------------------------------------------------------
void Controller::queue (const std::string& msg)
{
    // if nothing collects them (a stalled host), keep the newest rather than grow for ever
    if (s->outbox.size() >= 4096) s->outbox.erase (s->outbox.begin(), s->outbox.begin() + 1024);
    s->outbox.push_back (msg);
}
void Controller::queueState() { queue (stateJson()); }
void Controller::queueToast (const std::string& text)
{
    toast = text;
    queue (dumps (json { { "t", "toast" }, { "text", text } }));
}

std::vector<std::string> Controller::takeBroadcasts()
{
    std::vector<std::string> out;
    out.swap (s->outbox);
    return out;
}

std::string Controller::schemaJson() const
{
    json j;
    j["t"] = "schema";
    j["version"] = kVersion;
    j["params"] = json::array();
    for (int i = 0; i < kNumParams; ++i)
    {
        const auto& p = paramTable()[i];
        static const char* kinds[] = { "toggle", "choice", "flip", "slider" };
        json jp { { "id", p.id }, { "label", p.label }, { "module", p.module }, { "section", p.section },
                  { "kind", kinds[(int) p.kind] }, { "min", p.min }, { "max", p.max }, { "def", p.def },
                  { "unit", p.unit }, { "log", (p.flags & Log) != 0 }, { "global", (p.flags & Global) != 0 },
                  { "hidden", (p.flags & Hidden) != 0 } };
        std::string ch = p.choices;
        json arr = json::array();
        size_t st = 0;
        while (! ch.empty())
        {
            const size_t bar = ch.find ('|', st);
            arr.push_back (ch.substr (st, bar == std::string::npos ? std::string::npos : bar - st));
            if (bar == std::string::npos) break;
            st = bar + 1;
        }
        jp["choices"] = arr;
        if (*showIf ((P) i)) jp["showIf"] = showIf ((P) i);
        j["params"].push_back (jp);
    }
    int count = 0;
    j["pedals"] = json::array();
    for (const auto& pd : pedalTable())
    {
        json sw = json::array();
        for (const auto& w : pd.sw) sw.push_back ({ { "label", w.label }, { "tap", w.tap }, { "hold", w.hold } });
        j["pedals"].push_back ({ { "id", pd.id }, { "name", pd.name }, { "from", pd.from }, { "colour", pd.colour }, { "sw", sw }, { "combos", pd.combos } });
    }
    const auto* mods = moduleTable (count);
    j["modules"] = json::array();
    for (int i = 0; i < count; ++i)
        j["modules"].push_back ({ { "id", mods[i].id }, { "title", mods[i].title }, { "group", mods[i].group }, { "summary", mods[i].summary } });
    return dumps (j);
}

std::string Controller::stateJson() const
{
    json j;
    j["t"] = "state";
    json vals;
    for (int i = 0; i < kNumParams; ++i) vals[paramTable()[i].id] = engine.getParam ((P) i);
    j["values"] = vals;
    j["songs"] = json::array();
    j["parts"] = json::array();
    for (const auto& song : s->songs) { j["songs"].push_back (song.name); j["parts"].push_back (song.part); }
    j["current"] = s->current;
    j["bank"] = s->bank;
    j["tapping"] = s->tapArmed;
    j["rig"] = s->rig;
    j["kon"] = s->kon;   // Konsole is up (0.7.6: in the state the phone gets, where it always belonged); its own state comes as konState
    j["footMode"] = s->footMode;
    j["maxEntries"] = kMaxEntries;
    {
        const auto ids = kalInstalled ? kalInstalled() : std::vector<std::string>();
        j["kal"] = { { "on", s->kal }, { "loaded", s->kalId }, { "pick", ids.empty() ? 0 : std::clamp (s->kalPick, 0, (int) ids.size() - 1) },
                     { "installed", ids }, { "gigLock", s->gigLock } };
    }
    j["edited"] = edited();
    j["loopMode"] = s->kudLoop;
    if (! s->songs.empty())
    {
        const auto& song = s->songs[(size_t) s->current];
        j["moves"] = song.moves;
        j["morph"] = { { "heel", song.morph.contains ("heel") }, { "toe", song.morph.contains ("toe") }, { "list", morphList (song.morph) } };
    }
    j["maxSongs"] = kMaxSongs;
    j["tuner"] = tunerOn();
    j["capture"] = engine.captureName();
    j["captureFile"] = s->captureFile;
    j["captureShort"] = s->captureShort;
    j["captures"] = listCaptures();
    j["space"] = engine.spaceName();
    j["spaceFile"] = s->spaceFile;
    j["spaces"] = listSpaces();
    j["namAvailable"] = Engine::namAvailable();
    j["keeperLive"] = keeperLiveTag ? keeperLiveTag() : false;
    j["wifi"] = { { "on", s->wifiOn }, { "ssid", s->wifiSsid }, { "pass", s->wifiPass }, { "status", wifiStatus ? wifiStatus() : std::string() }, { "can", (bool) onWifi } };
    j["powerCan"] = (bool) onPower;
    j["footswitch"] = footswitchStatus ? footswitchStatus() : std::string();
    j["audio"] = audioStatus ? audioStatus() : std::string();
    j["version"] = kVersion;
    return dumps (j);
}

// base64 as the phone sends it (standard alphabet, padding optional, whitespace ignored)
std::string Controller::toBase64 (const std::vector<uint8_t>& in)
{
    static const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve ((in.size() + 2) / 3 * 4);
    for (size_t i = 0; i < in.size(); i += 3)
    {
        const uint32_t v = (uint32_t) in[i] << 16 | (i + 1 < in.size() ? (uint32_t) in[i + 1] << 8 : 0) | (i + 2 < in.size() ? in[i + 2] : 0);
        out += a[(v >> 18) & 63];
        out += a[(v >> 12) & 63];
        out += i + 1 < in.size() ? a[(v >> 6) & 63] : '=';
        out += i + 2 < in.size() ? a[v & 63] : '=';
    }
    return out;
}

std::vector<uint8_t> Controller::fromBase64 (const std::string& in)
{
    static const auto table = []
    {
        std::array<int, 256> t {};
        t.fill (-1);
        const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) t[(size_t) (unsigned char) a[i]] = i;
        return t;
    }();
    std::vector<uint8_t> out;
    out.reserve (in.size() * 3 / 4);
    uint32_t acc = 0; int bits = 0;
    for (unsigned char c : in)
    {
        const int v = table[c];
        if (v < 0) continue;
        acc = (acc << 6) | (uint32_t) v; bits += 6;
        if (bits >= 8) { bits -= 8; out.push_back ((uint8_t) (acc >> bits)); }
    }
    return out;
}

static json recentMarks (const Recorder& r)
{
    json a = json::array();
    for (auto& [t, what] : r.recentMarks (4)) a.push_back ({ std::round (t), what });
    return a;
}

// ---------------------------------------------------------------------------------------
// The listening pack
// ---------------------------------------------------------------------------------------
namespace
{
// One channel of one of the recorder's own takes (24-bit stereo, 44-byte header)
bool readTakeChannel (const fs::path& p, int channel, double from, double seconds, std::vector<float>& out, double& rate, std::string& error)
{
    std::ifstream f (p, std::ios::binary);
    if (! f) { error = "Couldn't open that take"; return false; }
    uint8_t h[44] {};
    f.read ((char*) h, 44);
    auto u16 = [&] (int o) { return (uint32_t) h[o] | ((uint32_t) h[o + 1] << 8); };
    auto u32 = [&] (int o) { return u16 (o) | (u16 (o + 2) << 16); };
    if (std::memcmp (h, "RIFF", 4) != 0 || u16 (22) != 2 || u16 (34) != 24 || std::memcmp (h + 36, "data", 4) != 0) { error = "That isn't one of Keystone's takes"; return false; }
    rate = (double) u32 (24);
    const int64_t frames = (int64_t) u32 (40) / 6;
    const int64_t start = std::clamp ((int64_t) (from * rate), (int64_t) 0, frames);
    const int64_t n = std::min (frames - start, (int64_t) (seconds * rate));
    if (n < (int64_t) rate) { error = "There's less than a second of the take there"; return false; }
    std::vector<uint8_t> raw ((size_t) n * 6);
    f.seekg (44 + start * 6);
    f.read ((char*) raw.data(), (std::streamsize) raw.size());
    out.assign ((size_t) n, 0.0f);
    for (int64_t i = 0; i < n; ++i)
    {
        const uint8_t* b = raw.data() + i * 6 + channel * 3;
        out[(size_t) i] = (float) ((int32_t) (((uint32_t) b[0] << 8) | ((uint32_t) b[1] << 16) | ((uint32_t) b[2] << 24)) >> 8) / 8388608.0f;
    }
    return true;
}

// 16-bit mono, small enough for the phone, with 10 ms fades so nothing clicks
bool writeWav16 (const fs::path& p, std::vector<float> x, double rate)
{
    const size_t fade = std::min (x.size() / 2, (size_t) (0.01 * rate));
    for (size_t i = 0; i < fade; ++i) { const float g = (float) i / (float) fade; x[i] *= g; x[x.size() - 1 - i] *= g; }
    std::ofstream f (p, std::ios::binary);
    if (! f) return false;
    const uint32_t data = (uint32_t) x.size() * 2, r = (uint32_t) std::lround (rate);
    auto w32 = [&] (uint32_t v) { f.put ((char) v); f.put ((char) (v >> 8)); f.put ((char) (v >> 16)); f.put ((char) (v >> 24)); };
    auto w16 = [&] (uint16_t v) { f.put ((char) v); f.put ((char) (v >> 8)); };
    f.write ("RIFF", 4); w32 (36 + data); f.write ("WAVEfmt ", 8); w32 (16); w16 (1); w16 (1); w32 (r); w32 (r * 2); w16 (2); w16 (16);
    f.write ("data", 4); w32 (data);
    for (float v : x) w16 ((uint16_t) (int16_t) std::lrint (std::clamp (v, -1.0f, 1.0f) * 32767.0f));
    return (bool) f;
}

std::string safeFileName (std::string n)
{
    for (auto& ch : n) if (std::string ("\\/:*?\"<>|").find (ch) != std::string::npos) ch = '-';
    return n;
}
} // namespace

bool Controller::startListening (const std::string& take, double fromSeconds, double seconds, std::string& error)
{
    if (s->listenBusy.load()) { error = "A listening pack is already being made"; return false; }
    if (take.empty() || take.find ("..") != std::string::npos || take.find_first_of ("/\\:") != std::string::npos) { error = "That isn't a take"; return false; }
    const auto recDir = toPath (s->recorder->folderPath());
    const auto wav = recDir / toPath (take + ".wav");
    if (s->recorder->recording() && s->recorder->takeName() == take) { error = "That take is still recording"; return false; }
    // it works the computer hard for a minute: never while you play
    if (s->recorder->quietSeconds() < 20.0) { error = "You're playing. Try again once the bass has been quiet for 20 seconds"; return false; }

    // everything the thread needs, copied now: it never touches the controller or the engine
    struct Job { std::string label; std::map<std::string, float> values; };
    std::vector<Job> jobs;
    const auto& list = s->rig == 1 ? s->other : s->songs;   // always Keystone's songs
    for (size_t i = 0; i < list.size(); ++i)
    {
        size_t head = i;
        while (head > 0 && list[head].part) --head;
        jobs.push_back ({ list[i].part ? list[head].name + ", " + list[i].name : list[i].name, list[i].values });
    }
    std::map<std::string, float> globals;
    for (int p = 0; p < kNumParams; ++p)
        if (paramTable()[p].flags & Global) globals[paramTable()[p].id] = engine.getParam ((P) p);
    globals["output.quality"] = 0;   // full effects, whatever the rig is doing now
    const std::string capture = s->captureFile.empty() ? std::string() : fromPath (toPath (capturesDir) / toPath (s->captureFile));
    const std::string space = s->spaceFile.empty() ? std::string() : fromPath (toPath (spacesDir()) / toPath (s->spaceFile));
    const auto folder = recDir / "Listening" / toPath (take);

    // what you were playing at the start of the stretch: the last song marker before it
    std::string playedLabel;
    for (const auto& mk : takeMarks (take))
        if (mk.first <= fromSeconds + 0.5 && mk.second.rfind ("Song: ", 0) == 0) playedLabel = mk.second.substr (6);
    json pack { { "take", take }, { "from", fromSeconds }, { "secs", seconds }, { "played", playedLabel }, { "files", json::array() } };
    pack["files"].push_back ({ { "file", "00 Dry bass.wav" }, { "label", "Dry bass" }, { "kind", "dry" } });
    pack["files"].push_back ({ { "file", "01 As you played it.wav" }, { "label", "As you played it" }, { "kind", "played" } });
    for (size_t j = 0; j < jobs.size(); ++j)
    {
        char num[16];
        std::snprintf (num, sizeof (num), "%02d ", (int) j + 2);
        pack["files"].push_back ({ { "file", num + safeFileName (jobs[j].label) + ".wav" }, { "label", jobs[j].label }, { "kind", "song" } });
    }
    const std::string packText = pack.dump (2);

    std::vector<float> dry, played;
    double rate = 48000;
    if (! readTakeChannel (wav, 0, fromSeconds, seconds, dry, rate, error)) return false;
    readTakeChannel (wav, 1, fromSeconds, seconds, played, rate, error);
    error.clear();

    if (s->listenThread.joinable()) s->listenThread.join();
    s->listenBusy.store (true);
    s->listenFinished.store (false);
    s->listenDone.store (0);
    s->listenTotal.store ((int) jobs.size());
    { const std::lock_guard<std::mutex> l (s->listenLock); s->listenFolder = fromPath (folder); s->listenError.clear(); }
    auto* st = s.get();
    auto log = onLog;
    const Recorder* rec = s->recorder.get();
    s->listenThread = std::thread ([st, rec, packText, jobs, globals, capture, space, folder, dry = std::move (dry), played = std::move (played), rate, log]
    {
        std::error_code ec;
        fs::remove_all (folder, ec);
        fs::create_directories (folder, ec);
        std::ofstream (folder / "pack.json") << packText;
        bool ok = writeWav16 (folder / "00 Dry bass.wav", dry, rate);
        if (! played.empty()) writeWav16 (folder / "01 As you played it.wav", played, rate);
        const int block = 256;
        std::vector<float> out (dry.size()), tail ((size_t) (2 * rate));
        bool stopped = false;
        for (size_t j = 0; j < jobs.size() && ok; ++j)
        {
            if (rec->quietSeconds() < 1.0) { stopped = true; break; }   // you've started playing: stop and leave the processor to you
            Engine e;
            e.prepare (rate, block);
            applyValues (e, globals);
            std::string err;
            if (! capture.empty()) e.loadCapture (capture, err);
            if (! space.empty()) e.loadSpace (space, err);
            applyValues (e, jobs[j].values);
            e.resetPedalJobs();
            e.setPedalBank (std::clamp ((int) std::lround (e.getParam (P::BankStart)), 0, 2));
            // a second of silence so loads and smoothing settle, then the take, then its tails
            std::vector<float> pre ((size_t) rate), sink ((size_t) rate);
            for (size_t i = 0; i < pre.size(); i += block) { const int n = (int) std::min<size_t> (block, pre.size() - i); e.process (pre.data() + i, sink.data() + i, n); e.idle(); }
            for (size_t i = 0; i < dry.size(); i += block) { const int n = (int) std::min<size_t> (block, dry.size() - i); e.process (dry.data() + i, out.data() + i, n); e.idle(); }
            std::vector<float> silence (tail.size(), 0.0f);
            for (size_t i = 0; i < tail.size(); i += block) { const int n = (int) std::min<size_t> (block, tail.size() - i); e.process (silence.data() + i, tail.data() + i, n); }
            std::vector<float> whole (out);
            whole.insert (whole.end(), tail.begin(), tail.end());
            char num[16];
            std::snprintf (num, sizeof (num), "%02d ", (int) j + 2);
            ok = writeWav16 (folder / toPath (num + safeFileName (jobs[j].label) + ".wav"), whole, rate);
            st->listenDone.store ((int) j + 1);
        }
        {
            const std::lock_guard<std::mutex> l (st->listenLock);
            if (! ok) st->listenError = "Couldn't save the listening pack on this device";
            else if (stopped) st->listenError = "Stopped because you started playing. The songs done so far are saved";
        }
        if (log) log (ok ? "Listening pack ready in " + fromPath (folder) : "Listening pack failed");
        st->listenFinished.store (true);
        st->listenBusy.store (false);
    });
    return true;
}

bool Controller::listening() const { return s->listenBusy.load(); }

// a take's markers from its JSON: seconds into the take, and what happened
std::vector<std::pair<double, std::string>> Controller::takeMarks (const std::string& take) const
{
    std::vector<std::pair<double, std::string>> out;
    if (take.find ("..") != std::string::npos || take.find_first_of ("/\\:") != std::string::npos) return out;
    const auto j = readJson (toPath (s->recorder->folderPath()) / toPath (take + ".json"));
    if (j.is_object() && j.contains ("marks") && j["marks"].is_array())
        for (const auto& m : j["marks"])
            if (m.is_object()) out.emplace_back (m.value ("t", 0.0), m.value ("what", std::string()));
    return out;
}

// The phone's Take and Listen pages
std::string Controller::listenMessage (const std::string& line)
{
    const auto m = json::parse (line, nullptr, false);
    const auto t = m.value ("t", std::string());
    const auto take = m.value ("take", std::string());
    if (take.empty() || take.find ("..") != std::string::npos || take.find_first_of ("/\\:") != std::string::npos)
        return dumps (json { { "t", t + "Ack" }, { "ok", false }, { "why", "That isn't a take" } });
    const auto recDir = toPath (s->recorder->folderPath());
    const auto packDir = recDir / "Listening" / toPath (take);
    if (t == "takeInfo")
    {
        json j { { "t", "takeInfo" }, { "take", take }, { "song", s->recorder->firstSong (take) }, { "marks", json::array() } };
        std::error_code ec;
        const auto bytes = (int64_t) fs::file_size (recDir / toPath (take + ".wav"), ec);
        const auto side = readJson (recDir / toPath (take + ".json"));
        const double rate = side.is_object() ? side.value ("rate", 48000.0) : 48000.0;
        j["seconds"] = ec ? 0.0 : std::round (std::max<int64_t> (0, bytes - 44) / 6.0 / rate);
        j["room"] = side.is_object() && side.contains ("room");
        for (auto& [sec, what] : takeMarks (take))
            if (what.rfind ("Song: ", 0) == 0) j["marks"].push_back ({ std::round (sec), what.substr (6) });
        const auto pack = readJson (packDir / "pack.json");
        if (pack.is_object()) j["pack"] = { { "from", pack.value ("from", 0.0) }, { "played", pack.value ("played", std::string()) } };
        return dumps (j);
    }
    if (t == "listenList")
    {
        auto pack = readJson (packDir / "pack.json");
        if (! pack.is_object()) return dumps (json { { "t", "listenList" }, { "take", take }, { "ok", false } });
        std::error_code ec;
        json files = json::array();
        for (auto& f : pack["files"])
        {
            const auto p = packDir / toPath (f.value ("file", std::string()));
            if (! fs::exists (p, ec)) continue;
            f["bytes"] = (int64_t) fs::file_size (p, ec);
            files.push_back (f);
        }
        pack["files"] = files;
        pack["t"] = "listenList";
        pack["ok"] = true;
        pack["making"] = s->listenBusy.load();
        return dumps (pack);
    }
    if (t == "listenGet")
    {
        // a piece of one file, for the phone to play
        const auto file = m.value ("file", std::string());
        const int64_t offset = std::max<int64_t> (0, m.value ("offset", (int64_t) 0));
        json a { { "t", "listenChunk" }, { "take", take }, { "file", file }, { "offset", offset } };
        if (file.empty() || file.find ("..") != std::string::npos || file.find_first_of ("/\\:") != std::string::npos) { a["ok"] = false; return dumps (a); }
        std::ifstream f (packDir / toPath (file), std::ios::binary);
        if (! f) { a["ok"] = false; return dumps (a); }
        f.seekg (0, std::ios::end);
        const int64_t total = (int64_t) f.tellg();
        std::vector<uint8_t> buf ((size_t) std::clamp<int64_t> (total - offset, 0, 96 * 1024));
        f.seekg (offset);
        f.read ((char*) buf.data(), (std::streamsize) buf.size());
        a["ok"] = true;
        a["total"] = total;
        a["data"] = toBase64 (buf);
        return dumps (a);
    }
    if (t == "listenUse")
    {
        // that song's sound onto the song you were playing, as an unsaved edit: Save keeps it,
        // Revert brings the old one back
        if (s->rig != 0) return dumps (json { { "t", "listenUseAck" }, { "ok", false }, { "why", "Switch to Keystone first" } });
        const auto from = m.value ("from", std::string()), onto = m.value ("onto", std::string());
        int src = -1, dst = -1;
        for (int i = 0; i < songCount(); ++i)
        {
            if (src < 0 && songLabel (i) == from) src = i;
            if (dst < 0 && songLabel (i) == onto) dst = i;
        }
        if (src < 0 || dst < 0) return dumps (json { { "t", "listenUseAck" }, { "ok", false }, { "why", src < 0 ? "That song isn't in the setlist any more" : "The song you played isn't in the setlist any more" } });
        if (dst != s->current) selectSong (dst);
        applyValues (engine, s->songs[(size_t) src].values);
        queueState();
        queueToast ("TRY IT, THEN SAVE OR REVERT");
        return dumps (json { { "t", "listenUseAck" }, { "ok", true }, { "onto", onto } });
    }
    return {};
}
void Controller::waitForListening() { if (s->listenThread.joinable()) s->listenThread.join(); }

// ---------------------------------------------------------------------------------------
// Your own defaults, an effect at a time
// ---------------------------------------------------------------------------------------
// The settings an effect's default covers: its own, but not whether it's on
static std::vector<int> moduleParams (const std::string& module)
{
    std::vector<int> out;
    for (int i = 0; i < kNumParams; ++i)
    {
        const auto& d = paramTable()[i];
        if (module != d.module || isGlobal (i) || (d.flags & Hidden)) continue;
        const std::string id = d.id;
        if (id.size() > 3 && id.compare (id.size() - 3, 3, ".on") == 0) continue;
        out.push_back (i);
    }
    return out;
}

float Controller::myDefault (int i) const
{
    const auto it = s->myDefaults.find (paramTable()[i].id);
    return it != s->myDefaults.end() ? it->second : paramTable()[i].def;
}

std::map<std::string, float> Controller::myDefaultsFor (int rig) const
{
    auto m = defaultsFor (rig);
    for (auto& [id, v] : m)
    {
        const auto it = s->myDefaults.find (id);
        if (it != s->myDefaults.end()) v = it->second;
    }
    return m;
}

std::string Controller::defaultMessage (const std::string& line)
{
    const auto m = json::parse (line, nullptr, false);
    const auto op = m.value ("op", std::string());
    const auto module = m.value ("module", std::string());
    const auto ps = moduleParams (module);
    json a { { "t", "defaultAck" }, { "op", op }, { "module", module }, { "ok", false } };
    if (ps.empty()) { a["why"] = "That effect has nothing to keep"; return dumps (a); }
    auto same = [] (float x, float y) { return std::fabs (x - y) < 1.0e-4f; };
    if (op == "save")
    {
        // what you have now becomes the default, and every song follows it straight away,
        // setting by setting: a setting a song still has on the old default moves to the new
        // one, a setting you changed for that song stays. Saved to disk before replying, so
        // it's there after a restart (0.6.19; before, songs only moved if you tapped Update,
        // and one changed setting kept a song's whole effect on the old default).
        s->lastDefault = { module, {}, {} };
        for (int i : ps)
        {
            const std::string id = paramTable()[i].id;
            s->lastDefault.before[id] = myDefault (i);
            s->lastDefault.after[id] = value ((P) i);
            s->myDefaults[id] = value ((P) i);
        }
        saveSettings();
        int moved = 0, kept = 0;
        for (int k = 0; k < songCount(); ++k)
        {
            auto& vals = s->songs[(size_t) k].values;
            bool any = false, own = false;
            for (auto& [id, old] : s->lastDefault.before)
            {
                const float now = s->lastDefault.after[id];
                if (same (old, now)) continue;
                auto f = vals.find (id);
                const float v = f != vals.end() ? f->second : old;
                if (same (v, old)) { vals[id] = now; any = true; }
                else if (! same (v, now)) own = true;
            }
            if (any) ++moved;
            if (own) ++kept;
        }
        if (moved) saveSetlist();
        queueState();
        a["ok"] = true;
        a["moved"] = moved;
        a["kept"] = kept;
        a["stale"] = 0;   // older phone apps: nothing left to update
        if (onLog) onLog ("Saved your default for " + module + ": " + std::to_string (moved) + " songs follow it, " + std::to_string (kept) + " keep some of their own");
        return dumps (a);
    }
    if (op == "apply")
    {
        // the songs still on the old default move to the new one; ones you changed stay
        if (s->lastDefault.module != module) { a["why"] = "Save the default first"; return dumps (a); }
        int moved = 0;
        bool currentMoved = false;
        for (int k = 0; k < songCount(); ++k)
        {
            auto& vals = s->songs[(size_t) k].values;
            bool onOld = true;
            for (auto& [id, old] : s->lastDefault.before)
            {
                const auto f = vals.find (id);
                onOld = onOld && same (f != vals.end() ? f->second : old, old);
            }
            if (! onOld) continue;
            for (auto& [id, v] : s->lastDefault.after) vals[id] = v;
            ++moved;
            currentMoved = currentMoved || k == s->current;
        }
        if (moved) saveSetlist();
        // the song you're on, if it moved and you haven't changed it since
        if (currentMoved && ! edited()) applySong (s->current);
        queueState();
        a["ok"] = true;
        a["moved"] = moved;
        return dumps (a);
    }
    if (op == "reset")
    {
        // back to your default, as an edit: Save keeps it, Revert undoes it
        for (int i : ps) setValue ((P) i, myDefault (i));
        queueState();
        a["ok"] = true;
        return dumps (a);
    }
    a["why"] = "Unknown step";
    return dumps (a);
}

// A password made once and kept: 12 letters and digits that read easily (no 0/O or 1/l)
static std::string newWifiPassword()
{
    static const char* a = "abcdefghjkmnpqrstuvwxyz23456789";
    std::random_device rd;
    std::string p;
    for (int i = 0; i < 12; ++i) p += a[rd() % 31];
    return p;
}

void Controller::startWifi()
{
    if (s->wifiPass.size() < 8) { s->wifiPass = newWifiPassword(); saveSettings(); }
    if (onWifi) onWifi (s->wifiOn, s->wifiSsid, s->wifiPass);
}

std::string Controller::updatesDir() const { return fromPath (toPath (dataDir) / "Updates"); }

std::string Controller::visualsDir() const { return fromPath (toPath (capturesDir).parent_path() / "Visuals"); }

// Send files, a piece at a time: begin, chunk, chunk, ..., end (0.5.9). Same steps as Update
// firmware, but filed by type and fine while you play: it only writes to the card.
std::string Controller::fileMessage (const std::string& line)
{
    const auto m = json::parse (line, nullptr, false);
    auto& f = s->in;
    const auto op = m.value ("op", std::string());
    auto answer = [&] (bool ok, const std::string& why = {}) {
        json a { { "t", "fileAck" }, { "op", op }, { "seq", m.value ("seq", -1) }, { "ok", ok } };
        if (! why.empty()) a["why"] = why;
        if (ok && op == "begin") a["kind"] = f.kind;
        return dumps (a);
    };
    auto dropPart = [&] {
        f.file.reset();
        if (! f.part.empty()) { std::error_code ec; fs::remove (toPath (f.part), ec); }
    };
    auto fail = [&] (const std::string& why) {
        dropPart();
        if (onLog) onLog ("Send files: " + (f.name.empty() ? std::string() : f.name + ": ") + why);
        f = {};
        return answer (false, why);
    };
    if (op == "begin")
    {
        dropPart();   // a send that stopped half way
        f = {};
        const auto name = m.value ("name", std::string());
        // a plain file name only: nothing that could reach outside the folder
        if (name.empty() || name.size() > 120 || name.find_first_of ("/\\:*?\"<>|") != std::string::npos
            || name[0] == '.' || name.find ("..") != std::string::npos)
            return fail ("That file name won't do: rename it and send it again");
        const auto ext = lowerCase (fromPath (toPath (name).extension()));
        std::string dir;
        int64_t most = 0;
        if (ext == ".nam") { f.kind = "capture"; dir = capturesDir; most = 50ll << 20; }
        else if (ext == ".wav") { f.kind = "space"; dir = spacesDir(); most = 200ll << 20; }
        else if (ext == ".mp4" || ext == ".mkv" || ext == ".mov" || ext == ".webm") { f.kind = "video"; dir = visualsDir(); most = 4ll << 30; }
        else return fail ("Keystone takes captures (.nam), spaces (.wav) and videos (.mp4, .mkv, .mov, .webm)");
        const int64_t size = m.value ("size", (int64_t) 0);
        if (size <= 0 || size > most) return fail ("That file is too big for a " + f.kind);
        std::error_code ec;
        fs::create_directories (toPath (dir), ec);
        const auto space = fs::space (toPath (dir), ec);
        if (! ec && (int64_t) space.available < size + (512ll << 20)) return fail ("Not enough room on Keystone for that");
        f.name = name;
        f.final = fromPath (toPath (dir) / toPath (name));
        f.part = fromPath (toPath (dir) / toPath ("." + name + ".part"));
        f.size = size;
        f.file = std::make_unique<std::ofstream> (toPath (f.part), std::ios::binary | std::ios::trunc);
        if (! *f.file) return fail ("Couldn't save it on Keystone");
        if (onLog) onLog ("Send files: receiving " + name + " (" + f.kind + ", " + std::to_string (size) + " bytes)");
        return answer (true);
    }
    if (op == "chunk")
    {
        if (! f.file) return fail ("The send started again, try once more");
        if (m.value ("seq", -1) != f.seq) return fail ("A piece went missing, try once more");
        const auto data = fromBase64 (m.value ("data", std::string()));
        f.got += (int64_t) data.size();
        if (f.got > f.size) return fail ("More arrived than expected, try once more");
        f.file->write ((const char*) data.data(), (std::streamsize) data.size());
        if (! *f.file) return fail ("Couldn't save it on Keystone");
        ++f.seq;
        return answer (true);
    }
    if (op == "end")
    {
        if (! f.file) return fail ("Nothing has arrived");
        f.file->flush();
        f.file.reset();
        if (f.got != f.size) return fail ("It didn't arrive whole, try once more");
        std::error_code ec;
        fs::rename (toPath (f.part), toPath (f.final), ec);   // replaces one of the same name
        if (ec) return fail ("Couldn't save it on Keystone");
        if (onLog) onLog ("Send files: " + f.name + " saved");
        const auto kind = f.kind;
        queueToast (kind == "capture" ? "CAPTURE RECEIVED" : kind == "space" ? "SPACE RECEIVED" : "VIDEO RECEIVED");
        queueState();   // the capture and space lists include it now
        if (kind == "capture")
        {
            s->konRig->capturesChanged();   // a Konsole preset waiting for this amp picks it up now
            if (s->kon) queue (s->konRig->stateJson());
        }
        f = {};
        return answer (true);
    }
    if (op == "cancel")
    {
        dropPart();
        f = {};
        return answer (true);
    }
    return answer (false, "Unknown step");
}

// Update firmware, a piece at a time: begin, chunk, chunk, ..., end
std::string Controller::firmwareMessage (const std::string& line)
{
    const auto m = json::parse (line, nullptr, false);
    auto& fw = s->fw;
    const auto op = m.value ("op", std::string());
    auto answer = [&] (bool ok, const std::string& why = {}) {
        json a { { "t", "fwAck" }, { "op", op }, { "seq", m.value ("seq", -1) }, { "ok", ok } };
        if (! why.empty()) a["why"] = why;
        return dumps (a);
    };
    auto fail = [&] (const std::string& why) {
        fw.file.reset();
        if (! fw.path.empty()) { std::error_code ec; fs::remove (toPath (fw.path), ec); }
        fw = {};
        if (onLog) onLog ("Update firmware: " + why);
        return answer (false, why);
    };
    const bool playing = s->recorder->quietSeconds() < 20.0;
    if (op == "begin")
    {
        if (! onFirmware) return fail ("This device can't update itself yet");
        const auto version = m.value ("version", std::string());
        const auto file = m.value ("file", std::string());
        static const std::regex okVersion (R"(\d{1,3}(\.\d{1,3}){1,3})");
        static const std::regex okFile (R"(Keystone-[0-9.]+(-Setup\.exe|-linux-arm64\.tar\.gz))");
        if (! std::regex_match (version, okVersion) || ! std::regex_match (file, okFile)) return fail ("That isn't a Keystone release");
        const int64_t size = m.value ("size", (int64_t) 0);
        if (size <= 0 || size > 300ll * 1024 * 1024) return fail ("That file is the wrong size");
        if (playing) return fail ("You're playing. Try again once the bass has been quiet for 20 seconds");
        std::error_code ec;
        fs::create_directories (toPath (updatesDir()), ec);
        fw = {};
        fw.path = fromPath (toPath (updatesDir()) / toPath (file));
        fw.version = version;
        fw.sha = m.value ("sha256", std::string());
        fw.size = size;
        fw.file = std::make_unique<std::ofstream> (toPath (fw.path), std::ios::binary | std::ios::trunc);
        if (! *fw.file) return fail ("Couldn't save the update on this device");
        if (onLog) onLog ("Update firmware: receiving " + file);
        return answer (true);
    }
    if (op == "chunk")
    {
        if (! fw.file) return fail ("The update started again, try once more");
        if (m.value ("seq", -1) != fw.seq) return fail ("A piece went missing, try once more");
        const auto data = fromBase64 (m.value ("data", std::string()));
        fw.got += (int64_t) data.size();
        if (fw.got > fw.size) return fail ("More arrived than expected, try once more");
        fw.file->write ((const char*) data.data(), (std::streamsize) data.size());
        if (! *fw.file) return fail ("Couldn't save the update on this device");
        ++fw.seq;
        return answer (true);
    }
    if (op == "end")
    {
        if (! fw.file) return fail ("Nothing has arrived");
        fw.file.reset();
        if (fw.got != fw.size) return fail ("The update didn't arrive whole, try once more");
        const auto sum = Sha256::ofFile (toPath (fw.path));
        if (fw.sha.empty() || sum != fw.sha) return fail ("The update didn't arrive whole, try once more");
        if (playing) return fail ("You're playing. Try again once the bass has been quiet for 20 seconds");
        const auto why = onFirmware (fw.path, fw.version);
        const auto version = fw.version;
        fw = {};
        if (! why.empty()) return answer (false, why);
        if (onLog) onLog ("Update firmware: installing " + version);
        queueToast ("UPDATING TO " + version);
        return answer (true);
    }
    return answer (false, "Unknown step");
}

std::string Controller::takesJson() const
{
    json j { { "t", "takes" }, { "list", json::array() }, { "free", s->recorder->freeBytes() } };
    int n = 0;
    for (const auto& tk : s->recorder->takes())
    {
        if (++n > 30) break;
        j["list"].push_back ({ { "name", tk.name }, { "song", s->recorder->firstSong (tk.name) }, { "seconds", std::round (tk.seconds) }, { "bytes", tk.bytes } });
    }
    return dumps (j);
}

// ---------------------------------------------------------------------------------------
// Kuddle's looper (0.6.26)
// ---------------------------------------------------------------------------------------
// the footswitches and the phone both come through here; the toast says what happens
bool Controller::loopMode() const { return s->kudLoop; }

void Controller::loopAction (const std::string& op)
{
    const auto li = engine.loopInfo();
    using L = Engine::Loop;
    static const char* dNames[] = { "HALF SPEED", "REVERSE", "TAPE STOP" };
    const int dDoes = std::clamp ((int) std::lround (value (P::KLoopD)), 0, 2);
    if (op == "rec")
    {
        engine.loop (L::RecDub);
        queueToast (li.state == 0 ? "RECORDING" : li.state == 1 || li.state == 3 ? "PLAYING" : "OVERDUB");
    }
    else if (op == "play")
    {
        if (li.state == 0) { queueToast ("NO LOOP YET"); return; }
        engine.loop (L::PlayStop);
        queueToast (li.state == 4 ? "PLAYING" : li.state == 1 ? "PLAYING" : "STOPPED");
    }
    else if (op == "catch")
    {
        static const char* bars[] = { "CAUGHT 1 BAR", "CAUGHT 2 BARS", "CAUGHT 4 BARS" };
        engine.loop (L::Catch);
        queueToast (bars[std::clamp ((int) std::lround (value (P::KLoopCatch)), 0, 2)]);
    }
    else if (op == "d") { engine.loop (L::DJob); queueToast (std::string (dNames[dDoes]) + (li.dOn ? " OFF" : "")); }
    else if (op == "undo") { engine.loop (L::Undo); queueToast ("UNDO"); }
    else if (op == "clear") { engine.loop (L::Clear); queueToast ("LOOP CLEARED"); }
    else return;
    if (s->rig == 1) mark ("Loop: " + op);
}

std::string Controller::loopPath (bool kuddleNow) const
{
    const auto& list = kuddleNow ? s->songs : s->other;
    const int i = kuddleNow ? s->current : s->otherCurrent;
    if (list.empty() || i < 0 || i >= (int) list.size()) return {};
    return loopFileFor (dataDir, list[(size_t) i].name).string();
}

// Kuddle's loop to the card, if it changed and the preset keeps its loop. force: right now
void Controller::saveLoop (bool force)
{
    s->loopSavedAt = steadyNow();
    const auto li = engine.loopInfo();
    if (li.changes == s->loopSaved || value (P::KLoopSave) < 0.5f) return;
    const auto file = loopPath (s->rig == 1);
    if (file.empty()) return;
    std::vector<float> audio;
    if (! engine.loopCopy (audio)) { if (force && onLog) onLog ("Looper: still recording, the loop wasn't saved"); return; }
    std::error_code ec;
    if (audio.empty()) std::filesystem::remove (file, ec);
    else if (! writeLoopWav (file, audio, (int) engine.sampleRate()) && onLog) onLog ("Looper: couldn't save " + file);
    s->loopSaved = li.changes;
}

// the preset's own loop, or none
void Controller::loadLoop()
{
    const auto file = loopPath (s->rig == 1);
    std::vector<float> audio;
    if (! file.empty() && std::filesystem::exists (file)) audio = readLoopWav (file);
    engine.loopLoad (audio);
    s->loopSaved = engine.loopInfo().changes;   // loading isn't a change to save
}

// ---------------------------------------------------------------------------------------
// Movement and Morph (0.6.25)
// ---------------------------------------------------------------------------------------
// Movement: a control moves by itself, saved with the song or part. Ramp goes from a to b
// over some bars in the song's tempo (once, looping, or there and back), Wave sways between
// them, and Your playing sits at a when you play softly and pushes towards b as you dig in.
// Morph: in the bank the song picks, the pedal blends the heel sound into the toe sound.
void Controller::driveTick()
{
    const double now = steadyNow();
    const float dt = (float) std::clamp (now - s->lastDrive, 0.0, 0.25);
    s->lastDrive = now;
    if (s->songs.empty() || s->kal) return;
    auto& song = s->songs[(size_t) s->current];
    const Meters m = engine.meters();
    // what's usual for you lately: the level you play at, followed over about 20 seconds
    const float inDb = gainToDb (std::max (m.inPeak, 1.0e-6f));
    if (inDb > -45.0f) s->usualDb += (inDb - s->usualDb) * (1.0f - std::exp (-dt / 20.0f));
    auto drive = [&] (int p, float v)
    {
        s->driven.emplace (p, engine.getParam ((P) p));   // the first time: the value under it
        if (paramTable()[p].kind == Kind::Choice) v = std::round (v);
        engine.setParam ((P) p, v);
    };

    // Morph first, so a control with Movement on it follows the Movement
    if (m.morphActive && m.morph >= 0.0f && std::fabs (m.morph - s->morphLast) > 1.0e-3f
        && song.morph.contains ("heel") && song.morph.contains ("toe"))
    {
        s->morphLast = m.morph;
        const auto& heel = song.morph["heel"];
        const auto& toe = song.morph["toe"];
        for (auto it = heel.begin(); it != heel.end(); ++it)
        {
            const int p = findParam (it.key().c_str());
            if (p < 0 || ! glides (p) || ! toe.contains (it.key()) || ! it.value().is_number()) continue;
            const float h = it.value().get<float>(), t = toe[it.key()].get<float>();
            if (std::fabs (t - h) < 1.0e-6f) continue;
            drive (p, between (p, h, t, m.morph));
        }
    }

    float dig = 0.0f;
    const float bpm = std::max (40.0f, engine.getParam (P::Tempo));
    for (auto it = song.moves.begin(); it != song.moves.end(); ++it)
    {
        const int p = findParam (it.key().c_str());
        if (p < 0 || isGlobal (p) || ! it.value().is_object()) continue;
        const auto& mv = it.value();
        const auto& in = paramTable()[p];
        const int kind = mv.value ("k", 0);
        const float a = mv.value ("a", in.def), b = mv.value ("b", in.def);
        float x = 0.0f;
        if (kind == 2)
        {
            // soft playing sits at a; "hard" is 3, 6 or 9 dB over what's usual for you
            static const float reach[] = { 3.0f, 6.0f, 9.0f }, follow[] = { 0.06f, 0.5f, 3.0f };
            const float lo = s->usualDb - 6.0f, hi = s->usualDb + reach[std::clamp (mv.value ("reach", 1), 0, 2)];
            const float target = clampf ((inDb - lo) / (hi - lo), 0.0f, 1.0f);
            float& sm = s->moveSmooth[it.key()];
            const float tau = follow[std::clamp (mv.value ("follow", 1), 0, 2)];
            // every note jumps up straight away and falls back a little slower
            const float t = kind == 2 && target > sm && tau < 0.1f ? 0.01f : tau;
            sm += (target - sm) * (1.0f - std::exp (-dt / t));
            x = sm;
            dig = std::max (dig, target);
        }
        else
        {
            const float bars = (float) std::clamp (mv.value ("bars", 8), 1, 64);
            double t = (now - s->moveStart) / (bars * 4.0 * 60.0 / bpm);
            if (kind == 1) x = 0.5f - 0.5f * (float) std::cos (2.0 * M_PI * t);   // Wave: a to b and back each time round
            else
            {
                const int when = mv.value ("when", 0);
                if (when == 0) t = std::min (t, 1.0);
                else if (when == 1) t -= std::floor (t);
                else { t = std::fmod (t, 2.0); if (t > 1.0) t = 2.0 - t; }
                const float u = (float) t;
                const int shape = mv.value ("shape", 1);
                x = shape == 0 ? u : shape == 1 ? u * u * (3.0f - 2.0f * u) : u * u * u;   // Straight, Swell, Late rush
            }
        }
        drive (p, between (p, a, b, x));
    }
    s->digNow = dig;
}

static json moveFrom (const json& in, int p)
{
    const auto& info = paramTable()[p];
    auto num = [&] (const char* k, float d) { return in.contains (k) && in[k].is_number() ? clampf (in[k].get<float>(), info.min, info.max) : d; };
    auto pick = [&] (const char* k, int d, int hi) { return in.contains (k) && in[k].is_number() ? std::clamp ((int) std::lround (in[k].get<double>()), 0, hi) : d; };
    static const int barsOk[] = { 1, 2, 4, 8, 16, 32, 64 };
    int bars = pick ("bars", 8, 64);
    if (std::find (std::begin (barsOk), std::end (barsOk), bars) == std::end (barsOk)) bars = 8;
    return json { { "k", pick ("k", 0, 2) }, { "a", num ("a", info.def) }, { "b", num ("b", info.max) }, { "bars", bars },
                  { "shape", pick ("shape", 1, 2) }, { "when", pick ("when", 0, 2) }, { "follow", pick ("follow", 1, 2) }, { "reach", pick ("reach", 1, 2) } };
}

// {"t":"move","op":"set","id":"delay.mix","m":{...}} or {"t":"move","op":"clear","id":...}
std::string Controller::moveMessage (const std::string& line)
{
    const auto m = json::parse (line, nullptr, false);
    const std::string id = m.is_object() ? m.value ("id", std::string()) : std::string();
    const int p = findParam (id.c_str());
    auto ack = [&] (bool ok, const std::string& why) { return dumps (json { { "t", "moveAck" }, { "ok", ok }, { "why", why }, { "id", id } }); };
    if (s->songs.empty() || p < 0 || ! glides (p)) return ack (false, "That control can't move by itself");
    auto& song = s->songs[(size_t) s->current];
    if (m.value ("op", std::string ("set")) == "clear")
    {
        song.moves.erase (id);
        if (auto d = s->driven.find (p); d != s->driven.end()) { engine.setParam ((P) p, d->second); s->driven.erase (d); }
        s->moveSmooth.erase (id);
    }
    else
    {
        if (! m.contains ("m") || ! m["m"].is_object()) return ack (false, "No movement sent");
        song.moves[id] = moveFrom (m["m"], p);
        s->moveStart = steadyNow();   // start again from the top, so you hear it straight away
        s->moveSmooth.erase (id);
    }
    saveSetlist();
    queueState();
    return ack (true, "");
}

// {"t":"morph","op":"heel"|"toe"|"clear"}: the sound now becomes the heel or toe sound
std::string Controller::morphMessage (const std::string& line)
{
    const auto m = json::parse (line, nullptr, false);
    const std::string op = m.is_object() ? m.value ("op", std::string()) : std::string();
    auto ack = [&] (bool ok, const std::string& why) { return dumps (json { { "t", "morphAck" }, { "ok", ok }, { "why", why }, { "op", op } }); };
    if (s->songs.empty() || s->rig != 0) return ack (false, "Morph is Keystone's");
    auto& song = s->songs[(size_t) s->current];
    if (op == "clear")
    {
        song.morph = json::object();
        // controls only Morph was holding go back to the value under them
        for (auto it = s->driven.begin(); it != s->driven.end();)
        {
            if (song.moves.contains (paramTable()[it->first].id)) { ++it; continue; }
            engine.setParam ((P) it->first, it->second);
            it = s->driven.erase (it);
        }
    }
    else if (op == "heel" || op == "toe")
    {
        json snap = json::object();
        for (const auto& [id, v] : song.values)
        {
            const int p = findParam (id.c_str());
            if (p >= 0 && glides (p)) snap[id] = engine.getParam ((P) p);
        }
        song.morph[op] = snap;
        // with both ends set, the heel sound plays until the pedal moves, and the toe edits
        // you made to get there don't count as changes to the song
        if (song.morph.contains ("heel") && song.morph.contains ("toe"))
        {
            const auto& heel = song.morph["heel"];
            const auto& toe = song.morph["toe"];
            for (auto it = heel.begin(); it != heel.end(); ++it)
            {
                const int p = findParam (it.key().c_str());
                if (p < 0 || ! toe.contains (it.key()) || std::fabs (toe[it.key()].get<float>() - it.value().get<float>()) < 1.0e-6f) continue;
                const float h = it.value().get<float>();
                const auto sv = song.values.find (it.key());
                s->driven[p] = sv != song.values.end() ? sv->second : h;
                const float pos = engine.meters().morph;
                engine.setParam ((P) p, engine.morphing() && pos >= 0.0f ? between (p, h, toe[it.key()].get<float>(), pos) : h);
            }
            s->morphLast = -2.0f;
        }
        queueToast (op == "heel" ? "HEEL SOUND SET" : "TOE SOUND SET");
    }
    else return ack (false, "Unknown");
    saveSetlist();
    queueState();
    return ack (true, "");
}

std::string Controller::meterJson (float cpuLoad, int bufferSize, double sampleRate, double latencyMs) const
{
    const auto m = engine.meters();
    json j;
    j["t"] = "meter";
    {
        auto& r = *s->recorder;
        j["rec"] = r.recording() ? json { { "on", true }, { "s", std::round (r.takeSeconds()) }, { "pk", std::round (r.takePeakDb()) },
                                         { "clip", r.clipped() }, { "take", r.takeName() }, { "marks", recentMarks (r) } }
                                 : json { { "on", false } };
    }
    if (s->listenBusy.load()) j["listen"] = { { "done", s->listenDone.load() }, { "of", s->listenTotal.load() } };
    j["out"] = std::round (gainToDb (m.outPeak) * 10) / 10;
    if (s->kon) j["kon"] = json::parse (s->konRig->meterJson());
    j["rms"] = std::round (gainToDb (m.outRms) * 10) / 10;
    j["in"] = std::round (gainToDb (m.inPeak) * 10) / 10;
    j["lim"] = std::round (m.limiterReduction * 10) / 10;
    j["bloom"] = std::round (m.bloom * 1000) / 1000;
    j["bank"] = m.pedalBank;
    j["job"] = m.pedalTarget;
    {
        const float jv[] = { m.dirtActive ? m.dirt : 1.0f, m.wahActive ? m.wah : 0.5f, m.volume, m.bloom, m.bitrot };
        j["jobv"] = std::round (jv[m.pedalTarget] * 1000) / 1000;
        const bool act[] = { m.dirtActive, m.wahActive, m.volumeActive, m.bloomActive, m.bitrotActive };
        j["jobOn"] = act[m.pedalTarget];
    }
    j["wait"] = m.waiting;
    {
        static const char* names[] = { "Dirt blend", "Wah", "Volume", "Bloom" };
        j["jobName"] = m.pedalTarget == (int) PedalJob::Bitrot ? "Bitrot: " + formatValue (P::BitrotPedal, engine.getParam (P::BitrotPedal))
                                                               : std::string (names[std::clamp (m.pedalTarget, 0, 3)]);
    }
    if (m.morphActive) { j["jobName"] = "Morph"; j["morph"] = std::round (m.morph * 1000) / 1000; j["jobv"] = std::max (0.0f, std::round (m.morph * 1000) / 1000); j["jobOn"] = m.morph >= 0.0f; }
    j["dig"] = std::round (s->digNow * 100) / 100;
    if (m.rig == 1)
    {
        const auto li = engine.loopInfo();
        j["loop"] = { { "st", li.state }, { "s", std::round (li.seconds * 10) / 10 }, { "p", std::round (li.position * 1000) / 1000 }, { "layers", li.layers }, { "d", li.dOn } };
    }
    if (s->watchSplit && (s->watchLive || s->watchGliding)) { j["jobv"] = std::round (s->watchNow * 1000) / 1000; j["jobOn"] = true; }
    j["watch"] = { { "on", watchConnected() }, { "live", s->watchLive }, { "motion", (int) std::lround (value (P::WatchMotion)) } };
    j["rig"] = m.rig;
    j["melt"] = std::round (m.melt * 1000) / 1000;
    j["sq"] = std::round (m.kuddleSqueezeDb * 10) / 10;
    j["pedal"] = std::round (m.pedal * 1000) / 1000;
    j["drone"] = m.droneLayers;
    j["swell"] = m.droneSwelling;
    j["grains"] = std::round (m.grainsActivity * 100) / 100;
    j["clip"] = m.clipped;
    j["light"] = m.light;
    j["cpu"] = std::round (cpuLoad * 1000) / 10;
    j["buf"] = bufferSize;
    j["sr"] = sampleRate;
    j["lat"] = std::round (latencyMs * 10) / 10;
    if (bufferFinder)
    {
        const auto bf = bufferFinder();
        if (! bf.empty()) { try { j["bf"] = json::parse (bf); } catch (...) {} }
    }
    if (m.tunerOn)
    {
        j["tuner"] = { { "on", true }, { "note", m.tunerMidi >= 0 ? noteName (m.tunerMidi) : "" },
                       { "oct", m.tunerMidi >= 0 ? m.tunerMidi / 12 - 1 : 0 }, { "cents", std::round (m.tunerCents * 10) / 10 },
                       { "hz", std::round (m.tunerFreq * 10) / 10 }, { "valid", m.tunerMidi >= 0 } };
    }
    return dumps (j);
}

void Controller::handleMessage (const std::string& line, const std::function<void (const std::string&)>& reply)
{
    try { handleMessageInner (line, reply); }
    catch (const std::exception& e) { if (onLog) onLog (std::string ("Link: couldn't handle ") + line.substr (0, 120) + ": " + e.what()); }
}

void Controller::handleMessageInner (const std::string& line, const std::function<void (const std::string&)>& reply)
{
    json m;
    try { m = json::parse (line); }
    catch (...) { return; }
    if (! m.is_object()) return;
    const std::string t = m.value ("t", std::string());

    if (t == "hello")
    {
        reply (schemaJson());
        reply (stateJson());
    }
    else if (t == "ping") reply (dumps (json { { "t", "pong" }, { "ts", m.value ("ts", 0.0) } }));
    else if (t == "set")
    {
        const int p = findParam (m.value ("id", std::string()).c_str());
        if (p >= 0 && m.contains ("v") && m["v"].is_number()) setValue ((P) p, m["v"].get<float>());
    }
    else if (t == "stomp")
    {
        const std::string k = m.value ("k", std::string());
        if (k.size() == 1 && k[0] >= 'A' && k[0] <= 'D') onFootswitch (k[0] - 'A', (int) FootswitchLogic::Tap);
    }
    else if (t == "song") selectSong (m.value ("i", 0));
    else if (t == "songStep") stepSong (m.value ("d", 1));
    else if (t == "setlist") setlistOp (m.value ("op", std::string()), m.value ("i", s->current), m.value ("to", -1), m.value ("name", std::string()));
    else if (t == "watchHello")
    {
        // the watch keeps Keystone's own Wi-Fi so it can ask for that network by name
        s->watchSeen = steadyNow();
        s->watchHelloed = true;
        if (onLog) onLog ("Watch: connected, app " + m.value ("v", std::string ("0.4.13 or older")) + ", " + m.value ("net", std::string ("network unknown"))
                          + ", dropped " + std::to_string (m.value ("drops", 0)) + " times since it opened");
        if (s->wifiOn && s->wifiPass.size() >= 8)
            reply (dumps (json { { "t", "watchWifi" }, { "ssid", s->wifiSsid }, { "pass", s->wifiPass } }));
    }
    else if (t == "wrist")   // the watch, about 50 times a second
    {
        if (m.contains ("q") && m["q"].is_array() && m["q"].size() == 4)
        {
            float q[4];
            for (int i = 0; i < 4; ++i) q[i] = m["q"][(size_t) i].is_number() ? m["q"][(size_t) i].get<float>() : 0.0f;
            watchWrist (q);
        }
        else s->watchSeen = steadyNow();
    }
    else if (t == "pedal")   // the phone's bar
    {
        if (s->rig == 1) engine.setMelt (m.value ("v", 0.0f));
        else if (engine.morphing()) engine.setMorph (m.value ("v", 0.0f));   // Morph: the bar blends like the pedal
        else engine.setJob ((PedalJob) engine.meters().pedalTarget, m.value ("v", 0.0f));
    }
    else if (t == "fw") reply (firmwareMessage (line));
    else if (t == "file") reply (fileMessage (line));
    else if (t == "proj") { if (onProjector) onProjector (line); }
    else if (t == "default") reply (defaultMessage (line));
    else if (t == "move") reply (moveMessage (line));
    else if (t == "morph") reply (morphMessage (line));
    else if (t == "loop") { if (s->rig == 1) loopAction (m.value ("op", std::string())); }
    else if (t == "loopMode") { if (s->rig == 1) { s->kudLoop = m.value ("on", ! s->kudLoop); queueToast (s->kudLoop ? "LOOP MODE" : "KUDDLE"); queueState(); } }
    else if (t == "takeInfo" || t == "listenList" || t == "listenGet" || t == "listenUse") reply (listenMessage (line));
    else if (t == "listen")
    {
        std::string why;
        const bool ok = startListening (m.value ("take", std::string()), m.value ("from", 0.0), std::clamp (m.value ("secs", 30.0), 5.0, 120.0), why);
        reply (dumps (json { { "t", "listenAck" }, { "ok", ok }, { "why", why } }));
    }
    else if (t == "recStop") { s->recorder->stopTake(); queueToast ("TAKE STOPPED"); }
    else if (t == "takes") reply (takesJson());
    else if (t == "room")
    {
        // the phone's room recording for a take, in pieces of base64
        const bool ok = s->recorder->addRoom (m.value ("take", std::string()), m.value ("seq", 0), m.value ("last", false),
                                              fromBase64 (m.value ("data", std::string())), m.value ("ext", std::string ("m4a")),
                                              m.contains ("at") && m["at"].is_number() ? m["at"].get<double>() : -1.0);
        reply (dumps (json { { "t", "roomAck" }, { "take", m.value ("take", std::string()) }, { "seq", m.value ("seq", 0) }, { "ok", ok } }));
    }
    else if (t == "footMode") setFootMode (m.value ("m", 1 - s->footMode));
    else if (t == "rig") setRig (m.value ("r", 1 - s->rig));
    else if (t == "kal")
    {
        const bool on = m.value ("on", ! s->kal);
        if (! on && m.contains ("rig")) setRig (m.value ("rig", s->rig));   // straight to a rig
        else setKaleidoscope (on);
    }
    else if (t == "kalLoad") loadPedal (m.value ("id", std::string()));
    else if (t == "konMode")
    {
        // leaving Konsole goes round to Keystone (0.7.7), as holding A and B does. Konsole only
        // put the band rig to sleep, so leaving it used to wake whichever rig was under it, and
        // from Kuddle that went round Kaleidoscope and Konsole without ever reaching Keystone
        const bool on = m.value ("on", ! s->kon);
        if (on) setKonsole (true);
        else if (s->kon) setRig (0);
        else queueState();
    }
    else if (t == "kon")
    {
        const auto r = s->konRig->message (m);
        if (! r.empty())
        {
            if (r.find ("\"konCatalogue\"") != std::string::npos) reply (r);   // just for the asker
            else queue (r);
        }
    }
    else if (t == "kalPick")
    {
        s->kalPick = std::max (0, m.value ("i", 0));
        queueState();
    }
    else if (t == "kalSet")
    {
        if (s->kal && ! s->kalId.empty() && onKalSet) onKalSet (m.value ("i", -1), std::clamp (m.value ("v", 0.0f), 0.0f, 1.0f));
    }
    else if (t == "kalParams") reply (dumps (json { { "t", "kalParams" }, { "id", s->kalId }, { "params", json::parse (kalParamsJson()) } }));
    else if (t == "gigLock")
    {
        s->gigLock = m.value ("on", ! s->gigLock);
        if (s->gigLock && s->kal) setKaleidoscope (false, false);
        saveSettings();
        queueState();
        queueToast (s->gigLock ? "GIG LOCK ON" : "GIG LOCK OFF");
    }
    else if (t == "bank") setBank (m.value ("i", 0));
    else if (t == "tuner")
    {
        engine.action (m.value ("on", false) ? Action::TunerOn : Action::TunerOff);
        queueState();
    }
    else if (t == "keep") keep();
    else if (t == "keepNote")
    {
        if (onKeepNote) onKeepNote (m.value ("n", lastKeepNumber ? lastKeepNumber() : 0), m.value ("text", std::string()).substr (0, 500));
        queueToast ("NOTE SAVED");
    }
    else if (t == "wifi")
    {
        s->wifiOn = m.value ("on", s->wifiOn);
        saveSettings();
        startWifi();
        queueState();
        queueToast (s->wifiOn ? "KEYSTONE WI-FI ON" : "KEYSTONE WI-FI OFF");
    }
    else if (t == "keeperLive")
    {
        if (setKeeperLiveTag) setKeeperLiveTag (m.value ("on", false));
        queueState();
    }
    else if (t == "drone")
    {
        const std::string op = m.value ("op", std::string());
        engine.action (op == "clear" ? Action::DroneClear : Action::DroneCapture);
    }
    else if (t == "tap") tapTempo (steadyNow());
    else if (t == "capture")
    {
        std::string err;
        if (useCapture (m.value ("file", std::string()), err)) queueToast ("CAPTURE LOADED");
        else queueToast (err);
        queueState();
    }
    else if (t == "captureShort")
    {
        setCaptureShort (m.value ("file", s->captureFile), m.value ("name", std::string()));
        queueState();
    }
    else if (t == "space")
    {
        std::string err;
        if (useSpace (m.value ("file", std::string()), err)) queueToast ("SPACE LOADED");
        else queueToast (err);
        queueState();
    }
    else if (t == "learn")
    {
        if (onLearnFootswitch) onLearnFootswitch (m.value ("sw", 0));
    }
    else if (t == "calibrate")
    {
        if (onCalibrate) onCalibrate (m.value ("step", 0));
    }
    else if (t == "state") reply (stateJson());
    else if (t == "restartAudio") { if (onRestartAudio) onRestartAudio(); queueToast ("RESTARTING AUDIO"); }
    else if (t == "power")
    {
        // from the Rig page (0.6.21): the phone has already asked you to tap twice
        const std::string op = m.value ("op", std::string());
        if (onPower && (op == "reboot" || op == "off"))
        {
            if (onLog) onLog (op == "reboot" ? "Restart the Pi, asked for from the phone" : "Shut down the Pi, asked for from the phone");
            queueToast (op == "reboot" ? "RESTARTING" : "SHUTTING DOWN");
            onPower (op);
        }
    }
    else if (t == "bufferFind") { if (onBufferFind) { onBufferFind (true); queueToast ("FINDING THE BEST BUFFER"); } else queueToast ("NOT ON THIS DEVICE"); }
    else if (t == "bufferStop") { if (onBufferFind) onBufferFind (false); }
    else if (t == "asioPanel") { if (onAsioPanel) onAsioPanel(); queueToast ("ASIO PANEL ON THE LAPTOP"); }
}
} // namespace ks
