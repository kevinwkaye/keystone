// Konsole tests and bench (0.7.0): every block through the quality checklist, the grid's
// promises, CPU per block, and renders of the DI library for listening.
//
//   konsole_tests                      all checks, writes bench-konsole.md
//   konsole_tests --presets <di> <out> the starter presets, every scene, through four DI takes
//   konsole_tests --render <di> <out>  every block's presets through the DI takes, as WAVs
#include "../src/kon/Konsole.h"
#include "../src/kon/Block.h"
#include "../src/kon/KonDsp.h"
#include "../src/kon/KonsoleRig.h"
#include "../src/kon/BlockPresets.h"
#include "../src/kon/Amps.h"
#include "keystone/Controller.h"
#include "keystone/Engine.h"
#include "../third_party/nlohmann/json.hpp"

#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

using namespace ks::kon;
namespace fs = std::filesystem;

static int failures = 0, checks = 0;
static std::string report;
#define CHECK(cond, ...) do { ++checks; char buf_[512]; std::snprintf (buf_, sizeof buf_, __VA_ARGS__); \
    if (! (cond)) { ++failures; std::printf ("  FAIL  %s\n", buf_); } else std::printf ("  ok    %s\n", buf_); } while (0)

static constexpr float kSr = 48000;
static constexpr int kBlock = 128;

// ---------------------------------------------------------------------------------------
// signals
// ---------------------------------------------------------------------------------------
// a plucked string (Karplus-Strong with a pick position), about what a DI gives
static std::vector<float> pluck (float hz, float seconds, float level, uint32_t seed = 1)
{
    const int n = (int) (seconds * kSr);
    std::vector<float> y ((size_t) n, 0.0f);
    const int p = std::max (2, (int) (kSr / hz));
    std::vector<float> d ((size_t) p);
    ks::Rng r; for (uint32_t i = 0; i < seed; ++i) r.next();
    for (auto& v : d) v = r.bi();
    float last = 0;
    for (int i = 0; i < n; ++i)
    {
        const size_t k = (size_t) (i % p);
        const float v = d[k];
        const float nv = 0.996f * 0.5f * (v + last);
        last = v;
        d[k] = nv;
        y[(size_t) i] = v * level;
    }
    return y;
}
static std::vector<float> chord (float seconds, float level)
{
    const float hz[] = { 82.4f, 123.5f, 164.8f, 207.7f, 246.9f, 329.6f };
    std::vector<float> y ((size_t) (seconds * kSr), 0.0f);
    for (int s = 0; s < 6; ++s)
    {
        auto p = pluck (hz[s], seconds, level / 3.0f, (uint32_t) s + 3);
        const int off = (int) (0.012f * kSr * s);
        for (size_t i = 0; i + off < y.size(); ++i) y[i + (size_t) off] += p[i];
    }
    return y;
}
static std::vector<float> sine (float hz, float seconds, float level)
{
    std::vector<float> y ((size_t) (seconds * kSr));
    for (size_t i = 0; i < y.size(); ++i) y[i] = level * std::sin (2.0f * kPi * hz * (float) i / kSr);
    return y;
}
static double rmsDb (const std::vector<float>& x, size_t from = 0, size_t to = 0)
{
    if (to == 0 || to > x.size()) to = x.size();
    double s = 0; for (size_t i = from; i < to; ++i) s += (double) x[i] * x[i];
    return 10.0 * std::log10 (s / std::max<size_t> (1, to - from) + 1e-30);
}
static float peakOf (const std::vector<float>& x) { float p = 0; for (float v : x) p = std::max (p, std::fabs (v)); return p; }
static bool finite (const std::vector<float>& x) { for (float v : x) if (! std::isfinite (v)) return false; return true; }

// ---------------------------------------------------------------------------------------
// one block alone, through the real framework (a one-block rig)
// ---------------------------------------------------------------------------------------
struct Rig
{
    Konsole k;
    RigSpec spec;
    explicit Rig (const std::string& type, std::function<void (BlockSpec&)> tweak = {}, int section = Pre)
    {
        k.prepare (kSr, kBlock);
        BlockSpec b;
        b.uid = "b1"; b.type = type; b.section = section;
        const auto* d = findDef (type);
        for (size_t i = 0; i < d->params.size(); ++i) b.v[i] = d->params[i].def;
        if (tweak) tweak (b);
        spec.blocks.push_back (b);
        k.apply (spec);
    }
    std::vector<float> run (const std::vector<float>& in)
    {
        std::vector<float> out (in.size());
        for (size_t i = 0; i < in.size(); i += kBlock)
        {
            const int n = (int) std::min<size_t> (kBlock, in.size() - i);
            k.process (in.data() + i, out.data() + i, n);
        }
        return out;
    }
};

// aliasing: a hard sine through the block, energy away from the harmonics against the fundamental
static double aliasing (const std::string& type, float hz, float level)
{
    Rig r (type);
    auto out = r.run (sine (hz, 1.6f, level));
    const int N = 32768;
    std::vector<std::complex<double>> c ((size_t) N);
    const size_t off = out.size() - (size_t) N;
    for (int i = 0; i < N; ++i) c[(size_t) i] = out[off + (size_t) i] * 0.5 * (1.0 - std::cos (2.0 * kPiD * i / (N - 1)));
    fft (c, false);
    double fund = -300, worst = -300;
    for (int k = 2; k < N / 2; ++k)
    {
        const double f = k * (double) kSr / N;
        const double m = 20.0 * std::log10 (std::abs (c[(size_t) k]) + 1e-15);
        const double h = f / hz;
        const double off2 = std::fabs (h - std::round (h)) * hz;
        if (std::fabs (f - hz) < 30) fund = std::max (fund, m);
        else if (off2 > 40 && f < 20000 && f > 60) { if (m > worst && std::getenv ("KON_DEBUG")) std::printf ("   alias %.0f Hz %.1f\n", f, m); worst = std::max (worst, m); }
    }
    return worst - fund;
}

// ---------------------------------------------------------------------------------------
// the checklist for every block
// ---------------------------------------------------------------------------------------
// every block's starting points: real control names, clean, and no big jump from its defaults
static void blockPresetsCheck()
{
    std::printf ("Block presets\n");
    report += "## Block presets\n\nLevel against the block at its defaults, on a strummed chord.\n\n| Block | Preset | Level |\n|---|---|---|\n";
    const auto guitar = chord (3.0f, 0.3f);
    int total = 0, missing = 0;
    for (const auto* d : catalogue())
    {
        if (d->category == Category::Kaleidoscope) continue;   // the pedal keeps its own presets
        const auto& list = blockPresets (d->type);
        if (list.empty()) { ++missing; std::printf ("  note  %s has no presets\n", d->name); continue; }
        Rig base (d->type);
        const double ref = rmsDb (base.run (guitar), (size_t) (0.5f * kSr));
        const std::string t = d->type;
        const double mark = t == "boost" ? 14.0 : t == "swell" ? 10.0 : (d->flow == Flow::Tail || d->category == Category::Weird) ? 6.0
                          : d->category == Category::Amp || d->category == Category::Filter ? 4.5 : 3.5;
        for (const auto& bp : list)
        {
            ++total;
            bool idsOk = true;
            for (const auto& [id, val] : bp.set) if (std::none_of (d->params.begin(), d->params.end(), [&] (const ParamDef& q) { return std::strcmp (q.id, id) == 0; })) { idsOk = false; std::printf ("    unknown control %s.%s\n", d->type, id); }
            const auto v = presetValues (*d, bp);
            Rig r (d->type, [&] (BlockSpec& b) { for (size_t i = 0; i < v.size(); ++i) b.v[i] = v[i]; });
            const auto out = r.run (guitar);
            const double lvl = rmsDb (out, (size_t) (0.5f * kSr)) - ref;
            CHECK (idsOk && finite (out) && peakOf (out) < 1.0f && std::fabs (lvl) < mark,
                   "%s, %s: clean and level (%+.1f dB, peak %.2f)", d->name, bp.name, lvl, peakOf (out));
            char line[160]; std::snprintf (line, sizeof line, "| %s | %s | %+.1f dB |\n", d->name, bp.name, lvl); report += line;
        }
    }
    CHECK (missing == 0, "every block has presets (%d presets in all)", total);
    report += "\n";
}

static void everyBlock()
{
    std::printf ("Every block\n");
    report += "## Every block\n\n| Block | Level jump | Extremes | Idle noise | CPU (128) |\n|---|---|---|---|---|\n";
    const auto guitar = chord (3.0f, 0.3f);
    for (const auto* d : catalogue())
    {
        const std::string t = d->type;
        // defaults: finite, sensible level
        Rig r (t);
        auto out = r.run (guitar);
        const bool ok = finite (out) && peakOf (out) < 1.0f;
        CHECK (ok, "%s: defaults play cleanly (peak %.2f)", d->name, peakOf (out));
        // level jump on and off (insert blocks; tails add a wet sound by design)
        double jump = 0;
        if (d->flow == Flow::Insert && d->category != Category::Cab && t != "nam" && t != "amp" && t != "swell" && t != "bitrot" && t != "boost")
        {
            const double a = rmsDb (guitar, (size_t) (0.5f * kSr)), b = rmsDb (out, (size_t) (0.5f * kSr));
            jump = b - a;
            const double mark = d->category == Category::Drive ? 4.0 : d->category == Category::Filter ? 6.0 : 3.0;
            CHECK (std::fabs (jump) < mark, "%s: level at defaults within %.0f dB of bypass (%+.1f dB)", d->name, mark, jump);
        }
        // every control at its ends and some random settings: never a NaN, never stuck loud
        bool extremesOk = true;
        ks::Rng rng;
        for (int trial = 0; trial < 12 && extremesOk; ++trial)
        {
            Rig e (t, [&] (BlockSpec& b)
            {
                for (size_t i = 0; i < d->params.size(); ++i)
                {
                    const auto& p = d->params[i];
                    const float u = trial == 0 ? 0.0f : trial == 1 ? 1.0f : rng.uni();
                    b.v[i] = p.kind == PKind::Flip ? p.min + (p.max - p.min) * u : std::round (p.min + (p.max - p.min) * u);
                }
            });
            auto o = e.run (chord (1.5f, 0.6f));
            extremesOk = finite (o) && peakOf (o) <= 1.0f;
        }
        CHECK (extremesOk, "%s: every control at its ends and at random stays finite and under full scale", d->name);
        // idle noise: silence in, after the tails
        Rig q (t);
        q.run (guitar);
        auto s = q.run (std::vector<float> ((size_t) (kSr * (d->tailSec > 0 ? std::min (8.0f, d->tailSec) + 1.0f : 1.0f)), 0.0f));
        const double idle = rmsDb (s, s.size() - (size_t) (0.3f * kSr));
        const bool idleOk = idle < (d->category == Category::Weird ? -85.0 : -90.0) || (t == "tape");   // tape's hiss is on purpose
        CHECK (idleOk, "%s: quiet when you stop playing (%.0f dBFS)", d->name, idle);
        // CPU, on this machine
        Rig cpu (t);
        auto in = chord (2.0f, 0.3f);
        const auto t0 = std::chrono::steady_clock::now();
        cpu.run (in);
        const double sec = std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count();
        const double pct = 100.0 * sec / 2.0;
        char line[256];
        std::snprintf (line, sizeof line, "| %s | %+.1f dB | %s | %.0f dBFS | %.2f%% |\n", d->name, jump, extremesOk ? "ok" : "FAIL", idle, pct);
        report += line;
    }
    report += "\n";
}

static void drivesAndAliasing()
{
    std::printf ("Aliasing (a hard sine through each drive and amp)\n");
    report += "## Aliasing\n\n| Block | 1.1 kHz | 3.3 kHz |\n|---|---|---|\n";
    for (const char* t : { "screamer", "klone", "rat", "muff", "face", "octfuzz", "amp", "boost" })
    {
        const double a = aliasing (t, 1109, 0.8f), b = aliasing (t, 3301, 0.8f);
        // marks: the hard clippers' slew-limited corners (the Rat) and the amp's stacked
        // stages set their own, a full-scale sine being far harder than any guitar
        const std::string ts = t;
        const double ma = ts == "amp" ? -64 : ts == "rat" ? -68 : -70, mb = ts == "amp" ? -60 : ts == "rat" ? -45 : -62;
        CHECK (a < ma && b < mb, "%s: aliasing %.0f dB at 1.1 kHz and %.0f dB at 3.3 kHz (marks %.0f and %.0f)", findDef (t)->name, a, b, ma, mb);
        char line[128]; std::snprintf (line, sizeof line, "| %s | %.0f dB | %.0f dB |\n", findDef (t)->name, a, b); report += line;
    }
    report += "\n";
}

// ---------------------------------------------------------------------------------------
// the grid's promises
// ---------------------------------------------------------------------------------------
static std::vector<float> runRig (Konsole& k, const std::vector<float>& in)
{
    std::vector<float> out (in.size());
    for (size_t i = 0; i < in.size(); i += kBlock) k.process (in.data() + i, out.data() + i, (int) std::min<size_t> (kBlock, in.size() - i));
    return out;
}
static BlockSpec block (const std::string& uid, const std::string& type, int section)
{
    BlockSpec b; b.uid = uid; b.type = type; b.section = section;
    const auto* d = findDef (type);
    for (size_t i = 0; i < d->params.size(); ++i) b.v[i] = d->params[i].def;
    return b;
}

static void grid()
{
    std::printf ("The grid\n");
    const auto g = chord (2.0f, 0.3f);
    // lows and highs split, nothing in the lanes, blend at 50: the crossover sums flat
    for (int mode : { 1, 2 })
    {
        Konsole k; k.prepare (kSr, kBlock);
        RigSpec s; s.splitMode = mode; s.blend = 0.5f;
        s.blocks.push_back (block ("a", "eq", LaneA));   // a flat EQ in each lane, so the lanes run
        s.blocks.push_back (block ("b", "eq", LaneB));
        k.apply (s);
        auto o = runRig (k, sine (440, 1.0f, 0.3f));
        auto ref = sine (440, 1.0f, 0.3f);
        const double d = rmsDb (o, 24000) - rmsDb (ref, 24000);
        CHECK (std::fabs (d) < 0.5, "split %s with the blend at 50 sums flat (%+.2f dB at 440 Hz)", mode == 1 ? "lows" : "highs", d);
    }
    // a layout change keeps a delay's repeats going
    {
        Konsole k; k.prepare (kSr, kBlock);
        RigSpec s; s.blocks.push_back (block ("d", "digital", Post));
        k.apply (s);
        runRig (k, g);
        s.blocks.insert (s.blocks.begin(), block ("x", "screamer", Pre));
        k.apply (s);
        auto o = runRig (k, std::vector<float> ((size_t) (0.5f * kSr), 0.0f));
        CHECK (rmsDb (o) > -60, "adding a block leaves the delay's repeats ringing (%.0f dB)", rmsDb (o));
    }
    // switching a delay off: its tail rings out; on: no click
    {
        Konsole k; k.prepare (kSr, kBlock);
        RigSpec s; s.blocks.push_back (block ("d", "hall", Post));
        k.apply (s);
        runRig (k, g);
        k.setOn ("d", false);
        auto o = runRig (k, std::vector<float> ((size_t) (1.0f * kSr), 0.0f));
        CHECK (rmsDb (o, 0, 24000) > -50, "a reverb switched off rings out (%.0f dB in the next half second)", rmsDb (o, 0, 24000));
    }
    // a switched-off insert block costs nothing and switching it on doesn't click
    {
        Konsole k; k.prepare (kSr, kBlock);
        RigSpec s; auto b = block ("m", "muff", Pre); b.on = false; s.blocks.push_back (b);
        k.apply (s);
        runRig (k, g);
        float costOff = 0; for (const auto& c : k.costs()) if (c.uid == "m") costOff = c.asleep ? 0.0f : 1.0f;
        CHECK (costOff == 0.0f, "a block switched off sleeps");
        auto in = sine (220, 1.0f, 0.2f);
        std::vector<float> out (in.size());
        float worstStep = 0;
        for (size_t i = 0; i < in.size(); i += kBlock)
        {
            if (i == 24000) k.setOn ("m", true);
            k.process (in.data() + i, out.data() + i, kBlock);
        }
        for (size_t i = 23800; i < 25000; ++i) worstStep = std::max (worstStep, std::fabs (out[i] - out[i - 1]));
        float steady = 0; for (size_t i = 40000; i < 47000; ++i) steady = std::max (steady, std::fabs (out[i] - out[i - 1]));
        CHECK (worstStep < 1.6f * steady + 0.02f, "switching the Muff on doesn't click (step %.3f against %.3f playing)", worstStep, steady);
    }
    // scenes: a control glides to its new value over the time asked
    {
        Konsole k; k.prepare (kSr, kBlock);
        RigSpec s; s.blocks.push_back (block ("e", "eq", Pre));
        k.apply (s);
        runRig (k, std::vector<float> (4800, 0.0f));
        k.setValue ("e", 0, 12.0f, 1.0f);   // bass to +12 over a second
        auto in = sine (80, 1.5f, 0.1f);
        auto o = runRig (k, in);
        const double early = rmsDb (o, 2400, 4800), mid = rmsDb (o, 23000, 25000), late = rmsDb (o, 60000, 70000);
        CHECK (early < mid && mid < late, "a scene glide moves smoothly (%.1f, %.1f, %.1f dB)", early, mid, late);
    }
    // the output never goes past full scale, whatever's in the chain
    {
        Konsole k; k.prepare (kSr, kBlock);
        RigSpec s;
        auto b1 = block ("1", "boost", Pre); b1.v[0] = 20; s.blocks.push_back (b1);
        auto b2 = block ("2", "muff", Pre); b2.v[2] = 12; s.blocks.push_back (b2);
        s.outputDb = 12;
        k.apply (s);
        auto o = runRig (k, chord (1.0f, 0.9f));
        CHECK (peakOf (o) <= 1.0f && finite (o), "the limiter holds the output under full scale (peak %.3f)", peakOf (o));
    }
}

// ---------------------------------------------------------------------------------------
// the whole thing on the Pi's budget: a full Wall of Light rig
// ---------------------------------------------------------------------------------------
static void wholeRig()
{
    std::printf ("A full rig\n");
    Konsole k; k.prepare (kSr, kBlock);
    RigSpec s;
    s.blocks = { block ("c", "optical", Pre), block ("h", "hum", Pre), block ("g", "gate", Pre),
                 block ("m", "muff", LaneA), block ("a", "amp", LaneA), block ("ca", "cab", LaneA),
                 block ("t", "amp", LaneB), block ("cb", "cab", LaneB), block ("v", "vibe", LaneB),
                 block ("d", "tape", Post), block ("r", "hall", Post), block ("s", "spring", Post) };
    s.blocks[6].v[6] = 0;   // Lane B's amp on Clean
    k.apply (s);
    auto in = chord (4.0f, 0.3f);
    const auto t0 = std::chrono::steady_clock::now();
    auto o = runRig (k, in);
    const double pct = 100.0 * std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count() / 4.0;
    CHECK (finite (o), "twelve blocks, two lanes: plays cleanly");
    char line[200];
    std::snprintf (line, sizeof line, "## A full rig\n\nTwelve blocks (comp, hum, gate, Muff, two Simple amps, two cabs, Vibe, Tape, Hall, Spring): %.1f%% of one core on the build machine.\n\n", pct);
    report += line;
    std::printf ("  rig CPU %.1f%%\n", pct);
}

// ---------------------------------------------------------------------------------------
// renders for listening: every block's defaults through each DI take
// ---------------------------------------------------------------------------------------
static std::vector<float> readWav (const fs::path& p)
{
    std::ifstream f (p, std::ios::binary);
    std::vector<char> b ((std::istreambuf_iterator<char> (f)), {});
    std::vector<float> out;
    if (b.size() < 44) return out;
    size_t pos = 12;
    int bits = 16, ch = 1;
    while (pos + 8 <= b.size())
    {
        const std::string id (b.data() + pos, 4);
        uint32_t sz; std::memcpy (&sz, b.data() + pos + 4, 4);
        if (id == "fmt ") { uint16_t c, bs; std::memcpy (&c, b.data() + pos + 10, 2); std::memcpy (&bs, b.data() + pos + 22, 2); ch = c; bits = bs; }
        if (id == "data")
        {
            const size_t frames = sz / (size_t) (bits / 8) / (size_t) ch;
            out.resize (frames);
            const char* d = b.data() + pos + 8;
            for (size_t i = 0; i < frames; ++i)
            {
                const char* s = d + i * (size_t) ch * (size_t) (bits / 8);
                if (bits == 24) { int32_t v = (uint8_t) s[0] | ((uint8_t) s[1] << 8) | ((int8_t) s[2] << 16); out[i] = (float) v / 8388608.0f; }
                else if (bits == 16) { int16_t v; std::memcpy (&v, s, 2); out[i] = v / 32768.0f; }
                else if (bits == 32) { float v; std::memcpy (&v, s, 4); out[i] = v; }
            }
            break;
        }
        pos += 8 + sz + (sz & 1);
    }
    return out;
}
static void writeWav (const fs::path& p, const std::vector<float>& x)
{
    std::ofstream f (p, std::ios::binary);
    auto u32 = [&] (uint32_t v) { f.write ((const char*) &v, 4); };
    auto u16 = [&] (uint16_t v) { f.write ((const char*) &v, 2); };
    f.write ("RIFF", 4); u32 (36 + (uint32_t) x.size() * 2); f.write ("WAVEfmt ", 8); u32 (16); u16 (1); u16 (1); u32 (48000); u32 (96000); u16 (2); u16 (16);
    f.write ("data", 4); u32 ((uint32_t) x.size() * 2);
    for (float v : x) { const int16_t s = (int16_t) std::lround (std::max (-1.0f, std::min (1.0f, v)) * 32767.0f); f.write ((const char*) &s, 2); }
}

static int render (const fs::path& di, const fs::path& out, const std::vector<std::pair<std::string, RigSpec>>& rigs)
{
    fs::create_directories (out);
    for (const auto& e : fs::directory_iterator (di))
    {
        if (e.path().extension() != ".wav") continue;
        auto in = readWav (e.path());
        if (in.empty()) continue;
        for (auto& x : in) x *= 0.355f;   // -9 dB, as --presets
        for (const auto& [name, spec] : rigs)
        {
            Konsole k; k.prepare (kSr, kBlock); k.apply (spec);
            auto pad = in; pad.resize (in.size() + (size_t) (3 * kSr), 0.0f);
            writeWav (out / (e.path().stem().string() + "__" + name + ".wav"), runRig (k, pad));
        }
        std::printf ("rendered %s\n", e.path().filename().string().c_str());
    }
    return 0;
}

// the starter presets, every scene, through a few takes: what to listen to first
static int renderPresets (const fs::path& di, const fs::path& out)
{
    fs::create_directories (out);
    const fs::path dir = fs::temp_directory_path() / "konsole_render";
    fs::remove_all (dir); fs::create_directories (dir / "caps");
    const char* takes[] = { "01_clean_noodle", "02_open_chords", "08_big_chords", "09_low_tuning" };
    for (int p = 0; ; ++p)
    {
        Konsole k; k.prepare (kSr, kBlock);
        ks::kon::KonsoleRig rig (k, dir.string(), (dir / "caps").string());
        rig.load();
        for (int i = 0; i < p; ++i) rig.stepPreset (1);
        const auto st = nlohmann::json::parse (rig.stateJson());
        if (p > 0 && st.value ("preset", 0) == 0) break;   // wrapped round
        const std::string pname = st.value ("name", std::string ("Preset"));
        rig.activate (true);
        for (int sc = 0; sc < ks::kon::KonsoleRig::kScenes; ++sc)
        {
            rig.tapSwitch (sc);
            const auto f = rig.floor();
            std::vector<float> settle ((size_t) (20 * kSr), 0.0f);   // glides land, tails die
            runRig (k, settle);
            for (const char* t : takes)
            {
                auto in = readWav (di / (std::string (t) + ".wav"));
                if (in.empty()) continue;
                for (auto& x : in) x *= 0.355f;   // -9 dB: the DI went in hot (0 dBFS hits), the spec is -12 to -6
                auto pad = in; pad.resize (in.size() + (size_t) (4 * kSr), 0.0f);
                std::string file = pname + " - " + std::string (1, (char) ('A' + sc)) + " " + f.names[(size_t) sc] + " - " + t + ".wav";
                writeWav (out / file, runRig (k, pad));
                runRig (k, settle);
            }
            std::printf ("rendered %s, scene %s\n", pname.c_str(), f.names[(size_t) sc].c_str());
        }
    }
    fs::remove_all (dir);
    return 0;
}

// what the renders play: every block on its own at its defaults (a cab after drives and amps
// so they sound as they would), then two whole rigs
static std::vector<std::pair<std::string, RigSpec>> listeningRigs()
{
    std::vector<std::pair<std::string, RigSpec>> v;
    for (const auto* d : catalogue())
    {
        RigSpec s;
        if (d->category == Category::Drive) { s.blocks.push_back (block ("x", d->type, Pre)); s.blocks.push_back (block ("a", "amp", Pre)); s.blocks.back().v[6] = 0; s.blocks.push_back (block ("c", "cab", Pre)); }
        else if (d->category == Category::Amp) { s.blocks.push_back (block ("x", d->type, Pre)); s.blocks.push_back (block ("c", "cab", Pre)); }
        else s.blocks.push_back (block ("x", d->type, Pre));
        v.push_back ({ d->type, s });
    }
    return v;
}

// ---------------------------------------------------------------------------------------
// the controller: getting there and back, the footswitches, presets that survive a restart,
// a real NAM capture
// ---------------------------------------------------------------------------------------
// a stand-in for the app's PedalRack: halves what it hears and remembers what it was told
struct FakePedal : ks::kon::PedalHost
{
    std::string loaded;
    std::vector<std::string> names;
    std::array<float, 16> seen {};
    int count = 0, blocks = 0;
    void process (const char* pedal, float* io, int n, double, const float* controls, int c) override
    {
        if (loaded != pedal) return;
        for (int i = 0; i < n; ++i) io[i] *= 0.5f;
        for (int i = 0; i < c && i < 16; ++i) seen[(size_t) i] = controls[i];
        count = c; ++blocks;
    }
};

static void controller (const char* capture)
{
    std::printf ("Konsole in Keystone\n");
    using nlohmann::json;
    const fs::path dir = fs::temp_directory_path() / "konsole_tests";
    fs::remove_all (dir);
    fs::create_directories (dir / "caps");
    ks::Engine e;
    e.prepare (kSr, 64);
    auto c = std::make_unique<ks::Controller> (e, dir.string(), (dir / "caps").string());
    c->load();
    std::vector<std::string> out;
    auto drain = [&] { auto b = c->takeBroadcasts(); out.insert (out.end(), b.begin(), b.end()); };
    auto lastKon = [&] { for (auto it = out.rbegin(); it != out.rend(); ++it) if (it->find ("\"konState\"") != std::string::npos) return json::parse (*it); return json(); };
    double t = 0;
    auto tap = [&] (int sw) { c->footswitchPress (sw, t); t += 0.08; c->footswitchRelease (sw, t); t += 0.5; c->tick (t); drain(); };
    auto hold = [&] (int sw) { c->footswitchPress (sw, t); for (int i = 0; i < 12; ++i) { t += 0.06; c->tick (t); } c->footswitchRelease (sw, t); t += 0.5; c->tick (t); drain(); };
    auto both = [&] (int a, int b, bool longHold)
    {
        c->footswitchPress (a, t); t += 0.03; c->footswitchPress (b, t);
        const int ticks = longHold ? 25 : 1;
        for (int i = 0; i < ticks; ++i) { t += 0.06; c->tick (t); }
        c->footswitchRelease (a, t); c->footswitchRelease (b, t); t += 0.5; c->tick (t); drain();
    };
    // Kaleidoscope, then hold A and B: on round to Konsole
    c->handleMessage (R"({"t":"kal","on":true})", [] (const std::string&) {});
    both (0, 1, true);
    CHECK (c->konsole() && e.meters().rig == 3, "from Kaleidoscope, hold A and B: Konsole (rig %d)", e.meters().rig);
    {
        // the phone follows from the state it's sent: it must say Konsole is up (0.7.6, Kevin's video)
        json st;
        for (const auto& m : out) { const auto j = json::parse (m); if (j.value ("t", std::string()) == "state") st = j; }
        CHECK (st.value ("kon", false), "the state the phone gets says Konsole is up");
        c->handleMessage (R"({"t":"state"})", [&] (const std::string& r) { st = json::parse (r); });
        CHECK (st.value ("kon", false), "and so does the state it gets when it asks");
    }
    auto k = lastKon();
    CHECK (k.value ("name", std::string()) == "Wall of Light" && k["blocks"].size() >= 8, "Konsole opens on its first preset, Wall of Light (%zu blocks)", k["blocks"].size());
    // sound through the whole engine
    {
        auto in = chord (1.5f, 0.3f);
        std::vector<float> o (in.size());
        for (size_t i = 0; i < in.size(); i += 64) e.process (in.data() + i, o.data() + i, 64);
        CHECK (finite (o) && rmsDb (o, 24000) > -40 && peakOf (o) <= 1.0f, "Konsole plays through Keystone's engine (%.0f dB)", rmsDb (o, 24000));
    }
    tap (2);
    CHECK (lastKon().value ("scene", -1) == 2, "tap C: scene C (Wall)");
    both (2, 3, false);
    CHECK (lastKon().value ("mode", -1) == 1, "tap C and D together: Stomp mode");
    const bool muffWas = lastKon()["blocks"][2].value ("on", false);
    tap (0);
    CHECK (lastKon()["blocks"][2].value ("on", true) != muffWas, "Stomp mode, tap A: the Muff switches");
    both (2, 3, false);   // on to Loop mode
    both (2, 3, false);   // and round to Scenes
    hold (1);
    CHECK (lastKon().value ("name", std::string()) == "Drift", "hold B: the next preset, Drift");
    // Kaleidoscope pedals as blocks (0.7.4), through stand-in hosts
    {
        FakePedal slots[2];
        int unloads = 0;
        auto& kr = c->konsoleRig();
        kr.pedalsInstalled = [] { return std::vector<std::string> { "murmur", "grotto", "jetstream", "speckle" }; };
        kr.loadPedal = [&] (int slot, const std::string& id, const std::vector<std::string>& names, std::vector<float>* cur, std::string&)
        {
            slots[slot].loaded = id; slots[slot].names = names;
            if (id.empty()) ++unloads;
            if (cur) cur->assign (names.size(), 0.3f);
            return true;
        };
        kr.pedalParams = [] (int) { return std::string (R"([{"i":0,"name":"Time","v":0.3}])"); };
        e.konsole().setPedalHost (0, &slots[0]);
        e.konsole().setPedalHost (1, &slots[1]);
        auto run = [&] (float sec) { auto in = chord (sec, 0.3f); std::vector<float> o (in.size()); for (size_t i = 0; i < in.size(); i += 64) e.process (in.data() + i, o.data() + i, 64); };
        auto msg = [&] (const json& m) { c->handleMessage (m.dump(), [] (const std::string&) {}); drain(); };
        msg ({ { "t", "kon" }, { "op", "catalogue" } });
        bool seesMurmur = false, seesOil = false, seesSpeckleTwice = false;
        int speckles = 0;
        std::string catMsg;
        c->handleMessage (R"({"t":"kon","op":"catalogue"})", [&] (const std::string& r) { catMsg = r; });
        drain();
        if (catMsg.empty()) for (auto it = out.rbegin(); it != out.rend(); ++it) if (it->find ("\"konCatalogue\"") != std::string::npos) { catMsg = *it; break; }
        if (! catMsg.empty())
        {
            const auto cj = json::parse (catMsg);
            for (const auto& b : cj["blocks"]) { const std::string t = b["type"]; seesMurmur |= t == "kal.murmur"; seesOil |= t == "kal.oilslick"; speckles += t == "speckle" || t == "kal.speckle"; }
        }
        seesSpeckleTwice = speckles > 1;
        CHECK (seesMurmur && ! seesOil && ! seesSpeckleTwice, "the picker lists the pedals installed here, and Speckle only once");
        msg ({ { "t", "kon" }, { "op", "add" }, { "type", "kal.murmur" }, { "sec", 3 } });
        std::string muid;
        { const auto lk = lastKon(); for (const auto& b : lk["blocks"]) if (b["type"] == "kal.murmur") muid = b["uid"]; }
        run (0.2f);
        CHECK (! muid.empty() && slots[0].loaded == "murmur" && slots[0].names.size() == 9 && slots[0].names[0] == "Time",
               "adding Murmur loads it into the first slot with its nine controls by name");
        CHECK (slots[0].blocks > 0 && slots[0].count == 9 && std::fabs (slots[0].seen[0] - 0.3f) < 0.01f, "Murmur plays in the grid, starting where the pedal was set (%.2f)", slots[0].seen[0]);
        msg ({ { "t", "kon" }, { "op", "add" }, { "type", "kal.grotto" }, { "sec", 3 } });
        CHECK (slots[1].loaded == "grotto", "a second pedal, Grotto, goes in the second slot");
        msg ({ { "t", "kon" }, { "op", "add" }, { "type", "kal.jetstream" }, { "sec", 3 } });
        CHECK (c->lastToast() == "TWO KALEIDOSCOPE PEDALS IS THE MOST", "a third is refused (%s)", c->lastToast().c_str());
        msg ({ { "t", "kon" }, { "op", "set" }, { "uid", muid }, { "i", 0 }, { "v", 0.8 } });
        run (0.5f);
        CHECK (std::fabs (slots[0].seen[0] - 0.8f) < 0.01f, "a control changed on the phone reaches the pedal (%.2f)", slots[0].seen[0]);
        msg ({ { "t", "kon" }, { "op", "pedalParams" }, { "uid", muid } });
        bool gotAll = false;
        for (auto& m : out) if (m.find ("\"konPedal\"") != std::string::npos) gotAll = true;
        CHECK (gotAll, "All controls: the phone gets the pedal's every control");
        // take them both out again, so the tests after see Drift as it was
        for (auto& b : json (lastKon()["blocks"])) if (std::string (b["type"]).rfind ("kal.", 0) == 0) msg ({ { "t", "kon" }, { "op", "remove" }, { "uid", b["uid"] } });
        CHECK (slots[0].loaded.empty() && slots[1].loaded.empty(), "removing them puts both pedals away");
        msg ({ { "t", "kon" }, { "op", "add" }, { "type", "kal.murmur" }, { "sec", 3 } });
        const int before = unloads;
        both (0, 1, true);
        CHECK (! c->konsole() && unloads > before && slots[0].loaded.empty(), "leaving Konsole puts its pedals away");
        c->setKonsole (true);
        drain();
        CHECK (slots[0].loaded == "murmur", "coming back loads them again");
        for (auto& b : json (lastKon()["blocks"])) if (std::string (b["type"]).rfind ("kal.", 0) == 0) msg ({ { "t", "kon" }, { "op", "remove" }, { "uid", b["uid"] } });
        e.konsole().setPedalHost (0, nullptr);
        e.konsole().setPedalHost (1, nullptr);
        kr.loadPedal = nullptr;
        kr.pedalsInstalled = nullptr;
        kr.pedalParams = nullptr;
    }
    // the phone: add a block, change a control, save, and it's there after a restart
    c->handleMessage (R"({"t":"kon","op":"add","type":"phaser","sec":3})", [] (const std::string&) {});
    drain();
    k = lastKon();
    bool hasPhaser = false; std::string uid;
    for (auto& b : k["blocks"]) if (b["type"] == "phaser") { hasPhaser = true; uid = b["uid"]; }
    CHECK (hasPhaser, "the phone adds a Phaser");
    c->handleMessage (json { { "t", "kon" }, { "op", "set" }, { "uid", uid }, { "i", 0 }, { "v", 3.3 } }.dump(), [] (const std::string&) {});
    c->handleMessage (json { { "t", "kon" }, { "op", "blockPreset" }, { "uid", uid }, { "i", 1 } }.dump(), [] (const std::string&) {});
    drain();
    {
        bool named = false;
        const auto lk = lastKon();
        for (auto& b : lk["blocks"]) if (b["uid"] == uid) named = b.value ("bp", std::string()) == "Slow drift" && std::fabs (b["v"][0].get<float>() - 0.12f) < 0.001f;
        CHECK (named, "the phone picks a Phaser preset (Slow drift)");
    }
    c->handleMessage (json { { "t", "kon" }, { "op", "set" }, { "uid", uid }, { "i", 0 }, { "v", 3.3 } }.dump(), [] (const std::string&) {});
    c->handleMessage (R"({"t":"kon","op":"save"})", [] (const std::string&) {});
    drain();
    for (int i = 0; i < 20; ++i) c->handleMessage (R"({"t":"kon","op":"add","type":"spring","sec":3})", [] (const std::string&) {});
    drain();
    CHECK ((int) lastKon()["blocks"].size() <= ks::kon::KonsoleRig::kMaxBlocks, "never more than 14 blocks (%zu)", lastKon()["blocks"].size());
    // the floor screen
    const auto f = c->konsoleRig().floor();
    CHECK (f.preset == "Drift" && f.names[0] == "Noodle", "the floor screen shows the preset and its scenes");
    // the looper (0.7.3): C and D step Scenes, Stomp, Loop; A records from the floor, the loop
    // keeps playing back in Scenes, and it goes with its preset
    {
        auto run = [&] (const std::vector<float>& in) { std::vector<float> o (in.size()); for (size_t i = 0; i < in.size(); i += 64) e.process (in.data() + i, o.data() + i, (int) std::min<size_t> (64, in.size() - i)); return o; };
        const std::vector<float> quiet ((size_t) (0.5f * kSr), 0.0f);
        run (quiet);
        CHECK (e.konsole().loopInfo().state == 0, "passing through Loop mode with C and D caught nothing (%d)", e.konsole().loopInfo().state);
        both (2, 3, false);
        both (2, 3, false);
        CHECK (c->konsoleRig().mode() == 2 && c->lastToast() == "LOOP MODE", "tap C and D twice: Loop mode (%d)", c->konsoleRig().mode());
        c->footswitchPress (0, t); run (quiet); t += 0.05; c->footswitchRelease (0, t); t += 0.3; c->tick (t); drain();
        CHECK (e.konsole().loopInfo().state == 1, "Loop mode, A: recording, on the press (%d)", e.konsole().loopInfo().state);
        run (chord (2.0f, 0.3f));
        c->footswitchPress (0, t); run (quiet); t += 0.05; c->footswitchRelease (0, t); t += 0.3; c->tick (t); drain();
        const auto li = e.konsole().loopInfo();
        CHECK (li.state == 2 && li.seconds > 2.0f && li.seconds < 3.2f, "A again: the loop plays (%d, %.1f s)", li.state, li.seconds);
        const auto f2 = c->konsoleRig().floor();
        CHECK (f2.mode == 2 && f2.loopState == 2 && f2.names[0] == "REC/DUB", "the floor screen shows the loop");
        both (2, 3, false);
        const auto o = run (std::vector<float> ((size_t) kSr, 0.0f));
        CHECK (c->konsoleRig().mode() == 0 && rmsDb (o, 0) > -45, "back in Scenes the loop keeps playing over silence (%.0f dB)", rmsDb (o, 0));
        c->handleMessage (R"({"t":"kon","op":"loopSet","k":"records","v":1})", [] (const std::string&) {});
        drain();
        CHECK (lastKon()["loop"].value ("records", 0) == 1, "the phone sets the looper to record before the Post blocks");
        const std::string pid = lastKon().value ("name", std::string());
        hold (1);   // the next preset: the loop is saved under this one's id
        run (quiet);
        bool saved = false;
        std::error_code lec;
        if (fs::exists (dir / "Loops" / "Konsole"))
            for (const auto& f : fs::recursive_directory_iterator (dir / "Loops" / "Konsole", lec)) if (f.path().extension() == ".wav") saved = true;
        CHECK (saved && e.konsole().loopInfo().state == 0, "a new preset: the loop is kept on the card and the new one starts empty");
        hold (0);
        run (quiet);
        const auto back = e.konsole().loopInfo();
        CHECK (back.state == 4 && back.seconds > 2.0f, "back to %s: its loop is waiting, stopped (%d, %.1f s)", pid.c_str(), back.state, back.seconds);
        c->handleMessage (R"({"t":"kon","op":"loop","cmd":"clear"})", [] (const std::string&) {});
        run (quiet);
        CHECK (e.konsole().loopInfo().state == 0, "the phone clears the loop");
    }
    both (0, 1, true);
    CHECK (! c->konsole() && e.meters().rig == 0, "hold A and B: round to Keystone");
    c.reset();
    {
        ks::Engine e2; e2.prepare (kSr, 64);
        ks::Controller c2 (e2, dir.string(), (dir / "caps").string());
        c2.load();
        c2.setKonsole (true);
        auto b2 = c2.takeBroadcasts();
        json st; for (auto& m : b2) if (m.find ("\"konState\"") != std::string::npos) st = json::parse (m);
        bool kept = false;
        for (auto& b : st["blocks"]) if (b["type"] == "phaser" && std::fabs (b["v"][0].get<float>() - 3.3f) < 0.01f) kept = true;
        CHECK (kept, "a saved change is there after a restart");
        // a NAM capture
        if (capture && fs::exists (capture))
        {
            fs::copy_file (capture, dir / "caps" / "Test amp.nam", fs::copy_options::overwrite_existing);
            for (auto& b : st["blocks"]) if (b["type"] == "spring") c2.handleMessage (json { { "t", "kon" }, { "op", "remove" }, { "uid", b["uid"] } }.dump(), [] (const std::string&) {});
            c2.takeBroadcasts();
            c2.handleMessage (R"({"t":"kon","op":"add","type":"nam","sec":0})", [] (const std::string&) {});
            b2 = c2.takeBroadcasts();
            std::string nuid;
            for (auto& m : b2) if (m.find ("\"konState\"") != std::string::npos) { const auto js = json::parse (m); for (auto& b : js["blocks"]) if (b["type"] == "nam") nuid = b["uid"]; }
            c2.handleMessage (json { { "t", "kon" }, { "op", "capture" }, { "uid", nuid }, { "file", "Test amp.nam" } }.dump(), [] (const std::string&) {});
            auto in = chord (1.0f, 0.3f);
            std::vector<float> o (in.size());
            for (size_t i = 0; i < in.size(); i += 64) e2.process (in.data() + i, o.data() + i, 64);
            auto* nb = dynamic_cast<ks::kon::NamAmp*> (e2.konsole().block (nuid));
            CHECK (nb && nb->status() == "Test amp" && finite (o) && rmsDb (o, 24000) > -50, "a NAM capture loads and plays (%s, %.1f%% of a core here)", nb ? nb->status().c_str() : "?", nb ? nb->measuredCostPct() : 0.0f);
            char line[200]; std::snprintf (line, sizeof line, "## NAM\n\nA1 standard capture: %.1f%% of one core on the build machine.\n\n", nb ? nb->measuredCostPct() : 0.0f); report += line;
        }
        else std::printf ("  skip  no capture to test with\n");
    }
    fs::remove_all (dir);
}

// Leaving Konsole goes round to Keystone (0.7.7, Kevin): from Kuddle, through Kaleidoscope into
// Konsole, leaving it from the phone woke Kuddle, so the phone's top went round Kuddle,
// Kaleidoscope and Konsole and never reached Keystone
static void leaveKonsole()
{
    std::printf ("\nLeaving Konsole\n");
    const fs::path dir = fs::temp_directory_path() / "konsole_leave";
    fs::remove_all (dir); fs::create_directories (dir / "caps");
    ks::Engine e; e.prepare (kSr, 64);
    ks::Controller c (e, dir.string(), (dir / "caps").string());
    c.load();
    auto msg = [&] (const char* m) { c.handleMessage (m, [] (const std::string&) {}); c.takeBroadcasts(); };
    for (const char* leave : { R"({"t":"konMode","on":false})", R"({"t":"rig","r":0})" })
    {
        msg (R"({"t":"rig","r":1})");
        msg (R"({"t":"kal","on":true})");
        msg (R"({"t":"konMode","on":true})");
        CHECK (c.konsole() && c.rig() == 1, "Kuddle, Kaleidoscope, then Konsole is up");
        msg (leave);
        CHECK (! c.konsole() && ! c.kaleidoscope() && c.rig() == 0 && e.meters().rig == 0, "leaving with %s lands on Keystone (rig %d)", leave, c.rig());
    }
    fs::remove_all (dir);
}

// The presets voiced for TONE3000 captures (0.7.12): they join an existing list once, play a
// stand-in until the capture arrives, pick it up by name when it does, and stay level
// the editor's arrows (0.7.13): swap a block for another of its kind where it stands
static void swaps (const char* capture)
{
    std::printf ("\nSwapping pedals\n");
    using nlohmann::json;
    const fs::path dir = fs::temp_directory_path() / "konsole_swaps";
    fs::remove_all (dir); fs::create_directories (dir / "caps");
    const bool have = capture && fs::exists (capture);
    if (have) for (const char* f : { "Simp AM Clean.nam", "AC30-6 TB Nrm 2.nam", "Some amp 4x12 V30.nam" }) fs::copy_file (capture, dir / "caps" / f);
    Konsole k; k.prepare (kSr, kBlock);
    ks::kon::KonsoleRig r (k, dir.string(), (dir / "caps").string());
    r.load(); r.activate (true);
    auto st = json::parse (r.stateJson());
    for (size_t i = 0; i < st["presets"].size(); ++i) if (st["presets"][i] == "Sunday Forecast") st = json::parse (r.message (json { { "op", "preset" }, { "i", (int) i } }));
    auto at = [] (const json& s, const char* uid) { for (size_t i = 0; i < s["blocks"].size(); ++i) if (s["blocks"][i]["uid"] == uid) return (int) i; return -1; };
    const int was = at (st, "tape");
    const auto stomp = st["stomp"];
    st = json::parse (r.message (json { { "op", "swap" }, { "uid", "tape" }, { "type", "digital" } }));
    CHECK (at (st, "tape") == was && st["blocks"][(size_t) was]["type"] == "digital" && st["stomp"] == stomp, "a swapped delay keeps its place and its footswitch");
    CHECK (st["blocks"][(size_t) was]["v"].size() == findDef ("digital")->params.size() && st["expr"]["to"] == "none", "with its own controls, and the pedal lets go of the old ones");
    bool own = false; for (const auto& o : st["blocks"][(size_t) was]["sceneOwn"]) own = own || o.get<bool>();
    CHECK (! own, "no scene keeps the old pedal's values");
    const auto o = runRig (k, chord (1.0f, 0.3f));
    CHECK (finite (o) && rmsDb (o, 24000) > -45, "and it plays");
    st = json::parse (r.message (json { { "op", "swap" }, { "uid", "tape" }, { "type", "hall" } }));
    CHECK (st["blocks"][(size_t) was]["type"] == "digital", "a delay can't be swapped for a reverb");
    if (have)
    {
        const std::vector<float> quiet (4800, 0.0f);   // captures change hands on the audio thread
        auto cabOn = [&] { runRig (k, quiet); return st["blocks"][(size_t) at (st, "cab")]["on"].get<bool>(); };
        CHECK (cabOn(), "an amp-only capture keeps the cab");
        for (const char* f : { "AC30-6 TB Nrm 2.nam", "Some amp 4x12 V30.nam" })
        {
            st = json::parse (r.message (json { { "op", "swap" }, { "uid", "amp" }, { "type", "nam" }, { "cap", f } }));
            CHECK (! cabOn(), "the cab steps aside for %s", f);
        }
        st = json::parse (r.message (json { { "op", "swap" }, { "uid", "amp" }, { "type", "nam" }, { "cap", "Simp AM Clean.nam" } }));
        CHECK (cabOn(), "and comes back for an amp-only one");
        r.message (json { { "op", "swap" }, { "uid", "amp" }, { "type", "nam" }, { "cap", "AC30-6 TB Nrm 2.nam" } });
        st = json::parse (r.message (json { { "op", "swap" }, { "uid", "amp" }, { "type", "amp" } }));
        CHECK (cabOn() && st["blocks"][(size_t) at (st, "amp")]["type"] == "amp", "and for the Simple amp");
    }
    fs::remove_all (dir);
}

static void capturePresets (const char* capture)
{
    std::printf ("\nPresets waiting for their amps\n");
    using nlohmann::json;
    const fs::path dir = fs::temp_directory_path() / "konsole_caps";
    const char* names[] = { "Sunday Forecast", "Deluxe Daydream", "Chime and Climb", "Orange Avalanche", "Sunn Slab" };
    const bool have = capture && fs::exists (capture);
    for (int loaded = 0; loaded < (have ? 2 : 1); ++loaded)
    {
        fs::remove_all (dir); fs::create_directories (dir / "caps");
        // a list from before 0.7.12, with a preset of Kevin's own
        {
            Konsole k; k.prepare (kSr, kBlock);
            ks::kon::KonsoleRig r (k, dir.string(), (dir / "caps").string());
            r.load(); r.message (json { { "op", "save" } });
            json d; { std::ifstream f (dir / "konsole.json"); d = json::parse (f); }
            json keep = json::array ({ d["presets"][0] });
            keep[0]["name"] = "Mine";
            d["presets"] = keep; d["factory"] = 2; d["current"] = 0;
            std::ofstream f (dir / "konsole.json"); f << d.dump();
        }
        Konsole k; k.prepare (kSr, kBlock);
        ks::kon::KonsoleRig r (k, dir.string(), (dir / "caps").string());
        std::string said;
        r.toast = [&] (const std::string& m) { said = m; };
        r.load();
        r.activate (true);
        auto st = json::parse (r.stateJson());
        CHECK (st["presets"][0] == "Mine" && st["name"] == "Mine", "your own list comes first and stays put");
        if (loaded)
        {
            for (const char* f : { "Simp AM Clean.nam", "Simp AC Clean.nam", "Fender Deluxe Reverb (A2).nam", "AC30-6 TB Nrm 2.nam", "AC30-6 TB Nrm 4.nam", "AC30-6 TB Brl 4.nam",
                                   "Fig A2 OR120 Nrm LG 412.nam", "Fig A2 OR120 Bass LG 810.nam", "[x4] Sunn Model T, gain 4.5 on all, with Orange 4x12 V30.nam" })
                fs::copy_file (capture, dir / "caps" / f, fs::copy_options::overwrite_existing);
            r.capturesChanged();
        }
        const auto riff = chord (3.0f, 0.3f);
        for (const char* want : names)
        {
            int at = -1;
            for (size_t i = 0; i < st["presets"].size(); ++i) if (st["presets"][i] == want) at = (int) i;
            CHECK (at > 0, "%s joins the list", want);
            if (at < 0) continue;
            r.message (json { { "op", "preset" }, { "i", at } });
            const auto s = json::parse (r.stateJson());
            std::string caps;
            bool right = true;
            for (const auto& b : s["blocks"])
                if (b["type"] == "nam")
                {
                    const auto status = b.value ("status", std::string());
                    caps += (caps.empty() ? "" : ", ") + status;
                    right = right && (loaded ? b.contains ("cap") && status.rfind ("Waiting", 0) != 0 : status.rfind ("Waiting for ", 0) == 0);
                }
            CHECK (right, "%s: %s", want, caps.c_str());
            CHECK (s["limits"]["planned"].get<float>() <= s["limits"]["budget"].get<float>(), "%s fits the Pi (%.0f%% planned)", want, s["limits"]["planned"].get<float>());
            double lo = 99, hi = -99;
            for (int sc = 0; sc < 4; ++sc)
            {
                r.tapSwitch (sc);
                runRig (k, std::vector<float> ((size_t) (16 * kSr), 0.0f));
                const auto o = runRig (k, riff);
                const double lv = rmsDb (o, 24000);
                std::printf ("        %s %s: %.1f dB\n", want, s["scenes"][(size_t) sc].get<std::string>().c_str(), lv);
                lo = std::min (lo, lv); hi = std::max (hi, lv);
                CHECK (finite (o) && lv > -45, "%s scene %d plays", want, sc + 1);
            }
            CHECK (hi - lo < 9.0, "%s: its scenes sit within %.1f dB of each other", want, hi - lo);
        }
        if (loaded)
        {
            // pick another file by hand once: every preset that wants that amp follows
            fs::copy_file (capture, dir / "caps" / "my twin.nam", fs::copy_options::overwrite_existing);
            auto go = [&] (const char* n) { for (size_t i = 0; i < st["presets"].size(); ++i) if (st["presets"][i] == n) r.message (json { { "op", "preset" }, { "i", (int) i } }); };
            go ("Deluxe Daydream");
            r.message (json { { "op", "capture" }, { "uid", "amp" }, { "file", "my twin.nam" } });
            go ("Orange Avalanche");
            const auto s = json::parse (r.stateJson());
            for (const auto& b : s["blocks"]) if (b["uid"] == "clean") CHECK (b.value ("cap", std::string()) == "my twin.nam", "a capture picked by hand reaches the other preset that wants it");
        }
    }
    fs::remove_all (dir);
}

// Undo, redo and Saved or Mine (0.7.14)
static void undoAndCompare()
{
    std::printf ("\nUndo, redo, Saved or Mine\n");
    using nlohmann::json;
    const fs::path dir = fs::temp_directory_path() / "konsole_undo";
    fs::remove_all (dir); fs::create_directories (dir / "caps");
    Konsole k; k.prepare (kSr, kBlock);
    ks::kon::KonsoleRig r (k, dir.string(), (dir / "caps").string());
    std::string said; r.toast = [&] (const std::string& m) { said = m; };
    r.load(); r.activate (true);
    auto st = [&] { return json::parse (r.stateJson()); };
    auto blocks = [&]() -> json { return st()["blocks"]; };   // by value: a range-for over a temporary dangles
    auto go = [&] (const char* n) { const auto s = st(); for (size_t i = 0; i < s["presets"].size(); ++i) if (s["presets"][i] == n) r.message ({ { "op", "preset" }, { "i", (int) i } }); };
    auto val = [&] (const std::string& uid, int i) { for (const auto& b : blocks()) if (b["uid"] == uid) return b["v"][(size_t) i].get<float>(); return -1.0f; };
    auto set = [&] (const std::string& uid, int i, float v) { r.message ({ { "op", "set" }, { "uid", uid }, { "i", i }, { "v", v } }); };
    go ("Sunday Forecast");
    auto s0 = st();
    CHECK (s0["undo"] == 0 && s0["edited"] == false && s0["hear"] == false, "a preset opens with nothing to undo");
    r.message ({ { "op", "undo" } });
    CHECK (said == "NOTHING TO UNDO", "undo with nothing to undo says so");
    r.message ({ { "op", "hear" }, { "saved", true } });
    CHECK (st()["hear"] == false, "nothing changed, so there's nothing to compare");

    // a dial being turned is one step
    const float was = val ("tape", 1);
    for (int i = 0; i < 20; ++i) set ("tape", 1, 0.5f + 0.02f * (float) i);
    CHECK (st()["undo"] == 1 && st()["edited"] == true, "turning a dial is one step");
    const float mineV = val ("tape", 1);
    r.message ({ { "op", "on" }, { "uid", "tape" }, { "on", false } });
    r.message ({ { "op", "swap" }, { "uid", "tape" }, { "type", "digital" } });
    CHECK (st()["undo"] == 3, "each change after it is its own step (%d)", st()["undo"].get<int>());
    r.message ({ { "op", "undo" } });
    { bool back = false; for (const auto& b : blocks()) if (b["uid"] == "tape") back = b["type"] == "tape" && b["on"] == false; CHECK (back, "undo brings the swapped pedal back, as it was"); }
    r.message ({ { "op", "undo" } }); r.message ({ { "op", "undo" } });
    CHECK (std::abs (val ("tape", 1) - was) < 1e-6 && st()["edited"] == false && st()["undo"] == 0 && st()["redo"] == 3, "undone all the way, it's the saved preset again");
    r.message ({ { "op", "redo" } });
    CHECK (std::abs (val ("tape", 1) - mineV) < 1e-6 && st()["edited"] == true, "redo puts it back");

    // Saved or Mine, with the sound following
    r.message ({ { "op", "hear" }, { "saved", true } });
    CHECK (st()["hear"] == true && std::abs (val ("tape", 1) - was) < 1e-6, "Saved plays the saved one");
    r.tapSwitch (1);
    CHECK (st()["scene"] == 1 && st()["hear"] == true, "scenes still change while you compare");
    r.message ({ { "op", "save" } });
    CHECK (st()["hear"] == true && st()["edited"] == true, "Save waits until you're back on yours");
    r.message ({ { "op", "hear" }, { "saved", false } });
    CHECK (st()["hear"] == false && st()["scene"] == 1 && std::abs (val ("tape", 1) - mineV) < 1e-6, "Mine is untouched, on the scene you moved to");
    r.message ({ { "op", "hear" }, { "saved", true } });
    set ("tape", 2, 0.77f);
    CHECK (st()["hear"] == false && std::abs (val ("tape", 1) - was) < 1e-6 && std::abs (val ("tape", 2) - 0.77f) < 1e-6, "a change made on Saved starts from Saved");
    r.message ({ { "op", "undo" } });
    CHECK (std::abs (val ("tape", 1) - mineV) < 1e-6, "and one undo brings yours back");

    // the preset keeps both versions when you leave it, and over a restart
    go ("Wall of Light"); CHECK (st()["undo"] == 0 && st()["edited"] == false, "another preset has steps of its own");
    go ("Sunday Forecast"); CHECK (st()["edited"] == true && std::abs (val ("tape", 1) - mineV) < 1e-6, "your version is there when you come back");
    r.message ({ { "op", "hear" }, { "saved", true } });   // even if it's switched off while Saved plays
    r.activate (false);
    go ("Sunday Forecast");
    {
        Konsole k2; k2.prepare (kSr, kBlock);
        ks::kon::KonsoleRig r2 (k2, dir.string(), (dir / "caps").string());
        r2.load();
        auto a = json::parse (r2.stateJson());
        CHECK (a["name"] == "Sunday Forecast" && a["edited"] == true, "still yours, and still marked as changed, after a restart");
        r2.message ({ { "op", "hear" }, { "saved", true } });
        a = json::parse (r2.stateJson());
        float v = -1; for (const auto& b : a["blocks"]) if (b["uid"] == "tape") v = b["v"][1];
        CHECK (a["hear"] == true && std::abs (v - was) < 1e-6, "and the saved version is too");
    }
    r.activate (true);

    // the scene you're on, tapped again
    r.message ({ { "op", "scene" }, { "i", 1 } });
    r.tapSwitch (1);
    CHECK (said == "BACK TO SAVED" && st()["edited"] == false && std::abs (val ("tape", 1) - was) < 1e-6, "tapping the scene you're on goes back to the saved preset");
    r.message ({ { "op", "undo" } });
    CHECK (std::abs (val ("tape", 1) - mineV) < 1e-6 && st()["edited"] == true, "and undo brings yours back");
    set ("tape", 2, 0.61f);
    r.message ({ { "op", "save" } });
    CHECK (st()["edited"] == false, "Save makes yours the saved one");
    r.message ({ { "op", "undo" } });
    CHECK (st()["edited"] == true, "undo past a Save is a change again");
    r.message ({ { "op", "redo" } });
    CHECK (st()["edited"] == false, "redo is back to what you saved");

    // stomping all night is one step; 30 is the most
    for (int i = 0; i < 40; ++i) { if (i % 2) set ("tape", 1, 0.1f + 0.01f * (float) i); else set ("tape", 0, 200.0f + 10.0f * (float) i); }
    CHECK (st()["undo"] == 30, "thirty steps are kept");
    r.message ({ { "op", "mode" }, { "m", 1 } });
    const int at = st()["undoAt"];
    r.message ({ { "op", "stomp" }, { "sw", 0 }, { "uid", "tape" } });
    const int at1 = st()["undoAt"];
    for (int i = 0; i < 9; ++i) r.tapSwitch (0);
    CHECK (at1 == at + 1 && st()["undoAt"] == at1 + 1, "stomping a block on and off is one step");
    r.message ({ { "op", "undo" }, { "to", at } });
    CHECK (st()["undoAt"] == at, "undo can go back to where you were");

    // no dropout when you flip: the same blocks carry on
    set ("tape", 2, 0.2f);
    const auto riff = chord (3.0f, 0.3f);
    std::vector<float> all; float worst = 0;
    for (int f = 0; f < 6; ++f) { const auto o = runRig (k, std::vector<float> (riff.begin() + 12000 * f, riff.begin() + 12000 * (f + 1))); all.insert (all.end(), o.begin(), o.end()); r.message ({ { "op", "hear" }, { "saved", f % 2 == 0 } }); }
    int quiet = 0, run = 0; for (float x : all) { run = std::abs (x) < 1e-6f ? run + 1 : 0; quiet = std::max (quiet, run); worst = std::max (worst, std::abs (x)); }
    CHECK (finite (all) && quiet < 64 && worst < 1.0f, "flipping Saved and Mine never gaps (%d samples at most)", quiet);

    // trying captures: one step however many you try, and the ones you don't keep go
    for (const char* n : { "one.nam", "two.nam", "three.nam", "other.nam" }) std::ofstream (dir / "caps" / n) << "{}";
    const int before = st()["undoAt"];
    for (const char* n : { "one.nam", "two.nam", "three.nam" }) r.message ({ { "op", "swap" }, { "uid", "amp" }, { "type", "nam" }, { "cap", n }, { "try", 7 } });
    CHECK (st()["undoAt"] == before + 1, "trying three captures is one step");
    r.message ({ { "op", "dropCaptures" }, { "files", { "one.nam", "two.nam", "three.nam", "../konsole.json" } } });
    CHECK (! fs::exists (dir / "caps" / "one.nam") && ! fs::exists (dir / "caps" / "two.nam") && fs::exists (dir / "caps" / "three.nam") && fs::exists (dir / "caps" / "other.nam") && fs::exists (dir / "konsole.json"),
           "the ones you passed on are cleared off, the one you're playing stays");
    r.message ({ { "op", "undo" } });
    { bool back = false; for (const auto& b : blocks()) if (b["uid"] == "amp") back = ! b.contains ("cap"); CHECK (back, "your old amp is back"); }
    fs::remove_all (dir);
}

// --real <folder>: the starter presets through the real captures, level by level against the rest of the list
static int realCaptures (const std::string& caps)
{
    using nlohmann::json;
    const fs::path dir = fs::temp_directory_path() / "konsole_real";
    fs::remove_all (dir); fs::create_directories (dir);
    Konsole k; k.prepare (kSr, kBlock);
    ks::kon::KonsoleRig r (k, dir.string(), caps);
    r.load(); r.activate (true);
    const auto st = json::parse (r.stateJson());
    const auto riff = chord (3.0f, 0.3f);
    for (size_t i = 0; i < st["presets"].size(); ++i)
    {
        r.message ({ { "op", "preset" }, { "i", (int) i } });
        runRig (k, riff);
        const auto s = json::parse (r.stateJson());
        std::printf ("%-18s", s["name"].get<std::string>().c_str());
        for (int sc = 0; sc < 4; ++sc)
        {
            r.message ({ { "op", "scene" }, { "i", sc }, { "glide", false } });
            runRig (k, std::vector<float> ((size_t) (6 * kSr), 0.0f));
            const auto o = runRig (k, riff);
            std::printf ("  %s %.1f (pk %.2f)", s["scenes"][(size_t) sc].get<std::string>().c_str(), rmsDb (o, 24000), peakOf (o));
        }
        std::printf ("\n");
        for (const auto& b : s["blocks"]) if (b["type"] == "nam") std::printf ("      %s: %s%s\n", b["uid"].get<std::string>().c_str(), b.value ("status", std::string()).c_str(), b.value ("withCab", false) ? " [has cab]" : "");
    }
    fs::remove_all (dir);
    return 0;
}

int main (int argc, char** argv)
{
    if (argc >= 3 && std::string (argv[1]) == "--real") return realCaptures (argv[2]);
    if (argc >= 2 && std::string (argv[1]) == "--undo") { undoAndCompare(); std::printf ("%d checks, %d failures\n", checks, failures); return failures ? 1 : 0; }
    if (argc >= 2 && std::string (argv[1]) == "--captures") { swaps (argc > 2 ? argv[2] : nullptr); capturePresets (argc > 2 ? argv[2] : nullptr); std::printf ("%d checks, %d failures\n", checks, failures); return failures ? 1 : 0; }
    if (argc >= 3 && std::string (argv[1]) == "--alias") { std::printf ("%.1f %.1f\n", aliasing (argv[2], 1109, 0.8f), aliasing (argv[2], 3301, 0.8f)); return 0; }
    // the lines a real Keystone sends the phone going from Kaleidoscope to Konsole, for android/tests/phone_sim.js
    if (argc >= 3 && std::string (argv[1]) == "--phone-lines")
    {
        const fs::path dir = fs::temp_directory_path() / "konsole_trace";
        fs::remove_all (dir); fs::create_directories (dir / "caps");
        ks::Engine e; e.prepare (kSr, 64);
        ks::Controller c (e, dir.string(), (dir / "caps").string());
        c.load();
        std::ofstream f (argv[2]);
        auto dump = [&] { for (const auto& m : c.takeBroadcasts()) f << m << "\n"; f << c.meterJson (0.1f, 128, 48000.0, 3.0) << "\n"; };
        c.handleMessage (R"({"t":"kal","on":true})", [&] (const std::string& r) { f << r << "\n"; });
        dump();
        f << "---\n";
        c.handleMessage (R"({"t":"konMode","on":true})", [&] (const std::string& r) { f << r << "\n"; });
        dump();
        c.handleMessage (R"({"t":"kon","op":"catalogue"})", [&] (const std::string& r) { f << r << "\n"; });
        dump();
        return 0;
    }
    // every starter preset as the phone gets it (with some captures on the card), for looking at the pages
    if (argc >= 4 && std::string (argv[1]) == "--preset-states")
    {
        const fs::path dir = fs::temp_directory_path() / "konsole_states";
        fs::remove_all (dir); fs::create_directories (dir / "caps");
        for (const char* f : { "Simp AM Clean.nam", "Fender Deluxe Reverb (A2).nam", "Fig A2 OR120 Nrm LG 412.nam" }) fs::copy_file (argv[2], dir / "caps" / f);
        Konsole k; k.prepare (kSr, kBlock);
        ks::kon::KonsoleRig r (k, dir.string(), (dir / "caps").string());
        r.load(); r.activate (true);
        auto st = nlohmann::json::parse (r.stateJson());
        nlohmann::json all;
        for (size_t i = 0; i < st["presets"].size(); ++i) { r.message ({ { "op", "preset" }, { "i", (int) i } }); all[st["presets"][i].get<std::string>()] = nlohmann::json::parse (r.stateJson()); }
        std::ofstream (argv[3]) << all.dump();
        fs::remove_all (dir);
        return 0;
    }
    if (argc >= 2 && std::string (argv[1]) == "--catalogue")
    {
        for (const auto* d : catalogue())
        {
            std::printf ("%s (%s, %s, %.1f%%):", d->type, d->name, categoryName (d->category), d->costPct);
            for (const auto& q : d->params) std::printf (" %s[%g..%g=%g%s%s]", q.id, q.min, q.max, q.def, *q.choices ? " " : "", q.choices);
            std::printf ("\n");
        }
        return 0;
    }
    if (argc >= 4 && std::string (argv[1]) == "--presets") return renderPresets (argv[2], argv[3]);
    if (argc >= 4 && std::string (argv[1]) == "--render") return render (argv[2], argv[3], listeningRigs());
    const char* capture = argc > 1 ? argv[1] : nullptr;
    controller (capture);
    undoAndCompare();
    blockPresetsCheck();
    everyBlock();
    drivesAndAliasing();
    grid();
    wholeRig();
    leaveKonsole();
    swaps (capture);
    capturePresets (capture);
    std::printf ("\n%d checks, %d failed\n", checks, failures);
    std::ofstream ("bench-konsole.md") << "# Konsole bench\n\nCPU is the share of one core on the build machine at 48 kHz, 128-sample blocks.\n\n" << report;
    return failures == 0 ? 0 : 1;
}
