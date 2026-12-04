// Konsole (0.7.2): starting points for every block, named for the job. A preset sets only
// the controls it names; the rest go back to the block's defaults. Voiced for Kevin's two
// worlds: lush psych (Khruangbin, Glass Beams, BALTHVS, Yuuf) and post rock to post metal
// (Cult of Luna, Neurosis, Isis, EITS, Mogwai, Lost in Kyiv). Choices are their index.
#include "BlockPresets.h"

#include <cstring>
#include <map>
#include <string>

namespace ks::kon
{
namespace
{
using P = BlockPreset;
const std::map<std::string, std::vector<BlockPreset>>& table()
{
    static const std::map<std::string, std::vector<BlockPreset>> t {
        // ---- Dynamics ----
        { "optical", { P { "Khruangbin glue", { { "squeeze", 0.4f }, { "gain", 1 }, { "emph", 0.3f } } },
                       P { "Glassy sustain", { { "squeeze", 0.7f }, { "gain", 4 }, { "emph", 0.5f } } },
                       P { "Parallel squash", { { "squeeze", 0.85f }, { "gain", 5 }, { "mix", 0.5f } } },
                       P { "Gentle level", { { "squeeze", 0.25f }, { "gain", 0.5f }, { "emph", 0.2f } } } } },
        { "studio", { P { "Fuzz leveller", { { "input", 0.55f }, { "ratio", 0 }, { "attack", 0.3f }, { "release", 200 }, { "sclow", 120 } } },
                      P { "Chug control", { { "input", 0.6f }, { "ratio", 1 }, { "attack", 0.1f }, { "release", 120 }, { "sclow", 150 } } },
                      P { "All buttons in", { { "input", 0.7f }, { "ratio", 4 }, { "mix", 0.5f }, { "output", -2 } } },
                      P { "Clean snap", { { "input", 0.4f }, { "ratio", 0 }, { "attack", 0.5f }, { "release", 300 } } } } },
        { "gate", { P { "Tight chugs", { { "thresh", -50 }, { "release", 60 }, { "range", -80 } } },
                    P { "Wall stops", { { "thresh", -56 }, { "release", 140 } } },
                    P { "Hum hush", { { "thresh", -66 }, { "release", 400 }, { "range", -20 } } },
                    P { "Low and loose", { { "thresh", -60 }, { "release", 600 }, { "range", -40 } } } } },
        { "swell", { P { "Slow Gear", { { "rise", 0.7f }, { "curve", 1 } } },
                     P { "Violin", { { "rise", 0.35f }, { "curve", 1 }, { "sense", 0.7f } } },
                     P { "Ambient pads", { { "rise", 1.4f }, { "curve", 1 }, { "sense", 0.5f } } },
                     P { "Tidal", { { "rise", 2.2f }, { "curve", 2 } } } } },
        { "boost", { P { "Clean lift", { { "gain", 4 }, { "bright", 0.3f }, { "char", 0 } } },
                     P { "EP warmth", { { "gain", 8 }, { "bright", 0.4f }, { "char", 1 } } },
                     P { "Push the fuzz", { { "gain", 12 }, { "bright", 0.2f }, { "char", 0 } } },
                     P { "Solo", { { "gain", 6 }, { "bright", 0.55f }, { "char", 1 } } } } },
        { "hum", { P { "UK mains", { { "mains", 0 } } },
                   P { "US mains", { { "mains", 1 } } },
                   P { "Single coils under fuzz", { { "upto", 2 }, { "depth", 1 } } },
                   P { "Light touch", { { "upto", 0 }, { "depth", 0.5f } } } } },
        // ---- Drive ----
        { "screamer", { P { "Edge of breakup", { { "drive", 0.25f }, { "tone", 0.5f }, { "level", 1 } } },
                        P { "Mid push", { { "drive", 0.45f }, { "tone", 0.55f } } },
                        P { "Tight boost", { { "drive", 0.1f }, { "tone", 0.6f }, { "level", 3 } } },
                        P { "Lead", { { "drive", 0.75f }, { "tone", 0.5f }, { "level", -4.5f } } } } },
        { "klone", { P { "Transparent", { { "gain", 0.2f }, { "treble", 0.5f }, { "output", 1 } } },
                     P { "Grit", { { "gain", 0.5f }, { "treble", 0.45f }, { "output", -3.5f } } },
                     P { "Mogwai crunch", { { "gain", 0.75f }, { "treble", 0.4f }, { "output", -9.5f } } } } },
        { "rat", { P { "Thick", { { "dist", 0.55f }, { "filter", 0.45f } } },
                   P { "Lost in Kyiv", { { "dist", 0.75f }, { "filter", 0.35f } } },
                   P { "Fuzzy Rat", { { "dist", 1 }, { "filter", 0.55f }, { "volume", -1 } } },
                   P { "Light dirt", { { "dist", 0.25f }, { "filter", 0.3f }, { "volume", 5.5f } } } } },
        { "muff", { P { "Cult of Luna wall", { { "sustain", 0.8f }, { "tone", 0.45f }, { "mids", 1 }, { "tight", 1 }, { "variant", 1 } } },
                    P { "Russian green", { { "sustain", 0.7f }, { "tone", 0.5f }, { "mids", 0 }, { "variant", 1 } } },
                    P { "Ram's Head lead", { { "sustain", 0.75f }, { "tone", 0.6f }, { "mids", 2 }, { "variant", 0 } } },
                    P { "Dying battery", { { "sustain", 0.9f }, { "tone", 0.35f }, { "sputter", 0.8f } } },
                    P { "Low tuning", { { "sustain", 0.7f }, { "tone", 0.5f }, { "mids", 2 }, { "tight", 1 } } } } },
        { "face", { P { "Cleans up", { { "fuzz", 0.6f }, { "volume", 3 } } },
                    P { "Purple haze", { { "fuzz", 0.85f } } },
                    P { "Sputter", { { "fuzz", 1 }, { "bias", 0.15f } } } } },
        { "octfuzz", { P { "Ghost octave", { { "fuzz", 0.6f }, { "octave", 0.8f } } },
                       P { "Ripping lead", { { "fuzz", 0.9f }, { "octave", 1 } } },
                       P { "Subtle", { { "fuzz", 0.45f }, { "octave", 0.35f }, { "volume", 4 } } } } },
        // ---- Amp ----
        { "nam", { P { "Flat", {} },
                   P { "Scooped", { { "bass", 2 }, { "mid", -4 }, { "treble", 2 } } },
                   P { "Mid forward", { { "mid", 3 }, { "treble", -1 } } },
                   P { "Dark", { { "treble", -4 }, { "presence", -3 } } },
                   P { "Tight lows", { { "bass", -3 }, { "presence", 2 } } } } },
        { "amp", { P { "Blackface clean", { { "voice", 0 }, { "gain", 0.4f }, { "bass", 0.45f }, { "mid", 0.4f }, { "treble", 0.65f } } },
                   P { "Glass Beams sparkle", { { "voice", 0 }, { "gain", 0.3f }, { "bass", 0.4f }, { "treble", 0.75f }, { "presence", 0.6f } } },
                   P { "Plexi crunch", { { "voice", 1 }, { "gain", 0.55f }, { "mid", 0.6f } } },
                   P { "Post metal", { { "voice", 2 }, { "gain", 0.45f }, { "mid", 0.55f }, { "presence", 0.6f } } },
                   P { "Sludge", { { "voice", 2 }, { "gain", 0.6f }, { "bass", 0.65f }, { "mid", 0.4f }, { "sag", 0.7f } } } } },
        { "cab", { P { "1x12 open back", { { "size", 0 }, { "bright", 0.55f }, { "room", 0.15f } } },
                   P { "2x12", { { "size", 1 }, { "bright", 0.5f }, { "room", 0.1f } } },
                   P { "4x12 wall", { { "size", 2 }, { "bright", 0.4f }, { "room", 0.05f } } },
                   P { "Dark and roomy", { { "size", 1 }, { "bright", 0.25f }, { "room", 0.45f } } } } },
        // ---- Mod ----
        { "chorus", { P { "CE-2", { { "rate", 0.8f }, { "depth", 0.55f } } },
                      P { "Khruangbin", { { "rate", 0.6f }, { "depth", 0.7f }, { "mix", 0.45f }, { "tone", 0.4f } } },
                      P { "Seasick", { { "rate", 0.35f }, { "depth", 0.9f }, { "mix", 0.55f } } },
                      P { "Shimmer", { { "rate", 1.6f }, { "depth", 0.35f }, { "mix", 0.4f }, { "tone", 0.65f } } } } },
        { "vibe", { P { "Machine Gun", { { "speed", 2.2f }, { "intensity", 0.7f } } },
                    P { "Slow throb", { { "speed", 0.9f }, { "intensity", 0.85f } } },
                    P { "Spinning", { { "speed", 5.5f }, { "intensity", 0.6f } } },
                    P { "Warble", { { "mode", 1 }, { "speed", 3.5f }, { "intensity", 0.5f } } } } },
        { "phaser", { P { "Phase 90", { { "rate", 0.5f }, { "depth", 0.8f }, { "reso", 0.35f }, { "stages", 0 } } },
                      P { "Slow drift", { { "rate", 0.12f }, { "depth", 0.9f }, { "reso", 0.5f }, { "stages", 1 } } },
                      P { "Quarter pulse", { { "sync", 2 }, { "depth", 0.7f } } },
                      P { "Watery", { { "rate", 2.5f }, { "depth", 0.6f }, { "reso", 0.6f }, { "stages", 1 } } } } },
        { "trem", { P { "Surf", { { "rate", 6 }, { "depth", 0.55f }, { "mode", 0 } } },
                    P { "Harmonic", { { "rate", 4 }, { "depth", 0.7f }, { "mode", 1 } } },
                    P { "EITS pulse", { { "sync", 4 }, { "depth", 0.8f }, { "shape", 2 }, { "mode", 2 } } },
                    P { "Slow sway", { { "rate", 1.8f }, { "depth", 0.5f }, { "mode", 2 } } } } },
        { "vibrato", { P { "Glass Beams", { { "rate", 4.5f }, { "depth", 0.3f }, { "wow", 0.5f } } },
                       P { "Seasick tape", { { "rate", 1.2f }, { "depth", 0.45f }, { "wow", 0.7f } } },
                       P { "Classic", { { "rate", 5.5f }, { "depth", 0.35f }, { "wow", 0.1f } } } } },
        { "flanger", { P { "Mistress", { { "rate", 0.25f }, { "depth", 0.7f }, { "manual", 1.5f }, { "regen", 0.55f } } },
                       P { "Jet", { { "rate", 0.12f }, { "depth", 0.9f }, { "regen", 0.8f } } },
                       P { "Metallic", { { "rate", 0.4f }, { "depth", 0.5f }, { "manual", 4 }, { "regen", -0.7f } } },
                       P { "Subtle", { { "rate", 0.3f }, { "depth", 0.4f }, { "regen", 0.2f }, { "mix", 0.35f } } } } },
        { "rotary", { P { "Slow", { { "speed", 0 } } },
                      P { "Fast", { { "speed", 1 } } },
                      P { "Dirty Leslie", { { "speed", 0 }, { "drive", 0.6f } } } } },
        // ---- Filter ----
        { "envfilt", { P { "Mu-Tron funk", { { "sense", 0.6f }, { "range", 0.55f }, { "reso", 0.6f }, { "mode", 1 } } },
                       P { "Quack", { { "sense", 0.75f }, { "reso", 0.75f }, { "mode", 0 }, { "release", 120 } } },
                       P { "Down sweep", { { "dir", 1 }, { "sense", 0.6f }, { "reso", 0.5f } } },
                       P { "Gentle", { { "sense", 0.5f }, { "range", 0.65f }, { "reso", 0.4f }, { "mode", 0 }, { "release", 300 } } } } },
        { "wah", { P { "Cry Baby", { { "voice", 0 }, { "range", 1 } } },
                   P { "Vox", { { "voice", 1 }, { "range", 1 }, { "q", 0.45f } } },
                   P { "Fuzz friendly", { { "voice", 2 }, { "range", 0 }, { "q", 0.4f } } },
                   P { "Parked mid", { { "auto", 0 }, { "pos", 0.45f }, { "q", 0.55f } } } } },
        { "autowah", { P { "Eighth notes", { { "sync", 4 } } },
                       P { "Slow sweep", { { "sync", 1 }, { "range", 0.7f } } },
                       P { "Random steps", { { "shape", 2 }, { "sync", 4 }, { "q", 0.6f } } } } },
        { "eq", { P { "Tighten the lows", { { "lowcut", 90 }, { "mud", -3 } } },
                  P { "Fill the scoop", { { "mids", 4 }, { "midhz", 900 } } },
                  P { "Darker", { { "highcut", 6000 }, { "presence", -2 } } },
                  P { "Glass", { { "presence", 3 }, { "mud", -2 }, { "lowcut", 70 } } } } },
        // ---- Pitch ----
        { "sub", { P { "OC-2", { { "sub", 0.7f } } },
                   P { "Neurosis floor", { { "sub", 0.85f }, { "tone", 0.3f } } },
                   P { "Chord sub", { { "mode", 1 }, { "sub", 0.5f } } } } },
        { "octup", { P { "Sparkle", { { "up", 0.45f }, { "tone", 0.7f } } },
                     P { "Organ", { { "up", 0.8f }, { "dry", 0.7f } } },
                     P { "Synthy", { { "up", 1 }, { "dry", 0.3f }, { "tone", 0.5f } } } } },
        { "whammy", { P { "Octave dive", { { "interval", 4 }, { "dry", 0 } } },
                      P { "Harmony fifth", { { "interval", 3 }, { "dry", 0.35f } } },
                      P { "Two octave scream", { { "interval", 5 }, { "dry", 0 } } },
                      P { "Drop an octave", { { "interval", 0 }, { "dry", 0.35f } } } } },
        { "detune", { P { "Thicken", { { "cents", 9 }, { "mix", 0.45f } } },
                      P { "Wide wobble", { { "cents", 18 }, { "mix", 0.5f } } },
                      P { "Subtle", { { "cents", 5 }, { "mix", 0.35f } } } } },
        // ---- Delay ----
        { "tape", { P { "Space Echo", { { "time", 380 }, { "feedback", 0.45f }, { "heads", 1 } } },
                    P { "Khruangbin slap", { { "time", 120 }, { "feedback", 0.15f }, { "mix", 0.3f }, { "wow", 0.35f } } },
                    P { "Dub runaway", { { "time", 450 }, { "feedback", 0.85f }, { "mix", 0.4f }, { "age", 0.6f } } },
                    P { "Worn tape", { { "time", 520 }, { "feedback", 0.5f }, { "wow", 0.7f }, { "age", 0.8f }, { "hiss", 0.3f } } } } },
        { "analog", { P { "Memory Man", { { "time", 330 }, { "feedback", 0.45f }, { "mod", 0.4f } } },
                      P { "Slap", { { "time", 110 }, { "feedback", 0.12f }, { "mix", 0.3f }, { "mod", 0.1f } } },
                      P { "Dark trails", { { "time", 550 }, { "feedback", 0.7f }, { "mod", 0.5f } } } } },
        { "digital", { P { "EITS dotted eighth", { { "sync", 3 }, { "feedback", 0.45f }, { "mix", 0.4f }, { "duck", 0.3f } } },
                       P { "Quarter wash", { { "sync", 2 }, { "feedback", 0.6f }, { "tone", 0.6f }, { "mod", 0.3f } } },
                       P { "Clean slap", { { "sync", 0 }, { "time", 90 }, { "feedback", 0.1f }, { "mix", 0.3f }, { "duck", 0 } } },
                       P { "Nearly forever", { { "sync", 2 }, { "feedback", 0.95f }, { "mix", 0.4f }, { "duck", 0.5f }, { "tone", 0.55f } } } } },
        { "reverse", { P { "Backwards", { { "sync", 2 } } },
                       P { "Long swell", { { "sync", 1 }, { "feedback", 0.45f }, { "mix", 0.5f } } },
                       P { "Short", { { "sync", 4 }, { "mix", 0.35f } } } } },
        { "lofi", { P { "Broken cassette", { { "crush", 0.5f }, { "warble", 0.7f } } },
                    P { "Radio", { { "crush", 0.7f }, { "warble", 0.2f }, { "time", 300 } } },
                    P { "Lo-fi haze", { { "sync", 2 }, { "feedback", 0.6f }, { "mix", 0.4f }, { "warble", 0.5f } } } } },
        { "ksdelay", { P { "TimeLine dotted eighth", { { "type", 0 }, { "sync", 2 }, { "feedback", 0.42f }, { "mix", 0.38f } } },
                       P { "Bucket brigade", { { "type", 1 }, { "sync", 1 }, { "feedback", 0.5f }, { "mod", 0.35f } } },
                       P { "Ice", { { "type", 6 }, { "sync", 1 }, { "feedback", 0.5f }, { "mix", 0.35f }, { "ice", 0 } } },
                       P { "Swell echoes", { { "type", 7 }, { "sync", 1 }, { "feedback", 0.55f }, { "mix", 0.4f } } },
                       P { "Galaxy", { { "type", 11 }, { "sync", 4 }, { "feedback", 0.6f }, { "mix", 0.35f } } } } },
        // ---- Reverb ----
        { "spring", { P { "Fender drip", { { "dwell", 0.65f }, { "mix", 0.35f } } },
                      P { "Surf", { { "dwell", 0.85f }, { "mix", 0.45f }, { "tone", 0.6f } } },
                      P { "Subtle", { { "dwell", 0.4f }, { "mix", 0.2f } } },
                      P { "Long tank", { { "decay", 4 }, { "mix", 0.35f } } } } },
        { "plate", { P { "Bright plate", { { "decay", 2.4f }, { "pre", 12 }, { "damp", 0.2f } } },
                     P { "Long plate", { { "decay", 5 }, { "pre", 30 }, { "damp", 0.35f }, { "mix", 0.35f } } },
                     P { "Short and sweet", { { "decay", 1.2f }, { "pre", 20 }, { "mix", 0.25f } } } } },
        { "room", { P { "Small room", { { "size", 0.3f }, { "decay", 0.6f }, { "early", 0.55f }, { "mix", 0.2f } } },
                    P { "Live room", { { "size", 0.5f }, { "decay", 1 }, { "early", 0.6f }, { "mix", 0.22f } } },
                    P { "Big room", { { "size", 0.75f }, { "decay", 1.6f }, { "early", 0.45f }, { "mix", 0.3f } } } } },
        { "hall", { P { "Concert hall", { { "decay", 3.5f }, { "mix", 0.3f } } },
                    P { "Post rock cathedral", { { "decay", 9 }, { "size", 1 }, { "pre", 60 }, { "mix", 0.45f }, { "tone", 0.5f }, { "mod", 0.45f } } },
                    P { "Endless", { { "decay", 20 }, { "size", 1 }, { "pre", 40 }, { "mix", 0.5f }, { "tone", 0.45f }, { "low", 1.4f } } },
                    P { "Tempo pre-delay", { { "presync", 4 }, { "decay", 4 } } } } },
        { "cloud", { P { "Cloud", {} },
                     P { "Mist", { { "decay", 6 }, { "swell", 0.3f }, { "mix", 0.3f } } },
                     P { "Bloom", { { "decay", 15 }, { "swell", 0.85f }, { "mix", 0.5f } } },
                     P { "Oceans", { { "decay", 30 }, { "swell", 0.7f }, { "mix", 0.55f } } } } },
        { "shimmer", { P { "Heaven", {} },
                       P { "Subtle shine", { { "shimmer", 0.25f }, { "mix", 0.3f } } },
                       P { "Fifths", { { "interval", 1 }, { "shimmer", 0.45f } } },
                       P { "Stratosphere", { { "interval", 2 }, { "decay", 15 }, { "shimmer", 0.6f }, { "mix", 0.5f } } } } },
        { "ksreverb", { P { "BigSky hall", { { "type", 1 }, { "decay", 4 } } },
                        P { "Cloud", { { "type", 5 }, { "decay", 9 }, { "mix", 0.4f } } },
                        P { "Bloom", { { "type", 6 }, { "decay", 7 }, { "mix", 0.38f } } },
                        P { "Chorale", { { "type", 7 }, { "decay", 6 }, { "mix", 0.16f } } },
                        P { "Magneto", { { "type", 9 }, { "decay", 4 }, { "mix", 0.35f } } } } },
        // ---- Weird ----
        { "speckle", { P { "Mosaic shimmer", { { "effect", 0 }, { "pitch", 1 } } },
                       P { "Haze", { { "effect", 3 } } },
                       P { "Glide", { { "effect", 2 } } },
                       P { "Arp", { { "effect", 8 }, { "time", 6 } } },
                       P { "Tunnel", { { "effect", 4 }, { "space", 0.7f } } } } },
        { "bitrot", { P { "8-bit", { { "square", 0.6f }, { "corrupt", 0.3f } } },
                      P { "Sub synth", { { "sub", 0.7f }, { "square", 0.3f }, { "osc", 0.2f }, { "corrupt", 0.1f } } },
                      P { "Broken", { { "corrupt", 0.8f } } } } },
        { "gloss", { P { "Warm pad", {} },
                     P { "Organ swell", { { "voice", 1 }, { "plays", 2 } } },
                     P { "Choir", { { "voice", 2 }, { "plays", 1 }, { "swell", 1500 }, { "bright", 1200 } } },
                     P { "Strings", { { "voice", 0 }, { "plays", 3 }, { "swell", 1200 }, { "spread", 0.8f }, { "ring", 1 } } } } },
        { "freeze", { P { "Hold", {} },
                      P { "Drone bed", { { "level", 0.5f }, { "fadein", 1 }, { "fadeout", 4 } } },
                      P { "Instant", { { "fadein", 0.02f }, { "fadeout", 0.3f } } } } },
    };
    return t;
}
} // namespace

const std::vector<BlockPreset>& blockPresets (const std::string& type)
{
    static const std::vector<BlockPreset> none;
    const auto& t = table();
    const auto it = t.find (type);
    return it == t.end() ? none : it->second;
}

std::vector<float> presetValues (const BlockDef& d, const BlockPreset& p)
{
    std::vector<float> v;
    for (const auto& q : d.params) v.push_back (q.def);
    for (const auto& [id, val] : p.set)
        for (size_t i = 0; i < d.params.size(); ++i)
            if (std::strcmp (d.params[i].id, id) == 0) v[i] = std::clamp (val, d.params[i].min, d.params[i].max);
    return v;
}
} // namespace ks::kon
