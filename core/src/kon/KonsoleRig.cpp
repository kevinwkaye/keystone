#include "KonsoleRig.h"
#include "BlockPresets.h"
#include "Amps.h"
#include "KalPedals.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>

namespace ks::kon
{
using json = nlohmann::json;
namespace fs = std::filesystem;

namespace
{
double now() { return std::chrono::duration<double> (std::chrono::steady_clock::now().time_since_epoch()).count(); }

int paramIndex (const BlockDef& d, const std::string& id)
{
    for (size_t i = 0; i < d.params.size(); ++i) if (id == d.params[i].id) return (int) i;
    return -1;
}

// a block for a preset: defaults, then the named controls set
json blk (const std::string& uid, const std::string& type, int sec, std::initializer_list<std::pair<const char*, float>> set = {}, bool on = true)
{
    const auto* d = findDef (type);
    json v = json::array();
    for (const auto& p : d->params) v.push_back (p.def);
    for (const auto& [id, val] : set) { const int i = paramIndex (*d, id); if (i >= 0) v[(size_t) i] = val; }
    return { { "uid", uid }, { "type", type }, { "sec", sec }, { "on", on }, { "v", v } };
}

json mkScene (const std::string& name, json on = json::object(), json v = json::object(), json blend = nullptr)
{
    return { { "name", name }, { "on", on }, { "v", v }, { "blend", blend } };
}

// A capture a starter preset was voiced for. Sending the file is enough: any .nam whose name
// holds every word in match is it, and picking one by hand once fills every preset that wants it
struct Wanted { const char* id; const char* name; std::vector<const char*> match; int stand; bool cab; };
const Wanted kSimplifier { "simplifier-clean", "Simp AM Clean", { "simp", "am", "clean" }, 0, false };
const Wanted kDeluxe     { "deluxe-clean", "Fender Deluxe Reverb (A2)", { "deluxe", "reverb" }, 0, true };
const Wanted kAc30Clean  { "ac30-clean", "AC30-6 TB Nrm 2", { "ac30", "nrm", "2" }, 0, true };
const Wanted kAc30Dirt   { "ac30-dirt", "AC30-6 TB Brl 4", { "ac30", "brl", "4" }, 1, true };
const Wanted kOr120      { "or120", "Fig A2 OR120 Nrm LG 412", { "or120", "nrm" }, 2, true };
const Wanted kSunn       { "sunn-t", "[x4] Sunn Model T", { "sunn" }, 2, true };

json cap (json b, const Wanted& w)
{
    json m = json::array();
    for (const auto* s : w.match) m.push_back (s);
    b["want"] = { { "id", w.id }, { "name", w.name }, { "match", m }, { "stand", w.stand }, { "cab", w.cab } };
    return b;
}

// a control's index as a scene's key, by name
std::string at (const std::string& type, const std::string& id) { return std::to_string (paramIndex (*findDef (type), id)); }

// "AC30-6 TB Nrm 2.nam" -> ac30, 6, tb, nrm, 2
std::set<std::string> words (const std::string& s)
{
    std::set<std::string> w;
    std::string t;
    for (const char ch : s + " ")
    {
        if (std::isalnum ((unsigned char) ch)) { t += (char) std::tolower ((unsigned char) ch); continue; }
        if (! t.empty()) w.insert (t);
        t.clear();
    }
    return w;
}

// Does this file already have a speaker in it? TONE3000's own files don't always say, so go by the
// captures the presets know and by the cabs and mics people put in a name
bool nameHasCab (const std::string& file)
{
    const auto w = words (file);
    for (const auto* k : { &kSimplifier, &kDeluxe, &kAc30Clean, &kAc30Dirt, &kOr120, &kSunn })
    {
        bool all = true;
        for (const auto* m : k->match) all = all && w.count (m) > 0;
        if (all) return k->cab && w.count ("di") == 0 && w.count ("head") == 0;
    }
    if (w.count ("di") || w.count ("head") || w.count ("preamp")) return false;
    for (const char* m : { "1x12", "2x12", "4x12", "1x10", "2x10", "4x10", "8x10", "112", "212", "410", "412", "810", "v30", "sm57", "r121", "md421", "combo" })
        if (w.count (m)) return true;
    return false;
}

std::string upper (std::string s) { for (auto& c : s) c = (char) std::toupper ((unsigned char) c); return s; }
} // namespace

// ---------------------------------------------------------------------------------------
// the presets Konsole starts with: both of Kevin's worlds
// ---------------------------------------------------------------------------------------
constexpr int kFactoryVersion = 3;   // 2 (0.7.2): Glass Beams, Dotted Eighths, Sludge, Khruangbin. 3 (0.7.12): the capture presets

json KonsoleRig::factory()
{
    json presets = json::array();
    // Wall of Light: post rock to post metal. Lane A the wall, Lane B the clean shimmer.
    {
        json p;
        p["name"] = "Wall of Light"; p["bpm"] = 100; p["mode"] = 0; p["glide"] = 4; p["scene"] = 0;
        p["split"] = { { "mode", 0 }, { "hz", 250 }, { "flip", false } };
        p["blend"] = 0.35; p["in"] = 0; p["out"] = 0;
        p["expr"] = { { "to", "blend" } };
        p["blocks"] = json::array ({
            blk ("hum", "hum", Pre), blk ("gate", "gate", Pre, { { "thresh", -62 } }),
            blk ("muff", "muff", LaneA, { { "sustain", 0.7f }, { "tone", 0.45f }, { "tight", 1 } }),
            blk ("ampA", "amp", LaneA, { { "voice", 2 }, { "gain", 0.35f }, { "mid", 0.45f }, { "master", 4.0f } }),
            blk ("cabA", "cab", LaneA, { { "size", 2 }, { "bright", 0.4f } }),
            blk ("ampB", "amp", LaneB, { { "voice", 0 }, { "gain", 0.4f }, { "treble", 0.65f }, { "master", -1.5f } }),
            blk ("cabB", "cab", LaneB, { { "size", 1 }, { "bright", 0.6f } }),
            blk ("trem", "trem", LaneB, { { "depth", 0.5f }, { "sync", 4 } }, false),
            blk ("dig", "digital", Post, { { "sync", 3 }, { "mix", 0.3f }, { "feedback", 0.4f } }),
            blk ("hall", "hall", Post, { { "decay", 5.5f }, { "mix", 0.3f } }),
            blk ("frz", "freeze", Post) });
        const int dm = 1;   // digital's mix index
        (void) dm;
        p["scenes"] = json::array ({
            mkScene ("Drift", { { "muff", false } }, { { "hall", { { "3", 0.35 } } } }, 0.1),
            mkScene ("Swell", { { "muff", false }, { "trem", true } }, { { "dig", { { "2", 0.42 } } }, { "hall", { { "3", 0.45 } } } }, 0.2),
            mkScene ("Wall", json::object(), json::object(), 0.7),
            mkScene ("Collapse", json::object(), { { "hall", { { "0", 12.0 }, { "3", 0.55 } } }, { "dig", { { "1", 0.75 } } } }, 0.85) });
        p["stomp"] = { "muff", "trem", "dig", "frz" };
        presets.push_back (p);
    }
    // Drift: lush psych. One path, clean amp, vibe and tape, a spring.
    {
        json p;
        p["name"] = "Drift"; p["bpm"] = 92; p["mode"] = 0; p["glide"] = 2; p["scene"] = 0;
        p["split"] = { { "mode", 0 }, { "hz", 250 }, { "flip", false } };
        p["blend"] = 0.5; p["in"] = 0; p["out"] = 0;
        p["expr"] = { { "to", "block" }, { "uid", "tape" }, { "i", 1 }, { "lo", 0.15 }, { "hi", 0.95 } };
        p["blocks"] = json::array ({
            blk ("hum", "hum", Pre), blk ("comp", "optical", Pre, { { "squeeze", 0.4f } }),
            blk ("face", "face", Pre, { { "fuzz", 0.6f }, { "volume", 6.0f } }, false),
            blk ("amp", "amp", Pre, { { "voice", 0 }, { "gain", 0.45f }, { "bass", 0.45f }, { "treble", 0.6f } }),
            blk ("cab", "cab", Pre, { { "size", 0 }, { "bright", 0.5f } }),
            blk ("vibe", "vibe", Post, { { "speed", 1.8f }, { "intensity", 0.75f } }),
            blk ("tape", "tape", Post, { { "time", 380 }, { "mix", 0.28f }, { "wow", 0.35f } }),
            blk ("spring", "spring", Post, { { "mix", 0.3f } }) });
        p["scenes"] = json::array ({
            mkScene ("Noodle", { { "vibe", false } }),
            mkScene ("Wobble"),
            mkScene ("Echoes", json::object(), { { "tape", { { "1", 0.62 }, { "2", 0.42 } } } }),
            mkScene ("Lead", { { "face", true } }, { { "tape", { { "2", 0.3 } } } }) });
        p["stomp"] = { "face", "vibe", "tape", "spring" };
        presets.push_back (p);
    }
    // Glass: warbly, Eastern-tinged cleans
    {
        json p;
        p["name"] = "Glass"; p["bpm"] = 104; p["mode"] = 1; p["glide"] = 1; p["scene"] = 0;
        p["split"] = { { "mode", 0 }, { "hz", 250 }, { "flip", false } };
        p["blend"] = 0.5; p["in"] = 0; p["out"] = 0;
        p["expr"] = { { "to", "block" }, { "uid", "chorus" }, { "i", 2 }, { "lo", 0.0 }, { "hi", 1.0 } };
        p["blocks"] = json::array ({
            blk ("hum", "hum", Pre), blk ("comp", "optical", Pre),
            blk ("amp", "amp", Pre, { { "voice", 0 }, { "gain", 0.5f }, { "mid", 0.6f } }),
            blk ("cab", "cab", Pre, { { "size", 1 } }),
            blk ("vib", "vibrato", Post, { { "rate", 5.2f }, { "depth", 0.25f }, { "wow", 0.5f } }),
            blk ("chorus", "chorus", Post, {}, false),
            blk ("ana", "analog", Post, { { "time", 290 }, { "mix", 0.3f } }),
            blk ("plate", "plate", Post) });
        p["scenes"] = json::array ({ mkScene ("One"), mkScene ("Two"), mkScene ("Three"), mkScene ("Four") });
        p["stomp"] = { "vib", "chorus", "ana", "plate" };
        presets.push_back (p);
    }
    // Collapse: swells into shimmer and cloud
    {
        json p;
        p["name"] = "Collapse"; p["bpm"] = 70; p["mode"] = 0; p["glide"] = 8; p["scene"] = 0;
        p["split"] = { { "mode", 0 }, { "hz", 250 }, { "flip", false } };
        p["blend"] = 0.5; p["in"] = 0; p["out"] = 0;
        p["expr"] = { { "to", "block" }, { "uid", "cloud" }, { "i", 3 }, { "lo", 0.2 }, { "hi", 0.9 } };
        p["blocks"] = json::array ({
            blk ("hum", "hum", Pre), blk ("swell", "swell", Pre),
            blk ("amp", "amp", Pre, { { "voice", 0 }, { "gain", 0.35f } }), blk ("cab", "cab", Pre, { { "size", 1 }, { "bright", 0.35f } }),
            blk ("det", "detune", Post),
            blk ("shim", "shimmer", Post, { { "mix", 0.3f } }),
            blk ("cloud", "cloud", Post),
            blk ("frz", "freeze", Post) });
        p["scenes"] = json::array ({
            mkScene ("Breathe", { { "shim", false } }),
            mkScene ("Rise", json::object(), { { "shim", { { "1", 0.35 } } } }),
            mkScene ("Bloom", json::object(), { { "shim", { { "1", 0.7 }, { "4", 0.45 } } } }),
            mkScene ("Dissolve", { { "swell", false } }, { { "cloud", { { "0", 25.0 }, { "3", 0.7 } } } }) });
        p["stomp"] = { "swell", "det", "shim", "frz" };
        presets.push_back (p);
    }
    // Glass Beams: warbly, Eastern-tinged psych. Vibrato and tape, a phaser and a fuzz to step on
    {
        json p;
        p["name"] = "Glass Beams"; p["bpm"] = 96; p["mode"] = 0; p["glide"] = 2; p["scene"] = 0;
        p["split"] = { { "mode", 0 }, { "hz", 250 }, { "flip", false } };
        p["blend"] = 0.5; p["in"] = 0; p["out"] = 0;
        p["expr"] = { { "to", "block" }, { "uid", "tape" }, { "i", 1 }, { "lo", 0.2 }, { "hi", 0.9 } };
        p["blocks"] = json::array ({
            blk ("hum", "hum", Pre), blk ("comp", "optical", Pre, { { "squeeze", 0.4f } }),
            blk ("face", "face", Pre, { { "fuzz", 0.6f }, { "volume", 6.0f } }, false),
            blk ("amp", "amp", Pre, { { "voice", 0 }, { "gain", 0.3f }, { "bass", 0.4f }, { "treble", 0.75f }, { "presence", 0.6f } }),
            blk ("cab", "cab", Pre, { { "size", 0 }, { "bright", 0.55f }, { "room", 0.15f } }),
            blk ("vib", "vibrato", Post, { { "rate", 4.5f }, { "depth", 0.3f }, { "wow", 0.5f } }),
            blk ("phaser", "phaser", Post, { { "rate", 0.15f }, { "depth", 0.7f }, { "reso", 0.4f }, { "stages", 0 }, { "mix", 0.45f } }, false),
            blk ("tape", "tape", Post, { { "time", 360 }, { "feedback", 0.35f }, { "mix", 0.3f }, { "wow", 0.4f } }),
            blk ("spring", "spring", Post, { { "dwell", 0.6f }, { "mix", 0.3f } }) });
        p["scenes"] = json::array ({
            mkScene ("Warble"),
            mkScene ("Phase", { { "phaser", true }, { "vib", false } }),
            mkScene ("Echo", json::object(), { { "tape", { { "1", 0.6 }, { "2", 0.4 } } } }),
            mkScene ("Fuzz", { { "face", true } }, { { "tape", { { "2", 0.25 } } } }) });
        p["stomp"] = { "vib", "phaser", "face", "tape" };
        presets.push_back (p);
    }
    // Dotted Eighths: Explosions in the Sky. Clean picking into a dotted-eighth delay, a dirty
    // lane to build into, and a hall that grows with it. Like Wall of Light, Lane A is the
    // dirt and Lane B the clean, so the pedal's heel is clean and its toe the build
    {
        json p;
        p["name"] = "Dotted Eighths"; p["bpm"] = 120; p["mode"] = 0; p["glide"] = 8; p["scene"] = 0;
        p["split"] = { { "mode", 0 }, { "hz", 250 }, { "flip", false } };
        p["blend"] = 0.05; p["in"] = 0; p["out"] = 0;
        p["expr"] = { { "to", "blend" } };
        p["blocks"] = json::array ({
            blk ("hum", "hum", Pre), blk ("comp", "optical", Pre, { { "squeeze", 0.3f } }),
            blk ("rat", "rat", LaneA, { { "dist", 0.3f }, { "filter", 0.3f }, { "volume", 4.0f } }),
            blk ("dirt", "amp", LaneA, { { "voice", 1 }, { "gain", 0.5f }, { "master", 5.0f } }),
            blk ("dirtcab", "cab", LaneA, { { "size", 1 }, { "bright", 0.45f } }),
            blk ("clean", "amp", LaneB, { { "voice", 0 }, { "gain", 0.4f }, { "treble", 0.65f } }),
            blk ("cleancab", "cab", LaneB, { { "size", 1 } }),
            blk ("trem", "trem", Post, { { "sync", 4 }, { "depth", 0.8f }, { "shape", 2 }, { "mode", 2 } }, false),
            blk ("dig", "digital", Post, { { "sync", 3 }, { "feedback", 0.45f }, { "mix", 0.38f }, { "duck", 0.3f } }),
            blk ("hall", "hall", Post, { { "decay", 6 }, { "size", 0.9f }, { "pre", 40 }, { "mix", 0.3f } }) });
        p["scenes"] = json::array ({
            mkScene ("Pick", json::object(), json::object(), 0.05),
            mkScene ("Pulse", { { "trem", true } }, json::object(), 0.05),
            mkScene ("Build", json::object(), { { "hall", { { "3", 0.38 } } } }, 0.5),
            mkScene ("Crescendo", json::object(), { { "dig", { { "1", 0.6 } } }, { "hall", { { "0", 9.0 }, { "3", 0.45 } } } }, 0.85) });
        p["stomp"] = { "rat", "trem", "dig", "hall" };
        presets.push_back (p);
    }
    // Sludge: Neurosis and Isis. Two heavy amps, a sub octave for the floor, and a quiet scene
    {
        json p;
        p["name"] = "Sludge"; p["bpm"] = 70; p["mode"] = 0; p["glide"] = 1; p["scene"] = 0;
        p["split"] = { { "mode", 0 }, { "hz", 250 }, { "flip", false } };
        p["blend"] = 0.5; p["in"] = 0; p["out"] = 0;
        p["expr"] = { { "to", "blend" } };
        p["blocks"] = json::array ({
            blk ("hum", "hum", Pre), blk ("gate", "gate", Pre, { { "thresh", -50 }, { "release", 60 }, { "range", -80 } }),
            blk ("sub", "sub", Pre, { { "sub", 0.85f }, { "tone", 0.3f } }, false),
            blk ("muff", "muff", LaneA, { { "sustain", 0.7f }, { "tone", 0.5f }, { "mids", 2 }, { "tight", 1 } }),
            blk ("ampA", "amp", LaneA, { { "voice", 2 }, { "gain", 0.6f }, { "bass", 0.65f }, { "mid", 0.4f }, { "sag", 0.7f }, { "master", 2.5f } }),
            blk ("cabA", "cab", LaneA, { { "size", 2 }, { "bright", 0.4f } }),
            blk ("rat", "rat", LaneB, { { "dist", 0.75f }, { "filter", 0.35f } }),
            blk ("ampB", "amp", LaneB, { { "voice", 2 }, { "gain", 0.45f }, { "mid", 0.55f }, { "presence", 0.6f }, { "master", 2.5f } }),
            blk ("cabB", "cab", LaneB, { { "size", 2 }, { "bright", 0.5f } }),
            blk ("room", "room", Post, { { "size", 0.75f }, { "decay", 1.6f }, { "early", 0.45f }, { "mix", 0.25f } }),
            blk ("frz", "freeze", Post) });
        p["scenes"] = json::array ({
            mkScene ("Riff"),
            mkScene ("Floor", { { "sub", true } }),
            mkScene ("Doom", { { "sub", true } }, { { "room", { { "3", 0.4 } } } }),
            mkScene ("Quiet", { { "muff", false }, { "rat", false } }, { { "ampA", { { "0", 0.15 } } }, { "ampB", { { "0", 0.15 } } } }) });
        p["stomp"] = { "sub", "muff", "rat", "room" };
        presets.push_back (p);
    }
    // Khruangbin: round, dry-ish cleans, chorus, a slapback and a spring, and a fuzz for the lead
    {
        json p;
        p["name"] = "Khruangbin"; p["bpm"] = 100; p["mode"] = 0; p["glide"] = 2; p["scene"] = 0;
        p["split"] = { { "mode", 0 }, { "hz", 250 }, { "flip", false } };
        p["blend"] = 0.5; p["in"] = 0; p["out"] = 0;
        p["expr"] = { { "to", "block" }, { "uid", "tape" }, { "i", 1 }, { "lo", 0.1 }, { "hi", 0.85 } };
        p["blocks"] = json::array ({
            blk ("hum", "hum", Pre), blk ("comp", "optical", Pre, { { "squeeze", 0.4f }, { "gain", 1 } }),
            blk ("octf", "octfuzz", Pre, { { "fuzz", 0.6f }, { "octave", 0.8f }, { "volume", 3.0f } }, false),
            blk ("amp", "amp", Pre, { { "voice", 0 }, { "gain", 0.4f }, { "bass", 0.45f }, { "mid", 0.4f }, { "treble", 0.65f } }),
            blk ("cab", "cab", Pre, { { "size", 0 }, { "bright", 0.55f }, { "room", 0.15f } }),
            blk ("chorus", "chorus", Post, { { "rate", 0.6f }, { "depth", 0.7f }, { "mix", 0.45f }, { "tone", 0.4f } }),
            blk ("tape", "tape", Post, { { "time", 120 }, { "feedback", 0.15f }, { "mix", 0.3f }, { "wow", 0.35f } }),
            blk ("spring", "spring", Post, { { "dwell", 0.65f }, { "mix", 0.35f } }) });
        p["scenes"] = json::array ({
            mkScene ("Groove"),
            mkScene ("Dry", { { "chorus", false } }, { { "spring", { { "1", 0.2 } } } }),
            mkScene ("Dub", json::object(), { { "tape", { { "0", 420.0 }, { "1", 0.7 }, { "2", 0.4 } } } }),
            mkScene ("Lead", { { "octf", true } }) });
        p["stomp"] = { "octf", "chorus", "tape", "spring" };
        presets.push_back (p);
    }
    // ---- 0.7.12: built round real amps from TONE3000. Each NAM block names the capture it was
    // voiced for; send that file from the phone and the preset finds it. Until then the Simple
    // amp stands in. Captures can't ship with Keystone (their licence), so the presets ask.
    //
    // Sunday Forecast: BALTHVS. Balthazar's own list: an SP comp, a Spark boost, a phaser, a
    // digital delay, an El Capistan and a Hall of Fame into a DSM & Humboldt Simplifier
    {
        json p;
        p["name"] = "Sunday Forecast"; p["bpm"] = 126; p["mode"] = 0; p["glide"] = 1; p["scene"] = 0;
        p["split"] = { { "mode", 0 }, { "hz", 250 }, { "flip", false } };
        p["blend"] = 0.5; p["in"] = 0; p["out"] = 0;
        p["expr"] = { { "to", "block" }, { "uid", "tape" }, { "i", 1 }, { "lo", 0.15 }, { "hi", 0.85 } };
        p["blocks"] = json::array ({
            blk ("hum", "hum", Pre), blk ("comp", "optical", Pre, { { "squeeze", 0.45f }, { "gain", 1 } }),
            blk ("boost", "boost", Pre, { { "gain", 5 } }, false),
            cap (blk ("amp", "nam", Pre, { { "bass", -1 }, { "treble", 1 } }), kSimplifier),
            blk ("cab", "cab", Pre, { { "size", 1 }, { "bright", 0.5f }, { "room", 0.15f } }),
            blk ("phaser", "phaser", Post, { { "rate", 0.3f }, { "depth", 0.6f }, { "reso", 0.25f }, { "stages", 0 }, { "mix", 0.4f } }, false),
            blk ("tape", "tape", Post, { { "time", 357 }, { "feedback", 0.28f }, { "mix", 0.24f }, { "wow", 0.3f } }),
            blk ("plate", "plate", Post, { { "mix", 0.28f } }) });
        p["scenes"] = json::array ({
            mkScene ("Groove"),
            mkScene ("Phase", { { "phaser", true } }),
            mkScene ("Float", { { "phaser", true } }, { { "tape", { { "1", 0.55 }, { "2", 0.36 } } }, { "plate", { { at ("plate", "mix"), 0.42 } } } }),
            mkScene ("Lead", { { "boost", true } }, { { "tape", { { "2", 0.32 } } } }) });
        p["stomp"] = { "boost", "phaser", "tape", "plate" };
        presets.push_back (p);
    }
    // Deluxe Daydream: Khruangbin and Yuuf. A blackface combo, a slow tremolo, a slapback
    {
        json p;
        p["name"] = "Deluxe Daydream"; p["bpm"] = 96; p["mode"] = 0; p["glide"] = 2; p["scene"] = 0;
        p["split"] = { { "mode", 0 }, { "hz", 250 }, { "flip", false } };
        p["blend"] = 0.5; p["in"] = 0; p["out"] = 0;
        p["expr"] = { { "to", "block" }, { "uid", "tape" }, { "i", 1 }, { "lo", 0.1 }, { "hi", 0.85 } };
        p["blocks"] = json::array ({
            blk ("hum", "hum", Pre), blk ("comp", "optical", Pre, { { "squeeze", 0.4f }, { "gain", 1 } }),
            blk ("face", "face", Pre, { { "fuzz", 0.55f }, { "volume", 4.0f } }, false),
            cap (blk ("amp", "nam", Pre), kDeluxe),
            blk ("trem", "trem", Post, { { "depth", 0.4f }, { "sync", 4 } }, false),
            blk ("vibe", "vibe", Post, { { "speed", 1.4f }, { "intensity", 0.65f }, { "volume", 1.5f } }, false),
            blk ("tape", "tape", Post, { { "time", 130 }, { "feedback", 0.15f }, { "mix", 0.25f }, { "wow", 0.3f } }),
            blk ("spring", "spring", Post, { { "dwell", 0.6f }, { "mix", 0.32f } }) });
        p["scenes"] = json::array ({
            mkScene ("Groove"),
            mkScene ("Sway", { { "vibe", true } }),
            mkScene ("Dub", { { "trem", true } }, { { "tape", { { "0", 420.0 }, { "1", 0.62 }, { "2", 0.38 } } } }),
            mkScene ("Lead", { { "face", true } }) });
        p["stomp"] = { "face", "trem", "vibe", "tape" };
        presets.push_back (p);
    }
    // Chime and Climb: Explosions in the Sky, Mogwai, Overhead the Albatross. One AC30 twice:
    // clean on Lane B, cranked on Lane A, and the pedal climbs from one to the other
    {
        json p;
        p["name"] = "Chime and Climb"; p["bpm"] = 120; p["mode"] = 0; p["glide"] = 8; p["scene"] = 0;
        p["split"] = { { "mode", 0 }, { "hz", 250 }, { "flip", false } };
        p["blend"] = 0.05; p["in"] = 0; p["out"] = 6;
        p["expr"] = { { "to", "blend" } };
        p["blocks"] = json::array ({
            blk ("hum", "hum", Pre), blk ("comp", "optical", Pre, { { "squeeze", 0.3f } }),
            blk ("rat", "rat", LaneA, { { "dist", 0.3f }, { "filter", 0.35f } }),
            cap (blk ("dirt", "nam", LaneA), kAc30Dirt),
            cap (blk ("clean", "nam", LaneB), kAc30Clean),
            blk ("trem", "trem", Post, { { "sync", 4 }, { "depth", 0.7f }, { "shape", 2 }, { "mode", 2 } }, false),
            blk ("dig", "digital", Post, { { "sync", 3 }, { "feedback", 0.42f }, { "mix", 0.36f }, { "duck", 0.3f } }),
            blk ("hall", "hall", Post, { { "decay", 6 }, { "size", 0.9f }, { "pre", 40 }, { "mix", 0.3f } }) });
        p["scenes"] = json::array ({
            mkScene ("Chime", json::object(), json::object(), 0.05),
            mkScene ("Pulse", { { "trem", true } }, json::object(), 0.1),
            mkScene ("Climb", json::object(), { { "hall", { { "3", 0.38 } } } }, 0.5),
            mkScene ("Crest", json::object(), { { "dig", { { "1", 0.58 } } }, { "hall", { { "0", 9.0 }, { "3", 0.45 } } } }, 0.9) });
        p["stomp"] = { "rat", "trem", "dig", "hall" };
        presets.push_back (p);
    }
    // Orange Avalanche: Cult of Luna, Isis, Lost in Kyiv. An OR120 and 4x12 for the wall, the
    // Deluxe for the quiet before it
    {
        json p;
        p["name"] = "Orange Avalanche"; p["bpm"] = 84; p["mode"] = 0; p["glide"] = 4; p["scene"] = 0;
        p["split"] = { { "mode", 0 }, { "hz", 250 }, { "flip", false } };
        p["blend"] = 0.1; p["in"] = 0; p["out"] = 8;
        p["expr"] = { { "to", "blend" } };
        p["blocks"] = json::array ({
            blk ("hum", "hum", Pre), blk ("gate", "gate", Pre, { { "thresh", -62 } }),
            blk ("muff", "muff", LaneA, { { "sustain", 0.6f }, { "tone", 0.45f }, { "mids", 1 }, { "tight", 1 } }),
            cap (blk ("wall", "nam", LaneA), kOr120),
            cap (blk ("clean", "nam", LaneB), kDeluxe),
            blk ("dig", "digital", Post, { { "sync", 3 }, { "mix", 0.28f }, { "feedback", 0.4f } }),
            blk ("hall", "hall", Post, { { "decay", 5 }, { "mix", 0.28f } }),
            blk ("frz", "freeze", Post) });
        p["scenes"] = json::array ({
            mkScene ("Still", json::object(), { { "hall", { { "3", 0.38 } } } }, 0.05),
            mkScene ("Stir", { { "muff", false } }, json::object(), 0.5),
            mkScene ("Slide", json::object(), json::object(), 0.85),
            mkScene ("Avalanche", json::object(), { { "hall", { { "0", 10.0 }, { "3", 0.45 } } }, { "dig", { { "1", 0.65 } } } }, 1.0) });
        p["stomp"] = { "muff", "dig", "hall", "frz" };
        presets.push_back (p);
    }
    // Sunn Slab: Neurosis and the slow end of Isis. Sunns on one lane, the Orange on the other
    {
        json p;
        p["name"] = "Sunn Slab"; p["bpm"] = 66; p["mode"] = 0; p["glide"] = 1; p["scene"] = 0;
        p["split"] = { { "mode", 0 }, { "hz", 250 }, { "flip", false } };
        p["blend"] = 0.6; p["in"] = 0; p["out"] = 5;
        p["expr"] = { { "to", "blend" } };
        p["blocks"] = json::array ({
            blk ("hum", "hum", Pre), blk ("gate", "gate", Pre, { { "thresh", -52 }, { "release", 80 } }),
            blk ("sub", "sub", Pre, { { "sub", 0.7f }, { "tone", 0.3f } }, false),
            blk ("rat", "rat", LaneA, { { "dist", 0.45f }, { "filter", 0.4f } }),
            cap (blk ("sunn", "nam", LaneA), kSunn),
            cap (blk ("orange", "nam", LaneB), kOr120),
            blk ("tape", "tape", Post, { { "time", 455 }, { "feedback", 0.35f }, { "mix", 0.2f } }, false),
            blk ("room", "room", Post, { { "size", 0.75f }, { "decay", 1.6f }, { "mix", 0.22f } }) });
        p["scenes"] = json::array ({
            mkScene ("Riff"),
            mkScene ("Slab", { { "sub", true } }),
            mkScene ("Drag", { { "tape", true } }, { { "room", { { "3", 0.36 } } } }),
            mkScene ("Hush", { { "rat", false }, { "tape", true } }, { { "sunn", { { "0", -10.0 } } }, { "orange", { { "0", -10.0 } } } }, 0.4) });
        p["stomp"] = { "sub", "rat", "tape", "room" };
        presets.push_back (p);
    }
    return json { { "v", 1 }, { "factory", kFactoryVersion }, { "presets", presets }, { "current", 0 }, { "learnt", json::object() }, { "interfaceDbu", 6.0 } };
}

// ---------------------------------------------------------------------------------------
KonsoleRig::KonsoleRig (Konsole& e, std::string data, std::string caps) : eng (e), dataDir (std::move (data)), capturesDir (std::move (caps)) {}

json& KonsoleRig::mine() { return doc["presets"][(size_t) current]; }
const json& KonsoleRig::mine() const { return doc["presets"][(size_t) current]; }
json& KonsoleRig::preset() { return hearing ? heard : mine(); }
const json& KonsoleRig::preset() const { return hearing ? heard : mine(); }

void KonsoleRig::load()
{
    doc = json();
    std::ifstream f (fs::path (dataDir) / "konsole.json");
    if (f) doc = json::parse (f, nullptr, false);
    if (! doc.is_object() || ! doc.contains ("presets") || ! doc["presets"].is_array() || doc["presets"].empty()) doc = factory();
    if (! doc.contains ("learnt") || ! doc["learnt"].is_object()) doc["learnt"] = json::object();
    // newer starter presets join the end of the list once; a preset you renamed or deleted
    // doesn't come back after that
    if (doc.value ("factory", 1) < kFactoryVersion)
    {
        const auto f = factory();
        for (const auto& fp : f["presets"])
        {
            bool have = false;
            for (const auto& q : doc["presets"]) if (q.value ("name", std::string()) == fp.value ("name", std::string())) have = true;
            if (! have && (int) doc["presets"].size() < 32) doc["presets"].push_back (fp);
        }
        doc["factory"] = kFactoryVersion;
    }
    // 0.7.14: these three were set by their stand-ins and came out low through the real captures. Only
    // a preset whose Out you haven't touched moves
    if (doc.value ("levels", 0) < 1)
    {
        const auto f = factory();
        for (auto& q : doc["presets"])
            for (const auto& fp : f["presets"])
                if (q.value ("name", std::string()) == fp.value ("name", std::string()) && q.value ("out", 0.0) == 0.0
                    && (q["name"] == "Chime and Climb" || q["name"] == "Orange Avalanche" || q["name"] == "Sunn Slab")) q["out"] = fp["out"];
        doc["levels"] = 1;
    }
    for (auto& q : doc["presets"]) if (! q.contains ("id") || ! q["id"].is_string()) q["id"] = newId();   // loops follow the id, not the name (0.7.3)
    interfaceDbu().store (doc.value ("interfaceDbu", 6.0f));
    current = std::clamp (doc.value ("current", 0), 0, (int) doc["presets"].size() - 1);
    // before 0.7.14 edits went straight into the preset and "working" was a second copy of the
    // same thing, so what's here is both yours and saved
    if (doc.contains ("working") && doc["working"].is_object() && doc.value ("workingOf", -1) == current) mine() = doc["working"];
    doc.erase ("working"); doc.erase ("workingOf");
    if (! doc.contains ("saved") || ! doc["saved"].is_object()) doc["saved"] = json::object();
    hearing = false;
    past.clear(); future.clear(); lastKey.clear();
    refreshEdited();
    scene = std::clamp (preset().value ("scene", 0), 0, kScenes - 1);
    applyPreset (false);
}

std::string KonsoleRig::newId()
{
    static uint32_t n = 0;
    const auto t = (uint64_t) std::chrono::system_clock::now().time_since_epoch().count();
    char b[32];
    std::snprintf (b, sizeof b, "p%llx%x", (unsigned long long) (t & 0xffffffffffULL), ++n);
    return b;
}

void KonsoleRig::save() const
{
    std::error_code ec;
    fs::create_directories (dataDir, ec);
    const auto p = fs::path (dataDir) / "konsole.json";
    const auto tmp = fs::path (dataDir) / "konsole.json.tmp";
    { std::ofstream f (tmp); f << doc.dump (1); }
    fs::rename (tmp, p, ec);
}

// ---------------------------------------------------------------------------------------
// undo, redo and Saved or Mine (0.7.14)
// ---------------------------------------------------------------------------------------
json KonsoleRig::bare (json p) { p.erase ("scene"); p.erase ("mode"); return p; }

void KonsoleRig::refreshEdited()
{
    auto& sv = doc["saved"];
    const std::string id = mine().value ("id", std::string());
    if (sv.contains (id) && bare (sv[id]) == bare (mine())) sv.erase (id);   // back where it was saved
    edited = sv.contains (id);
}

void KonsoleRig::noteEdit (const json& before, const std::string& key, double window)
{
    if (bare (before) == bare (mine())) return;
    auto& sv = doc["saved"];
    const std::string id = mine().value ("id", std::string());
    if (! sv.contains (id)) sv[id] = before;
    const double t = now();
    const bool joins = ! key.empty() && key == lastKey && ! past.empty() && (window < 0 || t - lastAt < window);
    if (! joins)
    {
        past.push_back (before);
        if (past.size() > kSteps) { past.erase (past.begin()); ++stepsGone; }
    }
    future.clear();
    lastKey = key; lastAt = t;
    dirty = true;
    refreshEdited();
}

void KonsoleRig::leavePreset()
{
    if (hearing) { mine()["scene"] = scene; hearing = false; heard = json(); }
    past.clear(); future.clear(); lastKey.clear();
}

void KonsoleRig::applyChange (const json& was)
{
    const auto& p = preset();
    const auto& a = was["blocks"];
    const auto& b = p["blocks"];
    bool same = a.size() == b.size();
    for (size_t i = 0; same && i < a.size(); ++i)
        same = a[i]["uid"] == b[i]["uid"] && a[i]["type"] == b[i]["type"] && a[i].value ("sec", 0) == b[i].value ("sec", 0);
    if (! same) { applyPreset (true); return; }
    // the same pedals in the same places: nothing is rebuilt, so flipping between two versions never gaps
    const auto r = specFor (scene);
    for (size_t i = 0; i < b.size(); ++i)
    {
        const std::string uid = b[i]["uid"];
        const auto* d = findDef (b[i]["type"]);
        if (d == nullptr) continue;
        for (const auto& bs : r.blocks)
        {
            if (bs.uid != uid) continue;
            for (size_t k = 0; k < d->params.size() && k < (size_t) kMaxParams; ++k) eng.setValue (uid, (int) k, bs.v[k], 0.05f);
            if (a[i].value ("mv", json::object()) != b[i].value ("mv", json::object()))
                for (size_t k = 0; k < d->params.size() && k < (size_t) kMaxParams; ++k) eng.setMove (uid, (int) k, bs.moves[k]);
            eng.setOn (uid, bs.on);
        }
    }
    eng.setSplit (r.splitMode, r.splitHz, r.flipB);
    eng.setBlend (r.blend, 0.05f);
    eng.setExpression (r.exprBlend, r.exprUid, r.exprParam, r.exprLo, r.exprHi);
    eng.setLevels (r.inputDb, r.outputDb);
    if (was.value ("bpm", 120.0) != p.value ("bpm", 120.0)) eng.setTempo (p.value ("bpm", 120.0));
    applyLoop();
    if (up) loadCaptures();   // only a capture that changed is loaded
}

void KonsoleRig::stepBack (bool redo, int to)
{
    if (hearing) hearSaved (false);
    auto& from = redo ? future : past;
    auto& onto = redo ? past : future;
    if (from.empty()) { if (toast) toast (redo ? "NOTHING TO REDO" : "NOTHING TO UNDO"); return; }
    const json was = mine();
    bool moved = false;
    while (! from.empty() && (! moved || (! redo && to >= 0)))
    {
        if (! redo && to >= 0 && stepsGone + (int) past.size() <= to) break;
        onto.push_back (mine());
        mine() = from.back();
        from.pop_back();
        moved = true;
    }
    if (! moved) return;
    mine()["scene"] = scene;
    mine()["mode"] = was.value ("mode", 0);
    auto& sv = doc["saved"];
    const std::string id = mine().value ("id", std::string());
    if (! sv.contains (id)) sv[id] = was;   // undone past a Save: what you saved is still the saved one
    lastKey.clear();
    dirty = true;
    refreshEdited();
    applyChange (was);
    if (toast) toast (redo ? "REDO" : "UNDO");
}

void KonsoleRig::hearSaved (bool on)
{
    if (on == hearing) return;
    if (on && ! edited) { if (toast) toast ("NOTHING CHANGED SINCE YOU SAVED"); return; }
    const json was = preset();
    const int mode = was.value ("mode", 0);
    if (on) { heard = doc["saved"][mine().value ("id", std::string())]; hearing = true; }
    else { hearing = false; heard = json(); }
    preset()["scene"] = scene;
    preset()["mode"] = mode;
    applyChange (was);
    if (toast) toast (on ? "SAVED" : "MINE");
}

// Captures sent only to try them, and not kept. The phone names files it has just sent itself; one
// that any preset plays, in your version, the saved one or a step you could go back to, stays.
void KonsoleRig::dropCaptures (const json& files)
{
    if (! files.is_array()) return;
    std::set<std::string> used;
    auto look = [&] (const json& p) { for (const auto& b : p["blocks"]) if (b.value ("type", std::string()) == "nam") used.insert (captureFor (b)); };
    for (const auto& p : doc["presets"]) look (p);
    for (const auto& p : doc["saved"]) look (p);
    for (const auto& p : past) look (p);
    for (const auto& p : future) look (p);
    if (hearing) look (heard);
    for (const auto& f : files)
    {
        if (! f.is_string()) continue;
        const std::string n = f.get<std::string>();
        const fs::path name (n);
        if (n.empty() || used.count (n) || n.find_first_of ("/\\") != std::string::npos || name.extension() != ".nam") continue;
        std::error_code ec;
        fs::remove (fs::path (capturesDir) / name, ec);
    }
}

void KonsoleRig::activate (bool on)
{
    up = on;
    eng.setHold (false);
    holding = false;
    disarmTap();
    if (on) { applyPreset (true); applyScene (scene, false); loadLoop(); }
    else { saveLoop (true); unloadPedals(); }
}

// ---------------------------------------------------------------------------------------
float KonsoleRig::valueIn (const json& b, int i, int s) const
{
    const auto& sc = preset()["scenes"][(size_t) s];
    const std::string uid = b["uid"];
    if (sc.contains ("v") && sc["v"].contains (uid))
    {
        const auto& o = sc["v"][uid];
        const auto key = std::to_string (i);
        if (o.contains (key)) return o[key].get<float>();
    }
    return b["v"][(size_t) i].get<float>();
}

bool KonsoleRig::onIn (const json& b, int s) const
{
    const auto& sc = preset()["scenes"][(size_t) s];
    const std::string uid = b["uid"];
    if (sc.contains ("on") && sc["on"].contains (uid)) return sc["on"][uid].get<bool>();
    return b.value ("on", true);
}

RigSpec KonsoleRig::specFor (int s) const
{
    const auto& p = preset();
    RigSpec r;
    for (const auto& b : p["blocks"])
    {
        BlockSpec bs;
        bs.uid = b["uid"]; bs.type = b["type"]; bs.section = b.value ("sec", 0); bs.on = onIn (b, s);
        const auto* d = findDef (bs.type);
        if (d == nullptr) continue;
        for (size_t i = 0; i < d->params.size() && i < (size_t) kMaxParams; ++i)
            bs.v[i] = i < b["v"].size() ? valueIn (b, (int) i, s) : d->params[i].def;
        if (b.contains ("mv"))
            for (auto it = b["mv"].begin(); it != b["mv"].end(); ++it)
            {
                const int i = std::stoi (it.key());
                if (i < 0 || i >= kMaxParams) continue;
                const auto& m = it.value();
                bs.moves[(size_t) i] = Move { m.value ("k", 0), m.value ("a", 0.0f), m.value ("b", 1.0f), m.value ("bars", 4.0f), m.value ("shape", 0), m.value ("mode", 0) };
            }
        r.blocks.push_back (bs);
    }
    r.splitMode = p["split"].value ("mode", 0);
    r.splitHz = p["split"].value ("hz", 250.0f);
    r.flipB = p["split"].value ("flip", false);
    const auto& sc = p["scenes"][(size_t) s];
    r.blend = sc.contains ("blend") && sc["blend"].is_number() ? sc["blend"].get<float>() : p.value ("blend", 0.5f);
    const auto& ex = p["expr"];
    r.exprBlend = ex.value ("to", std::string ("blend")) == "blend";
    if (ex.value ("to", std::string()) == "block") { r.exprUid = ex.value ("uid", std::string()); r.exprParam = ex.value ("i", -1); r.exprLo = ex.value ("lo", 0.0f); r.exprHi = ex.value ("hi", 1.0f); }
    r.inputDb = p.value ("in", 0.0f);
    r.outputDb = p.value ("out", 0.0f);
    return r;
}

void KonsoleRig::applyPreset (bool caps)
{
    auto& p = preset();
    if (! p.contains ("scenes") || ! p["scenes"].is_array()) p["scenes"] = json::array();
    while (p["scenes"].size() < (size_t) kScenes) p["scenes"].push_back (mkScene ("Scene " + std::to_string (p["scenes"].size() + 1)));
    if (! p.contains ("stomp") || ! p["stomp"].is_array()) p["stomp"] = json::array ({ "", "", "", "" });
    if (! p.contains ("expr") || ! p["expr"].is_object()) p["expr"] = { { "to", "blend" } };
    if (! p.contains ("split") || ! p["split"].is_object()) p["split"] = { { "mode", 0 }, { "hz", 250 }, { "flip", false } };
    if (! p.contains ("loop") || ! p["loop"].is_object()) p["loop"] = json::object();
    eng.apply (specFor (scene));
    applyLoop();
    eng.setTempo (p.value ("bpm", 120.0));
    eng.resetBeat();
    if (caps && up) { loadCaptures(); loadPedals(); }
}

// the file a NAM block plays: the one picked for it, else the one it was voiced for if it's here
std::string KonsoleRig::captureFor (const json& b) const
{
    if (b.contains ("cap")) return b.value ("cap", std::string());
    if (! b.contains ("want")) return {};
    const auto& w = b["want"];
    const auto files = captureFiles();
    if (doc.contains ("wanted") && doc["wanted"].is_object())
    {
        const auto picked = doc["wanted"].value (w.value ("id", std::string()), std::string());
        if (std::find (files.begin(), files.end(), picked) != files.end()) return picked;
    }
    for (const auto& f : files)
    {
        const auto has = words (f.substr (0, f.size() - 4));
        bool all = ! w["match"].empty();
        for (const auto& m : w["match"]) all = all && has.count (m.get<std::string>()) > 0;
        if (all) return f;
    }
    return {};
}

void KonsoleRig::capturesChanged() { if (up) loadCaptures(); }

void KonsoleRig::loadCaptures()
{
    for (const auto& b : preset()["blocks"])
    {
        if (b.value ("type", std::string()) != "nam") continue;
        const std::string file = captureFor (b);
        auto* nb = dynamic_cast<NamAmp*> (eng.block (b["uid"]));
        if (nb == nullptr) continue;
        const bool wants = b.contains ("want");
        const bool wantsCab = wants && b["want"].value ("cab", false);
        nb->setStandIn (wants ? b["want"].value ("stand", 1) : 1, wantsCab, wants ? b["want"].value ("name", std::string()) : std::string());
        if (file.empty()) { if (! nb->file().empty()) nb->unload(); continue; }
        const auto path = (fs::path (capturesDir) / file).string();
        if (nb->file() == path) continue;
        std::string err;
        if (! nb->load (path, err)) { if (toast) toast (upper (err)); }
        else if (b.value ("hasCab", false) || (wantsCab && ! b.contains ("cap")) || nameHasCab (file.substr (0, file.size() - 4))) nb->markCab();   // known to include one, whether the file says so or not
    }
}

// The cab after an amp, in the same lane, steps aside for a capture that has its own speaker and
// comes back when you change to one that hasn't (only if it was us who switched it off)
void KonsoleRig::cabFollows (const std::string& uid)
{
    auto& p = preset();
    auto* nb = dynamic_cast<NamAmp*> (eng.block (uid));
    const bool has = nb != nullptr && nb->hasCab();
    const auto* b = findBlock (uid);
    if (b == nullptr) return;
    const int sec = b->value ("sec", 0);
    bool after = false;
    for (auto& o : p["blocks"])
    {
        if (o["uid"] == uid) { after = true; continue; }
        if (! after || o.value ("sec", 0) != sec || o["type"] != "cab") continue;
        const bool stoodAside = o.value ("aside", false);
        if (has == stoodAside) return;
        if (has && ! onIn (o, scene)) return;   // already off, and not by us
        o["on"] = ! has;
        if (has) o["aside"] = true; else o.erase ("aside");
        for (auto& s : p["scenes"]) if (s.contains ("on")) s["on"].erase (o["uid"].get<std::string>());
        eng.setOn (o["uid"], ! has);
        if (toast) toast (has ? "CAB OFF: THE CAPTURE HAS ONE" : "CAB BACK ON");
        return;
    }
}

void KonsoleRig::applyScene (int i, bool glide)
{
    scene = std::clamp (i, 0, kScenes - 1);
    auto& p = preset();
    p["scene"] = scene;
    const double bpm = p.value ("bpm", 120.0);
    const float sec = glide ? (float) (p.value ("glide", 4.0) * 4.0 * 60.0 / bpm) : 0.0f;
    for (const auto& b : p["blocks"])
    {
        const auto* d = findDef (b["type"]);
        if (d == nullptr) continue;
        const std::string uid = b["uid"];
        for (size_t k = 0; k < d->params.size(); ++k)
            eng.setValue (uid, (int) k, valueIn (b, (int) k, scene), d->params[k].kind == PKind::Flip ? sec : 0.0f);
        const bool on = onIn (b, scene);
        eng.setOn (uid, on, on ? 0.0f : sec);
    }
    const auto& sc = p["scenes"][(size_t) scene];
    eng.setBlend (sc.contains ("blend") && sc["blend"].is_number() ? sc["blend"].get<float>() : p.value ("blend", 0.5f), sec);
    eng.restartMoves();
    if (mark) mark ("Konsole scene: " + sc.value ("name", std::string()));
}

// ---------------------------------------------------------------------------------------
// footswitches
// ---------------------------------------------------------------------------------------
void KonsoleRig::tapSwitch (int sw)
{
    if (sw < 0 || sw > 3) return;
    auto& p = preset();
    if (tapping && sw == 1) { tap (now()); return; }
    if (tapping) disarmTap();
    if (p.value ("mode", 0) == 0)
    {
        if (sw == scene && edited && ! hearing)
        {
            // the scene you're on, tapped again: back to the preset as saved (Undo brings yours back)
            const json was = mine();
            mine() = doc["saved"][was.value ("id", std::string())];
            mine()["scene"] = scene;
            mine()["mode"] = was.value ("mode", 0);
            noteEdit (was);
            applyChange (was);
            applyScene (sw, false);
            if (toast) toast ("BACK TO SAVED");
            save();
            return;
        }
        applyScene (sw, true);
        if (toast) toast (upper (p["scenes"][(size_t) scene].value ("name", std::string ("Scene"))));
    }
    else
    {
        const std::string uid = p["stomp"][(size_t) sw].get<std::string>();
        auto* b = findBlock (uid);
        if (b == nullptr) { if (toast) toast ("NOTHING ON " + std::string (1, (char) ('A' + sw))); return; }
        const bool on = ! onIn (*b, scene);
        const json was = mine();
        p["scenes"][(size_t) scene]["on"][uid] = on;
        eng.setOn (uid, on);
        if (! hearing) noteEdit (was, "stomp " + uid, -1);   // a night of stomping is one step, not thirty
        const auto* d = findDef ((*b)["type"]);
        if (toast) toast (upper (std::string (d ? d->name : "Block")) + (on ? " ON" : " OFF"));
    }
}

void KonsoleRig::toggleMode()
{
    auto& p = preset();
    p["mode"] = (p.value ("mode", 0) + 1) % 3;   // Scenes, Stomp, Loop (0.7.3)
    if (hearing) mine()["mode"] = p["mode"].get<int>();
    dirty = true;
    if (toast) toast (p["mode"] == 0 ? "SCENES" : p["mode"] == 1 ? "STOMP" : "LOOP MODE");
}

void KonsoleRig::stepPreset (int dir)
{
    const int n = (int) doc["presets"].size();
    leavePreset();               // your version is kept, nothing is lost
    saveLoop (true);             // and the loop goes with the preset it was made in
    current = ((current + dir) % n + n) % n;
    doc["current"] = current;
    refreshEdited();
    scene = std::clamp (preset().value ("scene", 0), 0, kScenes - 1);
    applyPreset (true);
    applyScene (scene, false);
    loadLoop();
    save();
    if (toast) toast (upper (preset().value ("name", std::string ("Preset"))));
    if (mark) mark ("Konsole: " + preset().value ("name", std::string()));
}

void KonsoleRig::hold (bool on) { holding = on; eng.setHold (on); }

// ---------------------------------------------------------------------------------------
// Kaleidoscope pedals (0.7.4): the first two pedal blocks in the preset, in its order, go in
// slots 0 and 1, the same rule Konsole uses to hand each block its host
// ---------------------------------------------------------------------------------------
int KonsoleRig::pedalSlot (const std::string& uid) const
{
    int n = 0;
    for (const auto& b : preset()["blocks"])
    {
        if (! findKalPedal (b.value ("type", std::string()))) continue;
        if (b.value ("uid", std::string()) == uid) return n < kMaxPedals ? n : -1;
        ++n;
    }
    return -1;
}

int KonsoleRig::pedalCount() const
{
    int n = 0;
    for (const auto& b : preset()["blocks"]) if (findKalPedal (b.value ("type", std::string()))) ++n;
    return n;
}

bool KonsoleRig::pedalInstalled (const std::string& id) const
{
    if (! pedalsInstalled) return false;
    const auto ids = pedalsInstalled();
    return std::find (ids.begin(), ids.end(), id) != ids.end();
}

void KonsoleRig::loadPedals()
{
    if (! loadPedal || ! up) return;
    int slot = 0;
    for (auto& b : preset()["blocks"])
    {
        const auto* kp = findKalPedal (b.value ("type", std::string()));
        if (kp == nullptr) continue;
        if (slot >= kMaxPedals) break;
        std::vector<float> cur;
        std::string err;
        const auto names = kalControlNames (*kp);
        if (! loadPedal (slot, kp->id, names, &cur, err)) { if (toast) toast ("COULDN'T LOAD " + upper (kp->name)); if (log) log ("Konsole: " + std::string (kp->name) + ": " + err); }
        else if (b.value ("fresh", false) && cur.size() == names.size())
        {
            // a block just added starts where the pedal itself is set
            for (size_t i = 0; i < cur.size(); ++i) { b["v"][i] = cur[i]; eng.setValue (b["uid"], (int) i, cur[i]); }
            b.erase ("fresh");
        }
        ++slot;
    }
    for (; slot < kMaxPedals; ++slot) { std::string err; loadPedal (slot, "", {}, nullptr, err); }
}

void KonsoleRig::unloadPedals()
{
    if (! loadPedal) return;
    for (int slot = 0; slot < kMaxPedals; ++slot) { std::string err; loadPedal (slot, "", {}, nullptr, err); }
}

int KonsoleRig::mode() const { return std::clamp (preset().value ("mode", 0), 0, 2); }

// ---------------------------------------------------------------------------------------
// The looper (0.7.3): Kuddle's, inside Konsole. Its settings live in the preset ("loop"),
// its audio on the card under Loops/Konsole, named by the preset's id so a rename keeps it.
// ---------------------------------------------------------------------------------------
LoopSettings KonsoleRig::loopSettings() const
{
    const auto& l = preset().contains ("loop") && preset()["loop"].is_object() ? preset()["loop"] : json::object();
    static const float bars[] = { 1, 2, 4 };
    LoopSettings s;
    s.records = std::clamp (l.value ("records", 0), 0, 1);
    s.catchBars = bars[std::clamp (l.value ("catch", 1), 0, 2)];
    s.speed = std::clamp (l.value ("speed", 1), 0, 3);
    s.freeSpeed = std::clamp (l.value ("free", 1.0f), 0.25f, 2.0f);
    s.dDoes = std::clamp (l.value ("d", 0), 0, 2);
    s.wear = std::clamp (l.value ("wear", 0.3f), 0.0f, 1.0f);
    s.dropper = std::clamp (l.value ("dropper", 0.0f), 0.0f, 1.0f);
    s.scramble = std::clamp (l.value ("scramble", 0.0f), 0.0f, 1.0f);
    s.levelDb = std::clamp (l.value ("level", 0.0f), -24.0f, 6.0f);
    s.additive = l.value ("additive", false);
    s.pedalMelts = l.value ("melt", true);
    return s;
}

void KonsoleRig::applyLoop() { eng.setLoop (loopSettings()); }

std::string KonsoleRig::loopFile (const json& p) const
{
    return (fs::path (dataDir) / "Loops" / "Konsole" / (p.value ("id", std::string ("none")) + ".wav")).string();
}

void KonsoleRig::loopAction (const std::string& op)
{
    const auto li = eng.loopInfo();
    using L = ks::Looper;
    static const char* dNames[] = { "HALF SPEED", "REVERSE", "TAPE STOP" };
    const auto ls = loopSettings();
    std::string say;
    if (op == "rec") { eng.loop (L::RecDub); say = li.state == 0 ? "RECORDING" : li.state == 1 || li.state == 3 ? "PLAYING" : "OVERDUB"; }
    else if (op == "play")
    {
        if (li.state == 0) { if (toast) toast ("NO LOOP YET"); return; }
        eng.loop (L::PlayStop);
        say = li.state == 4 || li.state == 1 ? "PLAYING" : "STOPPED";
    }
    else if (op == "catch")
    {
        eng.loop (L::Catch);
        say = ls.catchBars < 1.5f ? "CAUGHT 1 BAR" : ls.catchBars < 3.0f ? "CAUGHT 2 BARS" : "CAUGHT 4 BARS";
    }
    else if (op == "d") { eng.loop (L::DJob); say = std::string (dNames[ls.dDoes]) + (li.dOn ? " OFF" : ""); }
    else if (op == "undo") { eng.loop (L::Undo); say = "UNDO"; }
    else if (op == "clear") { eng.loop (L::Clear); say = "LOOP CLEARED"; }
    else return;
    if (toast) toast (say);
    if (mark) mark ("Konsole loop: " + op);
}

void KonsoleRig::saveLoop (bool force)
{
    if (! force && now() - loopSavedAt < 5.0) return;
    loopSavedAt = now();
    const auto li = eng.loopInfo();
    if (li.changes == loopSavedChanges || ! preset()["loop"].value ("save", true) || ! writeLoop) return;
    std::vector<float> audio;
    if (! eng.loopCopy (audio)) { if (force && log) log ("Konsole looper: still recording, the loop wasn't saved"); return; }
    const auto file = loopFile (preset());
    std::error_code ec;
    if (audio.empty()) fs::remove (file, ec);
    else
    {
        fs::create_directories (fs::path (file).parent_path(), ec);
        if (! writeLoop (file, audio, (int) eng.sampleRate()) && log) log ("Konsole looper: couldn't save " + file);
    }
    loopSavedChanges = li.changes;
}

void KonsoleRig::loadLoop()
{
    std::vector<float> audio;
    const auto file = loopFile (preset());
    if (readLoop && preset()["loop"].value ("save", true) && fs::exists (file)) audio = readLoop (file);
    eng.loopLoad (audio);
    loopSavedChanges = eng.loopInfo().changes;   // loading isn't a change to save
    loopSavedAt = now();
}

void KonsoleRig::armTap() { tapping = true; taps.clear(); if (toast) toast ("TAP B"); }

void KonsoleRig::tap (double t)
{
    if (! taps.empty() && t - taps.back() > 2.0) taps.clear();
    taps.push_back (t);
    if (taps.size() > 5) taps.erase (taps.begin());
    if (taps.size() >= 2)
    {
        const double bpm = 60.0 * (double) (taps.size() - 1) / (taps.back() - taps.front());
        if (bpm > 30 && bpm < 300)
        {
            const json was = mine();
            preset()["bpm"] = std::round (bpm * 10.0) / 10.0;
            eng.setTempo (bpm);
            if (! hearing) noteEdit (was, "tap", 3.0);
            if (toast) toast (std::to_string ((int) std::lround (bpm)) + " BPM");
        }
    }
}

// ---------------------------------------------------------------------------------------
// costs and limits
// ---------------------------------------------------------------------------------------
float KonsoleRig::costOf (const std::string& type) const
{
    if (doc["learnt"].contains (type)) return doc["learnt"][type].get<float>();
    const auto* d = findDef (type);
    return d ? d->costPct : 2.0f;
}

float KonsoleRig::plannedCost (const std::string& extra) const
{
    // every block in the preset, on or not: a scene or a stomp can switch any of them on
    float t = 0;
    for (const auto& b : preset()["blocks"]) t += costOf (b["type"]);
    if (! extra.empty()) t += costOf (extra);
    return t;
}

int KonsoleRig::namCount() const
{
    int n = 0;
    for (const auto& b : preset()["blocks"]) if (b["type"] == "nam") ++n;
    return n;
}

int KonsoleRig::namLimit() const { return 3; }

void KonsoleRig::learnCosts()
{
    for (const auto& c : eng.costs())
    {
        if (c.asleep || c.pct <= 0) continue;
        float pct = c.pct;
        if (c.type == "nam") if (auto* nb = dynamic_cast<NamAmp*> (eng.block (c.uid))) pct = std::max (pct, nb->measuredCostPct());
        auto& l = doc["learnt"];
        const float was = l.contains (c.type) ? l[c.type].get<float>() : pct;
        l[c.type] = pct > was ? pct : was * 0.999f + pct * 0.001f;
    }
}

json* KonsoleRig::findBlock (const std::string& uid)
{
    for (auto& b : preset()["blocks"]) if (b["uid"] == uid) return &b;
    return nullptr;
}

std::string KonsoleRig::newUid()
{
    for (int i = 1;; ++i)
    {
        const auto u = "b" + std::to_string (i);
        if (findBlock (u) == nullptr) return u;
    }
}

std::vector<std::string> KonsoleRig::captureFiles() const
{
    std::vector<std::string> v;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator (capturesDir, ec))
        if (e.path().extension() == ".nam") v.push_back (e.path().filename().string());
    std::sort (v.begin(), v.end());
    return v;
}

// ---------------------------------------------------------------------------------------
// the phone
// ---------------------------------------------------------------------------------------
std::string KonsoleRig::catalogueJson() const
{
    json list = json::array();
    const auto installed = pedalsInstalled ? pedalsInstalled() : std::vector<std::string>();
    for (const auto* d : catalogue())
    {
        if (const auto* kp = findKalPedal (d->type))   // only the Kaleidoscope pedals on this Pi
            if (std::find (installed.begin(), installed.end(), std::string (kp->id)) == installed.end()) continue;
        json ps = json::array();
        for (const auto& p : d->params)
            ps.push_back ({ { "id", p.id }, { "label", p.label }, { "min", p.min }, { "max", p.max }, { "def", p.def }, { "unit", p.unit },
                            { "kind", p.kind == PKind::Flip ? "flip" : p.kind == PKind::Choice ? "choice" : "toggle" },
                            { "choices", p.choices }, { "log", p.log }, { "main", p.main } });
        list.push_back ({ { "type", d->type }, { "name", d->name }, { "cat", categoryName (d->category) }, { "tail", d->flow == Flow::Tail },
                          { "blurb", d->blurb }, { "from", d->inspired }, { "cost", costOf (d->type) }, { "heavy", d->heavy }, { "nam", d->nam },
                          { "params", ps }, { "presets", [&] { json a = json::array(); for (const auto& bp : blockPresets (d->type)) a.push_back (bp.name); return a; }() } });
    }
    return json { { "t", "konCatalogue" }, { "blocks", list } }.dump();
}

std::string KonsoleRig::stateJson() const
{
    const auto& p = preset();
    json blocks = json::array();
    for (const auto& b : p["blocks"])
    {
        const auto* d = findDef (b["type"]);
        if (d == nullptr) continue;
        json v = json::array();
        json own = json::array();
        const std::string uid = b["uid"];
        const auto& sc = p["scenes"][(size_t) scene];
        for (size_t i = 0; i < d->params.size(); ++i)
        {
            v.push_back (valueIn (b, (int) i, scene));
            own.push_back (sc.contains ("v") && sc["v"].contains (uid) && sc["v"][uid].contains (std::to_string (i)));
        }
        json e { { "uid", uid }, { "type", b["type"] }, { "name", d->name }, { "sec", b.value ("sec", 0) }, { "on", onIn (b, scene) }, { "v", v }, { "sceneOwn", own } };
        if (b.contains ("mv")) e["mv"] = b["mv"];
        if (b.contains ("cap")) e["cap"] = b["cap"];
        else if (b.contains ("want")) { const auto f = captureFor (b); if (! f.empty()) e["cap"] = f; }
        if (b.contains ("bp")) e["bp"] = b["bp"];
        auto* self = const_cast<KonsoleRig*> (this);
        if (auto* blk = self->eng.block (uid)) { const auto st = blk->status(); if (! st.empty()) e["status"] = st; }
        if (d->nam) if (auto* nb = dynamic_cast<NamAmp*> (self->eng.block (uid))) e["withCab"] = nb->hasCab();
        blocks.push_back (e);
    }
    json names = json::array();
    for (const auto& q : doc["presets"]) names.push_back (q.value ("name", std::string ("Preset")));
    json scenes = json::array();
    for (const auto& s : p["scenes"]) scenes.push_back (s.value ("name", std::string ("Scene")));
    return json { { "t", "konState" }, { "on", up }, { "preset", current }, { "presets", names }, { "name", p.value ("name", std::string()) },
                  { "edited", edited }, { "undo", (int) past.size() }, { "redo", (int) future.size() }, { "undoAt", stepsGone + (int) past.size() }, { "hear", hearing }, { "mode", p.value ("mode", 0) }, { "scene", scene }, { "scenes", scenes },
                  { "glide", p.value ("glide", 4.0) }, { "bpm", p.value ("bpm", 120.0) }, { "tapping", tapping }, { "holding", holding },
                  { "split", p["split"] }, { "blend", p.value ("blend", 0.5) }, { "sceneBlend", p["scenes"][(size_t) scene]["blend"] },
                  { "expr", p["expr"] }, { "stomp", p["stomp"] }, { "in", p.value ("in", 0.0) }, { "out", p.value ("out", 0.0) },
                  { "loop", p.contains ("loop") ? p["loop"] : json::object() },
                  { "blocks", blocks }, { "captures", captureFiles() }, { "interfaceDbu", interfaceDbu().load() },
                  { "limits", { { "blocks", (int) p["blocks"].size() }, { "maxBlocks", kMaxBlocks }, { "nam", namCount() }, { "maxNam", namLimit() },
                                { "planned", plannedCost() }, { "budget", kBudgetPct } } } }.dump();
}

std::string KonsoleRig::meterJson() const
{
    auto* self = const_cast<KonsoleRig*> (this);
    self->learnCosts();
    if (self->dirty && now() - self->lastWorkSave > 3.0) { self->save(); self->dirty = false; self->lastWorkSave = now(); }
    if (up) self->saveLoop (false);   // a new loop reaches the card within seconds
    const auto li = eng.loopInfo();
    json costs = json::object();
    for (const auto& c : eng.costs()) costs[c.uid] = { { "pct", c.asleep ? 0.0f : c.pct }, { "on", c.on } };
    return json { { "costs", costs }, { "total", eng.totalCost() }, { "a", eng.laneAPeak() }, { "b", eng.laneBPeak() }, { "blend", eng.blendNow() }, { "bpm", eng.tempo() },
                 { "loop", { { "st", li.state }, { "s", li.seconds }, { "p", li.position }, { "layers", li.layers }, { "d", li.dOn } } } }.dump();
}

KonsoleRig::Floor KonsoleRig::floor() const
{
    Floor f;
    const auto& p = preset();
    f.preset = p.value ("name", std::string());
    f.mode = p.value ("mode", 0);
    f.scene = scene;
    f.bpm = p.value ("bpm", 120.0);
    f.holding = holding;
    f.tapping = tapping;
    {
        const auto li = eng.loopInfo();
        static const char* dj[] = { "HALF", "REVERSE", "TAPE STOP" };
        f.loopState = li.state; f.loopPos = li.position; f.loopSecs = li.seconds; f.loopLayers = li.layers; f.loopD = li.dOn;
        const auto ls = loopSettings();
        f.dJob = dj[ls.dDoes];
        f.catchWord = ls.catchBars < 1.5f ? "1 BAR" : ls.catchBars < 3.0f ? "2 BARS" : "4 BARS";
    }
    if (f.mode == 2)
    {
        f.names = { "REC/DUB", "PLAY", "CATCH", f.dJob };
        f.on = { f.loopState == 1 || f.loopState == 3, f.loopState == 2 || f.loopState == 3, false, f.loopD };
        return f;
    }
    for (int i = 0; i < 4; ++i)
    {
        if (f.mode == 0) f.names[(size_t) i] = p["scenes"][(size_t) i].value ("name", std::string());
        else
        {
            const std::string uid = p["stomp"][(size_t) i].get<std::string>();
            auto* self = const_cast<KonsoleRig*> (this);
            if (auto* b = self->findBlock (uid)) { const auto* d = findDef ((*b)["type"]); f.names[(size_t) i] = d ? d->name : ""; f.on[(size_t) i] = onIn (*b, scene); }
        }
    }
    return f;
}

// Everything the phone asks for comes through here, so every change is a step you can undo,
// whichever page it was made on
std::string KonsoleRig::message (const json& m)
{
    const std::string op = m.value ("op", std::string());
    if (op == "undo") { stepBack (false, m.value ("to", -1)); return stateJson(); }
    if (op == "redo") { stepBack (true, -1); return stateJson(); }
    if (op == "hear") { hearSaved (m.value ("saved", false)); return stateJson(); }
    if (op == "dropCaptures") { dropCaptures (m.value ("files", json::array())); return stateJson(); }
    if (op == "save" && hearing) { if (toast) toast ("TAP MINE FIRST, THEN SAVE"); return stateJson(); }
    // these don't change the preset, look after themselves, or leave it for another one
    static const std::set<std::string> plain { "state", "catalogue", "scene", "pedalParams", "pedalParam", "loop", "tap", "interface",
                                               "preset", "newPreset", "copyPreset", "deletePreset", "save" };
    if (plain.count (op)) return handle (m);

    const json was = mine();
    const bool listening = hearing;
    const json before = preset();
    auto reply = handle (m);
    if (listening && bare (heard) == bare (before)) { mine()["mode"] = heard.value ("mode", 0); return reply; }
    if (listening)
    {
        // a change made while you listen to Saved starts from Saved and is yours from there. What
        // you had is one Undo away
        mine() = heard;
        hearing = false;
        heard = json();
        noteEdit (was);
        return stateJson();
    }
    std::string key;
    double window = 1.0;
    if (op == "set") key = "set " + m.value ("uid", std::string()) + " " + std::to_string (m.value ("i", -1));
    else if (op == "blend" || op == "split" || op == "tempo" || op == "levels") key = op;
    else if (op == "swap" && m.contains ("try")) { key = "try " + m.value ("uid", std::string()) + " " + m["try"].dump(); window = -1; }   // a tone's models, tried one after another
    noteEdit (was, key, window);
    return op == "set" || op == "blend" ? reply : reply.empty() ? reply : stateJson();
}

std::string KonsoleRig::handle (const json& m)
{
    const std::string op = m.value ("op", std::string());
    auto& p = preset();
    auto touched = [&] { dirty = true; };
    if (op == "state") return stateJson();
    if (op == "catalogue") return catalogueJson();
    if (op == "add")
    {
        const std::string type = m.value ("type", std::string());
        const auto* d = findDef (type);
        if (d == nullptr) { if (toast) toast ("NO SUCH BLOCK"); return stateJson(); }
        if ((int) p["blocks"].size() >= kMaxBlocks) { if (toast) toast ("14 BLOCKS IS THE MOST"); return stateJson(); }
        if (d->nam && namCount() >= namLimit()) { if (toast) toast ("NAM SPOTS FULL"); return stateJson(); }
        if (const auto* kp = findKalPedal (type))
        {
            if (! pedalInstalled (kp->id)) { if (toast) toast (upper (kp->name) + " ISN'T INSTALLED"); return stateJson(); }
            if (pedalCount() >= kMaxPedals) { if (toast) toast ("TWO KALEIDOSCOPE PEDALS IS THE MOST"); return stateJson(); }
            for (const auto& q : p["blocks"]) if (q.value ("type", std::string()) == type) { if (toast) toast (upper (kp->name) + " IS ALREADY IN"); return stateJson(); }
        }
        if (plannedCost (type) > kBudgetPct) { if (toast) toast ("THAT WOULD OVERLOAD THE PI"); return stateJson(); }
        const int sec = std::clamp (m.value ("sec", 0), 0, 3);
        auto b = blk (newUid(), type, sec);
        if (findKalPedal (type)) b["fresh"] = true;   // takes the pedal's own settings when it loads
        // after: the uid of the block it goes after; otherwise the end of its section
        const std::string after = m.value ("after", std::string());
        auto& bl = p["blocks"];
        size_t at = bl.size();
        bool placed = false;
        if (! after.empty())
            for (size_t i = 0; i < bl.size(); ++i) if (bl[i]["uid"] == after) { at = i + 1; placed = true; break; }
        if (! placed)
            for (size_t i = 0; i < bl.size(); ++i) if (bl[i].value ("sec", 0) > sec) { at = i; break; }
        bl.insert (bl.begin() + (long) at, b);
        touched();
        applyPreset (true);
        applyScene (scene, false);
        if (mark) mark ("Konsole: added " + std::string (d->name));
        return stateJson();
    }
    if (op == "remove")
    {
        const std::string uid = m.value ("uid", std::string());
        auto& bl = p["blocks"];
        for (size_t i = 0; i < bl.size(); ++i) if (bl[i]["uid"] == uid) { bl.erase (bl.begin() + (long) i); break; }
        for (auto& s : p["scenes"]) { if (s.contains ("on")) s["on"].erase (uid); if (s.contains ("v")) s["v"].erase (uid); }
        for (auto& s : p["stomp"]) if (s == uid) s = "";
        if (p["expr"].value ("uid", std::string()) == uid) p["expr"] = { { "to", "blend" } };
        touched();
        applyPreset (true);
        applyScene (scene, false);
        return stateJson();
    }
    if (op == "move")
    {
        // to: section, at: index within that section
        const std::string uid = m.value ("uid", std::string());
        auto& bl = p["blocks"];
        json moving;
        for (size_t i = 0; i < bl.size(); ++i) if (bl[i]["uid"] == uid) { moving = bl[i]; bl.erase (bl.begin() + (long) i); break; }
        if (moving.is_null()) return stateJson();
        const int sec = std::clamp (m.value ("sec", moving.value ("sec", 0)), 0, 3);
        moving["sec"] = sec;
        const int at = std::max (0, m.value ("at", 999));
        int seen = 0;
        size_t pos = bl.size();
        for (size_t i = 0; i < bl.size(); ++i)
        {
            if (bl[i].value ("sec", 0) > sec || (bl[i].value ("sec", 0) == sec && seen == at)) { pos = i; break; }
            if (bl[i].value ("sec", 0) == sec) ++seen;
        }
        bl.insert (bl.begin() + (long) pos, moving);
        touched();
        applyPreset (false);
        applyScene (scene, false);
        return stateJson();
    }
    if (op == "set")
    {
        const std::string uid = m.value ("uid", std::string());
        const int i = m.value ("i", -1);
        auto* b = findBlock (uid);
        const auto* d = b ? findDef ((*b)["type"]) : nullptr;
        if (d == nullptr || i < 0 || i >= (int) d->params.size()) return {};
        const float v = std::clamp (m.value ("v", 0.0f), d->params[(size_t) i].min, d->params[(size_t) i].max);
        auto& sc = p["scenes"][(size_t) scene];
        const auto key = std::to_string (i);
        const bool own = m.value ("sceneOnly", false) || (sc.contains ("v") && sc["v"].contains (uid) && sc["v"][uid].contains (key));
        if (own) sc["v"][uid][key] = v;
        else (*b)["v"][(size_t) i] = v;
        b->erase ("bp");
        eng.setValue (uid, i, v, 0.0f);
        touched();
        return {};   // the phone already shows it; a full state follows on the next change of layout
    }
    if (op == "blockPreset")
    {
        // a starting point: every control to the preset's value (unnamed ones to their defaults),
        // and no scene keeps its own value for this block any more
        const std::string uid = m.value ("uid", std::string());
        auto* b = findBlock (uid);
        const auto* d = b ? findDef ((*b)["type"]) : nullptr;
        if (d == nullptr) return {};
        const auto& list = blockPresets (d->type);
        const int i = m.value ("i", -1);
        if (i < 0 || i >= (int) list.size()) return {};
        const auto v = presetValues (*d, list[(size_t) i]);
        for (size_t k = 0; k < v.size(); ++k) (*b)["v"][k] = v[k];
        (*b)["bp"] = list[(size_t) i].name;
        for (auto& sc : p["scenes"]) if (sc.contains ("v")) sc["v"].erase (uid);
        for (size_t k = 0; k < v.size(); ++k) eng.setValue (uid, (int) k, v[k], 0.15f);
        touched();
        if (mark) mark ("Konsole: " + std::string (d->name) + " preset " + list[(size_t) i].name);
        return stateJson();
    }
    if (op == "allScenes")
    {
        // a control the scene set goes back to the preset's value (this scene stops owning it)
        const std::string uid = m.value ("uid", std::string());
        const int i = m.value ("i", -1);
        auto& sc = p["scenes"][(size_t) scene];
        if (sc.contains ("v") && sc["v"].contains (uid)) sc["v"][uid].erase (std::to_string (i));
        if (auto* b = findBlock (uid)) eng.setValue (uid, i, valueIn (*b, i, scene), 0.0f);
        touched();
        return stateJson();
    }
    if (op == "on")
    {
        const std::string uid = m.value ("uid", std::string());
        auto* b = findBlock (uid);
        if (b == nullptr) return {};
        const bool on = m.value ("on", true);
        // on and off belong to the scene you're on
        p["scenes"][(size_t) scene]["on"][uid] = on;
        eng.setOn (uid, on);
        touched();
        return stateJson();
    }
    if (op == "split")
    {
        p["split"] = { { "mode", std::clamp (m.value ("mode", 0), 0, 2) }, { "hz", std::clamp (m.value ("hz", 250.0f), 80.0f, 2000.0f) }, { "flip", m.value ("flip", false) } };
        eng.setSplit (p["split"]["mode"], p["split"]["hz"], p["split"]["flip"]);
        touched();
        return stateJson();
    }
    if (op == "blend")
    {
        const float v = std::clamp (m.value ("v", 0.5f), 0.0f, 1.0f);
        auto& sc = p["scenes"][(size_t) scene];
        if (sc.contains ("blend") && sc["blend"].is_number()) sc["blend"] = v; else p["blend"] = v;
        eng.setBlend (v, 0.02f);
        touched();
        return {};
    }
    if (op == "expr")
    {
        const std::string to = m.value ("to", std::string ("blend"));
        if (to == "block") p["expr"] = { { "to", "block" }, { "uid", m.value ("uid", std::string()) }, { "i", m.value ("i", 0) }, { "lo", m.value ("lo", 0.0f) }, { "hi", m.value ("hi", 1.0f) } };
        else p["expr"] = { { "to", to } };
        const auto r = specFor (scene);
        eng.setExpression (r.exprBlend, r.exprUid, r.exprParam, r.exprLo, r.exprHi);
        touched();
        return stateJson();
    }
    if (op == "scene") { applyScene (m.value ("i", 0), m.value ("glide", true)); return stateJson(); }
    if (op == "sceneName") { const int i = std::clamp (m.value ("i", 0), 0, kScenes - 1); p["scenes"][(size_t) i]["name"] = m.value ("name", std::string()).substr (0, 24); touched(); return stateJson(); }
    if (op == "glide") { p["glide"] = std::clamp (m.value ("bars", 4.0), 0.0, 32.0); touched(); return stateJson(); }
    if (op == "mode") { p["mode"] = std::clamp (m.value ("m", 0), 0, 2); touched(); return stateJson(); }
    if (op == "pedalParams" || op == "pedalParam")
    {
        const std::string uid = m.value ("uid", std::string());
        const int slot = pedalSlot (uid);
        if (slot < 0) return {};
        if (op == "pedalParam") { if (pedalParam) pedalParam (slot, m.value ("i", -1), m.value ("v", 0.0f)); }
        json params = json::array();
        if (pedalParams) { try { params = json::parse (pedalParams (slot)); } catch (...) {} }
        return json { { "t", "konPedal" }, { "uid", uid }, { "params", params } }.dump();
    }
    if (op == "loop") { loopAction (m.value ("cmd", std::string())); return stateJson(); }
    if (op == "loopSet")
    {
        static const std::set<std::string> keys { "records", "catch", "speed", "free", "d", "wear", "dropper", "scramble", "level", "additive", "melt", "save" };
        const std::string k = m.value ("k", std::string());
        if (! keys.count (k) || ! m.contains ("v")) return {};
        p["loop"][k] = m["v"];
        applyLoop();
        touched();
        return stateJson();
    }
    if (op == "stomp") { const int sw = std::clamp (m.value ("sw", 0), 0, 3); p["stomp"][(size_t) sw] = m.value ("uid", std::string()); touched(); return stateJson(); }
    if (op == "tempo") { p["bpm"] = std::clamp (m.value ("bpm", 120.0), 30.0, 300.0); eng.setTempo (p["bpm"]); touched(); return stateJson(); }
    if (op == "tap") { tap (now()); return stateJson(); }
    if (op == "levels") { p["in"] = std::clamp (m.value ("in", 0.0f), -24.0f, 24.0f); p["out"] = std::clamp (m.value ("out", 0.0f), -40.0f, 12.0f); eng.setLevels (p["in"], p["out"]); touched(); return stateJson(); }
    if (op == "interface") { doc["interfaceDbu"] = std::clamp (m.value ("dbu", 6.0f), -10.0f, 24.0f); interfaceDbu().store (doc["interfaceDbu"]); save(); return stateJson(); }
    if (op == "motion")
    {
        const std::string uid = m.value ("uid", std::string());
        const int i = m.value ("i", -1);
        auto* b = findBlock (uid);
        if (b == nullptr || i < 0) return {};
        const int k = m.value ("k", 0);
        if (k == 0) { if (b->contains ("mv")) (*b)["mv"].erase (std::to_string (i)); }
        else (*b)["mv"][std::to_string (i)] = { { "k", k }, { "a", m.value ("a", 0.0f) }, { "b", m.value ("b", 1.0f) }, { "bars", m.value ("bars", 4.0f) }, { "shape", m.value ("shape", 0) }, { "mode", m.value ("mode", 0) } };
        eng.setMove (uid, i, Move { k, m.value ("a", 0.0f), m.value ("b", 1.0f), m.value ("bars", 4.0f), m.value ("shape", 0), m.value ("mode", 0) });
        touched();
        return stateJson();
    }
    if (op == "capture")
    {
        const std::string uid = m.value ("uid", std::string());
        auto* b = findBlock (uid);
        if (b == nullptr) return {};
        (*b)["cap"] = m.value ("file", std::string());
        b->erase ("hasCab");
        // picked for a block that was waiting for one: every preset that wants the same amp has it now
        if (b->contains ("want") && ! (*b)["cap"].get<std::string>().empty())
        {
            if (! doc.contains ("wanted") || ! doc["wanted"].is_object()) doc["wanted"] = json::object();
            doc["wanted"][(*b)["want"].value ("id", std::string())] = (*b)["cap"];
        }
        loadCaptures();
        cabFollows (uid);
        touched();
        return stateJson();
    }
    if (op == "swap")
    {
        // the editor's arrows (0.7.13): another pedal of the same kind in the same place, on the
        // same footswitch. For an amp it can be a capture: cap names the file
        const std::string uid = m.value ("uid", std::string());
        const std::string type = m.value ("type", std::string());
        auto* b = findBlock (uid);
        const auto* d = findDef (type);
        const auto* was = b ? findDef ((*b)["type"]) : nullptr;
        if (d == nullptr || was == nullptr || d->category != was->category) return stateJson();
        if (type != was->type)
        {
            if (d->nam && namCount() >= namLimit()) { if (toast) toast ("NAM SPOTS FULL"); return stateJson(); }
            if (const auto* kp = findKalPedal (type))
            {
                if (! pedalInstalled (kp->id)) { if (toast) toast (upper (kp->name) + " ISN'T INSTALLED"); return stateJson(); }
                for (const auto& q : p["blocks"]) if (q.value ("type", std::string()) == type) { if (toast) toast (upper (kp->name) + " IS ALREADY IN"); return stateJson(); }
            }
            if (plannedCost (type) - costOf (was->type) > kBudgetPct) { if (toast) toast ("THAT WOULD OVERLOAD THE PI"); return stateJson(); }
            auto nb = blk (uid, type, b->value ("sec", 0), {}, b->value ("on", true));
            if (findKalPedal (type)) nb["fresh"] = true;
            *b = nb;
            for (auto& s : p["scenes"]) if (s.contains ("v")) s["v"].erase (uid);   // another pedal's controls mean nothing here
            if (p["expr"].value ("uid", std::string()) == uid) p["expr"] = { { "to", "none" } };
        }
        if (d->nam && m.contains ("cap")) { (*b)["cap"] = m.value ("cap", std::string()); if (m.value ("hasCab", false)) (*b)["hasCab"] = true; else b->erase ("hasCab"); }   // TONE3000 says which have a speaker
        touched();
        applyPreset (true);
        if (d->category == Category::Amp) cabFollows (uid);
        applyScene (scene, false);
        return stateJson();
    }
    if (op == "preset") { const int n = (int) doc["presets"].size(); stepPreset (((m.value ("i", 0) - current) % n + n) % n); return stateJson(); }
    if (op == "save")
    {
        doc["saved"].erase (p.value ("id", std::string()));
        edited = false;
        lastKey.clear();
        save();
        if (toast) toast ("SAVED");
        return stateJson();
    }
    if (op == "rename") { p["name"] = m.value ("name", std::string ("Preset")).substr (0, 32); touched(); return stateJson(); }
    if (op == "newPreset" || op == "copyPreset")
    {
        json q = op == "copyPreset" ? p : factory()["presets"][0];
        if (op == "newPreset")
        {
            q["blocks"] = json::array ({ blk ("b1", "amp", Pre, { { "voice", 0 } }), blk ("b2", "cab", Pre), blk ("b3", "hall", Post) });
            q["scenes"] = json::array ({ mkScene ("A"), mkScene ("B"), mkScene ("C"), mkScene ("D") });
            q["stomp"] = { "", "", "", "" };
            q["expr"] = { { "to", "blend" } };
        }
        q["name"] = m.value ("name", std::string (op == "copyPreset" ? p.value ("name", std::string()) + " copy" : "New rig")).substr (0, 32);
        q["scene"] = 0;
        q["id"] = newId();
        leavePreset();
        saveLoop (true);
        doc["presets"].push_back (q);
        current = (int) doc["presets"].size() - 1;
        doc["current"] = current;
        refreshEdited();
        scene = 0;
        applyPreset (true);
        loadLoop();
        applyScene (0, false);
        save();
        return stateJson();
    }
    if (op == "deletePreset")
    {
        if (doc["presets"].size() <= 1) { if (toast) toast ("KONSOLE NEEDS ONE PRESET"); return stateJson(); }
        { std::error_code ec; fs::remove (loopFile (doc["presets"][(size_t) current]), ec); }   // its loop goes with it
        leavePreset();
        doc["saved"].erase (mine().value ("id", std::string()));
        doc["presets"].erase (doc["presets"].begin() + current);
        current = std::min (current, (int) doc["presets"].size() - 1);
        doc["current"] = current;
        refreshEdited();
        scene = std::clamp (preset().value ("scene", 0), 0, kScenes - 1);
        applyPreset (true);
        loadLoop();
        applyScene (scene, false);
        save();
        return stateJson();
    }
    return {};
}
} // namespace ks::kon
