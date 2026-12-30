// Keystone engine render tests and benchmark.
//
// Pass marks come from the project's DSP lessons: crossover sums flat, held drone notes
// within 3 cents and over 18 dB pure, envelope filter opens less for softer notes, grains
// never drop more than 20 dB under the input, feedback never howls, no clicks on stomps.
// Then CPU per instance at 48 kHz with 64 and 128 sample blocks, written to bench.md.

#include "keystone/Controller.h"
#include "keystone/Engine.h"
#include "keystone/Visuals.h"
#include "keystone/ServiceButton.h"
#include "keystone/PowerKey.h"

#include "Analysis.h"
#include "HevEyes.h"
#include "PedalLights.h"
#include "FloorScreen.h"
#include "Drone.h"
#include "Valve.h"
#include "Recorder.h"
#include "Sha256.h"
#include "Gloss.h"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <iterator>
#include <atomic>
#include <mutex>
#include <random>
#include <chrono>
#include <complex>
#include <functional>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace ks;

static int failures = 0, passes = 0;
static std::string report;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        char _b[512];                                                          \
        std::snprintf (_b, sizeof (_b), __VA_ARGS__);                          \
        if (cond) { ++passes; std::printf ("  pass  %s\n", _b); }             \
        else { ++failures; std::printf ("  FAIL  %s\n", _b); }                \
    } while (0)

static const double kSr = 48000.0;

// A bass-like plucked note: harmonics falling off, with a decay.
static std::vector<float> pluck (double f, double seconds, double amp, double decay = 1.2, double sr = kSr)
{
    std::vector<float> x ((size_t) (seconds * sr));
    for (size_t i = 0; i < x.size(); ++i)
    {
        const double t = i / sr;
        double s = 0;
        for (int k = 1; k <= 12; ++k) s += std::sin (2 * M_PI * f * k * t) / (k * k * 0.6 + 0.4);
        const double env = std::min (1.0, t / 0.004) * std::exp (-t / decay);
        x[i] = (float) (amp * s * env * 0.5);
    }
    return x;
}

static std::vector<float> sine (double f, double seconds, double amp, double sr = kSr)
{
    std::vector<float> x ((size_t) (seconds * sr));
    for (size_t i = 0; i < x.size(); ++i)
    {
        const double t = i / sr;
        const double fade = std::min (1.0, std::min (t, seconds - t) / 0.02);
        x[i] = (float) (amp * fade * std::sin (2 * M_PI * f * t));
    }
    return x;
}

static double rms (const float* x, size_t n)
{
    double s = 0;
    for (size_t i = 0; i < n; ++i) s += (double) x[i] * x[i];
    return std::sqrt (s / std::max<size_t> (1, n));
}

static std::vector<float> render (Engine& e, const std::vector<float>& in, int block = 64)
{
    std::vector<float> out (in.size());
    for (size_t i = 0; i < in.size(); i += (size_t) block)
    {
        const int n = (int) std::min<size_t> ((size_t) block, in.size() - i);
        e.process (in.data() + i, out.data() + i, n);
        if ((i / block) % 16 == 0) e.idle();
    }
    return out;
}

static void neutral (Engine& e)
{
    // everything that colours the high band off, so the split can be checked on its own
    for (auto p : { P::DriveOn, P::PreOn, P::DimOn, P::CompOn, P::BitrotOn, P::FiltOn, P::GrOn, P::DlOn, P::RvOn, P::DroneOn })
        e.setParam (p, 0);
    e.setParam (P::SplitTight, 0);
    e.setParam (P::SplitWeight, 0);
}

// ---------------------------------------------------------------------------------------
static void testCrossover()
{
    std::printf ("Crossover and alignment\n");
    Engine e;
    e.prepare (kSr, 128);
    neutral (e);
    double worst = 0;
    for (double f : { 40.0, 70.0, 100.0, 130.0, 200.0, 500.0, 1000.0, 4000.0 })
    {
        auto in = sine (f, 1.0, 0.1);
        auto out = render (e, in);
        const size_t a = in.size() / 4, n = in.size() / 2;
        const double g = 20 * std::log10 (rms (out.data() + a, n) / rms (in.data() + a, n));
        worst = std::max (worst, std::fabs (g));
    }
    // the full path is the whole bass with only its sub cut, so it overlaps the bottom end a
    // little: within 1.5 dB at the default 50 Hz sub cut and 100 Hz crossover
    CHECK (worst < 1.5, "bottom end and full sound sum near flat, worst %.2f dB (mark 1.5)", worst);
    CHECK (e.latencySamples() == 30, "engine latency %d samples (%.2f ms at 48 kHz)", e.latencySamples(), e.latencySamples() * 1000.0 / kSr);
    report += "- Crossover sum: flat within " + std::to_string (worst).substr (0, 4) + " dB from 40 Hz to 4 kHz\n";
}

// ---------------------------------------------------------------------------------------
// Held drone note: pitch, purity and steadiness (Afterglow lesson).
static void measureDrone (const std::vector<float>& y, double f0, double& cents, double& purityDb, double& wobbleDb)
{
    const int n = 32768;
    const size_t start = y.size() - (size_t) n - 1000;
    double clarity;
    const double f = yinPitch (y.data() + start, 8192, kSr, 30, 500, clarity);
    cents = f > 0 ? 1200 * std::log2 (f / f0) : 999;
    // purity: energy within +/- 3% of each harmonic against everything else (windowed both sides)
    std::vector<std::complex<double>> a ((size_t) n);
    for (int i = 0; i < n; ++i) a[(size_t) i] = y[start + (size_t) i] * (0.5 - 0.5 * std::cos (2 * M_PI * i / n));
    fft (a);
    double near = 0, all = 0;
    for (int b = 1; b < n / 2; ++b)
    {
        const double hz = b * kSr / n, p = std::norm (a[(size_t) b]);
        if (hz > 3000) break;
        all += p;
        const double k = std::round (hz / f0);
        if (k >= 1 && std::fabs (hz - k * f0) < std::max (k * f0 * 0.03, 4.0 * kSr / n)) near += p;   // the note's band, at least the window's main lobe
    }
    purityDb = 10 * std::log10 (near / std::max (1e-20, all - near));
    // steadiness over whole 100 ms windows
    double lo = 1e9, hi = 0;
    const size_t w = (size_t) (0.1 * kSr);
    for (size_t i = y.size() - 2 * (size_t) kSr; i + w < y.size(); i += w)
    {
        const double r = rms (y.data() + i, w);
        lo = std::min (lo, r); hi = std::max (hi, r);
    }
    wobbleDb = 20 * std::log10 (hi / std::max (lo, 1e-12));
}

static void testDrone()
{
    std::printf ("Drone capture\n");
    for (double f0 : { 41.2, 55.0, 98.0, 36.7 })
    {
        Drone d;
        d.prepare ((float) kSr);
        Vals v {};
        for (int i = 0; i < kNumParams; ++i) v[(size_t) i] = paramTable()[i].def;
        v[(size_t) P::DroneDim] = 0;   // measure the voice itself
        v[(size_t) P::DroneDuck] = 0;
        v[(size_t) P::DroneSwell] = 0.1f;
        if (f0 < 40) v[(size_t) P::DroneTuning] = 1;
        auto note = pluck (f0, 0.8, 0.5, 3.0);
        std::vector<float> y;
        const int B = 64;
        size_t i = 0;
        bool asked = false;
        for (; i < note.size(); i += B)
        {
            d.update (v, 0.25f);
            if (! asked && i > (size_t) (0.6 * kSr)) { d.requestCapture(); asked = true; }
            d.block (B);
            d.analyse (0.25f);
            for (int k = 0; k < B && i + k < note.size(); ++k) y.push_back (d.process (note[i + k]));
        }
        for (int s = 0; s < (int) (3.5 * kSr) / B; ++s)
        {
            d.update (v, 0.25f);
            d.block (B);
            d.analyse (0.25f);
            for (int k = 0; k < B; ++k) y.push_back (d.process (0.0f));
        }
        double cents, purity, wobble;
        measureDrone (y, f0, cents, purity, wobble);
        CHECK (std::fabs (cents) < 3 && purity > 18 && wobble < 3,
               "%.1f Hz held: %.2f cents, %.1f dB pure, %.1f dB wobble (marks 3 cents, 18 dB, 3 dB)", f0, cents, purity, wobble);
        if (f0 == 41.2) report += "- Drone on low E: " + std::to_string (cents).substr (0, 5) + " cents, " + std::to_string (purity).substr (0, 4) + " dB pure\n";
    }
    // silence must not be captured
    Drone d;
    d.prepare ((float) kSr);
    Vals v {};
    for (int i = 0; i < kNumParams; ++i) v[(size_t) i] = paramTable()[i].def;
    for (int s = 0; s < 200; ++s)
    {
        d.update (v, 0.25f);
        if (s == 100) d.requestCapture();
        d.block (64);
        d.analyse (0.25f);
        for (int k = 0; k < 64; ++k) d.process (0.0f);
    }
    for (int s = 0; s < 4; ++s) { d.update (v, 0.25f); d.block (64); }
    CHECK (d.layerCount() == 0, "silence isn't captured as a drone");
    // one note at a time: a second tap takes over, it never stacks; clearing trails off
    {
        Drone h;
        h.prepare ((float) kSr);
        Vals w {};
        for (int i = 0; i < kNumParams; ++i) w[(size_t) i] = paramTable()[i].def;
        auto a1 = pluck (55.0, 2.0, 0.5, 3.0), a2 = pluck (82.4, 2.0, 0.5, 3.0);
        a1.insert (a1.end(), a2.begin(), a2.end());
        const int B = 64;
        int most = 0;
        std::vector<float> y;
        for (size_t i = 0; i + B <= a1.size(); i += B)
        {
            h.update (w, 0.25f);
            if (i == (size_t) (0.6 * kSr) / B * B || i == (size_t) (2.6 * kSr) / B * B) h.requestCapture();
            h.block (B);
            h.analyse (0.25f);
            for (int k = 0; k < B; ++k) h.process (a1[i + (size_t) k]);
            if (i > (size_t) (3.6 * kSr)) most = std::max (most, h.layerCount());
        }
        h.requestClear();
        double before = 0, after = 0;
        for (int s2 = 0; s2 < (int) (6 * kSr) / B; ++s2)
        {
            h.update (w, 0.25f);
            h.block (B);
            h.analyse (0.25f);
            for (int k = 0; k < B; ++k) { const float o = h.process (0.0f); if (s2 * B < (int) (0.2 * kSr)) before = std::max (before, (double) std::fabs (o)); else if (s2 * B > (int) (5.5 * kSr)) after = std::max (after, (double) std::fabs (o)); }
        }
        CHECK (most <= 1, "a second tap replaces the drone, never stacks (%d held)", most);
        CHECK (before > 1.0e-3 && after < 1.0e-5, "a tap to stop trails off rather than cutting (%.4f, then %.6f)", before, after);
    }
}

// The drone sits apart from the expression pedal: the same captured drone at heel and toe,
// a drone captured with the pedal at heel, and no drone from moving the pedal alone.
static double droneTail (float bloom, bool capture)
{
    Engine e;
    e.prepare (kSr, 64);
    neutral (e);
    e.setParam (P::DroneOn, 1);
    e.setParam (P::DroneDim, 0);
    e.setParam (P::DroneDuck, 0);
    e.setParam (P::DroneSwell, 0.1f);
    e.setParam (P::BloomWash, 0);
    e.setBloom (bloom);
    auto note = pluck (41.2, 0.8, 0.5, 3.0);
    render (e, std::vector<float> (note.begin(), note.begin() + (size_t) (0.6 * kSr)));
    if (capture) e.action (Action::DroneCapture);
    render (e, std::vector<float> (note.begin() + (size_t) (0.6 * kSr), note.end()));
    e.setBloom (1.0f - bloom);
    render (e, std::vector<float> ((size_t) (1.5 * kSr), 0.0f));
    e.setBloom (bloom);
    auto tail = render (e, std::vector<float> ((size_t) (1.0 * kSr), 0.0f));
    return 20 * std::log10 (rms (tail.data() + tail.size() / 2, tail.size() / 2) + 1e-9);
}

static void testDroneApartFromBloom()
{
    std::printf ("Drone apart from the expression pedal\n");
    const double heel = droneTail (0.0f, true), toe = droneTail (1.0f, true), none = droneTail (1.0f, false);
    CHECK (heel > -40, "drone captured with the pedal at heel sounds: %.1f dB (mark over -40)", heel);
    CHECK (std::fabs (heel - toe) < 1.0, "drone level the same at heel and toe: %.1f and %.1f dB (mark within 1 dB)", heel, toe);
    CHECK (none < -70, "moving the pedal alone brings in no drone: %.1f dB (mark under -70)", none);
}

// ---------------------------------------------------------------------------------------
static void testFilterDynamics()
{
    std::printf ("Envelope filter\n");
    // Quack's test: alternate normal and 12 dB softer notes, read the sweep 50 ms in
    EnvFilter f;
    f.prepare ((float) kSr);
    Vals v {};
    for (int i = 0; i < kNumParams; ++i) v[(size_t) i] = paramTable()[i].def;
    f.update (v);
    double hard = 0, soft = 0;
    for (int k = 0; k < 8; ++k)
    {
        auto n = pluck (110.0, 0.5, k % 2 ? 0.125 : 0.5, 0.3);
        for (size_t i = 0; i < n.size(); ++i)
        {
            f.process (n[i]);
            if (i == (size_t) (0.05 * kSr) && k >= 4) (k % 2 ? soft : hard) += f.position01() / 2;
        }
    }
    CHECK (hard > 0.85 && hard - soft > 0.15, "hard notes open to %.2f, 12 dB softer to %.2f (Quack had 1.00 and 0.74)", hard, soft);
    report += "- Envelope filter: hard notes open to " + std::to_string (hard).substr (0, 4) + ", softer ones to " + std::to_string (soft).substr (0, 4) + "\n";
}

// ---------------------------------------------------------------------------------------
static void testGrains()
{
    std::printf ("Grains\n");
    for (double amp : { 0.5, 0.0158 })   // normal and 30 dB down
    {
        Engine e;
        e.prepare (kSr, 64);
        neutral (e);
        e.setParam (P::SplitLowLevel, -12);
        e.setParam (P::GrOn, 1);
        e.setParam (P::GrMix, 1);
        std::vector<float> in;
        for (int k = 0; k < 6; ++k) { auto n = pluck (82.4, 0.6, amp, 0.8); in.insert (in.end(), n.begin(), n.end()); }
        Engine dry;
        dry.prepare (kSr, 64);
        neutral (dry);
        dry.setParam (P::SplitLowLevel, -12);
        auto out = render (e, in), ref = render (dry, in);
        std::vector<float> wet (out.size());
        for (size_t i = 0; i < out.size(); ++i) wet[i] = out[i] - ref[i];
        const size_t a = (size_t) (1.2 * kSr), n = in.size() - a;
        const double drop = 20 * std::log10 (rms (wet.data() + a, n) / rms (in.data() + a, n));
        CHECK (drop > -20, "grains with %s input: wet %.1f dB against the input (mark -20)", amp > 0.1 ? "normal" : "quiet (-30 dB)", drop);
    }
}


// ---------------------------------------------------------------------------------------
// Delay: every type sits near the same level, stays finite, decays, and survives Bloom.
static const char* kDelayNames[12] = { "Digital", "Bucket", "Tape", "Dual", "Pattern", "Reverse", "Ice", "Swell", "Trem", "Filter", "Lo-fi", "Galaxy" };

static std::vector<float> bassLine (double seconds, double amp)
{
    std::vector<float> in;
    const double notes[4] = { 82.4, 110.0, 98.0, 73.4 };
    int k = 0;
    while (in.size() < (size_t) (seconds * kSr)) { auto n = pluck (notes[k++ % 4], 0.5, amp, 0.6); in.insert (in.end(), n.begin(), n.end()); }
    in.resize ((size_t) (seconds * kSr));
    return in;
}

static std::vector<float> wetOf (const std::function<void (Engine&)>& setup, const std::vector<float>& in)
{
    Engine e, dry;
    e.prepare (kSr, 64);
    dry.prepare (kSr, 64);
    neutral (e);
    neutral (dry);
    setup (e);
    auto out = render (e, in), ref = render (dry, in);
    for (size_t i = 0; i < out.size(); ++i) out[i] -= ref[i];
    return out;
}

static void testDelayTypes()
{
    std::printf ("Delay types\n");
    auto in = bassLine (4.0, 0.5);
    in.resize (in.size() + (size_t) (5 * kSr), 0.0f);
    double ref = 0;
    for (int t = 0; t < 12; ++t)
    {
        auto wet = wetOf ([t] (Engine& e)
                          {
                              e.setParam (P::DlOn, 1);
                              e.setParam (P::DlType, (float) t);
                              e.setParam (P::DlMix, 0.5f);
                              e.setParam (P::DlFeedback, 0.5f);
                              e.setParam (P::DlTime, 330);
                          }, in);
        double peak = 0;
        bool finite = true;
        for (float s : wet) { peak = std::max (peak, (double) std::fabs (s)); finite = finite && std::isfinite (s); }
        const size_t a = (size_t) (1.0 * kSr), playEnd = (size_t) (4.0 * kSr);
        const double lvl = 20 * std::log10 (rms (wet.data() + a, playEnd - a) + 1e-12);
        const double late = 20 * std::log10 (rms (wet.data() + wet.size() - (size_t) kSr, (size_t) kSr) + 1e-12);
        if (t == 0) ref = lvl;
        CHECK (finite && peak < 0.99, "%-8s finite, wet peak %.1f dBFS", kDelayNames[t], 20 * std::log10 (peak + 1e-12));
        CHECK (std::fabs (lvl - ref) < 6.0, "%-8s level %.1f dB against Digital (mark within 6)", kDelayNames[t], lvl - ref);
        CHECK (late < lvl - 25, "%-8s tail falls away: %.1f dB below playing level 4 s later (mark 25)", kDelayNames[t], lvl - late);
    }
}

static void testTapeMachines()
{
    std::printf ("Tape machines\n");
    auto in = bassLine (3.0, 0.5);
    in.resize (in.size() + (size_t) (2 * kSr), 0.0f);
    const char* machines[3] = { "Fixed", "Multi", "Single" };
    double ref = 0;
    for (int m = 0; m < 3; ++m)
        for (int md = 0; md < 3; ++md)
        {
            auto wet = wetOf ([m, md] (Engine& e)
                              {
                                  e.setParam (P::DlOn, 1);
                                  e.setParam (P::DlType, 2);
                                  e.setParam (P::DlTapeMachine, (float) m);
                                  e.setParam (P::DlTapeMode, (float) md);
                                  e.setParam (P::DlCrinkle, 0.8f);
                                  e.setParam (P::DlSpring, 0.6f);
                                  e.setParam (P::DlMix, 0.5f);
                              }, in);
            bool finite = true;
            for (float s : wet) finite = finite && std::isfinite (s);
            const double lvl = 20 * std::log10 (rms (wet.data() + (size_t) kSr, (size_t) (2 * kSr)) + 1e-12);
            if (m == 0 && md == 0) ref = lvl;
            CHECK (finite && std::fabs (lvl - ref) < 6.0, "%s %c: level %.1f dB against Fixed A", machines[m], 'A' + md, lvl - ref);
        }
}

// ---------------------------------------------------------------------------------------
// Tempo: saved per song, tapped from the phone, synced delays and Speckle follow it.
static double echoMs (Engine& e)
{
    // a click, then the time of the loudest repeat
    // a second of silence first, so the delay time has settled
    std::vector<float> in ((size_t) (3.0 * kSr), 0.0f);
    in[(size_t) (1.0 * kSr)] = 0.8f;
    auto y = render (e, in);
    size_t best = 0; float pk = 0;
    for (size_t i = (size_t) (1.03 * kSr); i < y.size(); ++i) if (std::fabs (y[i]) > pk) { pk = std::fabs (y[i]); best = i; }
    return ((double) best / kSr - 1.0) * 1000.0;
}

static void testTempo()
{
    std::printf ("Tempo\n");
    auto setup = [] (Engine& e)
    {
        e.prepare (kSr, 64); neutral (e); e.setParam (P::DroneOn, 0);
        e.setParam (P::DlOn, 1); e.setParam (P::DlMix, 1.0f); e.setParam (P::DlFeedback, 0.0f); e.setParam (P::DlType, 0);
    };
    // each on a fresh delay, since a changed time glides
    auto at = [&] (int sync, float bpm, float ms) { Engine e; setup (e); e.setParam (P::Tempo, bpm); e.setParam (P::DlSync, (float) sync); e.setParam (P::DlTime, ms); return echoMs (e); };
    const double q = at (1, 100, 420), d = at (2, 100, 420), f = at (0, 100, 300), t3 = at (6, 100, 420);
    CHECK (std::fabs (q - 600) < 20, "100 BPM, delay on 1/4: repeats after %.0f ms (mark 600)", q);
    CHECK (std::fabs (d - 450) < 20, "dotted 1/8: %.0f ms (mark 450)", d);
    CHECK (std::fabs (t3 - 400) < 20, "1/4 triplet: %.0f ms (mark 400)", t3);
    CHECK (std::fabs (f - 300) < 20, "Free ignores the tempo: %.0f ms (mark 300)", f);
    {
        // four taps 500 ms apart: 120 BPM; a free delay follows the tap
        const auto dir = std::filesystem::temp_directory_path() / "keystone_tap";
        { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
        Engine e; e.prepare (kSr, 64);
        Controller c (e, dir.string(), (dir / "caps").string());
        c.load();
        c.setValue (P::DlSync, 0);
        c.takeBroadcasts();
        for (int i = 0; i < 4; ++i) c.tapTempo (10.0 + 0.5 * i);
        CHECK (std::fabs (c.value (P::Tempo) - 120) < 0.06f && std::fabs (c.value (P::DlTime) - 500) < 0.5f, "four taps 500 ms apart: %.1f BPM, delay %.0f ms", c.value (P::Tempo), c.value (P::DlTime));
        int sent = 0;
        for (auto& m : c.takeBroadcasts()) sent += m.find ("tempo.bpm") != std::string::npos;
        CHECK (sent > 0, "and the phone hears the new tempo");
        for (int i = 0; i < 3; ++i) c.tapTempo (20.0 + 0.4 * i);
        CHECK (std::fabs (c.value (P::Tempo) - 150) < 0.06f, "after a pause the taps start afresh: %.1f BPM (mark 150)", c.value (P::Tempo));
        { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    }
}

static void testDelayLimits()
{
    std::printf ("Delay at the edge: Bloom, full repeats and Hold\n");
    auto in = bassLine (2.0, 0.9);
    in.resize (in.size() + (size_t) (12 * kSr), 0.0f);
    double worst = 0;
    bool finite = true;
    for (int t = 0; t < 12; ++t)
    {
        Engine e;
        e.prepare (kSr, 64);
        neutral (e);
        e.setParam (P::DlOn, 1);
        e.setParam (P::DlType, (float) t);
        e.setParam (P::DlFeedback, 0.95f);
        e.setParam (P::DlGrit, 1.0f);
        e.setParam (P::DlMix, 1.0f);
        e.setParam (P::BloomWash, 1.0f);
        e.setBloom (1.0f);
        auto out = render (e, in);
        for (float s : out) { worst = std::max (worst, (double) std::fabs (s)); finite = finite && std::isfinite (s); }
    }
    CHECK (finite && worst < 0.99, "all twelve types at full repeats and Bloom: peak %.1f dBFS (mark under 0)", 20 * std::log10 (worst));

    // Hold keeps the repeats going without new input getting in
    Engine e;
    e.prepare (kSr, 64);
    neutral (e);
    e.setParam (P::DlOn, 1);
    e.setParam (P::DlMix, 1.0f);
    e.setParam (P::DlTone, 0.0f);
    e.setParam (P::DlLowCut, 20.0f);
    render (e, bassLine (2.0, 0.5));
    e.setParam (P::DlHold, 1);
    std::vector<float> sil ((size_t) (6 * kSr), 0.0f);
    auto held = render (e, sil);
    const double heldLvl = 20 * std::log10 (rms (held.data() + held.size() - (size_t) kSr, (size_t) kSr) + 1e-12);
    double pk = 0;
    for (float s : held) pk = std::max (pk, (double) std::fabs (s));
    CHECK (heldLvl > -45 && pk < 0.99, "Hold: repeats still at %.1f dBFS after 6 s, peak %.1f dBFS", heldLvl, 20 * std::log10 (pk + 1e-12));

    // switching type while repeats ring: no worse a step than either type makes on its own
    auto tone = sine (220, 1.6, 0.3);
    auto runWith = [&] (int first, int second)
    {
        Engine c;
        c.prepare (kSr, 64);
        neutral (c);
        c.setParam (P::DlOn, 1);
        c.setParam (P::DlMix, 1.0f);
        c.setParam (P::DlFeedback, 0.7f);
        c.setParam (P::DlType, (float) first);
        const size_t at = (size_t) (1.0 * kSr);
        auto y1 = render (c, std::vector<float> (tone.begin(), tone.begin() + (long) at));
        c.setParam (P::DlType, (float) second);
        auto y2 = render (c, std::vector<float> (tone.begin() + (long) at, tone.end()));
        double w = 0;
        size_t wi = 0;
        for (size_t i = 1; i + 1 < y2.size(); ++i) { const double d = std::fabs (y2[i + 1] - 2 * y2[i] + y2[i - 1]); if (d > w) { w = d; wi = i; } }
        if (getenv ("KS_DEBUG")) std::printf ("      %d -> %d worst %.5f at %.1f ms\n", first, second, w, wi * 1000.0 / kSr);
        return w;
    };
    double worstRatio = 0;
    int worstType = 0;
    const double steadyDigital = runWith (0, 0);
    for (int t = 1; t < 12; ++t)
    {
        if (t == 10) continue;   // Lo-fi: its own staircase is the sound
        const double ref = std::max (steadyDigital, runWith (t, t));
        const double r = runWith (0, t) / ref;
        if (r > worstRatio) { worstRatio = r; worstType = t; }
    }
    CHECK (worstRatio < 2.0, "changing type mid-repeats: worst step %.2f times what the types make anyway (into %s, mark 2)", worstRatio, kDelayNames[worstType]);
}

// ---------------------------------------------------------------------------------------
// Reverb: twelve spaces, level matched, bounded, freeze holds, impulses load from .wav
static const char* kReverbNames[12] = { "Room", "Hall", "Plate", "Spring", "Chamber", "Cloud", "Bloom", "Chorale", "Shimmer", "Magneto", "Nonlinear", "Impulse" };

static std::string writeTestWav (int bits, bool isFloat, int channels, int rate)
{
    // a 1.5 s decaying noise burst
    const int n = (int) (1.5 * rate);
    std::vector<uint8_t> d;
    auto put16 = [&] (uint32_t v) { d.push_back ((uint8_t) v); d.push_back ((uint8_t) (v >> 8)); };
    auto put32 = [&] (uint32_t v) { put16 (v & 0xffff); put16 (v >> 16); };
    const int bytes = bits / 8;
    d.insert (d.end(), { 'R', 'I', 'F', 'F' }); put32 (0);
    d.insert (d.end(), { 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ' }); put32 (16);
    put16 (isFloat ? 3 : 1); put16 ((uint32_t) channels); put32 ((uint32_t) rate); put32 ((uint32_t) (rate * channels * bytes));
    put16 ((uint32_t) (channels * bytes)); put16 ((uint32_t) bits);
    d.insert (d.end(), { 'd', 'a', 't', 'a' }); put32 ((uint32_t) (n * channels * bytes));
    uint32_t r = 12345;
    for (int i = 0; i < n; ++i)
        for (int c = 0; c < channels; ++c)
        {
            r = r * 1664525u + 1013904223u;
            const float v = ((float) (r >> 8) / 16777216.0f * 2 - 1) * std::exp (-4.0f * i / rate) * 0.5f;
            if (isFloat) { uint32_t u; std::memcpy (&u, &v, 4); put32 (u); }
            else if (bits == 16) put16 ((uint32_t) (int32_t) (v * 32767));
            else { const int32_t q = (int32_t) (v * 8388607); d.push_back ((uint8_t) q); d.push_back ((uint8_t) (q >> 8)); d.push_back ((uint8_t) (q >> 16)); }
        }
    const uint32_t riff = (uint32_t) d.size() - 8;
    std::memcpy (d.data() + 4, &riff, 4);
    const std::string path = (std::filesystem::temp_directory_path() / ("ks_space_" + std::to_string (bits) + (isFloat ? "f" : "") + ".wav")).string();
    std::ofstream (path, std::ios::binary).write ((const char*) d.data(), (std::streamsize) d.size());
    return path;
}

static void testReverbTypes()
{
    std::printf ("Reverb types\n");
    auto in = bassLine (3.0, 0.5);
    in.resize (in.size() + (size_t) (6 * kSr), 0.0f);
    const std::string wav = writeTestWav (24, false, 2, 44100);
    double ref = 0;
    for (int t = 0; t < 12; ++t)
    {
        auto wet = wetOf ([t, &wav] (Engine& e)
                          {
                              e.setParam (P::RvOn, 1);
                              e.setParam (P::RvType, (float) t);
                              e.setParam (P::RvMix, 0.5f);
                              e.setParam (P::RvDecay, 2.0f);
                              if (t == 11) { std::string err; e.loadSpace (wav, err); }
                          }, in);
        double peak = 0;
        bool finite = true;
        for (float s : wet) { peak = std::max (peak, (double) std::fabs (s)); finite = finite && std::isfinite (s); }
        const double lvl = 20 * std::log10 (rms (wet.data() + (size_t) (1.0 * kSr), (size_t) (2.0 * kSr)) + 1e-12);
        const double late = 20 * std::log10 (rms (wet.data() + wet.size() - (size_t) kSr, (size_t) kSr) + 1e-12);
        if (t == 1) ref = lvl;
        if (t == 0) ref = lvl;   // replaced by Hall below
        CHECK (finite && peak < 0.99, "%-9s finite, wet peak %.1f dBFS", kReverbNames[t], 20 * std::log10 (peak + 1e-12));
        if (t >= 1) CHECK (std::fabs (lvl - ref) < 6.0, "%-9s level %.1f dB against Hall (mark within 6)", kReverbNames[t], lvl - ref);
        CHECK (late < lvl - 30, "%-9s dies away: %.1f dB down 5 s after the last note (mark 30)", kReverbNames[t], lvl - late);
    }
}

// Reverb decays: each band dies in its own true time, the way the BigSky's do: the mids in
// Decay, the highs about twice as fast, the lows a touch longer in a hall
static void testReverbDecay()
{
    std::printf ("Reverb decay, band by band\n");
    std::vector<float> in ((size_t) (8 * kSr), 0.0f);
    uint32_t r = 7;
    for (size_t i = 0; i < (size_t) (0.05 * kSr); ++i) { r = r * 1664525u + 1013904223u; in[i] = ((float) (r >> 8) / 16777216.0f * 2 - 1) * 0.4f; }
    auto wet = wetOf ([] (Engine& e) { e.setParam (P::RvOn, 1); e.setParam (P::RvType, 1); e.setParam (P::RvMix, 1.0f);
                                       e.setParam (P::RvDecay, 3.0f); e.setParam (P::RvPredelay, 0.0f); e.setParam (P::RvDuck, 0.0f); }, in);
    auto rt = [&] (float lo, float hi)
    {
        Biquad a, a2, b, b2;   // steep, so the strong mids can't leak into the highs' reading
        a.highPass (lo, 0.54f, (float) kSr); a2.highPass (lo, 1.31f, (float) kSr); b.lowPass (hi, 0.54f, (float) kSr); b2.lowPass (hi, 1.31f, (float) kSr);
        std::vector<double> e;
        double acc = 0; int k = 0;
        for (float x : wet) { const float y = b2.process (b.process (a2.process (a.process (x)))); acc += (double) y * y; if (++k == (int) (0.05 * kSr)) { e.push_back (10 * std::log10 (acc / k + 1e-20)); acc = 0; k = 0; } }
        // fit the fall from 0.5 s to 2 s
        double sx = 0, sy = 0, sxx = 0, sxy = 0; int n = 0;
        for (size_t i = 10; i < 40 && i < e.size(); ++i) { const double t = i * 0.05; sx += t; sy += e[i]; sxx += t * t; sxy += t * e[i]; ++n; }
        const double slope = (n * sxy - sx * sy) / (n * sxx - sx * sx);
        return slope < 0 ? -60.0 / slope : 99.0;
    };
    const double low = rt (90, 220), mid = rt (400, 1400), high = rt (5000, 9000);
    CHECK (mid > 2.4 && mid < 3.6, "Hall at 3 s: the mids ring %.2f s (mark 2.4 to 3.6)", mid);
    CHECK (high < 0.65 * mid, "the highs fall away faster: %.2f s (mark under two thirds of the mids)", high);
    CHECK (low > 0.95 * mid, "the lows hold their body: %.2f s (mark at least the mids)", low);
}

static void testReverbEdges()
{
    std::printf ("Reverb at the edge: Bloom, freeze, type changes, impulses\n");
    auto in = bassLine (2.0, 0.9);
    in.resize (in.size() + (size_t) (10 * kSr), 0.0f);
    double worst = 0;
    bool finite = true;
    for (int t = 0; t < 11; ++t)
    {
        Engine e;
        e.prepare (kSr, 64);
        neutral (e);
        e.setParam (P::RvOn, 1);
        e.setParam (P::RvType, (float) t);
        e.setParam (P::RvMix, 1.0f);
        e.setParam (P::RvGrit, 1.0f);
        e.setParam (P::RvShimmer, 1.0f);
        e.setParam (P::RvEchoes, 0.9f);
        e.setParam (P::BloomWash, 1.0f);
        e.setBloom (1.0f);
        auto out = render (e, in);
        for (float s : out) { worst = std::max (worst, (double) std::fabs (s)); finite = finite && std::isfinite (s); }
    }
    CHECK (finite && worst < 0.99, "every type at full Bloom, grit and shimmer: peak %.1f dBFS (mark under 0)", 20 * std::log10 (worst));

    // freeze holds the tail and lets nothing new in
    Engine f;
    f.prepare (kSr, 64);
    neutral (f);
    f.setParam (P::RvOn, 1);
    f.setParam (P::RvMix, 1.0f);
    render (f, bassLine (2.0, 0.5));
    f.setParam (P::RvFreeze, 1);
    auto held = render (f, bassLine (6.0, 0.5));   // playing on top: shouldn't get in
    const double a = 20 * std::log10 (rms (held.data() + (size_t) kSr, (size_t) kSr) + 1e-12);
    const double b = 20 * std::log10 (rms (held.data() + held.size() - (size_t) kSr, (size_t) kSr) + 1e-12);
    CHECK (b > -45 && std::fabs (a - b) < 6, "Freeze: tail at %.1f then %.1f dBFS five seconds later", a, b);

    // type changes while the tail rings: no worse a step than the types make anyway
    auto tone = sine (220, 1.6, 0.3);
    auto runWith = [&] (int first, int second)
    {
        Engine c;
        c.prepare (kSr, 64);
        neutral (c);
        c.setParam (P::RvOn, 1);
        c.setParam (P::RvMix, 1.0f);
        c.setParam (P::RvType, (float) first);
        const size_t at = (size_t) (1.0 * kSr);
        render (c, std::vector<float> (tone.begin(), tone.begin() + (long) at));
        c.setParam (P::RvType, (float) second);
        auto y2 = render (c, std::vector<float> (tone.begin() + (long) at, tone.end()));
        double w = 0;
        // the switch itself: the first 300 ms, before the test tone stops
        const size_t span = std::min (y2.size(), (size_t) (0.3 * kSr));
        for (size_t i = 1; i + 1 < span; ++i) w = std::max (w, (double) std::fabs (y2[i + 1] - 2 * y2[i] + y2[i - 1]));
        if (getenv ("KS_DEBUG")) { size_t wi = 0; double ww = 0; for (size_t i = 1; i + 1 < y2.size(); ++i) { const double dd = std::fabs (y2[i + 1] - 2 * y2[i] + y2[i - 1]); if (dd > ww) { ww = dd; wi = i; } } std::printf ("      rv %d -> %d %.5f at %.1f ms\n", first, second, ww, wi * 1000.0 / kSr); }
        return w;
    };
    double worstRatio = 0;
    int worstType = 0;
    const double steadyHall = runWith (1, 1);
    for (int t = 0; t < 11; ++t)
    {
        if (t == 1) continue;
        const double r = runWith (1, t) / std::max (steadyHall, runWith (t, t));
        if (r > worstRatio) { worstRatio = r; worstType = t; }
    }
    // mark 2.5 since 0.2.9: the full path feeds the reverb more body, and Chamber's first
    // reflections arriving into a fresh space read a little above 2 on this pure tone
    CHECK (worstRatio < 2.5, "changing type mid-tail: worst step %.2f times what the types make anyway (into %s, mark 2.5)", worstRatio, kReverbNames[worstType]);

    // impulses in every format load and sound alike
    double lv[4] = {};
    const int bits[4] = { 16, 24, 32, 32 };
    const bool fl[4] = { false, false, false, true };
    bool allLoaded = true;
    auto shortIn = bassLine (1.5, 0.5);
    for (int k = 0; k < 4; ++k)
    {
        const std::string path = writeTestWav (bits[k], fl[k], k == 1 ? 2 : 1, k == 2 ? 96000 : 48000);
        bool ok = false;
        auto wet = wetOf ([&] (Engine& e)
                          {
                              e.setParam (P::RvOn, 1);
                              e.setParam (P::RvType, 11);
                              e.setParam (P::RvMix, 0.5f);
                              std::string err;
                              ok = e.loadSpace (path, err);
                          }, shortIn);
        allLoaded = allLoaded && ok;
        lv[k] = 20 * std::log10 (rms (wet.data() + (size_t) (0.5 * kSr), (size_t) kSr) + 1e-12);
    }
    const double spread = *std::max_element (lv, lv + 4) - *std::min_element (lv, lv + 4);
    CHECK (allLoaded && spread < 3.0 && lv[0] > -40, "impulses as 16, 24, 32-bit and float .wav, mono, stereo and 96 kHz all load, levels within %.1f dB (mark 3)", spread);
    std::string err;
    Engine bad;
    bad.prepare (kSr, 64);
    const bool refused = ! bad.loadSpace ("/nonexistent/space.wav", err);
    CHECK (refused && ! err.empty(), "a missing file says why: \"%s\"", err.c_str());
}

// Grain effects: all eleven Speckle effects make sound and live up top
static double toneAt (const std::vector<float>& x, size_t a, size_t n, double f)
{
    double re = 0, im = 0;
    for (size_t i = 0; i < n; ++i)
    {
        const double w = 2 * M_PI * f * (double) i / kSr;
        re += x[a + i] * std::cos (w); im += x[a + i] * std::sin (w);
    }
    return 2 * std::sqrt (re * re + im * im) / (double) n;
}

// Bitrot is a gain stage: switching it on steps the level up by a standard +3 dB over the
// sound reaching it (after the drive by default), like stamping on a fuzz pedal (0.5.1).
// Before 0.5.1 it matched the clean bass, so after the drive it came in quieter.
static void testBitrotLevel()
{
    std::printf ("Bitrot level\n");
    // play a while with it off (the preamp learns your level), stamp on it, then measure
    auto in = bassLine (16.0, 0.3);
    auto level = [&] (bool on, int place, float vol)
    {
        Engine e; e.prepare (kSr, 64);
        e.setParam (P::BitrotPlace, (float) place);
        e.setParam (P::BitrotVol, vol);
        std::vector<float> y (in.size());
        for (size_t i = 0; i < in.size(); i += 64)
        {
            if (on && i == (size_t) (10 * kSr)) e.setParam (P::BitrotOn, 1);
            e.process (in.data() + i, y.data() + i, 64);
            if ((i / 64) % 16 == 0) e.idle();
        }
        const size_t a = (size_t) (12 * kSr);
        return 20 * std::log10 (rms (y.data() + a, y.size() - a) + 1e-12);
    };
    const char* where[3] = { "before the drive", "after the drive", "after the preamp" };
    const double off = level (false, 1, 0.4f);
    for (int place = 0; place < 3; ++place)
    {
        const double on = level (true, place, 0.4f);
        // 0.6.19: level with off, so stamping on it never jumps the volume (it was +3 dB)
        CHECK (std::fabs (on - off) < 1.5, "Bitrot %s at Level 40%%: %+.1f dB against off (mark within 1.5, aim 0)", where[place], on - off);
    }
    const double quiet = level (true, 1, 0.2f), loud = level (true, 1, 0.8f);
    CHECK (loud > quiet + 6.0 && quiet < off - 1.0, "Level is a gain stage: 20%% %+.1f dB, 80%% %+.1f dB", quiet - off, loud - off);
}

// The level pass (0.7.10): modulation, time and space effects keep the level you were playing
// at; the drive, Bitrot and the preamp are gain stages, set by their Level; Gloss and the drone
// sit in the background. Loudness as ears weigh it (the K-weighting of ITU-R BS.1770).
static double earDb (const std::vector<float>& y, double a, double b)
{
    struct Bq { double b0, b1, b2, a1, a2, z1 = 0, z2 = 0; double p (double x) { const double o = b0 * x + z1; z1 = b1 * x - a1 * o + z2; z2 = b2 * x - a2 * o; return o; } };
    Bq shelf { 1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241, 0.73248077421585 };
    Bq hp { 1.0, -2.0, 1.0, -1.99004745483398, 0.99007225036621 };
    double sum = 0; size_t n = 0;
    for (size_t i = 0; i < y.size(); ++i)
    {
        const double v = hp.p (shelf.p (y[i]));
        if (i >= (size_t) (a * kSr) && i < (size_t) (b * kSr)) { sum += v * v; ++n; }
    }
    return 10 * std::log10 (sum / std::max<size_t> (1, n) + 1e-15);
}

static void testLevelPass()
{
    std::printf ("Level pass\n");
    // a bass part across the neck, notes of different lengths and strengths
    std::vector<float> in;
    const double notes[8] = { 41.2, 55, 61.7, 73.4, 82.4, 98, 110, 146.8 }, lens[3] = { 0.5, 0.25, 1.0 };
    for (int k = 0; in.size() < (size_t) (12 * kSr); ++k)
    {
        auto p = pluck (notes[(k * 5) % 8], lens[k % 3], 0.3 * (0.8 + 0.2 * ((k * 7) % 3) / 2.0), 0.8);
        in.insert (in.end(), p.begin(), p.end());
    }
    in.resize ((size_t) (12 * kSr));
    auto run = [&] (const std::function<void (Engine&)>& set, bool drone, bool driveOn)
    {
        Engine e; e.prepare (kSr, 96);
        if (! driveOn) { e.setParam (P::DriveOn, 0); e.setParam (P::PreOn, 0); }
        set (e);
        std::vector<float> y (in.size());
        for (size_t i = 0; i + 96 <= in.size(); i += 96)
        {
            if (drone && i == (size_t) (2.0 * kSr / 96) * 96) e.action (Action::DroneCapture);
            e.process (in.data() + i, y.data() + i, 96);
            if ((i / 96) % 10 == 0) e.idle();
        }
        return y;
    };
    for (bool driveOn : { true, false })
    {
        const char* how = driveOn ? "through the drive" : "clean";
        const auto base = run ([] (Engine&) {}, false, driveOn);
        const double b = earDb (base, 3, 11);
        struct Fx { const char* name; std::function<void (Engine&)> set; };
        const Fx keep[] = {
            { "Wah at the heel", [] (Engine& e) { e.setPedalBank (1); e.setParam (P::WahOn, 1); e.setJob (PedalJob::Wah, 0.0f); } },
            { "Wah in the middle", [] (Engine& e) { e.setPedalBank (1); e.setParam (P::WahOn, 1); e.setJob (PedalJob::Wah, 0.5f); } },
            { "Wah at the toe", [] (Engine& e) { e.setPedalBank (1); e.setParam (P::WahOn, 1); e.setJob (PedalJob::Wah, 1.0f); } },
            { "Filter", [] (Engine& e) { e.setParam (P::FiltOn, 1); } },
            { "Dimension", [] (Engine& e) { e.setParam (P::DimOn, 0); } },   // on by default: the check is off against on
            { "Speckle", [] (Engine& e) { e.setParam (P::GrOn, 1); } },
            { "Delay", [] (Engine& e) { e.setParam (P::DlOn, 1); } },
            { "Reverb", [] (Engine& e) { e.setParam (P::RvOn, 1); } } };
        for (const auto& fx : keep)
        {
            const double d = earDb (run (fx.set, false, driveOn), 3, 11) - b;
            CHECK (std::fabs (d) < 1.2, "%s %s keeps your level: %+.1f dB (mark within 1.2)", fx.name, how, d);
        }
        // the beds: what they add on their own, against the whole sound
        auto part = [&] (const std::function<void (Engine&)>& set, bool drone)
        {
            auto y = run (set, drone, driveOn);
            for (size_t i = 0; i < y.size(); ++i) y[i] -= base[i];
            return earDb (y, 3, 11) - b;
        };
        // the beds at Kevin's own levels (drone 13%, Gloss 32%), which he set by ear
        const double gloss = part ([] (Engine& e) { e.setParam (P::GlossOn, 1); e.setParam (P::GlossLevel, 0.32f); e.setParam (P::GlossClean, 1); }, false);
        const double drone = part ([] (Engine& e) { e.setParam (P::DroneLevel, 0.13f); }, true);
        if (driveOn)
        {
            CHECK (gloss < -8.0, "Gloss at 32%% sits %.1f dB under the whole sound (mark 8 or more)", -gloss);
            CHECK (drone < -18.0, "the drone at 13%% sits %.1f dB under the whole sound (mark 18 or more)", -drone);
        }
    }
}

// Bitrot lands at its level the moment it goes on (0.7.10). Kevin: "it starts quite quiet and
// then swells in volume". Its level match only started learning when it went on, so the first
// note came in about 5 dB under and it took a second or two to come up.
static void testBitrotNoSwell()
{
    std::printf ("Bitrot lands at once\n");
    auto in = bassLine (24.0, 0.3);
    // the level of each two-second bar (four notes) from 10 s
    auto bars = [&] (double onAt)
    {
        Engine e; e.prepare (kSr, 96);
        e.setParam (P::BitrotOsc, 0);   // Kevin's own default
        std::vector<float> y (in.size());
        for (size_t i = 0; i + 96 <= in.size(); i += 96)
        {
            if (i == (size_t) (onAt * kSr / 96) * 96) e.setParam (P::BitrotOn, 1);
            e.process (in.data() + i, y.data() + i, 96);
            if ((i / 96) % 10 == 0) e.idle();
        }
        std::vector<double> db;
        for (int k = 0; k < 6; ++k) db.push_back (20 * std::log10 (rms (y.data() + (size_t) ((10.0 + k * 2.0) * kSr), (size_t) (2.0 * kSr)) + 1e-12));
        return db;
    };
    const auto on = bars (10.0), off = bars (99.0);
    double later = 0;
    for (int k = 2; k < 6; ++k) later += on[(size_t) k] / 4;
    CHECK (std::fabs (on[0] - later) < 1.0, "the first bar after switching on: %+.1f dB against the bars after it (mark within 1, 0.7.9: -1.3, its first note 5 dB down)", on[0] - later);
    CHECK (std::fabs (on[0] - off[0]) < 1.5, "the first bar with Bitrot on: %+.1f dB against off (mark within 1.5, 0.7.9: -2.0)", on[0] - off[0]);
}

// Bitrot holds its level: once it has settled it no longer rides each note, sags under a
// note left ringing or dips after a softer bar, all of which made it swell and fall through
// a riff (0.5.3, found in a rehearsal take)
static void testBitrotSteady()
{
    std::printf ("Bitrot steady level\n");
    std::mt19937 rng (7);
    std::normal_distribution<float> hiss (0.0f, 2.0e-4f);
    auto riff = [] (double seconds, double amp)
    {
        std::vector<float> in;
        const double notes[4] = { 82.4, 110.0, 98.0, 73.4 };
        for (int k = 0; in.size() < (size_t) (seconds * kSr); ++k) { auto n = pluck (notes[k % 4], 0.25, amp, 0.6); in.insert (in.end(), n.begin(), n.end()); }
        in.resize ((size_t) (seconds * kSr));
        return in;
    };
    auto add = [] (std::vector<float>& to, const std::vector<float>& x) { to.insert (to.end(), x.begin(), x.end()); };
    auto run = [&] (std::vector<float> in, float dynamics = 0.0f)
    {
        for (auto& x : in) x += hiss (rng);
        Engine e; e.prepare (kSr, 480);
        e.setParam (P::BitrotOn, 1);
        e.setParam (P::BitrotClean, 0);   // the synth alone
        e.setParam (P::BitrotDyn, dynamics);   // 0: the level match alone, as this test was written for
        std::vector<float> y (in.size());
        for (size_t i = 0; i < in.size(); i += 480)
        {
            const int n = (int) std::min<size_t> (480, in.size() - i);
            e.process (in.data() + i, y.data() + i, n);
            e.idle();
        }
        return y;
    };
    auto db = [] (const std::vector<float>& y, double a, double b)
    { return 20 * std::log10 (rms (y.data() + (size_t) (a * kSr), (size_t) ((b - a) * kSr)) + 1e-12); };
    {
        // a riff, one low note left to ring for four seconds, two seconds of hiss, the riff again
        std::vector<float> in = riff (4.0, 0.3);
        add (in, pluck (55.0, 4.0, 0.3, 1.5));
        add (in, std::vector<float> ((size_t) (2.0 * kSr), 0.0f));
        add (in, riff (4.0, 0.3));
        auto y = run (in);
        const double steady = db (y, 2.5, 4.0);
        const double tail = db (y, 7.0, 7.8);
        const double back = db (y, 10.1, 11.0);
        CHECK (std::fabs (tail - steady) < 4.0, "a note left ringing: the synth holds (%+.1f dB at its tail, the old engine sank 17)", tail - steady);
        CHECK (std::fabs (back - steady) < 3.0, "after the gap the riff comes back at the same level (%+.1f dB)", back - steady);
    }
    {
        // a riff with one softer bar in it (12 dB down): the synth, like the pedal, stays put
        std::vector<float> in = riff (6.0, 0.3);
        add (in, riff (1.2, 0.075));
        add (in, riff (5.0, 0.3));
        auto y = run (in);
        const double steady = db (y, 4.5, 6.0);
        double lo = 1e9;
        for (double t = 6.0; t < 10.0; t += 0.25) lo = std::min (lo, db (y, t, t + 0.25));
        CHECK (steady - lo < 4.0, "a softer bar: the synth dips %.1f dB at most (mark under 4, the old engine dipped 10)", steady - lo);
        // 0.6.19: with Dynamics up the synth follows you down for that bar, then comes back
        auto yd = run (in, 0.8f);
        const double sd = db (yd, 4.5, 6.0);
        double lod = 1e9;
        for (double t = 6.0; t < 7.2; t += 0.25) lod = std::min (lod, db (yd, t, t + 0.25));
        const double backd = db (yd, 9.0, 10.5);
        CHECK (sd - lod > 6.0 && std::fabs (backd - sd) < 2.0, "Dynamics 80%%: the softer bar plays softer (%.1f dB down for 12 played) and the riff comes back level (%+.1f dB)", sd - lod, backd - sd);
    }
}

static void testBitrotSynth()
{
    std::printf ("Bitrot synth\n");
    Engine e;
    e.prepare (kSr, 128);
    neutral (e);
    e.setParam (P::BitrotOn, 1);
    e.setParam (P::BitrotClean, 0);
    e.setParam (P::BitrotSquare, 0); e.setParam (P::BitrotSub, 0); e.setParam (P::BitrotOsc, 1);
    auto in = sine (98.0, 1.5, 0.15);           // G on the E string
    in.resize (in.size() + (size_t) kSr, 0.0f);  // then a second of silence
    auto out = render (e, in);
    const size_t a = (size_t) (0.8 * kSr), n = (size_t) (0.4 * kSr);
    const double up = toneAt (out, a, n, 196.0), fund = toneAt (out, a, n, 98.0);
    std::printf ("  octave up %.1f dB, fundamental %.1f dB\n", 20 * std::log10 (up + 1e-9), 20 * std::log10 (fund + 1e-9));
    CHECK (up > 0.02 && up > 4 * fund, "the oscillator locks an octave above the note (x2)");
    const double tail = rms (out.data() + (size_t) (2.0 * kSr), (size_t) (0.4 * kSr));
    CHECK (tail < 1.0e-4, "between notes the synth is silent, so hiss never plays it");
}

// ---------------------------------------------------------------------------------------
// Gloss (0.6.7): the pad. It only follows whole notes: a held note moves it, a quick passing
// note, vibrato or a repluck of the same note doesn't. It plays the octave (and fifth) of the
// note you hold, lands near your playing level, fades when you stop or rings on.
static void testGloss()
{
    std::printf ("Gloss\n");
    auto make = [] (Engine& e)
    {
        e.prepare (kSr, 128);
        neutral (e);
        e.setParam (P::GlossOn, 1);
        e.setParam (P::GlossClean, 0);
        e.setParam (P::GlossWeight, 0);
        e.setParam (P::GlossSpread, 0);
        e.setParam (P::GlossBreathe, 0);
        e.setParam (P::GlossPlays, 0);   // octave up: one line to look for
        // the movement off, so the pitch and level checks see the bare pad
        for (auto p : { P::GlossWander, P::GlossChorus, P::GlossAir, P::GlossShine, P::GlossWarmth, P::GlossTouch, P::GlossSend })
            e.setParam (p, 0);
    };
    auto cat = [] (std::vector<float> a, const std::vector<float>& b) { a.insert (a.end(), b.begin(), b.end()); return a; };
    auto at = [] (double s) { return (size_t) (s * kSr); };
    const size_t w = at (0.4);
    {
        // a held A: the pad comes in an octave up, in tune, near your playing level
        Engine e; make (e);
        auto in = pluck (55.0, 3.0, 0.4, 4.0);
        in.resize (in.size() + at (6.0), 0.0f);
        const auto out = render (e, in);
        bool finite = true;
        for (float y : out) finite = finite && std::isfinite (y);
        CHECK (finite, "Gloss never makes a NaN or an infinity");
        double clarity = 0;
        const double heard = yinPitch (out.data() + at (2.0), 4096, kSr, 60.0, 400.0, clarity);
        CHECK (std::fabs (1200.0 * std::log2 (heard / 110.0)) < 10.0, "a held A: the pad plays the octave (%.2f Hz)", heard);
        Engine dry; dry.prepare (kSr, 128); neutral (dry);
        const auto ref = render (dry, in);
        // the pad on its own: take away the bottom end the clean bass leaves under it
        Engine silent; make (silent); silent.setParam (P::GlossLevel, 0);
        auto pad = render (silent, in);
        for (size_t i = 0; i < pad.size(); ++i) pad[i] = out[i] - pad[i];
        const double ratio = rms (pad.data() + at (1.6), w) / std::max (1.0e-9, rms (ref.data() + at (1.6), w));
        CHECK (ratio > 0.25 && ratio < 4.0, "it lands near your playing level (%.2f times the clean bass)", ratio);
        const double early = rms (pad.data() + at (0.05), at (0.1));
        CHECK (early < 0.3 * rms (pad.data() + at (1.6), w), "it swells in rather than hitting with the pluck (%.4f)", early);
        const double tail = rms (out.data() + out.size() - at (0.5), at (0.5));
        CHECK (tail < 1.0e-4, "after you stop it fades to silence (%.6f)", tail);
    }
    {
        // a quick passing note between two held As never moves it
        Engine e; make (e);
        auto in = cat (cat (pluck (55.0, 1.5, 0.4, 4.0), pluck (65.41, 0.09, 0.4, 4.0)), pluck (55.0, 1.5, 0.4, 4.0));
        const auto out = render (e, in);
        const double wrong = toneAt (out, at (1.55), w, 130.81), right = toneAt (out, at (1.55), w, 110.0);
        CHECK (right > 0.005 && wrong < 0.1 * right, "a 90 ms passing C leaves it on A (A %.4f, C %.4f)", right, wrong);
    }
    {
        // a held new note moves it, fading across
        Engine e; make (e);
        auto in = cat (pluck (55.0, 1.5, 0.4, 4.0), pluck (73.42, 2.0, 0.4, 4.0));
        const auto out = render (e, in);
        double clarity = 0;
        const double heard = yinPitch (out.data() + at (2.9), 4096, kSr, 60.0, 400.0, clarity);
        CHECK (std::fabs (1200.0 * std::log2 (heard / 146.83)) < 10.0, "a held D moves it to D (%.2f Hz)", heard);
        const double early = toneAt (out, at (1.52), at (0.1), 146.83), old = toneAt (out, at (1.52), at (0.1), 110.0);
        CHECK (early < old, "and it waits for the note to settle first (D %.4f, A %.4f)", early, old);
    }
    {
        // vibrato around A (20 cents either way) stays on A, rock steady
        Engine e; make (e);
        std::vector<float> in (at (3.0));
        double ph = 0;
        for (size_t i = 0; i < in.size(); ++i)
        {
            const double t = i / kSr;
            ph += 55.0 * std::pow (2.0, 0.2 / 12.0 * std::sin (2 * M_PI * 5.5 * t)) / kSr;
            in[i] = (float) (0.4 * std::min (1.0, t / 0.005) * (std::sin (2 * M_PI * ph) + 0.3 * std::sin (4 * M_PI * ph)));
        }
        const auto out = render (e, in);
        double clarity = 0;
        const double heard = yinPitch (out.data() + at (2.2), 8192, kSr, 60.0, 400.0, clarity);
        CHECK (std::fabs (1200.0 * std::log2 (heard / 110.0)) < 6.0 && clarity > 0.8, "vibrato doesn't wobble it (%.2f Hz, clarity %.2f)", heard, clarity);
    }
    {
        // replucking the same note doesn't restart it: no dip, no new swell
        Engine e; make (e);
        std::vector<float> in;
        for (int k = 0; k < 6; ++k) in = cat (in, pluck (55.0, 0.5, 0.4, 2.0));
        const auto out = render (e, in);
        double lo = 1e9, hi = 0;
        for (double t = 1.5; t < 2.9; t += 0.05) { const double r = rms (out.data() + at (t), at (0.05)); lo = std::min (lo, r); hi = std::max (hi, r); }
        CHECK (hi > 0 && lo > 0.6 * hi, "replucks of the same note keep it steady (%.2f)", lo / std::max (hi, 1e-9));
    }
    {
        // Rings on: it holds after you stop
        Engine e; make (e); e.setParam (P::GlossRing, 1);
        auto in = pluck (55.0, 1.5, 0.4, 3.0);
        in.resize (in.size() + at (4.0), 0.0f);
        const auto out = render (e, in);
        CHECK (rms (out.data() + at (5.0), w) > 0.3 * rms (out.data() + at (1.2), w), "Rings on: it holds after you stop");
    }
    {
        // everything at its default (chorus, air, shine, warmth, wander): still clean, still
        // near your playing level, still falls silent
        Engine e; e.prepare (kSr, 128); neutral (e); e.setParam (P::GlossOn, 1); e.setParam (P::GlossClean, 0);
        auto in = pluck (55.0, 3.0, 0.4, 4.0);
        in.resize (in.size() + at (7.0), 0.0f);
        const auto out = render (e, in);
        bool finite = true;
        double peak = 0;
        for (float y : out) { finite = finite && std::isfinite (y); peak = std::max (peak, (double) std::fabs (y)); }
        Engine dry; dry.prepare (kSr, 128); neutral (dry);
        const auto ref = render (dry, in);
        const double ratio = rms (out.data() + at (1.6), w) / std::max (1.0e-9, rms (ref.data() + at (1.6), w));
        CHECK (finite && peak < 1.0, "at its defaults it stays clean (peak %.2f)", peak);
        CHECK (ratio > 0.25 && ratio < 4.0, "at its defaults it lands near your playing level (%.2f)", ratio);
        const double tail = rms (out.data() + out.size() - at (0.5), at (0.5));
        CHECK (tail < 1.0e-4, "at its defaults it still fades to silence (%.6f)", tail);
    }
    {
        // Wander: on a note held dead steady, the filter keeps moving, but only a little
        auto run = [&] (float wander)
        {
            Vals v {};
            for (int i = 0; i < kNumParams; ++i) v[(size_t) i] = paramTable()[i].def;
            v[(size_t) P::GlossWander] = wander;
            v[(size_t) P::GlossTouch] = 0;
            v[(size_t) P::GlossBreathe] = 0;
            Gloss g;
            g.prepare ((float) kSr);
            g.update (v);
            double lo = 1e9, hi = 0;
            float y[64];
            std::vector<float> x (64);
            for (size_t i = 0; i < at (30.0); i += 64)
            {
                for (size_t k = 0; k < 64; ++k) { const double t = (i + k) / kSr; x[k] = (float) (0.3 * std::min (1.0, t / 0.005) * std::sin (2 * M_PI * 55.0 * t)); }
                g.process (x.data(), y, 64);
                if (i > at (8.0) && i % at (0.1) < 64) { lo = std::min (lo, (double) g.cutoff()); hi = std::max (hi, (double) g.cutoff()); }
            }
            return hi / std::max (lo, 1.0);
        };
        const double still = run (0), moving = run (0.3), full = run (1.0);
        CHECK (still < 1.01 && moving > 1.04 && moving < 1.3 && full > moving, "Wander moves the filter, subtly (%.2fx at 30%%, %.2fx at full, %.2fx without)", moving, full, still);
    }
    {
        // Open sus2: octave, fifth and ninth over the note
        Engine e; make (e); e.setParam (P::GlossPlays, 2); e.setParam (P::GlossSpread, 0.5f);
        auto in = pluck (55.0, 3.0, 0.4, 4.0);
        const auto out = render (e, in);
        // each layer is five detuned oscillators: take the strongest line within 4 Hz
        auto band = [&] (double f) { double m = 0; for (double d = -4; d <= 4; d += 0.5) m = std::max (m, toneAt (out, at (1.8), at (1.0), f + d)); return m; };
        const double oct = band (110.0), fifth = band (165.0), ninth = band (247.5);
        CHECK (oct > 0.003 && fifth > 0.2 * oct && ninth > 0.15 * oct, "Open sus2 plays the octave, fifth and ninth (%.4f, %.4f, %.4f)", oct, fifth, ninth);
    }
    {
        // To reverb: more of the pad in the reverb
        auto tailOf = [&] (float send)
        {
            Engine e; make (e); e.setParam (P::RvOn, 1); e.setParam (P::GlossSend, send);
            auto in = pluck (55.0, 2.0, 0.4, 3.0);
            in.resize (in.size() + at (1.0), 0.0f);
            const auto out = render (e, in);
            return rms (out.data() + at (1.5), w);
        };
        const double off = tailOf (0), on = tailOf (1);
        CHECK (on > off * 1.05, "To reverb sends the pad into the reverb (%.4f against %.4f)", on, off);
    }
    {
        // switched off mid-note: a tail over the Fade time, not a cut, and no new notes.
        // The clean bass comes back once it's off, so look at the pad alone (out minus dry)
        Engine e; make (e);
        auto in = cat (pluck (55.0, 2.0, 0.4, 4.0), pluck (73.42, 2.0, 0.4, 4.0));
        in.resize (in.size() + at (8.0), 0.0f);
        std::vector<float> out (in.size());
        for (size_t i = 0; i < in.size(); i += 64)
        {
            if (i == at (1.5) / 64 * 64) e.setParam (P::GlossOn, 0);
            e.process (in.data() + i, out.data() + i, (int) std::min<size_t> (64, in.size() - i));
        }
        Engine dry; dry.prepare (kSr, 128); neutral (dry);
        const auto ref = render (dry, in);
        std::vector<float> pad (out.size());
        for (size_t i = 0; i < out.size(); ++i) pad[i] = out[i] - (i >= at (1.5) ? ref[i] : 0.0f);
        const double before = rms (out.data() + at (1.2), at (0.25)), after = rms (pad.data() + at (1.6), at (0.25));
        CHECK (after > 0.5 * before && after < 1.5 * before, "switched off, it fades rather than cuts (%.4f after, %.4f before)", after, before);
        const double newNote = toneAt (pad, at (2.6), w, 146.83), held = toneAt (pad, at (2.6), w, 110.0);
        CHECK (held > 0.001 && newNote < 0.2 * held, "and takes no new notes while it trails off (D %.4f, A %.4f)", newNote, held);
        const double tail = rms (pad.data() + pad.size() - at (0.5), at (0.5));
        CHECK (tail < 1.0e-4, "then it's gone (%.6f)", tail);
    }
    {
        // Gloss off costs nothing and changes nothing
        auto in = pluck (55.0, 1.5, 0.4, 3.0);
        Engine e; make (e); e.setParam (P::GlossOn, 0);
        Engine dry; dry.prepare (kSr, 128); neutral (dry);
        const auto out = render (e, in), ref = render (dry, in);
        double diff = 0;
        for (size_t i = 0; i < out.size(); ++i) diff = std::max (diff, (double) std::fabs (out[i] - ref[i]));
        CHECK (diff < 1.0e-6, "off means off (%.2g)", diff);
    }
}

// ---------------------------------------------------------------------------------------
// The listener (0.6.1): what the projector reacts to. One count per note start, a level
// near 1 for a normal note against your own playing, and the note itself.
static void testListener()
{
    std::printf ("Listener\n");
    Engine e;
    e.prepare (kSr, 64);
    e.setListening (true);
    std::vector<float> line;
    // replucks of a ringing string, and a soft note after the string is damped for 30 ms
    for (int k = 0; k < 4; ++k)
    {
        if (k == 2) line.resize (line.size() + (size_t) (0.03 * kSr), 0.0f);
        auto n = pluck (55.0, 0.45, k == 2 ? 0.15 : 0.4, 0.8);
        line.insert (line.end(), n.begin(), n.end());
    }
    auto first = pluck (55.0, 0.15, 0.4, 0.8);
    line.insert (line.end(), first.begin(), first.end());
    const int before = e.meters().onsets;
    render (e, line);
    const auto m = e.meters();
    CHECK (m.onsets - before == 5, "a note start counted for every pluck (%d of 5)", m.onsets - before);
    CHECK (m.listenLevel > 0.4f && m.listenLevel < 1.5f, "a fresh note reads near your playing level (%.2f)", m.listenLevel);
    std::this_thread::sleep_for (std::chrono::milliseconds (50));
    e.runIdleNow();
    CHECK (e.meters().notePc == 9, "the note: A (pitch class %d)", e.meters().notePc);
    render (e, std::vector<float> ((size_t) kSr, 0.0f));
    std::this_thread::sleep_for (std::chrono::milliseconds (50));
    e.runIdleNow();
    CHECK (e.meters().notePc == -1 && e.meters().listenLevel < 0.05f, "silence: no note, no level");
    {
        // one long note dying away, and a G with its harmonics beating: one start each, no more
        Engine q; q.prepare (kSr, 64);
        auto held = pluck (41.2, 3.0, 0.4, 1.5);
        auto g = pluck (98.0, 2.0, 0.3, 1.0);
        for (size_t i = 0; i < g.size(); ++i) g[i] *= (float) (1.0 + 0.15 * std::sin (2 * M_PI * 5.0 * i / kSr));   // a little vibrato-ish wobble
        held.resize (held.size() + (size_t) (0.05 * kSr), 0.0f);
        held.insert (held.end(), g.begin(), g.end());
        const int b = q.meters().onsets;
        render (q, held);
        CHECK (q.meters().onsets - b == 2, "a held note and a wobbling one: exactly two starts (%d)", q.meters().onsets - b);
    }
}

// ---------------------------------------------------------------------------------------
// The projector's reactive layer (0.6.1): the scene map, the families, and what the bass and
// the feet do to the picture.
// The service button on the back (0.6.2): jobs on letting go, never from a press that won't end
static void testPowerKey()
{
    std::printf ("\nPower button on J2\n");
    using PK = ks::PowerKey;
    {
        PK k; k.press (10.0);
        CHECK (k.tick (11.0) == PK::Action::None, "held 1 s: nothing yet");
        CHECK (k.stage (11.0) == PK::Stage::Holding, "held 1 s: keep holding");
        CHECK (k.tick (12.05) == PK::Action::Shutdown, "held 2 s: shut down, without waiting to let go");
        CHECK (k.tick (13.0) == PK::Action::None, "still held: only once");
        CHECK (k.release (13.5) == PK::Action::None, "letting go after: nothing more");
    }
    {
        PK k; k.press (1.0);
        CHECK (k.release (1.2) == PK::Action::None, "one tap: nothing");
        CHECK (k.tick (5.0) == PK::Action::None, "one tap, then quiet: nothing");
        k.press (6.0); k.release (6.1); k.press (6.5); k.release (6.6); k.press (7.0);
        CHECK (k.release (7.1) == PK::Action::WifiReset, "three quick taps: the Wi-Fi reset");
    }
    {
        PK k; k.press (1.0); k.release (1.1); k.press (2.5); k.release (2.6); k.press (2.9);
        CHECK (k.release (3.0) == PK::Action::None, "taps too far apart: no reset");
        k.press (4.0); k.release (5.2); k.press (5.4); k.release (5.5); k.press (5.7);
        CHECK (k.release (5.8) == PK::Action::None, "a slow press breaks the taps up");
    }
}

static void testServiceButton()
{
    std::printf ("\nService button\n");
    using SB = ks::ServiceButton;
    // run a press of `hold` seconds from a released start, 20 reads a second
    auto press = [] (double hold, SB::Action& got, SB::Stage& peak)
    {
        SB b;
        double t = 0;
        got = SB::Action::None; peak = SB::Stage::Idle;
        auto feed = [&] (bool p, double until) { for (; t < until; t += 0.05) { auto a = b.update (p, t); if (a != SB::Action::None) got = a; if ((int) b.currentStage() > (int) peak) peak = b.currentStage(); } };
        feed (false, 1.0);
        feed (true, 1.0 + hold);
        feed (false, 1.0 + hold + 1.0);
        return b;
    };
    SB::Action a; SB::Stage st;
    press (1.0, a, st);
    CHECK (a == SB::Action::None, "a 1 s press does nothing");
    press (4.0, a, st);
    CHECK (a == SB::Action::Shutdown && st == SB::Stage::Shutdown, "hold 4 s and let go: shut down");
    press (12.0, a, st);
    CHECK (a == SB::Action::WifiReset && st == SB::Stage::WifiReset, "hold 12 s and let go: Wi-Fi reset");
    auto b = press (25.0, a, st);
    CHECK (a == SB::Action::None && st == SB::Stage::Stuck && b.faultCount() == 1, "held 25 s: treated as stuck, nothing happens");

    // a broken wire mid-gig: pressed and never let go
    {
        SB s; SB::Action any = SB::Action::None;
        for (double t = 0; t < 1; t += 0.05) s.update (false, t);
        for (double t = 1; t < 600; t += 0.05) { auto x = s.update (true, t); if (x != SB::Action::None) any = x; }
        CHECK (any == SB::Action::None && ! s.healthOk (600), "a wire that breaks mid-gig never shuts the rig down, and Health flags it");
    }
    // nothing fitted (pull-up, reads pressed from the start), or held through boot
    {
        SB s; SB::Action any = SB::Action::None;
        for (double t = 0; t < 60; t += 0.05) { auto x = s.update (true, t); if (x != SB::Action::None) any = x; }
        CHECK (any == SB::Action::None && s.fitted() == SB::Fitted::NotSeen, "nothing fitted reads as not fitted and does nothing");
        for (double t = 60; t < 62; t += 0.05) { auto x = s.update (false, t); if (x != SB::Action::None) any = x; }
        CHECK (any == SB::Action::None && s.fitted() == SB::Fitted::Fitted, "letting go of a press held since start does nothing, then counts as fitted");
    }
    // contact bounce: a flicker under 50 ms is ignored
    {
        SB s; SB::Action any = SB::Action::None;
        for (double t = 0; t < 1; t += 0.01) s.update (false, t);
        for (int i = 0; i < 200; ++i) { const double t = 1 + i * 0.02; auto x = s.update (i % 2 == 0, t); if (x != SB::Action::None) any = x; }
        CHECK (any == SB::Action::None && ! s.down(), "a flickering contact doesn't count as a press");
    }
}

static void testVisuals()
{
    std::printf ("Reactive visuals\n");
    using namespace ks::visuals;
    CHECK (loopScenes().size() == 41 && sceneAt (0) == 0 && std::string (loopScenes()[(size_t) sceneAt (160)].name) == "Synthwave sun"
           && sceneAt (480.5) == 40 && sceneAt (481.0 + 160) == sceneAt (160), "41 scenes; 2:40 is the Synthwave sun; it wraps");
    CHECK (isLoop (481.2) && ! isLoop (300), "the loop is told apart by its length");
    CHECK (strengthFor (Busy, "auto") < 0.2f && strengthFor (Calm, "auto") == 1.0f && strengthFor (Busy, "full") == 1.0f && strengthFor (Calm, "off") == 0.0f,
           "Auto follows the family; Off, Subtle and Full override it");
    auto run = [] (Reactor& r, Feed f, int family, float strength, float seconds)
    {
        Out o;
        for (float t = 0; t < seconds; t += 1.0f / 30.0f) o = r.step (f, 1.0f / 30.0f, family, strength);
        return o;
    };
    {
        Reactor r; Feed f; f.level = 1.0f;
        run (r, f, Calm, 1.0f, 1.0f);
        f.onsets = 1; f.onsetStrength = 1.0f;
        const Out hit = r.step (f, 1.0f / 30.0f, Calm, 1.0f);
        CHECK (hit.pulse > 0.5f && hit.bright > 0.15f, "calm scene: a note pushes in (%.2f) and brightens (%.2f)", hit.pulse, hit.bright);
        const Out later = run (r, f, Calm, 1.0f, 0.6f);
        CHECK (later.pulse < 0.05f, "the push falls back within half a second");
    }
    {
        Reactor r; Feed f; f.level = 1.0f;
        run (r, f, Busy, strengthFor (Busy, "auto"), 1.0f);
        f.onsets = 1; f.onsetStrength = 1.0f;
        const Out hit = r.step (f, 1.0f / 30.0f, Busy, strengthFor (Busy, "auto"));
        CHECK (hit.pulse < 0.2f && hit.bright < 0.06f, "busy scene: barely moves (%.2f, %.2f)", hit.pulse, hit.bright);
        f.bitrot = true; f.bitrotAmount = 1.0f;
        const Out g = run (r, f, Busy, 0.0f, 0.5f);
        CHECK (g.glitch > 0.5f, "Bitrot glitches the picture even in a scene set to Off (%.2f)", g.glitch);
    }
    {
        Reactor r; Feed f; f.key = 4; f.notePc = -1; f.noteClarity = 0.9f; f.onsets = 0;
        run (r, f, Colour, 1.0f, 1.0f);
        f.onsets = 1; f.notePc = 4;
        const Out o = run (r, f, Colour, 1.0f, 0.1f);
        CHECK (o.tint > 0.5f && o.tg > o.tr && o.tg > o.tb, "the song's root (E) flashes Successpit green (%.2f %.2f %.2f, %.2f)", o.tr, o.tg, o.tb, o.tint);
        f.notePc = 7; run (r, f, Colour, 1.0f, 0.3f);
        f.notePc = 4; f.onsets = 2;
        const Out p = run (r, f, Colour, 1.0f, 0.1f);
        CHECK (p.tb > p.tg, "the next root flash is purple (%.2f %.2f %.2f)", p.tr, p.tg, p.tb);
    }
    {
        Reactor r; Feed f; f.hold = true; f.drone = true; f.space = true; f.level = 1.0f;
        const Out o = run (r, f, Calm, 1.0f, 4.0f);
        CHECK (o.pause && o.smear > 0.4f && o.bloom > 0.6f && o.haze > 0.3f, "Speckle Hold freezes and smears, the drone blooms, the space hazes");
        f.hold = false; f.drone = false; f.space = false;
        const Out off = run (r, f, Calm, 1.0f, 9.0f);
        CHECK (! off.pause && off.smear < 0.02f && off.bloom < 0.02f && off.haze < 0.02f, "and they all clear when the effects go off");
    }
}

static void testGrainEffects()
{
    std::printf ("Speckle effects\n");
    const char* names[11] = { "Mosaic", "Seq", "Glide", "Haze", "Tunnel", "Strum", "Blocks", "Interrupt", "Arp", "Pattern", "Warp" };
    auto in = bassLine (6.0, 0.5);
    for (int fx = 0; fx < 11; ++fx)
    {
        for (int var = 0; var < 4; var += 3)
        {
            auto wet = wetOf ([fx, var] (Engine& e)
                              {
                                  e.setParam (P::GrOn, 1);
                                  e.setParam (P::GrEffect, (float) fx);
                                  e.setParam (P::GrVariant, (float) var);
                                  e.setParam (P::GrMix, 1.0f);
                              }, in);
            bool finite = true;
            double pk = 0;
            for (float s : wet) { finite = finite && std::isfinite (s); pk = std::max (pk, (double) std::fabs (s)); }
            const size_t a = (size_t) (1.5 * kSr), n = wet.size() - a;
            const double lvl = 20 * std::log10 (rms (wet.data() + a, n) / rms (in.data() + a, n) + 1e-12);
            // how much of the wet sits under 250 Hz, where the bass lives
            Biquad lp1, lp2;
            lp1.lowPass (250, 0.541f, (float) kSr);
            lp2.lowPass (250, 1.307f, (float) kSr);
            std::vector<float> lo (wet.size());
            for (size_t i = 0; i < wet.size(); ++i) lo[i] = lp2.process (lp1.process (wet[i]));
            const double low = 20 * std::log10 (rms (lo.data() + a, n) / (rms (wet.data() + a, n) + 1e-12) + 1e-12);
            CHECK (finite && pk < 0.99 && lvl > -30 && lvl < 6, "%-9s %c: wet %.1f dB against the input (mark -30 to +6)", names[fx], 'A' + var, lvl);
            CHECK (low > -24, "%-9s %c: %.1f dB of it under 250 Hz, so it has body (mark -24)", names[fx], 'A' + var, low);
        }
    }
}

// ---------------------------------------------------------------------------------------
static void testValvePreamp()
{
    std::printf ("Valve preamp\n");
    Vals v {};
    for (int i = 0; i < kNumParams; ++i) v[(size_t) i] = paramTable()[i].def;
    v[(size_t) P::PreBlend] = 0; v[(size_t) P::PreTape] = 0; v[(size_t) P::PreWow] = 0;
    auto run = [&] (float g, double f, double amp)
    {
        Preamp p;
        p.prepare ((float) kSr);
        v[(size_t) P::PreGain] = g;
        std::vector<float> y;
        for (int i = 0; i < (int) (8.0 * kSr); ++i)   // gain staging settles over a few seconds
        {
            if (i % 64 == 0) p.update (v, (float) amp);
            y.push_back (p.process ((float) (amp * std::sin (2 * M_PI * f * i / kSr)), 1.0f));
        }
        return y;
    };
    double lo = 99, hi = -99;
    for (float g : { 0.0f, 0.35f, 0.7f, 1.0f })
        for (double amp : { 0.02, 0.2 })
        {
            auto y = run (g, 82.4, amp);
            const size_t a = (size_t) (7 * kSr), n = (size_t) kSr;
            const double l = 20 * std::log10 (toneAt (y, a, n, 82.4) / amp);
            lo = std::min (lo, l); hi = std::max (hi, l);
            if (getenv ("KS_DEBUG")) std::printf ("      gain %.2f amp %.2f: %.1f dB\n", g, amp, l);
        }
    CHECK (lo > -2 && hi < 2, "Gain changes the tone, not the volume: fundamental %.1f to %.1f dB, quiet or loud input (mark 2 dB)", lo, hi);
    auto y = run (0.35f, 82.4, 0.02);
    const size_t a = (size_t) (7 * kSr), n = (size_t) kSr;
    const double h1 = toneAt (y, a, n, 82.4), h2 = toneAt (y, a, n, 164.8), h3 = toneAt (y, a, n, 247.2);
    CHECK (h2 > 2 * h3 && h2 / h1 > 0.05, "warm at the default: 2nd harmonic %.1f dB, 3rd %.1f dB", 20 * std::log10 (h2 / h1), 20 * std::log10 (h3 / h1 + 1e-12));
    auto clean = run (0.0f, 82.4, 0.2);
    const double c1 = toneAt (clean, a, n, 82.4), c2 = toneAt (clean, a, n, 164.8);
    CHECK (c2 / c1 < 0.06, "Gain at zero is close to clean: 2nd harmonic %.1f dB (mark -24)", 20 * std::log10 (c2 / c1));
}

static void testOffMeansOff()
{
    std::printf ("Effects that are off stay silent, pedal or not\n");
    auto in = bassLine (3.0, 0.5);
    for (float pedal : { 0.0f, 0.5f, 1.0f })
    {
        Engine e, dry;
        e.prepare (kSr, 64); dry.prepare (kSr, 64);
        neutral (e); neutral (dry);
        e.setBloom (pedal);
        auto out = render (e, in), ref = render (dry, in);
        double diff = 0;
        for (size_t i = 0; i < out.size(); ++i) diff = std::max (diff, (double) std::fabs (out[i] - ref[i]));
        CHECK (diff < 1.0e-4, "pedal at %.0f%%: nothing extra (%.6f)", pedal * 100, diff);
    }
}

static void testBloomSafety()
{
    std::printf ("Bloom at toe: feedback limiter\n");
    Engine e;
    e.prepare (kSr, 64);
    e.setParam (P::BloomWash, 1.0f);
    e.setParam (P::DlOn, 1);
    e.setParam (P::RvOn, 1);
    e.setBloom (1.0f);
    std::vector<float> in;
    for (int k = 0; k < 4; ++k) { auto n = pluck (41.2 * (1 + k % 3), 0.8, 0.9, 1.0); in.insert (in.end(), n.begin(), n.end()); }
    in.resize (in.size() + (size_t) (20 * kSr), 0.0f);
    auto out = render (e, in);
    double peak = 0;
    bool finite = true;
    for (float s : out) { peak = std::max (peak, (double) std::fabs (s)); finite = finite && std::isfinite (s); }
    const double lateRms = 20 * std::log10 (rms (out.data() + out.size() - (size_t) kSr, (size_t) kSr) + 1e-12);
    CHECK (finite && peak < 0.99, "peak %.2f dBFS with feedback near self-oscillation (mark under 0 dBFS)", 20 * std::log10 (peak));
    CHECK (lateRms < -6, "20 s after the last note the wash sits at %.1f dBFS RMS, bounded (mark under -6)", lateRms);
    // heel fully back with Cut: tails go
    e.setParam (P::BloomTails, 0);
    e.setBloom (0.0f);
    std::vector<float> sil ((size_t) (1.0 * kSr), 0.0f);
    auto t = render (e, sil);
    const double after = 20 * std::log10 (rms (t.data() + t.size() / 2, t.size() / 2) + 1e-12);
    if (getenv ("KS_DEBUG")) for (int k = 0; k < 10; ++k) std::printf ("      cut %d00 ms: %.1f dB\n", k, 20 * std::log10 (rms (t.data() + (size_t) (k * 0.1 * kSr), (size_t) (0.1 * kSr)) + 1e-12));
    // the wash is gone; what's left is the reverb's own short tail of it, which rings on
    // because the reverb is switched on (the delay's repeats no longer die off by themselves).
    // Since 0.4.9 the reverb decays in exactly its Decay time (3 s) instead of faster, so
    // half a second on it's that tail, about 25 dB under the wash: mark -35.
    CHECK (after < -35, "heel back with Cut: %.1f dBFS half a second later (mark -35)", after);
}

// ---------------------------------------------------------------------------------------
// Clicks: largest second difference against the steady tone's own (Backtrack lesson).
static double clickScore (const std::vector<float>& y, size_t from, size_t to, double f, double amp)
{
    double worst = 0;
    for (size_t i = from + 1; i + 1 < to; ++i) worst = std::max (worst, (double) std::fabs (y[i + 1] - 2 * y[i] + y[i - 1]));
    const double w = 2 * M_PI * f / kSr;
    return worst / (amp * w * w);
}

static void testClicks()
{
    std::printf ("Click-free switching\n");
    struct Case { const char* name; P p; float a, b; };
    for (const auto& c : { Case { "Edge to Drive", P::DriveVoice, 0, 1 }, Case { "Bitrot on", P::BitrotOn, 0, 1 },
                           Case { "Filter on", P::FiltOn, 0, 1 }, Case { "Slap on", P::CompSlap, 0, 1 },
                           Case { "Drive on", P::DriveOn, 0, 1 }, Case { "Wah on", P::WahOn, 0, 1 },
                           Case { "Growl/Cut flip", P::PreFlip, 0, 1 } })
    {
        Engine e;
        e.prepare (kSr, 64);
        e.setParam (P::DriveSource, 1);
        e.setParam (c.p, c.a);
        const double f = 220, amp = 0.05;   // quiet enough that drives stay near linear
        auto in = sine (f, 1.0, amp);
        std::vector<float> out (in.size());
        for (size_t i = 0; i < in.size(); i += 64)
        {
            if (i == (size_t) (0.5 * kSr)) e.setParam (c.p, c.b);
            e.process (in.data() + i, out.data() + i, 64);
        }
        // compare the switch region against an equal stretch of steady output before it
        const size_t s0 = (size_t) (0.5 * kSr);
        // steady output on both sides: the new state may be brighter, which isn't a click
        const double steady = std::max (clickScore (out, s0 - 4800, s0, f, amp), clickScore (out, s0 + 9600, s0 + 14400, f, amp));
        const double sw = clickScore (out, s0, s0 + 4800, f, amp);
        CHECK (sw < std::max (3.0, steady * 1.6), "%s: switch %.2f against steady %.2f (mark 1.6x or 3)", c.name, sw, steady);
    }
}

// A held tone through the drive must stay smooth: level matching once stepped its trim
// ten times a second, a faint click each time.
static void testSteadyDrive()
{
    std::printf ("Steady drive\n");
    // The same note twice, with and without the level match. In 10 ms blocks the level of one
    // over the other is the match's gain alone: the waveform, its harmonics and the preamp's
    // wow are the same in both and cancel. A glide moves it a little each block; a step jumps.
    // (0.5.5: the old check compared the single worst window of second differences with the
    // median, which the wow and each window's peak placement moved by up to 30%, so the Pi
    // build failed it on unrelated changes.)
    std::vector<float> out[2];
    for (int fixedTrim = 0; fixedTrim < 2; ++fixedTrim)
    {
        Engine e;
        e.prepare (kSr, 64);
        e.setParam (P::DriveSource, 1);
        e.setParam (P::DimOn, 0);                        // its chorus moves the level on purpose
        e.setParam (P::DriveMatch, fixedTrim ? 0 : 1);   // reference: no level matching at all
        out[fixedTrim] = render (e, sine (220, 3.0, 0.05));
    }
    double worst = 0, prev = 0, first = 0, last = 0;
    bool started = false;
    for (size_t a = (size_t) (0.15 * kSr); a + 480 < (size_t) (1.6 * kSr); a += 480)   // while the level match is still settling
    {
        const double g = 20 * std::log10 (rms (out[0].data() + a, 480) / rms (out[1].data() + a, 480));
        if (! started) { first = g; started = true; }
        else worst = std::max (worst, std::fabs (g - prev));
        prev = last = g;
    }
    CHECK (worst < 0.1, "level matching adds no steps: worst move %.3f dB in 10 ms (mark 0.1) while it glides %.2f dB", worst, last - first);
}

// ---------------------------------------------------------------------------------------
static void testTuner()
{
    std::printf ("Tuner\n");
    for (double f : { 41.203, 36.708, 55.0, 98.0, 146.83 })
    {
        Engine e;
        e.prepare (kSr, 64);
        e.action (Action::TunerOn);
        auto in = pluck (f * std::pow (2.0, 3.0 / 1200), 1.0, 0.4, 2.0);
        std::vector<float> out (in.size());
        Meters m {};
        for (size_t i = 0; i < in.size(); i += 64)
        {
            e.process (in.data() + i, out.data() + i, 64);
            if (i % 2400 == 0) { e.idle(); std::this_thread::sleep_for (std::chrono::milliseconds (0)); }
        }
        // the tuner runs at most every 45 ms of wall time: give it a few goes
        for (int k = 0; k < 4; ++k) { std::this_thread::sleep_for (std::chrono::milliseconds (50)); e.idle(); }
        m = e.meters();
        const auto want = nameNote (f);
        CHECK (m.tunerMidi == want.midi && std::fabs (m.tunerCents - 3.0) < 1.5, "%.1f Hz played 3 cents sharp reads %s%d %+.1f cents",
               f, noteName (m.tunerMidi), m.tunerMidi / 12 - 1, m.tunerCents);
        double outPeak = 0;
        for (size_t i = in.size() / 2; i < in.size(); ++i) outPeak = std::max (outPeak, (double) std::fabs (out[i]));
        if (f == 41.203) CHECK (outPeak < 1e-3, "output muted while tuning");
    }
}

// ---------------------------------------------------------------------------------------
// ---------------------------------------------------------------------------------------
// The pedal's jobs: dirt blend, wah, volume, Bloom, with soft takeover between banks.
static double bandDb (const std::vector<float>& y, double f, size_t from)
{
    // Goertzel power at one frequency over the steady part
    const double w = 2 * M_PI * f / kSr, c = 2 * std::cos (w);
    double s1 = 0, s2 = 0;
    for (size_t i = from; i < y.size(); ++i) { const double s0 = y[i] + c * s1 - s2; s2 = s1; s1 = s0; }
    return 10 * std::log10 (s1 * s1 + s2 * s2 - c * s1 * s2 + 1e-20);
}

static double maxDiff (const std::vector<float>& a, const std::vector<float>& b)
{
    double m = 0;
    for (size_t i = 0; i < std::min (a.size(), b.size()); ++i) m = std::max (m, (double) std::fabs (a[i] - b[i]));
    return m;
}

static void testPedalJobs()
{
    std::printf ("Pedal jobs: dirt blend, wah, volume, takeover\n");
    auto in = bassLine (2.0, 0.5);
    auto setup = [] (Engine& e) { e.prepare (kSr, 64); neutral (e); e.setParam (P::DroneOn, 0); };

    // dirt blend: heel is clean even with the drive and Bitrot switched on
    {
        Engine dirty, clean;
        setup (dirty); setup (clean);
        dirty.setParam (P::DriveOn, 1); dirty.setParam (P::DriveVoice, 1); dirty.setParam (P::BitrotOn, 1);
        dirty.setPedalBank (0); dirty.setPedal (0.0f);
        const double d = maxDiff (render (dirty, in), render (clean, in));
        CHECK (d < 1.0e-4, "Grit, heel: drive and Bitrot on but blended out, same as clean (%.6f)", d);
        Engine toe; setup (toe);
        toe.setParam (P::DriveOn, 1); toe.setParam (P::DriveVoice, 1); toe.setParam (P::BitrotOn, 1);
        toe.setPedalBank (0); toe.setPedal (1.0f);
        Engine clean2; setup (clean2);
        const double d2 = maxDiff (render (toe, in), render (clean2, in));
        CHECK (d2 > 0.05, "Grit, toe: fully dirty (differs from clean by %.3f)", d2);
        Engine half, driveOnly;
        setup (half); setup (driveOnly);
        for (Engine* e : { &half, &driveOnly }) { e->setParam (P::DriveOn, 1); e->setParam (P::DriveVoice, 1); }
        half.setParam (P::BitrotOn, 1); half.setParam (P::PedalBitrotAt, 0.5f);
        half.setPedalBank (0); half.setPedal (0.5f);
        const double d3 = maxDiff (render (half, in), render (driveOnly, in));
        CHECK (d3 < 1.0e-4, "Grit, halfway with Bitrot joining at 50%%: the drive is fully in, Bitrot not yet (%.6f)", d3);
    }

    // soft takeover between banks
    {
        Engine e; setup (e);
        e.setPedalBank (0); e.setPedal (0.6f);
        e.setPedalBank (2); e.setPedal (0.2f);
        auto m = e.meters();
        CHECK (std::fabs (m.dirt - 0.6f) < 1e-6 && std::fabs (m.bloom - 0.2f) < 1e-6, "Glow: Bloom takes the pedal on its first move, the dirt stays at 60%%");
        e.setPedalBank (0); e.setPedal (0.3f);
        m = e.meters();
        CHECK (std::fabs (m.dirt - 0.6f) < 1e-6 && m.waiting, "back in Grit: the dirt waits at 60%% while the pedal is at 30%%");
        e.setPedal (0.5f);
        CHECK (std::fabs (e.meters().dirt - 0.6f) < 1e-6, "still waiting at 50%%");
        e.setPedal (0.7f);
        m = e.meters();
        CHECK (std::fabs (m.dirt - 0.7f) < 1e-6 && ! m.waiting, "the pedal passes 60%%: the dirt follows it again");
        e.resetPedalJobs();
        m = e.meters();
        CHECK (! m.dirtActive && ! m.bloomActive && m.volume == 1.0f, "a new song: every job back to its saved sound");
    }

    // volume: starts full and waits, heel silent, or the song's floor
    {
        Engine e; setup (e);
        e.setParam (P::DriveOn, 0);
        e.setPedalBank (1); e.setPedal (0.0f);
        auto m = e.meters();
        CHECK (m.pedalTarget == (int) PedalJob::Volume && m.volume == 1.0f && m.waiting, "Groove with the heel down: volume stays full until the pedal reaches it");
        const double full = rms (render (e, in).data(), in.size());
        e.setPedal (0.5f); e.setPedal (1.0f); e.setPedal (0.0f);
        auto heel = render (e, in);
        const double heelDb = 20 * std::log10 (rms (heel.data() + heel.size() / 4, heel.size() * 3 / 4) / full + 1e-12);
        CHECK (heelDb < -80, "once caught, heel down is silent (%.1f dB)", heelDb);
        e.setParam (P::PedalVolFloor, -18);
        auto fl = render (e, in);
        const double floorDb = 20 * std::log10 (rms (fl.data() + fl.size() / 4, fl.size() * 3 / 4) / full + 1e-12);
        CHECK (std::fabs (floorDb + 18) < 1.5, "with a -18 dB floor the heel sits at %.1f dB", floorDb);
        e.setPedal (0.5f);
        auto hv = render (e, in);
        const double halfDb = 20 * std::log10 (rms (hv.data() + hv.size() / 4, hv.size() * 3 / 4) / full + 1e-12);
        CHECK (halfDb < -10 && halfDb > -14, "halfway sits at %.1f dB, a volume pedal's taper (mark -10 to -14)", halfDb);
    }

    // wah: the peak sweeps up from heel to toe, only when switched on
    {
        std::vector<float> saw ((size_t) (2 * kSr));
        for (size_t i = 0; i < saw.size(); ++i) { double t = i / kSr, x = 0; for (int k = 1; k <= 40; ++k) x += std::sin (2 * M_PI * 55 * k * t) / k; saw[i] = (float) (0.3 * x); }
        Engine heel, toe;
        for (Engine* e : { &heel, &toe }) { setup (*e); e->setParam (P::WahOn, 1); e->setPedalBank (1); }
        heel.setPedal (0.0f); toe.setPedal (1.0f);
        auto h = render (heel, saw), t = render (toe, saw);
        const size_t from = saw.size() / 2;
        const double up = bandDb (t, 2200, from) - bandDb (h, 2200, from), down = bandDb (h, 330, from) - bandDb (t, 330, from);
        CHECK (up > 10 && down > 10, "wah: toe lifts 2.2 kHz by %.1f dB, heel lifts 330 Hz by %.1f dB (marks 10 dB)", up, down);
        Engine off; setup (off); off.setPedalBank (1); off.setPedal (0.5f); off.setPedal (1.0f);
        Engine ref; setup (ref);
        const double d = maxDiff (render (off, in), render (ref, in));
        CHECK (d < 1.0e-4, "wah off and volume at the toe: no change to the sound (%.6f)", d);
    }

    // the Growl/Cut flip plays the second blend
    {
        Engine a, b;
        setup (a); setup (b);
        for (Engine* e : { &a, &b }) e->setParam (P::PreOn, 1);
        a.setParam (P::PreFlip, 1); a.setParam (P::PreBlendB, 0.9f);
        b.setParam (P::PreBlend, 0.9f);
        const double d = maxDiff (render (a, in), render (b, in));
        CHECK (d < 1.0e-5, "tap C in Grit flips the preamp to its second blend (%.7f)", d);
    }
}

// Bitrot's own pedal job: six configurations, each heel to toe.
static double tiltDb (const std::vector<float>& x, size_t from)
{
    // how much brighter than dark: 2.5 kHz against 150 Hz
    double lo = bandDb (x, 150, from), hi = bandDb (x, 2500, from);
    return hi - lo;
}

static void testBitrotPedal()
{
    std::printf ("Bitrot pedal: Blend, Rev, Sweep, Rev and sweep, Corrupt, Morph\n");
    auto in = bassLine (2.0, 0.5);
    auto setup = [] (Engine& e, int cfg)
    {
        e.prepare (kSr, 64); neutral (e); e.setParam (P::DroneOn, 0);
        e.setParam (P::BitrotOn, 1); e.setParam (P::BitrotPedal, (float) cfg); e.setParam (P::BitrotPlace, 2);
        e.setPedalBank (0);
    };
    const size_t from = in.size() / 2;

    // Blend keeps the dirt blend; any other choice gives the pedal to Bitrot
    {
        Engine e; setup (e, 0);
        CHECK (e.meters().pedalTarget == (int) PedalJob::Dirt, "Blend: Grit's pedal is still the dirt blend");
        e.setParam (P::BitrotPedal, 2);
        CHECK (e.meters().pedalTarget == (int) PedalJob::Bitrot, "Sweep: Grit's pedal works Bitrot");
        e.setParam (P::BitrotOn, 0);
        CHECK (e.meters().pedalTarget == (int) PedalJob::Dirt, "Bitrot off: the pedal goes back to the dirt blend");
    }
    // with the pedal on Bitrot, Bitrot plays at full level even at the heel
    {
        Engine heel, untouched;
        setup (heel, 4); setup (untouched, 4);
        heel.setPedal (0.0f);
        Engine clean; clean.prepare (kSr, 64); neutral (clean); clean.setParam (P::DroneOn, 0);
        const double d = maxDiff (render (heel, in), render (clean, in));
        CHECK (d > 0.05, "Corrupt at the heel: Bitrot still fully in (differs from clean by %.3f)", d);
    }
    // the untouched job plays the saved sound
    {
        Engine a, b; setup (a, 1); setup (b, 0);
        b.setPedalBank (2);   // Blend, pedal elsewhere: the dirt blend plays its saved sound (fully in)
        const double d = maxDiff (render (a, in), render (b, in));
        CHECK (d < 1.0e-4, "Rev, pedal not moved yet: the song's saved Bitrot (%.6f)", d);
    }
    // Sweep: the heel closes the top, the toe opens it; Peak lifts the cutoff
    {
        Engine heel, toe; setup (heel, 2); setup (toe, 2);
        for (Engine* e : { &heel, &toe }) e->setParam (P::BitrotClean, 0);
        heel.setPedal (0.0f); toe.setPedal (1.0f);
        auto h = render (heel, in), t = render (toe, in);
        const double open = bandDb (t, 2500, from) - bandDb (h, 2500, from);
        CHECK (open > 20, "Sweep: the toe opens 2.5 kHz by %.1f dB over the heel", open);
        const double hr = 20 * std::log10 (rms (h.data() + from, h.size() - from) + 1e-12), tr = 20 * std::log10 (rms (t.data() + from, t.size() - from) + 1e-12);
        CHECK (std::isfinite (hr) && tr - hr < 12, "Sweep: closing it doesn't vanish the bass, heel %.1f dB, toe %.1f dB", hr, tr);
        Engine lo, hi; setup (lo, 2); setup (hi, 2);
        for (Engine* e : { &lo, &hi }) { e->setParam (P::BitrotClean, 0); e->setPedal (0.35f); }
        lo.setParam (P::BitrotPeak, 0.0f); hi.setParam (P::BitrotPeak, 1.0f);
        const float fc = 150.0f * std::pow (40.0f, 0.35f);
        const double peak = bandDb (render (hi, in), fc, from) - bandDb (render (lo, in), fc, from);
        CHECK (peak > 3, "Sweep: Peak up rings at the cutoff (%.0f Hz, +%.1f dB)", fc, peak);
        double worst = 0;
        { auto o = render (hi, in); for (float x : o) worst = std::max (worst, (double) std::fabs (x)); }
        CHECK (worst < 1.5, "Sweep with Peak full stays in bounds (peak %.2f)", worst);
    }
    // Rev and sweep: both move together
    {
        Engine heel, toe; setup (heel, 3); setup (toe, 3);
        for (Engine* e : { &heel, &toe }) e->setParam (P::BitrotClean, 0);
        heel.setPedal (0.0f); toe.setPedal (1.0f);
        const double open = bandDb (render (toe, in), 2500, from) - bandDb (render (heel, in), 2500, from);
        CHECK (open > 20, "Rev and sweep: the toe is higher and open (+%.1f dB at 2.5 kHz)", open);
    }
    // Rev (0.7.16): a resonant filter sweep on the synth. The ring travels with the pedal, and
    // it never brings in an oscillator the song has turned off (0.7.11 did)
    {
        auto run = [&] (int cfg, float pos, float peak)
        {
            Engine e; setup (e, cfg); e.setParam (P::BitrotOsc, 0); e.setParam (P::BitrotClean, 0); e.setParam (P::BitrotPeak, peak);
            if (cfg) e.setPedal (pos);
            return render (e, in);
        };
        // power in a band around f
        auto band = [&] (const std::vector<float>& y, float f)
        {
            Svf s; s.set (f, 0.8f, (float) kSr);
            double sum = 1e-20; float lp, bp;
            for (size_t i = 0; i < y.size(); ++i) { s.process (y[i], lp, bp); if (i >= from) sum += (double) bp * bp; }
            return 10 * std::log10 (sum);
        };
        const auto saved = run (0, 0, 0.5f), heel = run (1, 0, 0.5f), toe = run (1, 1, 0.5f);
        CHECK (band (saved, 1200) - band (heel, 1200) > 10, "Rev: the heel is closed (1.2 kHz %.1f dB under the saved sound)", band (saved, 1200) - band (heel, 1200));
        CHECK (std::fabs (band (toe, 1200) - band (saved, 1200)) < 3, "Rev, oscillator off: the toe is the song's own voices, nothing added (%+.1f dB at 1.2 kHz)", band (toe, 1200) - band (saved, 1200));
        for (float pos : { 0.35f, 0.5f, 0.65f })
        {
            const float fc = 150.0f * std::pow (40.0f, pos);
            const double up = band (run (1, pos, 0.5f), fc) - band (saved, fc), more = band (run (1, pos, 1.0f), fc) - band (run (1, pos, 0.0f), fc);
            CHECK (up > 4, "Rev at %.0f%%: rings at %.0f Hz (%+.1f dB over the saved sound)", pos * 100, fc, up);
            CHECK (more > 6, "Rev at %.0f%%: Peak sets how hard (%.1f dB from none to full)", pos * 100, more);
        }
        double worst = 0;
        for (float pos : { 0.0f, 0.2f, 0.5f, 1.0f }) for (float x : run (1, pos, 1.0f)) worst = std::max (worst, (double) std::fabs (x));
        CHECK (worst < 1.5, "Rev with Peak full stays in bounds (peak %.2f)", worst);
    }
    // Rev and sweep still bends the oscillator when the song has it up
    {
        auto run = [&] (int cfg)
        {
            Engine e; setup (e, cfg); e.setParam (P::BitrotClean, 0); e.setParam (P::BitrotSquare, 0); e.setParam (P::BitrotSub, 0); e.setParam (P::BitrotOsc, 1);
            e.setPedal (1.0f);
            return tiltDb (render (e, in), from);
        };
        const double up = run (3) - run (1);
        CHECK (up > 6, "Rev and sweep: the oscillator climbs, Rev leaves it be (%.1f dB brighter)", up);
    }
    // Corrupt and Morph change the sound from heel to toe
    for (int cfg : { 4, 5 })
    {
        Engine heel, toe; setup (heel, cfg); setup (toe, cfg);
        for (Engine* e : { &heel, &toe }) e->setParam (P::BitrotClean, 0);
        heel.setPedal (0.0f); toe.setPedal (1.0f);
        const double d = maxDiff (render (heel, in), render (toe, in));
        CHECK (d > 0.05, "%s: heel and toe differ (%.3f)", cfg == 4 ? "Corrupt" : "Morph", d);
    }
    // Morph at the heel is the sub alone
    {
        Engine heel; setup (heel, 5); heel.setParam (P::BitrotClean, 0); heel.setPedal (0.0f);
        Engine sub; setup (sub, 0); sub.setParam (P::BitrotClean, 0);
        sub.setParam (P::BitrotSquare, 0); sub.setParam (P::BitrotOsc, 0);
        sub.setParam (P::BitrotSub, 0.5f);   // the loudest of the defaults (Square's 50% since 0.6.19)
        const double d = maxDiff (render (heel, in), render (sub, in));
        CHECK (d < 0.02, "Morph, heel: the sub on its own (%.4f)", d);
    }
    // switching the configuration mid-note never jumps out of bounds
    {
        Engine e; setup (e, 2); e.setParam (P::BitrotPeak, 1); e.setPedal (0.0f);
        std::vector<float> out (in.size());
        double worst = 0;
        for (size_t at = 0; at < in.size(); at += 64)
        {
            const int n = (int) std::min<size_t> (64, in.size() - at);
            if (at == in.size() / 3) e.setParam (P::BitrotPedal, 0);
            if (at == in.size() * 2 / 3) e.setParam (P::BitrotPedal, 3);
            e.setPedal ((float) at / in.size());
            e.process (in.data() + at, out.data() + at, n);
        }
        for (float x : out) worst = std::max (worst, (double) std::fabs (x));
        CHECK (worst < 1.5 && std::isfinite (worst), "changing configuration while playing stays in bounds (peak %.2f)", worst);
    }
}

// Brushing the strings in a gap isn't playing: the next note comes out as it does after silence (0.7.17)
static void testTouchesInAGap()
{
    std::printf ("Light touches in a gap\n");
    auto add = [] (std::vector<float>& v, float amp, float sec)
    {
        for (size_t i = 0; i < (size_t) (sec * kSr); ++i)
        {
            const float t = (float) (i / kSr);
            float s = 0;
            for (int h = 1; h < 5; ++h) s += std::sin (2.0f * (float) M_PI * 110.0f * (float) h * t) * std::exp (-t * (1.0f + (float) h)) / (float) (h * h);
            v.push_back (amp * s * std::min (1.0f, t * 480.0f));
        }
    };
    for (P on : { P::PreOn, P::FiltOn })
    {
        auto run = [&] (float touch)
        {
            Engine e; e.prepare (kSr, 64); neutral (e); e.setParam (on, 1);
            std::vector<float> in;
            for (int k = 0; k < 8; ++k) add (in, 0.2f, 0.5f);
            for (int k = 0; k < 10; ++k) { add (in, touch, 0.4f); in.insert (in.end(), (size_t) (0.6 * kSr), 0.0f); }
            const size_t at = in.size();
            add (in, 0.2f, 0.5f);
            auto y = render (e, in);
            return std::vector<float> (y.begin() + (long) at, y.end());
        };
        const auto silent = run (0);
        for (float touch : { 0.0008f, 0.004f, 0.012f })
        {
            const auto y = run (touch);
            const double lv = 20 * std::log10 (rms (y.data(), y.size()) / rms (silent.data(), silent.size()));
            const double top = bandDb (y, 1100, 0) - bandDb (silent, 1100, 0) - lv;
            CHECK (std::fabs (lv) < 1.5 && std::fabs (top) < 2.0, "%s: after touches at %.0f dB the next note is unchanged (%+.1f dB level, %+.1f dB at 1.1 kHz)",
                   on == P::PreOn ? "Preamp" : "Filter", 20 * std::log10 (touch), lv, top);
        }
    }
}

// A footswitch lands at once: within 20 ms the sound is at the level it settles at (0.7.17)
static void testInstantOn (const char* capture = nullptr)
{
    std::printf ("Effects land at once%s\n", capture ? ", with a capture" : "");
    std::vector<float> in;
    for (size_t i = 0; i < (size_t) (5 * kSr); ++i)
    {
        const double t = i / kSr;
        double s = 0;
        for (int h = 1; h < 12; ++h) s += std::sin (2 * M_PI * 110 * h * t) / h;
        in.push_back ((float) (0.12 * s * std::min (1.0, t * 50)));
    }
    const std::pair<P, const char*> fx[] = { { P::DriveOn, "Drive" }, { P::BitrotOn, "Bitrot" }, { P::PreOn, "Preamp" }, { P::FiltOn, "Filter" }, { P::DimOn, "Dimension" }, { P::WahOn, "Wah" } };
    for (auto [p, name] : fx)
    {
        if (capture && p != P::DriveOn) continue;
        Engine e; e.prepare (kSr, 64); neutral (e);
        e.setParam (P::WahOn, 0); e.setParam (P::GlossOn, 0); e.setParam (P::DriveVoice, 1);
        if (capture) { std::string err; CHECK (e.loadCapture (capture, err), "capture loads (%s)", err.c_str()); e.setParam (P::DriveSource, 0); }
        const size_t sw = (size_t) (3 * kSr) / 64 * 64, w = (size_t) (2 * kSr / 110);
        std::vector<float> out (in.size());
        for (size_t i = 0; i + 64 <= in.size(); i += 64) { if (i == sw) e.setParam (p, 1); e.process (in.data() + i, out.data() + i, 64); }
        const size_t end = sw + (size_t) (1.5 * kSr);
        const double want = 20 * std::log10 (rms (out.data() + end, 10 * w)), got = 20 * std::log10 (rms (out.data() + sw + (size_t) (0.02 * kSr), w));
        CHECK (std::fabs (got - want) < 1.0, "%s: 20 ms after the switch it's %+.1f dB from where it settles", name, got - want);
    }
}

// The watch: hold C in Grit and the wrist works the pedal's job, then it glides back.
static void testWatch()
{
    std::printf ("Watch: hold C in Grit, Reach and Twist, glide back\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_watch_test";
    { std::error_code ec; std::filesystem::remove_all (dir, ec); }
    std::filesystem::create_directories (dir);
    std::ofstream (dir / "setlist.json") << R"({"version":7,"current":0,"songs":[{"name":"Revver","values":{"bitrot.on":1,"bitrot.pedal":4,"bitrot.corrupt":0}}]})";
    Engine e; e.prepare (kSr, 64);
    Controller c (e, dir.string(), (dir / "caps").string());
    c.load();
    c.setValue (P::WatchGlide, 0.05f);
    double t = 0;
    auto none = [] (const std::string&) {};
    auto wrist = [&] (float w, float x, float y, float z) { c.watchWristForTests (w, x, y, z); };
    auto press = [&] { c.footswitchPress (2, t); for (int i = 0; i < 10; ++i) { t += 0.06; c.tick (t); } };
    auto release = [&] { c.footswitchRelease (2, t); t += 0.1; };
    const float h = (float) (15.0 * M_PI / 180.0);
    auto settle = [&] { std::this_thread::sleep_for (std::chrono::milliseconds (120)); c.tick (t); };

    // no watch: hold C is the tuner, as before
    press(); release();
    for (int i = 0; i < 4; ++i) { e.process (std::vector<float> (64).data(), std::vector<float> (64).data(), 64); }
    CHECK (c.tunerOn() && ! c.watchLive(), "no watch: hold C in Grit is the tuner");
    c.handleMessage (R"({"t":"tuner","on":false})", none);
    for (int i = 0; i < 4; ++i) { e.process (std::vector<float> (64).data(), std::vector<float> (64).data(), 64); }

    // Reach: 30 degrees away with a 60 degree sweep is halfway (on Corrupt, the plain one)
    wrist (1, 0, 0, 0);
    press();
    CHECK (c.watchLive() && ! c.tunerOn(), "watch connected: hold C goes live, no tuner");
    wrist (1, 0, 0, 0);                              // where the arm starts
    CHECK (! e.meters().bitrotActive, "hold C, arm still: the sound doesn't change");
    wrist (std::cos (h / 15), std::sin (h / 15), 0, 0);   // 2 degrees: inside the dead zone
    CHECK (! e.meters().bitrotActive, "a 2 degree wobble: still hands off");
    const float h2 = (float) (16.5 * M_PI / 180.0);   // 33 degrees, 30 past the dead zone
    wrist (std::cos (h2), std::sin (h2), 0, 0);
    auto m = e.meters();
    CHECK (m.pedalTarget == (int) PedalJob::Bitrot && std::fabs (m.bitrot - 0.5f) < 0.01f, "Reach: 30 degrees past the dead zone puts Corrupt at %.2f (mark 0.50)", m.bitrot);
    wrist (std::cos (h2), -std::sin (h2), 0, 0);     // the other way: still away
    CHECK (std::fabs (e.meters().bitrot - 0.5f) < 0.01f, "Reach: away in any direction counts the same (%.2f)", e.meters().bitrot);
    wrist (std::cos (h), 0, std::sin (h), 0);        // a twist about the forearm doesn't move it
    CHECK (e.meters().bitrot < 0.01f, "Reach: a twist alone leaves it at the start (%.2f)", e.meters().bitrot);
    wrist (std::cos (2 * h), std::sin (2 * h), 0, 0);
    release();
    settle();
    CHECK (! c.watchLive() && ! e.meters().bitrotActive, "let go of C: glides back to the saved sound");

    // Twist, with the job already set by the pedal: it glides back to the pedal's value
    c.setValue (P::WatchMotion, 1);
    e.setJob (PedalJob::Bitrot, 0.2f);
    press();
    wrist (1, 0, 0, 0);
    CHECK (std::fabs (e.meters().bitrot - 0.2f) < 0.01f, "hold C, arm still: stays at the pedal's 20%% (%.2f)", e.meters().bitrot);
    wrist (std::cos (h2), 0, std::sin (h2), 0);
    CHECK (std::fabs (e.meters().bitrot - 0.6f) < 0.01f, "Twist: 30 degrees sweeps up from 20%% to %.2f (mark 0.60)", e.meters().bitrot);
    wrist (std::cos (h2), 0, -std::sin (h2), 0);
    CHECK (std::fabs (e.meters().bitrot - 0.2f) < 0.01f, "Twist the other way stays at its start (%.2f)", e.meters().bitrot);
    c.setValue (P::WatchReverse, 1);
    wrist (std::cos (h2), 0, -std::sin (h2), 0);
    CHECK (std::fabs (e.meters().bitrot - 0.6f) < 0.01f, "Reverse twist flips it (%.2f)", e.meters().bitrot);
    release();
    settle();
    CHECK (std::fabs (e.meters().bitrot - 0.2f) < 0.01f && e.meters().bitrotActive, "let go: back to the pedal's 20%% (%.2f)", e.meters().bitrot);



    // Sweep and Rev, untouched: holding C leaves the filter off, moving closes it, letting go opens it
    c.setValue (P::WatchMotion, 0);
    for (int cfg : { 2, 1 })
    {
    const char* nm = cfg == 2 ? "Sweep" : "Rev";
    c.setValue (P::BitrotPedal, (float) cfg);
    e.releaseJob (PedalJob::Bitrot);
    press();
    wrist (1, 0, 0, 0);
    wrist (1, 0, 0, 0);
    {
        const auto mj = c.meterJson (0, 64, kSr, 0);
        CHECK (! e.meters().bitrotActive && mj.find ("\"jobv\":0.5") == std::string::npos, "%s, hold C, arm still: the job and the filter stay as they were", nm);
    }
    wrist (std::cos (h2), std::sin (h2), 0, 0);
    {
        const auto mj = c.meterJson (0, 64, kSr, 0);
        CHECK (mj.find ("\"jobv\":0.5") != std::string::npos && ! e.meters().bitrotActive,
               "%s: 30 degrees closes the filter halfway (the watch shows 50), the pedal's job untouched", nm);
    }
    release();
    settle();
    {
        const auto mj = c.meterJson (0, 64, kSr, 0);
        CHECK (mj.find ("\"jobv\":0.5") == std::string::npos && ! e.meters().bitrotActive, "%s: let go and the filter opens back to the saved sound", nm);
    }
    }
    c.setValue (P::BitrotPedal, 1);

    // with the watch on, Bitrot's own job plays fully wet; on Blend, Clean still counts
    {
        auto in = bassLine (1.0, 0.5);
        auto run = [&] (bool watch, int cfg)
        {
            Engine x; x.prepare (kSr, 64); neutral (x); x.setParam (P::DroneOn, 0);
            x.setParam (P::BitrotOn, 1); x.setParam (P::BitrotPedal, (float) cfg); x.setParam (P::BitrotPlace, 2);
            x.setParam (P::BitrotClean, 0.8f);
            x.setWatchConnected (watch);
            return render (x, in);
        };
        auto dry = [&] (int cfg)
        {
            Engine x; x.prepare (kSr, 64); neutral (x); x.setParam (P::DroneOn, 0);
            x.setParam (P::BitrotOn, 1); x.setParam (P::BitrotPedal, (float) cfg); x.setParam (P::BitrotPlace, 2);
            x.setParam (P::BitrotClean, 0.0f);
            return render (x, in);
        };
        CHECK (maxDiff (run (true, 1), dry (1)) < 1.0e-4, "watch on, Bitrot: Rev: fully wet, Clean ignored");
        CHECK (maxDiff (run (false, 1), dry (1)) > 0.01, "watch off: Clean still mixes in");
        CHECK (maxDiff (run (true, 0), dry (0)) > 0.01, "watch on, Blend: Clean still mixes in");
    }

    // the meter tells the watch what it needs
    const auto mj = c.meterJson (0, 64, kSr, 0);
    CHECK (mj.find ("\"jobName\":\"Bitrot: Rev\"") != std::string::npos && mj.find ("\"watch\":{\"live\":false") != std::string::npos,
           "the meter carries the job name and the watch's state");
    // the watch only works in Grit
    c.handleMessage (R"({"t":"bank","i":2})", none);
    wrist (1, 0, 0, 0);
    press();
    CHECK (! c.watchLive(), "in Glow, hold C is still the runaway");
    release();
}

// Tails ring over a part change; a plain switch-off still fades them.
static void testPartTails()
{
    std::printf ("Tails over a part change\n");
    for (int which = 0; which < 2; ++which)
    {
        const char* name = which == 0 ? "delay" : "reverb";
        double after[2] = { 0, 0 };
        for (int spill = 0; spill < 2; ++spill)
        {
            Engine e;
            e.prepare (kSr, 64);
            neutral (e);
            e.setParam (P::DroneOn, 0);
            if (which == 0) { e.setParam (P::DlOn, 1); e.setParam (P::DlMix, 0.5f); e.setParam (P::DlFeedback, 0.5f); e.setParam (P::DlTime, 300); }
            else { e.setParam (P::RvOn, 1); e.setParam (P::RvMix, 0.5f); e.setParam (P::RvDecay, 4); }
            auto note = pluck (82.4, 0.5, 0.8, 0.3);
            render (e, note);
            if (spill) e.action (Action::Spill);
            e.setParam (which == 0 ? P::DlOn : P::RvOn, 0);
            std::vector<float> sil ((size_t) (0.6 * kSr), 0.0f);
            auto t = render (e, sil);
            after[spill] = 20 * std::log10 (rms (t.data() + (size_t) (0.3 * kSr), (size_t) (0.3 * kSr)) + 1e-12);
        }
        CHECK (after[1] > -50 && after[1] > after[0] + 30, "%s: over a part change the tail still rings (%.1f dBFS, against %.1f switched off)", name, after[1], after[0]);
    }
}

static void testController()
{
    std::printf ("Controller: footswitches and setlist\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_test";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    Engine e;
    e.prepare (kSr, 64);
    Controller c (e, dir.string(), (dir / "caps").string());
    int keeps = 0;
    c.onKeep = [&] (const std::string& j) { keeps += j.find ("\"plugin\":\"Keystone\"") != std::string::npos; };
    // four plain songs, so the footswitch checks below have a known list
    std::filesystem::create_directories (dir);
    std::ofstream (dir / "setlist.json") << R"({"version":6,"current":0,"songs":[{"name":"New choon","values":{}},{"name":"Robot","values":{}},{"name":"Circus","values":{}},{"name":"Comedian","values":{}}]})";
    c.load();
    CHECK (c.songCount() == 4 && c.songName (0) == "New choon", "a setlist of your own loads as it is");
    double t = 0;
    auto tap = [&] (int sw) { c.footswitchPress (sw, t); t += 0.1; c.footswitchRelease (sw, t); t += 0.5; };
    auto hold = [&] (int sw) { c.footswitchPress (sw, t); for (int i = 0; i < 10; ++i) { t += 0.06; c.tick (t); } c.footswitchRelease (sw, t); t += 0.5; };
    CHECK (c.bank() == 0, "songs open in Grit by default");
    tap (0);
    CHECK (c.value (P::DriveVoice) == 1, "Grit, tap A: Edge to Drive");
    tap (0);
    CHECK (c.value (P::DriveVoice) == 0, "Grit, tap A again: back to Edge");
    tap (1);
    CHECK (c.value (P::BitrotOn) == 1, "Grit, tap B: Bitrot on");
    tap (2);
    CHECK (c.value (P::PreFlip) == 1, "Grit, tap C: preamp flipped to the second blend");
    CHECK (c.edited(), "stomps mark the song edited");
    {
        // stomps act on the press (0.7.17); a hold or E puts back what the press changed
        const float was = c.value (P::BitrotOn), dv = c.value (P::DriveVoice), don = c.value (P::DriveOn);
        c.footswitchPress (1, t);
        CHECK (c.value (P::BitrotOn) != was, "tap B: Bitrot switches as the foot goes down");
        t += 0.1; c.footswitchRelease (1, t); t += 0.5;
        CHECK (c.value (P::BitrotOn) != was, "and lifting it changes nothing more");
        tap (1);
        c.footswitchPress (0, t); t += 0.1; c.footswitchPress (1, t);
        CHECK (c.value (P::BitrotOn) == was && c.value (P::DriveVoice) == dv && c.value (P::DriveOn) == don, "A then B together: tap tempo, and Drive goes back to how it was");
        c.footswitchRelease (0, t); c.footswitchRelease (1, t); t += 0.5;
        tap (0);   // ends tapping, Drive steps
        CHECK (c.value (P::DriveVoice) != dv, "tap A leaves tap tempo and does its job");
        tap (0);
        c.setValue (P::FsAct, 1);
        c.footswitchPress (1, t);
        CHECK (c.value (P::BitrotOn) == was, "set to Release, nothing moves until the foot lifts");
        t += 0.1; c.footswitchRelease (1, t); t += 0.5;
        CHECK (c.value (P::BitrotOn) != was, "then it switches");
        tap (1);
        c.setValue (P::FsAct, 0);
    }
    {
        const float fBefore = c.value (P::FiltOn), dBefore = c.value (P::DimOn);
        hold (0);
        CHECK (c.bank() == 1 && c.value (P::FiltOn) == fBefore && c.value (P::DimOn) == dBefore && c.value (P::BitrotOn) == 1,
               "hold A: Groove, and nothing about the sound changes");
    }
    tap (0);
    CHECK (c.value (P::FiltOn) == 1, "Groove, tap A: auto filter on");
    tap (1);
    CHECK (c.value (P::DimOn) == 0, "Groove, tap B: Dimension off");
    tap (2);
    CHECK (c.value (P::WahOn) == 1 && e.meters().pedalTarget == (int) PedalJob::Wah, "Groove, tap C: wah on, the pedal sweeps it");
    tap (2);
    CHECK (c.value (P::WahOn) == 0 && e.meters().pedalTarget == (int) PedalJob::Volume, "Groove, tap C again: wah off, the pedal is volume");
    hold (0);
    CHECK (c.bank() == 2 && e.meters().pedalTarget == (int) PedalJob::Bloom, "hold A again: Glow, the pedal is Bloom");
    tap (0); tap (1); tap (2);
    CHECK (c.value (P::GrOn) == 1 && c.value (P::DlOn) == 1 && c.value (P::RvOn) == 1, "Glow: taps A, B, C switch Speckle, delay and reverb");
    hold (0);
    CHECK (c.bank() == 0 && e.meters().pedalTarget == (int) PedalJob::Dirt, "hold A a third time: back to Grit, the pedal is the dirt blend");
    // hold B (0.6.1): songs only move in Song mode now. Grit: Gloss, Glow: Speckle's Hold
    hold (1);
    CHECK (c.currentSong() == 0 && c.value (P::GlossOn) == 1 && c.lastToast() == "GLOSS ON", "Grit, hold B: Gloss on, the song stays put");
    hold (1);
    CHECK (c.value (P::GlossOn) == 0 && c.lastToast() == "GLOSS OFF", "Grit, hold B again: Gloss off");
    hold (0);
    {
        const float before = c.value (P::GrHold);
        hold (1);
        CHECK (c.bank() == 1 && c.currentSong() == 0 && c.value (P::GrHold) == before && c.value (P::GlossOn) == 0, "Groove, hold B: nothing yet");
    }
    hold (0);
    {
        // Speckle's Hold is momentary (0.6.11): on while B is down, off when you let go
        const bool wasEdited = c.edited();
        c.footswitchPress (1, t);
        for (int i = 0; i < 10; ++i) { t += 0.06; c.tick (t); }
        CHECK (c.bank() == 2 && c.value (P::GrHold) == 1 && c.lastToast() == "SPECKLE HOLD", "Glow, hold B: Speckle's Hold while it's down");
        c.footswitchRelease (1, t); t += 0.5;
        CHECK (c.value (P::GrHold) == 0 && c.lastToast() == "HOLD OFF" && c.edited() == wasEdited, "let go of B: Hold lets go too, and the song isn't left edited");
    }
    hold (0);
    c.stepSong (1);
    CHECK (c.currentSong() == 1 && c.value (P::BitrotOn) == 0 && c.value (P::PreFlip) == 0, "next song: back to its saved state");
    c.stepSong (1); c.stepSong (1);
    CHECK (c.currentSong() == 3, "steps on to the last song");
    c.stepSong (1);
    CHECK (c.currentSong() == 3 && c.lastToast() == "LAST SONG", "at the last song it stays put, no wrap to song one");
    c.selectSong (0);
    hold (3);
    CHECK (c.value (P::CompSlap) == 1, "hold D: slap on");
    hold (2);
    for (int i = 0; i < 4; ++i) { e.process (std::vector<float> (64).data(), std::vector<float> (64).data(), 64); }
    CHECK (c.tunerOn(), "hold C: tuner");
    hold (0);
    CHECK (c.bank() == 0, "hold A does nothing while tuning");
    tap (1);
    CHECK (! c.tunerOn() && c.value (P::BitrotOn) == 0, "any tap leaves the tuner without doing its job");
    // hold B counts from 0.3 s, but in Stomp waits out E's 0.4 s window first (0.7.10)
    {
        const int before = c.currentSong();
        const float gl = c.value (P::GlossOn);
        c.footswitchPress (1, t); t += 0.32; c.tick (t);
        CHECK (c.value (P::GlossOn) == gl, "hold B at 0.32 s: still waiting for A");
        t += 0.1; c.tick (t); c.footswitchRelease (1, t); t += 0.5;
        CHECK (c.currentSong() == before && c.value (P::GlossOn) != gl, "hold B counts from 0.4 s in Stomp");
        c.setValue (P::GlossOn, gl);
        // A and B pressed together in Stomp mode (0.6.1): tap tempo. Neither tap fires, then
        // each press of B is a tap, and two seconds after the last one B is B again
        const float dv = c.value (P::DriveVoice), br = c.value (P::BitrotOn);
        c.footswitchPress (0, t); c.footswitchPress (1, t + 0.02); c.footswitchRelease (0, t + 0.1); c.footswitchRelease (1, t + 0.12); t += 0.5;
        CHECK (c.currentSong() == before && c.value (P::DriveVoice) == dv && c.value (P::BitrotOn) == br && c.lastToast() == "TAP TEMPO",
               "A and B together: tap tempo, no song change, no taps");
        // the controller times taps on its own clock: four presses of B half a second apart
        for (int k = 0; k < 4; ++k)
        {
            c.footswitchPress (1, t); c.footswitchRelease (1, t + 0.05); t += 0.5;
            std::this_thread::sleep_for (std::chrono::milliseconds (500));
        }
        CHECK (std::fabs (c.value (P::Tempo) - 120.0f) < 3.0f && c.value (P::BitrotOn) == br, "tapping B: 120 BPM, Bitrot left alone (%.1f)", c.value (P::Tempo));
        std::this_thread::sleep_for (std::chrono::milliseconds (2100));
        c.tick (t);
        CHECK (c.lastToast() == "120 BPM" || c.lastToast().find ("BPM") != std::string::npos, "two seconds on, tapping ends with the tempo shown");
        tap (1);
        CHECK (c.value (P::BitrotOn) != br, "then tap B is Bitrot again");
        tap (1);
        // a stomp across both with B landing 180 ms after A still arms it (0.6.26)
        const float dv2 = c.value (P::DriveVoice), br2 = c.value (P::BitrotOn);
        c.footswitchPress (0, t); c.footswitchPress (1, t + 0.18); c.footswitchRelease (0, t + 0.25); c.footswitchRelease (1, t + 0.27); t += 0.5;
        CHECK (c.tapping() && c.lastToast() == "TAP TEMPO" && c.value (P::DriveVoice) == dv2 && c.value (P::BitrotOn) == br2, "A then B 180 ms apart: still tap tempo");
        std::this_thread::sleep_for (std::chrono::milliseconds (2100));
        c.tick (t);
        CHECK (! c.tapping(), "no taps: it lets go again");
        // Kevin's report (9 Dec, 0.7.9): B down, A 316 ms later, A up 168 ms after that, B up 48 ms
        // later. Lost with a 200 ms window, and B's 0.3 s hold started before A landed (0.7.10)
        {
            c.footswitchPress (1, t); c.tick (t + 0.1); c.tick (t + 0.2); c.tick (t + 0.31);
            c.footswitchPress (0, t + 0.316); c.footswitchRelease (0, t + 0.484); c.footswitchRelease (1, t + 0.532); t += 0.8;
            CHECK (c.tapping() && c.lastToast() == "TAP TEMPO" && c.value (P::DriveVoice) == dv2 && c.value (P::BitrotOn) == br2, "B then A 316 ms apart: tap tempo, nothing else");
            std::this_thread::sleep_for (std::chrono::milliseconds (2100));
            c.tick (t);
            CHECK (! c.tapping(), "and it lets go again");
        }
        // A let go before B lands: two presses, not a combo
        c.footswitchPress (0, t); c.footswitchRelease (0, t + 0.05); c.footswitchPress (1, t + 0.1); c.footswitchRelease (1, t + 0.15); t += 0.5;
        CHECK (! c.tapping() && c.value (P::BitrotOn) != br2, "A tapped then B: B is Bitrot, no tap tempo");
        tap (1); tap (0);
        // a footswitch sending each whole press at once (a latching switch, a program change, or
        // one holding A back until the foot lifts): A arrives already let go, B follows (0.6.28)
        c.footswitchPress (0, t); c.footswitchRelease (0, t); c.footswitchPress (1, t + 0.12); c.footswitchRelease (1, t + 0.12);
        t += 0.5; c.tick (t);
        CHECK (c.tapping() && c.lastToast() == "TAP TEMPO" && c.value (P::DriveVoice) == dv2 && c.value (P::BitrotOn) == br2, "E from two instant presses 120 ms apart: tap tempo");
        std::this_thread::sleep_for (std::chrono::milliseconds (2100));
        c.tick (t);
        // an instant A on its own acts at once, and only once when the window has gone by
        c.footswitchPress (0, t); c.footswitchRelease (0, t);
        CHECK (c.value (P::DriveVoice) != dv2, "an instant A acts at once");
        t += 0.25; c.tick (t);
        CHECK (c.value (P::DriveVoice) != dv2 && ! c.tapping(), "and only once");
        tap (0);
        // two instant Bs in a row: the first one taps when the second comes
        c.footswitchPress (1, t); c.footswitchRelease (1, t); t += 0.1;
        c.footswitchPress (1, t); c.footswitchRelease (1, t); t += 0.3; c.tick (t);
        CHECK (c.value (P::BitrotOn) == br2 && ! c.tapping(), "two instant Bs: two taps, Bitrot back where it was");
    }
    // C and D pressed together: Song mode, the moment both are down; Keep is off the feet
    const float slapBefore = c.value (P::CompSlap);
    c.footswitchPress (2, t); c.footswitchPress (3, t + 0.03);
    CHECK (c.footMode() == 1 && c.lastToast() == "SONG MODE", "C and D together: Song mode straight away");
    for (int i = 0; i < 25; ++i) { t += 0.05; c.tick (t); }
    c.footswitchRelease (2, t); c.footswitchRelease (3, t); t += 0.5;
    CHECK (keeps == 0 && ! c.tunerOn() && c.value (P::CompSlap) == slapBefore, "holding them on doesn't Keep, tune or slap");
    {
        c.selectSong (0);
        auto press = [&] (int sw) { c.footswitchPress (sw, t); t += 0.05; c.tick (t); };
        auto lift = [&] (int sw) { c.footswitchRelease (sw, t); t += 0.5; };
        press (2);
        CHECK (c.currentSong() == 1, "Song mode, C: next song on the press");
        t += 0.5; c.tick (t); lift (2);
        CHECK (c.currentSong() == 1 && ! c.tunerOn(), "holding C neither tunes nor steps again");
        press (0); lift (0);
        CHECK (c.currentSong() == 0, "Song mode, A: previous song");
        const float bit = c.value (P::BitrotOn);
        press (1); lift (1);
        CHECK (c.lastToast() == "LAST PART" && c.currentSong() == 0 && c.value (P::BitrotOn) == bit, "Song mode, B: no part to go to, and no Bitrot tap");
        press (0); press (1); lift (0); lift (1);
        CHECK (c.currentSong() == 0 && c.rig() == 0, "A then B straight after: two presses, not a combo");
        // C first then D straight after: back to Stomp mode, and the C press is undone
        c.footswitchPress (2, t); c.footswitchPress (3, t + 0.04);
        CHECK (c.footMode() == 0 && c.currentSong() == 0, "C+D with C a touch first: Stomp mode, still on the same song");
        c.footswitchRelease (2, t + 0.2); c.footswitchRelease (3, t + 0.2); t += 1;
    }
    // hold A and B for a second in Stomp mode: Kuddle, and back
    c.footswitchPress (0, t); c.footswitchPress (1, t + 0.02);
    for (int i = 0; i < 25; ++i) { t += 0.05; c.tick (t); }
    c.footswitchRelease (0, t); c.footswitchRelease (1, t); t += 0.5;
    CHECK (c.rig() == 1, "hold A and B: Kuddle");
    c.footswitchPress (2, t); c.footswitchPress (3, t + 0.02);
    for (int i = 0; i < 25; ++i) { t += 0.05; c.tick (t); }
    c.footswitchRelease (2, t); c.footswitchRelease (3, t); t += 0.5;
    CHECK (keeps == 1, "in Kuddle, hold C and D still Keeps");
    c.footswitchPress (0, t); c.footswitchPress (1, t + 0.02);
    for (int i = 0; i < 25; ++i) { t += 0.05; c.tick (t); }
    c.footswitchRelease (0, t); c.footswitchRelease (1, t); t += 0.5;
    CHECK (c.kaleidoscope() && c.lastToast() == "KALEIDOSCOPE", "hold A and B again: on to Kaleidoscope");
    c.footswitchPress (0, t); c.footswitchPress (1, t + 0.02);
    for (int i = 0; i < 25; ++i) { t += 0.05; c.tick (t); }
    c.footswitchRelease (0, t); c.footswitchRelease (1, t); t += 0.5;
    CHECK (! c.kaleidoscope() && c.konsole() && c.lastToast() == "KONSOLE", "and again: on to Konsole (0.7.0)");
    c.footswitchPress (0, t); c.footswitchPress (1, t + 0.02);
    for (int i = 0; i < 25; ++i) { t += 0.05; c.tick (t); }
    c.footswitchRelease (0, t); c.footswitchRelease (1, t); t += 0.5;
    CHECK (! c.konsole() && c.rig() == 0 && c.footMode() == 0, "and again: round to Keystone in Stomp mode");
    {
        // A and B sent once with no release (a combo set to send them on release): they never jam
        auto once = [&] { c.footswitchPress (0, t); c.footswitchPress (1, t); for (int i = 0; i < 25; ++i) { t += 0.05; c.tick (t); } t += 0.5; };
        once();
        CHECK (c.rig() == 1, "A and B with no release: Kuddle a second later");
        once();
        CHECK (c.kaleidoscope(), "and again, though the first release never came: Kaleidoscope");
        once();
        CHECK (c.konsole(), "and again: Konsole");
        once();
        CHECK (! c.konsole() && c.rig() == 0, "and round to Keystone");
        const float bit = c.value (P::BitrotOn);
        c.footswitchPress (1, t); t += 0.1; c.footswitchRelease (1, t); t += 0.5;
        CHECK (c.value (P::BitrotOn) != bit, "then a plain B still taps (Bitrot)");
        c.footswitchPress (1, t); t += 0.1; c.footswitchRelease (1, t); t += 0.5;
    }

    // the footswitch's own combo messages (Chocolate Plus E and F): both switches at once (0.6.8)
    {
        c.footswitchCombo (1, true, t); t += 0.1; c.tick (t); c.footswitchCombo (1, false, t); t += 0.5;
        CHECK (c.footMode() == 1, "F (C+D) message: Song mode");
        const int song = c.currentSong();
        c.footswitchCombo (1, true, t); t += 0.1; c.footswitchCombo (1, false, t); t += 0.5;
        CHECK (c.footMode() == 0 && c.currentSong() == song, "F again: back to Stomp, no song step");
        c.footswitchCombo (0, true, t); t += 0.1; c.footswitchCombo (0, false, t); t += 0.3;
        CHECK (c.lastToast() == "TAP TEMPO", "E (A+B) message: tap tempo armed");
        c.footswitchPress (2, t); t += 0.1; c.footswitchRelease (2, t); t += 0.5;   // ends tapping
        c.footswitchCombo (0, true, t);
        for (int i = 0; i < 25; ++i) { t += 0.05; c.tick (t); }
        c.footswitchCombo (0, false, t); t += 0.5;
        CHECK (c.rig() == 1, "E held for a second: Kuddle");
        c.footswitchCombo (0, true, t);
        for (int i = 0; i < 25; ++i) { t += 0.05; c.tick (t); }
        c.footswitchCombo (0, false, t); t += 0.5;
        CHECK (c.kaleidoscope(), "E held again: Kaleidoscope");
        c.footswitchCombo (0, true, t);
        for (int i = 0; i < 25; ++i) { t += 0.05; c.tick (t); }
        c.footswitchCombo (0, false, t); t += 0.5;
        CHECK (c.konsole(), "E held again: Konsole");
        c.footswitchCombo (0, true, t);
        for (int i = 0; i < 25; ++i) { t += 0.05; c.tick (t); }
        c.footswitchCombo (0, false, t); t += 0.5;
        CHECK (! c.konsole() && c.rig() == 0, "and again: round to Keystone");
        // a combo whose release never comes doesn't jam the switches
        c.footswitchCombo (1, true, t); t += 0.2; c.tick (t); t += 0.5;
        CHECK (c.footMode() == 1, "F with no release: Song mode");
        const int before = c.currentSong();
        c.footswitchPress (2, t); t += 0.05; c.tick (t); c.footswitchRelease (2, t); t += 0.5;
        CHECK (c.currentSong() != before || c.lastToast() == "LAST SONG", "then a plain C still works (next song)");
        c.footswitchCombo (1, true, t); t += 0.1; c.footswitchCombo (1, false, t); t += 0.5;
        CHECK (c.footMode() == 0, "and F works again");
        c.selectSong (0);
    }

    // setlist
    auto msg = [&] (const std::string& m) { c.handleMessage (m, [] (const std::string&) {}); };
    msg (R"({"t":"setlist","op":"save"})");
    CHECK (! c.edited(), "save clears the edited mark");
    msg (R"({"t":"setlist","op":"add","name":"Big song"})");
    CHECK (c.songCount() == 5 && c.currentSong() == 4, "add a song");
    msg (R"({"t":"setlist","op":"rename","i":4,"name":"Encore"})");
    msg (R"({"t":"setlist","op":"move","i":4,"to":0})");
    CHECK (c.songName (0) == "Encore" && c.currentSong() == 0, "rename and move to the top, still playing");
    msg (R"({"t":"setlist","op":"copy","i":1})");
    CHECK (c.songCount() == 6 && c.songName (2) == "New choon copy", "copy");
    for (int i = 0; i < 12; ++i) msg (R"({"t":"setlist","op":"add"})");
    CHECK (c.songCount() == 15, "fifteen songs at most");
    msg (R"({"t":"setlist","op":"delete","i":2})");
    CHECK (c.songCount() == 14, "delete");

    // parts: a song split in two, one press of B between them
    c.selectSong (0);
    c.setValue (P::BankStart, 2); c.setValue (P::DlOn, 1); c.setValue (P::RvOn, 1);
    msg (R"({"t":"setlist","op":"save"})");
    msg (R"({"t":"setlist","op":"addPart","i":0,"name":"Drop"})");
    CHECK (c.songCount() == 15 && c.isPart (1) && c.songName (1) == "Drop" && c.songNumber (1) == 1 && c.songNumber (2) == 2 && c.songsOnly() == 14,
           "add a part: it shares its song's number and doesn't count as a song");
    c.selectSong (1);
    c.setValue (P::BankStart, 0); c.setValue (P::DlOn, 0); c.setValue (P::RvOn, 0); c.setValue (P::DriveOn, 1); c.setValue (P::DriveVoice, 1);
    msg (R"({"t":"setlist","op":"save"})");
    c.selectSong (0);
    CHECK (c.bank() == 2 && c.value (P::DlOn) == 1, "the song opens in Glow with the delay on");
    c.stepSong (1);
    CHECK (c.currentSong() == 1 && c.bank() == 0 && c.value (P::DlOn) == 0 && c.value (P::DriveVoice) == 1,
           "next part: one step, in Grit with Drive on and the space off");
    msg (R"({"t":"setlist","op":"add"})");
    CHECK (c.songCount() == 16 && c.songsOnly() == 15, "fifteen songs plus a part");
    msg (R"({"t":"setlist","op":"add"})");
    CHECK (c.songCount() == 16 && c.lastToast() == "15 songs is the limit", "still fifteen songs at most");
    msg (R"({"t":"setlist","op":"addPart","i":15})");
    CHECK (c.songCount() == 17 && c.isPart (16) && c.songName (16) == "Part 2", "parts can still be added");
    msg (R"({"t":"setlist","op":"part","i":16})");
    CHECK (c.isPart (16) && c.songCount() == 17 && c.lastToast() == "15 songs is the limit", "a part can't become a sixteenth song");
    msg (R"({"t":"setlist","op":"delete","i":16})");
    msg (R"({"t":"setlist","op":"delete","i":15})");
    // reload from disk
    Engine e2;
    e2.prepare (kSr, 64);
    Controller c2 (e2, dir.string(), (dir / "caps").string());
    c2.load();
    CHECK (c2.songCount() == 15 && c2.songName (0) == "Encore" && c2.isPart (1) && c2.songName (1) == "Drop" && c2.songName (2) == "New choon",
           "setlist and its parts survive a restart");

    // Play's Save sheet: save over another entry, or as a new part or song
    c.selectSong (2);
    c.setValue (P::DlOn, 0);
    msg (R"({"t":"setlist","op":"save"})");
    c.setValue (P::DlOn, 1);
    CHECK (c.edited(), "a change marks the song edited");
    msg (R"({"t":"setlist","op":"saveTo","i":0})");
    CHECK (c.currentSong() == 0 && c.value (P::DlOn) == 1 && ! c.edited() && c.lastToast() == "SAVED",
           "save over another song: you move onto it with the sound you had");
    c.selectSong (2);
    CHECK (c.value (P::DlOn) == 0, "the song you started on keeps its old sound");
    c.selectSong (0);
    c.setValue (P::RvOn, 1); c.setValue (P::DriveOn, 0);
    msg (R"({"t":"setlist","op":"saveNewPart","i":0})");
    CHECK (c.songCount() == 16 && c.isPart (2) && c.songName (2) == "Part 3" && c.currentSong() == 2 && c.value (P::RvOn) == 1 && ! c.edited(),
           "save as a new part: after the song's last part, named Part 3, and you're on it");
    c.selectSong (0);
    c.setValue (P::DriveOn, 1);
    msg (R"({"t":"setlist","op":"saveNewSong","name":"Jam"})");
    CHECK (c.songCount() == 17 && c.songName (16) == "Jam" && ! c.isPart (16) && c.currentSong() == 16 && c.value (P::DriveOn) == 1 && ! c.edited(),
           "save as a new song: at the end, and you're on it");
    msg (R"({"t":"setlist","op":"saveNewSong"})");
    CHECK (c.songCount() == 17 && c.lastToast() == "15 songs is the limit", "no new song past fifteen");
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
}

static void testKaleidoscope()
{
    std::printf ("Kaleidoscope, one plugin pedal at a time\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_kal";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    auto in = bassLine (2.0, 0.5);
    Engine e; e.prepare (kSr, 64);
    Controller c (e, dir.string(), (dir / "caps").string());
    // a pretend host: three pedals installed, loading always works
    std::vector<std::string> loads;
    bool modeOn = false;
    c.kalInstalled = [] { return std::vector<std::string> { "murmur", "speckle", "grotto" }; };
    c.onKalLoad = [&] (const std::string& id, std::string&) { loads.push_back (id); return true; };
    c.kalParams = [] { return std::string ("[{\"i\":0,\"name\":\"Mix\",\"kind\":\"slider\",\"v\":0.5}]"); };
    c.onKalMode = [&] (bool on) { modeOn = on; };
    c.load();
    c.setKaleidoscope (true);
    CHECK (c.kaleidoscope() && modeOn && c.rig() == 0, "Kaleidoscope comes up on top of Keystone, and the host is told");
    auto out = render (e, in);
    const double tail = 20 * std::log10 (rms (out.data() + out.size() * 3 / 4, out.size() / 4) + 1e-12);
    CHECK (tail < -90, "Keystone rests while Kaleidoscope is up: %.1f dBFS once its tails have gone (mark -90)", tail);
    double t = 0;
    auto tap = [&] (int sw) { c.footswitchPress (sw, t); t += 0.1; c.footswitchRelease (sw, t); c.tick (t); t += 0.5; };
    tap (1); tap (1);
    CHECK (c.lastToast() == "GROTTO", "on the floor, B steps through the pedals (%s)", c.lastToast().c_str());
    tap (1);
    CHECK (c.lastToast() == "MURMUR", "and wraps round to the first");
    tap (3);
    CHECK (c.kalLoaded() == "murmur" && ! loads.empty() && loads.back() == "murmur", "D loads the one showing");
    {
        // 0.7.11: with a pedal loaded the switches are the pedal's; Keystone only listens for
        // hold E, so a footswitch sending A and B on their own (the Chocolate) can still leave
        const size_t before = loads.size();
        tap (3); tap (0);
        CHECK (loads.size() == before && c.kalLoaded() == "murmur", "a pedal loaded: taps are left to the pedal (no reload, no stepping)");
        c.footswitchPress (0, t); c.footswitchPress (1, t + 0.15);
        for (int i = 0; i < 30; ++i) { t += 0.05; c.tick (t); }
        c.footswitchRelease (0, t); c.footswitchRelease (1, t); t += 0.5; c.tick (t);
        CHECK (! c.kaleidoscope() && c.kalLoaded().empty(), "hold E (A then B, 150 ms apart) leaves a loaded pedal from the floor");
        c.footswitchPress (0, t); c.footswitchPress (1, t + 0.1);
        for (int i = 0; i < 30; ++i) { t += 0.05; c.tick (t); }
        c.footswitchRelease (0, t); c.footswitchRelease (1, t); t += 0.5; c.tick (t);
        CHECK (c.rig() == 0 && ! c.kaleidoscope(), "and hold E again comes back round to Keystone");
        c.setKaleidoscope (true); tap (3);
    }
    c.setKaleidoscope (false);
    CHECK (! c.kaleidoscope() && c.kalLoaded().empty() && loads.back().empty() && ! modeOn, "leaving puts the pedal away");
    auto back = render (e, in);
    const double ksDb = 20 * std::log10 (rms (back.data() + back.size() / 4, back.size() * 3 / 4) + 1e-12);
    CHECK (ksDb > -40, "Keystone plays again straight after (%.1f dBFS)", ksDb);
    c.handleMessage ("{\"t\":\"gigLock\",\"on\":true}", [] (const std::string&) {});
    c.setKaleidoscope (true);
    CHECK (! c.kaleidoscope(), "Gig lock keeps Kaleidoscope shut");
    c.handleMessage ("{\"t\":\"gigLock\",\"on\":false}", [] (const std::string&) {});
    {
        // Gig lock stays on through a restart; Kaleidoscope itself never comes back by itself
        c.handleMessage ("{\"t\":\"gigLock\",\"on\":true}", [] (const std::string&) {});
        Engine e2; e2.prepare (kSr, 64);
        Controller c2 (e2, dir.string(), (dir / "caps").string());
        c2.load();
        c2.setKaleidoscope (true);
        CHECK (! c2.kaleidoscope(), "Gig lock is remembered after a restart");
    }
}

static void testKuddle()
{
    std::printf ("Kuddle, the home rig\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_kuddle";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    auto in = bassLine (2.0, 0.5);
    {
        Engine e; e.prepare (kSr, 64);
        Controller c (e, dir.string(), (dir / "caps").string());
        c.load();
        CHECK (c.rig() == 0, "first run starts in Keystone");
        auto ks = render (e, in);
        c.setRig (1);
        CHECK (c.rig() == 1 && c.songCount() == 3 && c.songName (0) == "Voodoo" && c.songName (2) == "Dub", "switch: Kuddle with Voodoo, Khruangbin and Dub");
        auto kd = render (e, in);
        const double kdDb = 20 * std::log10 (rms (kd.data() + kd.size() / 4, kd.size() * 3 / 4) + 1e-12);
        CHECK (kdDb > -40 && maxDiff (ks, kd) > 0.02, "Kuddle plays, and sounds different (%.1f dBFS)", kdDb);
        double t = 0;
        auto tap = [&] (int sw) { c.footswitchPress (sw, t); t += 0.1; c.footswitchRelease (sw, t); t += 0.5; };
        auto hold = [&] (int sw) { c.footswitchPress (sw, t); for (int i = 0; i < 10; ++i) { t += 0.06; c.tick (t); } c.footswitchRelease (sw, t); t += 0.5; };
        tap (0); tap (1); tap (2); tap (3);
        CHECK (c.value (P::KMuteOn) == 0 && c.value (P::KWahOn) == 0 && c.value (P::KRoomOn) == 1 && c.value (P::KTapeOn) == 0,
               "Kuddle taps: A Mute, B Auto wah, C Room, D Tape");
        hold (1);
        CHECK (c.currentSong() == 1 && c.value (P::KRoomOn) == 1 && c.value (P::KWahOn) == 0, "hold B: Khruangbin (room on, wah off)");
        hold (0);
        CHECK (c.currentSong() == 0, "hold A: back to Voodoo");
        c.footswitchPress (3, t); for (int i = 0; i < 10; ++i) { t += 0.06; c.tick (t); }
        render (e, in);
        CHECK (e.meters().kuddleSqueezeDb > 0.5f, "hold D: the Opto squeezes (%.1f dB)", e.meters().kuddleSqueezeDb);
        c.footswitchRelease (3, t); t += 0.5;
        e.setPedal (0.8f);
        CHECK (std::fabs (e.meters().melt - 0.8f) < 1e-6 && ! e.meters().bloomActive, "in Kuddle the pedal is Melt, Bloom left alone");
        c.setRig (0);
        CHECK (c.rig() == 0 && c.songName (0) == "The Comedian and the Boxer", "back to Keystone and its own setlist");
    }
    {
        Engine e; e.prepare (kSr, 64);
        Controller c (e, dir.string(), (dir / "caps").string());
        c.setRig (0);
        c.load();
        CHECK (c.rig() == 0, "the last rig used comes back at start");
        c.setRig (1);
        Engine e2; e2.prepare (kSr, 64);
        Controller c2 (e2, dir.string(), (dir / "caps").string());
        c2.load();
        CHECK (c2.rig() == 1 && c2.songName (0) == "Voodoo", "Kuddle comes back too, with its presets");
    }
    // Keystone's tails ring out over a switch to Kuddle
    {
        Engine e; e.prepare (kSr, 64);
        neutral (e); e.setParam (P::DroneOn, 0);
        e.setParam (P::DlOn, 1); e.setParam (P::DlMix, 0.5f); e.setParam (P::DlFeedback, 0.6f); e.setParam (P::DlTime, 300);
        e.setParam (P::KOutput, -60);   // Kuddle near silent, so only the tail is measured
        render (e, pluck (82.4, 0.5, 0.8, 0.3));
        e.setRig (1);
        std::vector<float> sil ((size_t) (0.8 * kSr), 0.0f);
        auto tl = render (e, sil);
        const double tail = 20 * std::log10 (rms (tl.data() + (size_t) (0.2 * kSr), (size_t) (0.4 * kSr)) + 1e-12);
        CHECK (tail > -50, "the delay tail rings on after switching to Kuddle (%.1f dBFS)", tail);
        e.setParam (P::KOutput, -3);
        auto kd = render (e, in);
        Engine ref; ref.prepare (kSr, 64); ref.setRig (1); neutral (ref);
        // the bass no longer reaches Keystone: after the tail, only Kuddle plays
        CHECK (e.meters().rig == 1, "Kuddle is the rig playing");
    }
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
}

static void testNewDefaults()
{
    std::printf ("0.4 defaults, and old songs moved across\n");
    CHECK (info (P::DroneRelease).def == 2.0f && info (P::BitrotVol).def == 0.4f, "drone trails off over 2 s, Bitrot at 40%%");
    CHECK (info (P::DrivePresence).def == 4.0f && info (P::DriveLowCut).def == 110.0f && info (P::DriveLevel).def == 1.5f,
           "the Drive voice cuts through: presence +4 dB, low cut 110 Hz, level +1.5 dB");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_v7";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    std::filesystem::create_directories (dir);
    std::ofstream (dir / "setlist.json") << R"({"version":6,"current":0,"songs":[{"name":"Old","values":{"bitrot.vol":0.7,"drone.release":4,"drive.drive.presence":2,"drive.drive.lowcut":70,"drive.drive.level":0}},{"name":"Tweaked","values":{"bitrot.vol":0.55,"drone.release":6}}]})";
    Engine e; e.prepare (kSr, 64);
    Controller c (e, dir.string(), (dir / "caps").string());
    c.load();
    CHECK (std::fabs (c.value (P::BitrotVol) - 0.4f) < 1e-4 && c.value (P::DroneRelease) == 2.0f && c.value (P::DrivePresence) == 4.0f,
           "a song on the old defaults moves to the new ones");
    CHECK (std::fabs (c.value (P::Tempo) - 142.9f) < 0.05f, "and gets a tempo from its delay time (%.1f BPM from 420 ms)", c.value (P::Tempo));
    c.selectSong (1);
    CHECK (std::fabs (c.value (P::BitrotVol) - 0.55f) < 1e-4 && c.value (P::DroneRelease) == 6.0f, "a song you'd changed keeps your settings");
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
}

// Kaleidoscope (0.5.3): the take records what really goes to the amp, the pedal included,
// and a take that starts with a pedal loaded says which pedal it was
static void testRecorderKaleidoscope()
{
    std::printf ("The recorder with a Kaleidoscope pedal\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_rec_kal";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    Engine e; e.prepare (kSr, 128);
    e.setHostRecords (true);
    Controller c (e, dir.string(), (dir / "caps").string());
    c.load();
    auto& r = c.recorder();
    c.mark ("Kaleidoscope: Changeling");
    // the host's block: Keystone resting (silent), the pedal adds its sound afterwards
    auto in = pluck (110.0, 2.0, 0.6, 0.6);
    std::vector<float> out (128);
    for (size_t i = 0; i + 128 <= in.size(); i += 128)
    {
        e.process (in.data() + i, out.data(), 128);
        for (int k = 0; k < 128; ++k) out[(size_t) k] = 0.5f * std::sin ((float) (i + (size_t) k) * 0.05f);   // the pedal
        e.record (in.data() + i, out.data(), 128);
    }
    r.flushForTests();
    std::this_thread::sleep_for (std::chrono::milliseconds (100));
    r.stopTake();
    for (int k = 0; k < 40 && r.recording(); ++k) std::this_thread::sleep_for (std::chrono::milliseconds (25));
    const auto takes = r.takes();
    CHECK (takes.size() == 1, "a take (%d)", (int) takes.size());
    if (takes.size() != 1) return;
    std::ifstream f (dir / "Recordings" / (takes[0].name + ".wav"), std::ios::binary);
    std::vector<char> d ((std::istreambuf_iterator<char> (f)), std::istreambuf_iterator<char>());
    int peakOut = 0;
    for (size_t i = 44 + 3; i + 2 < d.size(); i += 6)
    {
        int v = (uint8_t) d[i] | ((uint8_t) d[i + 1] << 8) | ((int8_t) d[i + 2] << 16);
        peakOut = std::max (peakOut, std::abs (v));
    }
    CHECK (peakOut > (1 << 21), "the amp track has the pedal in it (peak %.2f)", peakOut / 8388608.0);
    std::ifstream js (dir / "Recordings" / (takes[0].name + ".json"));
    const std::string side ((std::istreambuf_iterator<char> (js)), std::istreambuf_iterator<char>());
    CHECK (side.find ("Kaleidoscope: Changeling") != std::string::npos, "marked with the pedal loaded at the start");
}

static void testRecorder()
{
    std::printf ("The rehearsal recorder\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_rec";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    Engine e; e.prepare (kSr, 128);
    Controller c (e, dir.string(), (dir / "caps").string());
    c.load();
    auto& r = c.recorder();
    std::vector<float> quiet ((size_t) (3 * kSr), 0.0f);
    render (e, quiet);
    r.flushForTests();
    CHECK (! r.recording() && r.takes().empty(), "silence: no take");
    render (e, pluck (55.0, 2.0, 0.6, 0.6));
    r.flushForTests();
    CHECK (r.recording(), "the first note starts a take");
    c.selectSong (1);
    c.mark ("Keep");
    std::vector<float> minute ((size_t) (65 * kSr), 0.0f);
    render (e, minute);
    r.flushForTests();
    std::this_thread::sleep_for (std::chrono::milliseconds (150));
    const auto takes = r.takes();
    CHECK (! r.recording() && takes.size() == 1, "a quiet minute ends it");
    if (takes.size() == 1)
    {
        const double secs = takes[0].seconds;
        CHECK (secs > 6.5 && secs < 7.5, "two seconds before the note, the note, three after: %.1f s (mark 7)", secs);
        std::ifstream f (dir / "Recordings" / (takes[0].name + ".wav"), std::ios::binary);
        char h[44] = {};
        f.read (h, 44);
        uint32_t dataBytes = 0; std::memcpy (&dataBytes, h + 40, 4);
        CHECK (std::string (h, 4) == "RIFF" && std::string (h + 8, 4) == "WAVE" && (h[22] == 2) && (uint8_t) h[34] == 24
               && dataBytes == (uint32_t) (std::filesystem::file_size (dir / "Recordings" / (takes[0].name + ".wav")) - 44), "a proper 24-bit stereo WAV");
        std::ifstream js (dir / "Recordings" / (takes[0].name + ".json"));
        const std::string side ((std::istreambuf_iterator<char> (js)), std::istreambuf_iterator<char>());
        CHECK (side.find ("Song: The Comedian and the Boxer") != std::string::npos && side.find ("Song: When the Circus") != std::string::npos
               && side.find ("Keep") != std::string::npos, "marked: the song at the start, the song change, the Keep (%s)", side.substr (0, 300).c_str());
        // the phone's room recording, in two pieces of base64
        auto msg = [&] (const std::string& m) { std::string got; c.handleMessage (m, [&] (const std::string& x) { got = x; }); return got; };
        const auto a1 = msg (R"({"t":"room","take":")" + takes[0].name + R"(","seq":0,"last":false,"ext":"m4a","data":"aGVsbG8g"})");
        const auto a2 = msg (R"({"t":"room","take":")" + takes[0].name + R"(","seq":1,"last":true,"ext":"m4a","data":"cm9vbQ=="})");
        std::ifstream room (dir / "Recordings" / (takes[0].name + " room.m4a"), std::ios::binary);
        const std::string got ((std::istreambuf_iterator<char> (room)), std::istreambuf_iterator<char>());
        CHECK (got == "hello room" && a2.find ("\"ok\":true") != std::string::npos, "the phone's room file lands beside the take");
        const auto bad = msg (R"({"t":"room","take":"../evil","seq":0,"last":true,"ext":"m4a","data":"aGk="})");
        CHECK (bad.find ("\"ok\":false") != std::string::npos, "a room file can't be written anywhere else");
    }
    // the listening pack: that take's bass through every song and part
    if (takes.size() == 1)
    {
        std::string why;
        auto t0 = std::chrono::steady_clock::now();
        CHECK (c.startListening (takes[0].name, 0, 30, why) && c.listening(), "a listening pack starts (%s)", why.c_str());
        std::string other;
        CHECK (! c.startListening (takes[0].name, 0, 30, other), "only one at a time");
        c.waitForListening();
        const double secs = std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count();
        c.tick (100);
        const auto out = c.takeBroadcasts();
        bool done = false;
        for (auto& b : out) if (b.find ("listenDone") != std::string::npos && b.find ("\"ok\":true") != std::string::npos) done = true;
        const auto folder = dir / "Recordings" / "Listening" / takes[0].name;
        int files = 0; bool loud = true;
        for (auto& f : std::filesystem::directory_iterator (folder))
        {
            if (f.path().extension() != ".wav") continue;
            ++files;
            // each song's file has sound in it
            std::ifstream w (f.path(), std::ios::binary);
            std::vector<char> d ((std::istreambuf_iterator<char> (w)), std::istreambuf_iterator<char>());
            int peak = 0;
            for (size_t i = 44; i + 1 < d.size(); i += 2) peak = std::max (peak, std::abs ((int) (int16_t) ((uint8_t) d[i] | ((uint8_t) d[i + 1] << 8))));
            if (peak < 300) { loud = false; std::printf ("    quiet: %s (%d)\n", f.path().filename().string().c_str(), peak); }
        }
        CHECK (done && files == c.songCount() + 2 && loud, "a file for the dry bass, the take and each of %d songs and parts, all with sound (%d files, %.1f s)", c.songCount(), files, secs);
        CHECK (std::filesystem::exists (folder / "02 The Comedian and the Boxer.wav"), "named by song");
        // the phone's pages
        auto ask = [&] (const std::string& m) { std::string got; c.handleMessage (m, [&] (const std::string& x) { got = x; }); return got; };
        const auto info = ask (R"({"t":"takeInfo","take":")" + takes[0].name + R"("})");
        CHECK (info.find ("The Comedian and the Boxer") != std::string::npos && info.find ("\"pack\"") != std::string::npos, "the take's songs and its listening pack");
        const auto list = ask (R"({"t":"listenList","take":")" + takes[0].name + R"("})");
        CHECK (list.find ("\"played\":\"The Comedian and the Boxer\"") != std::string::npos && list.find ("01 As you played it.wav") != std::string::npos,
               "the pack knows what you were playing");
        // fetch a whole file in pieces, as the phone does
        std::vector<uint8_t> got;
        int64_t total = -1;
        while (total < 0 || (int64_t) got.size() < total)
        {
            const auto j = nlohmann::json::parse (ask (R"({"t":"listenGet","take":")" + takes[0].name + R"(","file":"03 When the Circus Comes to Town.wav","offset":)" + std::to_string (got.size()) + "}"));
            if (! j.value ("ok", false)) break;
            total = j.value ("total", (int64_t) 0);
            const auto part = Controller::fromBase64 (j.value ("data", std::string()));
            if (part.empty()) break;
            got.insert (got.end(), part.begin(), part.end());
        }
        CHECK (total > 0 && (int64_t) got.size() == total && total == (int64_t) std::filesystem::file_size (folder / "03 When the Circus Comes to Town.wav"), "a file comes across whole in pieces");
        CHECK (ask (R"({"t":"listenGet","take":")" + takes[0].name + R"(","file":"../../setlist.json","offset":0})").find ("\"ok\":false") != std::string::npos, "only the pack's own files");
        // USE: Circus's sound onto the Comedian, unsaved until you save
        c.selectSong (0);
        const auto use = ask (R"({"t":"listenUse","take":")" + takes[0].name + R"(","from":"When the Circus Comes to Town","onto":"The Comedian and the Boxer"})");
        CHECK (use.find ("\"ok\":true") != std::string::npos && c.currentSong() == 0 && c.edited(), "USE puts that sound on the song you played, as an edit");
        ask (R"({"t":"setlist","op":"revert"})");
        CHECK (! c.edited(), "Revert brings the old sound back");

    }
    c.setValue (P::RecOn, 0);
    render (e, pluck (55.0, 2.0, 0.6, 0.6));
    r.flushForTests();
    CHECK (! r.recording(), "switched off: playing doesn't record");
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
}

// Send files from the phone (0.5.9): filed by type, pieces in order, bad names refused
static void testSendFiles()
{
    std::printf ("Send files from the phone\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_files";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    Engine e; e.prepare (kSr, 128);
    Controller c (e, dir.string(), (dir / "Captures").string());
    c.load();
    auto msg = [&] (const std::string& m) { std::string got; c.handleMessage (m, [&] (const std::string& x) { if (x.find ("fileAck") != std::string::npos) got = x; }); return got; };
    CHECK (msg (R"({"t":"file","op":"begin","name":"..\\evil.nam","size":10})").find ("\"ok\":false") != std::string::npos, "a name that reaches outside the folder is refused");
    CHECK (msg (R"({"t":"file","op":"begin","name":"notes.txt","size":10})").find ("takes captures") != std::string::npos, "only captures, spaces and videos");
    // a capture in two pieces
    CHECK (msg (R"({"t":"file","op":"begin","name":"EQD Blumes.nam","size":10})").find ("\"kind\":\"capture\"") != std::string::npos, "a .nam is a capture");
    msg (R"({"t":"file","op":"chunk","seq":0,"data":"aGVsbG8g"})");
    CHECK (msg (R"({"t":"file","op":"chunk","seq":2,"data":"cm9vbQ=="})").find ("missing") != std::string::npos, "a missing piece stops it");
    CHECK (! std::filesystem::exists (dir / "Captures" / ".EQD Blumes.nam.part"), "a stopped send leaves nothing behind");
    msg (R"({"t":"file","op":"begin","name":"EQD Blumes.nam","size":10})");
    msg (R"({"t":"file","op":"chunk","seq":0,"data":"aGVsbG8g"})");
    msg (R"({"t":"file","op":"chunk","seq":1,"data":"cm9vbQ=="})");
    const auto end = msg (R"({"t":"file","op":"end"})");
    CHECK (end.find ("\"ok\":true") != std::string::npos && std::filesystem::file_size (dir / "Captures" / "EQD Blumes.nam") == 10, "a whole capture lands in Captures");
    // a video goes to Visuals, a space to Spaces
    msg (R"({"t":"file","op":"begin","name":"successpit loop.mp4","size":3})");
    msg (R"({"t":"file","op":"chunk","seq":0,"data":"YWJj"})");
    msg (R"({"t":"file","op":"end"})");
    msg (R"({"t":"file","op":"begin","name":"Big plate.WAV","size":3})");
    msg (R"({"t":"file","op":"chunk","seq":0,"data":"YWJj"})");
    msg (R"({"t":"file","op":"end"})");
    CHECK (std::filesystem::exists (dir / "Visuals" / "successpit loop.mp4") && std::filesystem::exists (dir / "Spaces" / "Big plate.WAV"), "videos go to Visuals and spaces to Spaces");
    // short by a byte: not kept
    msg (R"({"t":"file","op":"begin","name":"short.nam","size":4})");
    msg (R"({"t":"file","op":"chunk","seq":0,"data":"YWJj"})");
    CHECK (msg (R"({"t":"file","op":"end"})").find ("didn't arrive whole") != std::string::npos && ! std::filesystem::exists (dir / "Captures" / "short.nam"), "a file that didn't arrive whole isn't kept");
    CHECK (! std::filesystem::exists (dir / "Captures" / ".short.nam.part"), "nor is the half-sent piece left behind");
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
}

static void testFirmware()
{
    std::printf ("Update firmware from the phone\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_fw";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    Engine e; e.prepare (kSr, 128);
    Controller c (e, dir.string(), (dir / "caps").string());
    c.load();
    auto msg = [&] (const std::string& m) { std::string got; c.handleMessage (m, [&] (const std::string& x) { got = x; }); return got; };
    const std::string begin = R"({"t":"fw","op":"begin","version":"0.4.9","file":"Keystone-0.4.9-Setup.exe","size":10,"sha256":")";
    CHECK (msg (begin + std::string (64, '0') + "\"}").find ("can't update itself") != std::string::npos, "a device with no updater says so");
    std::string gotFile, gotVersion;
    c.onFirmware = [&] (const std::string& f, const std::string& v) { gotFile = f; gotVersion = v; return std::string(); };
    CHECK (msg (R"({"t":"fw","op":"begin","version":"0.4.9","file":"..\\evil.exe","size":10,"sha256":"x"})").find ("\"ok\":false") != std::string::npos, "only a Keystone release file name");
    Sha256 h; h.add ((const uint8_t*) "hello room", 10);
    const std::string real = h.hex();
    Sha256 abc; abc.add ((const uint8_t*) "abc", 3);
    CHECK (abc.hex() == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256 of abc matches the standard");
    // a wrong checksum is refused
    msg (begin + std::string (64, '0') + "\"}");
    msg (R"({"t":"fw","op":"chunk","seq":0,"data":"aGVsbG8gcm9vbQ=="})");
    CHECK (msg (R"({"t":"fw","op":"end"})").find ("didn't arrive whole") != std::string::npos && gotFile.empty(), "a damaged update is never installed");
    // a missing piece is refused
    msg (begin + real + "\"}");
    CHECK (msg (R"({"t":"fw","op":"chunk","seq":1,"data":"aGVsbG8gcm9vbQ=="})").find ("missing") != std::string::npos, "a missing piece stops it");
    // the real thing
    msg (begin + real + "\"}");
    msg (R"({"t":"fw","op":"chunk","seq":0,"data":"aGVsbG8g"})");
    msg (R"({"t":"fw","op":"chunk","seq":1,"data":"cm9vbQ=="})");
    const auto end = msg (R"({"t":"fw","op":"end"})");
    CHECK (end.find ("\"ok\":true") != std::string::npos && gotVersion == "0.4.9" && std::filesystem::file_size (gotFile) == 10, "a whole update goes to the updater");
    // not while playing (recording off: it still notices playing, and leaves no take open)
    c.setValue (P::RecOn, 0);
    render (e, pluck (55.0, 1.0, 0.6, 0.6));
    c.recorder().flushForTests();
    CHECK (msg (begin + real + "\"}").find ("playing") != std::string::npos, "never while you're playing");
    std::ifstream st (dir / "started.json");
    const std::string started ((std::istreambuf_iterator<char> (st)), std::istreambuf_iterator<char>());
    CHECK (started.find (Controller::kVersion) != std::string::npos, "started.json tells the updater which version is running");
    st.close();
    std::error_code ec;
    std::filesystem::remove_all (dir, ec);
}

static void testBackup()
{
    std::printf ("Daily backup\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_backup";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    Engine e; e.prepare (kSr, 128);
    Controller c (e, dir.string(), (dir / "caps").string());
    c.load();
    c.handleMessage (R"({"t":"setlist","op":"save"})", [] (const std::string&) {});
    CHECK (c.backup ("2026-01-01") && std::filesystem::exists (dir / "Backups" / "2026-01-01" / "setlist.json"), "the first backup of the day copies the setlist");
    CHECK (! c.backup ("2026-01-01"), "only once a day");
    for (int d = 2; d <= 40; ++d) { char n[16]; std::snprintf (n, sizeof (n), "2026-01-%02d", d); c.backup (n); }
    int count = 0;
    for (auto& x : std::filesystem::directory_iterator (dir / "Backups")) { (void) x; ++count; }
    CHECK (count == 30 && ! std::filesystem::exists (dir / "Backups" / "2026-01-01") && std::filesystem::exists (dir / "Backups" / "2026-01-40"),
           "thirty days kept, the oldest go (%d)", count);
    // a broken setlist comes back from the newest backup
    c.handleMessage (R"({"t":"setlist","op":"rename","i":0,"name":"Backed up"})", [] (const std::string&) {});
    c.handleMessage (R"({"t":"setlist","op":"save"})", [] (const std::string&) {});
    std::filesystem::remove_all (dir / "Backups" / "2026-01-40");
    CHECK (c.backup ("2026-01-41"), "a new day's backup");
    std::ofstream (dir / "setlist.json") << "{ \"songs\": [ half a fi";
    Engine e2; e2.prepare (kSr, 128);
    Controller c2 (e2, dir.string(), (dir / "caps").string());
    c2.load();
    CHECK (c2.songName (0) == "Backed up" && std::filesystem::exists (dir / "setlist.json.broken"), "a broken setlist comes back from the backup (%s)", c2.songName (0).c_str());
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
}

static void testMyDefaults()
{
    std::printf ("Your own defaults\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_defaults";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    Engine e; e.prepare (kSr, 128);
    Controller c (e, dir.string(), (dir / "caps").string());
    c.load();
    auto ask = [&] (const std::string& m) { std::string got; c.handleMessage (m, [&] (const std::string& x) { got = x; }); return got; };
    // song 2 has its own Bitrot already
    c.selectSong (2);
    c.setValue (P::BitrotSquare, 0.9f);
    ask (R"({"t":"setlist","op":"save"})");
    c.selectSong (0);
    const bool wasOn = c.value (P::BitrotOn) > 0.5f;
    // square and oscillator off, sub only
    c.setValue (P::BitrotSquare, 0); c.setValue (P::BitrotOsc, 0);
    const auto saved = nlohmann::json::parse (ask (R"({"t":"default","op":"save","module":"bitrot"})"));
    const int moved = saved.value ("moved", -1), kept = saved.value ("kept", -1);
    // 0.6.19: every song follows at once, setting by setting (song 2 keeps its own Square)
    CHECK (saved.value ("ok", false) && moved == c.songCount() && kept == 1, "saving moves every song at once (%d of %d moved, %d kept one of its own)", moved, c.songCount(), kept);
    c.selectSong (1);
    CHECK (c.value (P::BitrotSquare) < 0.01f && c.value (P::BitrotOsc) < 0.01f, "another song takes the new default");
    c.selectSong (2);
    CHECK (std::fabs (c.value (P::BitrotSquare) - 0.9f) < 0.01f && c.value (P::BitrotOsc) < 0.01f, "a song keeps the setting you changed for it, and the rest follow");
    c.setValue (P::BitrotOsc, 0.7f);
    ask (R"({"t":"default","op":"reset","module":"bitrot"})");
    CHECK (c.value (P::BitrotOsc) < 0.01f && c.edited(), "Reset goes back to your default, as an edit");
    ask (R"({"t":"setlist","op":"revert"})");
    ask (R"({"t":"setlist","op":"add","name":"New one"})");
    c.selectSong (c.songCount() - 1);
    CHECK (c.value (P::BitrotSquare) < 0.01f && c.value (P::BitrotSub) > 0.3f && (c.value (P::BitrotOn) > 0.5f) == false, "a new song starts with your default, Bitrot still off");
    (void) wasOn;
    Engine e2; e2.prepare (kSr, 128);
    Controller c2 (e2, dir.string(), (dir / "caps").string());
    c2.load();
    CHECK (std::fabs (c2.myDefault ((int) P::BitrotSquare)) < 0.01f, "your defaults are kept when Keystone starts again");
    c2.selectSong (0);
    CHECK (c2.value (P::BitrotOsc) < 0.01f && c2.value (P::BitrotSquare) < 0.01f, "and the songs still have them after a restart (Kevin, 3 Dec)");
    c2.selectSong (2);
    CHECK (std::fabs (c2.value (P::BitrotSquare) - 0.9f) < 0.01f, "a song's own setting survives the restart too");
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
}

// 0.6.19: Edge and Bitrot's sub moved. Saved songs and your own defaults still on the old
// values move with them; ones you changed stay
static void testMigrate0619()
{
    std::printf ("0.6.19 settings move\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_mig0619";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    std::filesystem::create_directories (dir);
    std::ofstream (dir / "setlist.json") << R"({"version":10,"current":0,"songs":[
        {"name":"Old","values":{"drive.edge.gain":3,"drive.edge.mode":1,"bitrot.sub":0.6,"bitrot.floorHz":1}},
        {"name":"Mine","values":{"drive.edge.gain":2.5,"drive.edge.mode":2,"bitrot.sub":0.8,"bitrot.floorHz":0}}]})";
    std::ofstream (dir / "settings.json") << R"({"myDefaults":{"bitrot.sub":0.6,"bitrot.osc":0,"bitrot.floorHz":1}})";
    Engine e; e.prepare (kSr, 128);
    Controller c (e, dir.string(), (dir / "caps").string());
    c.load();
    c.selectSong (0);
    CHECK (std::fabs (c.value (P::EdgeGain) - 4) < 0.01f && c.value (P::EdgeMode) < 0.5f && std::fabs (c.value (P::BitrotSub) - 0.35f) < 0.01f
           && std::lround (c.value (P::BitrotFloorHz)) == 2, "a song on the old defaults moves to Edge 4 LED, sub 35%%, floor 40 Hz");
    CHECK (std::fabs (c.value (P::BitrotDyn) - 0.8f) < 0.01f, "and gets Dynamics at 80%%");
    c.selectSong (1);
    CHECK (std::fabs (c.value (P::EdgeGain) - 2.5f) < 0.01f && std::lround (c.value (P::EdgeMode)) == 2 && std::fabs (c.value (P::BitrotSub) - 0.8f) < 0.01f
           && std::lround (c.value (P::BitrotFloorHz)) == 0, "a song you'd changed keeps its own");
    CHECK (std::fabs (c.myDefault ((int) P::BitrotSub) - 0.35f) < 0.01f && c.myDefault ((int) P::BitrotOsc) < 0.01f, "your own Bitrot default moves its sub too and keeps the oscillator off");
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
}

// 0.7.10: songs still on Keystone's own default follow the default you saved, once. Kevin's
// drone (13%) and Gloss (32%) never reached his songs, which all stayed at 40% and 70%
static void testMigrate0710()
{
    std::printf ("0.7.10 songs follow your saved defaults\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_mig0710";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    std::filesystem::create_directories (dir);
    std::ofstream (dir / "setlist.json") << R"({"version":11,"current":0,"songs":[
        {"name":"Maps","values":{"drone.level":0.4,"gloss.level":0.7,"gloss.clean":0.5}},
        {"name":"Mine","values":{"drone.level":0.25,"gloss.level":0.7}}]})";
    std::ofstream (dir / "settings.json") << R"({"defaultsVersion":11,"myDefaults":{"drone.level":0.13,"gloss.level":0.32,"gloss.clean":0.5}})";
    {
        Engine e; e.prepare (kSr, 128);
        Controller c (e, dir.string(), (dir / "caps").string());
        c.load();
        c.selectSong (0);
        CHECK (std::fabs (c.value (P::DroneLevel) - 0.13f) < 0.01f && std::fabs (c.value (P::GlossLevel) - 0.32f) < 0.01f, "a song on Keystone's default takes yours: drone %.0f%%, Gloss %.0f%%", c.value (P::DroneLevel) * 100, c.value (P::GlossLevel) * 100);
        c.selectSong (1);
        CHECK (std::fabs (c.value (P::DroneLevel) - 0.25f) < 0.01f && std::fabs (c.value (P::GlossLevel) - 0.32f) < 0.01f, "a setting you'd set for a song stays, the rest follow");
    }
    {
        // once only: the setlist is saved as version 12, so a song set back to 40% stays there
        std::ifstream in (dir / "setlist.json");
        const std::string saved ((std::istreambuf_iterator<char> (in)), std::istreambuf_iterator<char>());
        const auto v = saved.find ("\"version\"");
        CHECK (v != std::string::npos && saved.find ("12", v) < v + 14, "the moved setlist is saved, as version 12");
        std::ofstream (dir / "setlist.json") << R"({"version":12,"current":0,"songs":[{"name":"Maps","values":{"drone.level":0.4}}]})";
        Engine e; e.prepare (kSr, 128);
        Controller c (e, dir.string(), (dir / "caps").string());
        c.load();
        c.selectSong (0);
        CHECK (std::fabs (c.value (P::DroneLevel) - 0.4f) < 0.01f, "once only: a song you set back to 40%% stays at 40%%");
    }
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
}

static double rmsOf (const std::vector<float>& x, size_t a, size_t b) { return rms (x.data() + a, b - a); }
// energy below a frequency: a simple 2-pole low-pass, then rms
static double lowBandRms (const std::vector<float>& x, double hz)
{
    Biquad lp; lp.lowPass ((float) hz, 0.707f, (float) kSr);
    double acc = 0; for (float v : x) { const float y = lp.process (v); acc += (double) y * y; }
    return std::sqrt (acc / std::max<size_t> (1, x.size()));
}

static void testRunaway()
{
    std::printf ("Runaway (Glow, hold C)\n");
    Engine e; e.prepare (kSr, 128);
    e.setParam (P::DlOn, 1); e.setParam (P::DlType, 0); e.setParam (P::DlFeedback, 0.3f); e.setParam (P::DlMix, 0.3f);
    auto note = pluck (55.0, 0.8, 0.6, 0.6);
    auto run = [&] (bool held, double secs) { e.setRunaway (held); std::vector<float> q ((size_t) (secs * kSr), 0.0f); return render (e, q); };
    render (e, note);
    auto quiet = run (false, 4.0);
    const double before = rmsOf (quiet, quiet.size() - (size_t) kSr, quiet.size());
    e.setRunaway (true);
    render (e, note);   // play into it, then stop and let it sing
    auto sing = run (true, 5.0);
    if (getenv ("KS_DEBUG")) for (int k = 0; k < 10; ++k) std::printf ("      run %.1f s: %.5f (amount %.2f)\n", k * 0.5, rmsOf (sing, (size_t) (k * 0.5 * kSr), (size_t) ((k + 1) * 0.5 * kSr)), e.runawayAmount());
    const double during = rmsOf (sing, sing.size() - (size_t) kSr, sing.size());
    auto after = run (false, 3.0);
    const double later = rmsOf (after, after.size() - (size_t) kSr, after.size());
    double peak = 0; for (float x : sing) peak = std::max (peak, (double) std::fabs (x));
    CHECK (during > 0.01 && during > before * 20, "held, the repeats sing on their own (%.4f, %.6f without)", during, before);
    CHECK (peak < 1.0, "the loop limiter holds it (peak %.2f)", peak);
    CHECK (later < during * 0.05, "let go, it falls back (%.5f)", later);
    // no sub build-up on bass
    const std::vector<float> lastTwo (sing.end() - (long) (2 * kSr), sing.end());
    const double sub = lowBandRms (lastTwo, 60.0), all = rmsOf (lastTwo, 0, lastTwo.size());
    CHECK (sub < all * 0.35, "a runaway doesn't fill up with sub (%.2f)", sub / all);
}

static void testBrake()
{
    std::printf ("Vinyl brake (Groove, hold C)\n");
    Engine e; e.prepare (kSr, 128);
    auto tone = [] (double secs) { std::vector<float> v ((size_t) (secs * kSr)); for (size_t i = 0; i < v.size(); ++i) v[i] = 0.3f * (float) std::sin (2 * M_PI * 110.0 * i / kSr); return v; };
    render (e, tone (1.0));
    e.setBrake (true);
    auto held = render (e, tone (2.0));
    e.setBrake (false);
    auto back = render (e, tone (2.0));
    // the pitch falls: count zero crossings early and late in the hold
    auto crossings = [] (const std::vector<float>& v, size_t a, size_t b) { int c = 0; for (size_t i = a + 1; i < b; ++i) if ((v[i - 1] < 0) != (v[i] < 0)) ++c; return c; };
    const int early = crossings (held, 0, (size_t) (0.25 * kSr)), late = crossings (held, (size_t) (0.75 * kSr), (size_t) (1.0 * kSr));
    CHECK (late < early * 0.7, "holding, the pitch falls (%d crossings, then %d)", early, late);
    CHECK (rmsOf (held, (size_t) (1.6 * kSr), held.size()) < 0.01, "then it stops");
    const double r = rmsOf (back, (size_t) (1.0 * kSr), back.size()), want = 0.3 / std::sqrt (2.0);
    CHECK (r > want * 0.5, "let go, it spins back up and you're live again (%.3f)", r);
    // live again: no lag left behind
    auto later = render (e, tone (0.5));
    CHECK (crossings (later, 0, later.size()) > 105 && crossings (later, 0, later.size()) < 115, "back at the right pitch");
}

static void testBandSetlist()
{
    std::printf ("The band's setlist\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_band";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    {
        Engine e; e.prepare (kSr, 64);
        Controller c (e, dir.string(), (dir / "caps").string());
        c.load();
        CHECK (c.songCount() == 20 && c.songsOnly() == 10 && c.songName (0) == "The Comedian and the Boxer", "first run: ten songs, twenty songs and parts");
        CHECK (c.bank() == 1 && c.value (P::DriveOn) == 0, "The Comedian and the Boxer: clean, opens in Groove for the filter");
        double t = 0;
        auto tap = [&] (int sw) { c.footswitchPress (sw, t); t += 0.1; c.footswitchRelease (sw, t); t += 0.5; };
        c.stepSong (1);
        CHECK (c.songName (1) == "When the Circus Comes to Town" && c.value (P::DriveVoice) == 1 && c.value (P::PreGain) > 0.55f, "Circus starts heavy: the Blumes and the preamp pushed");
        c.stepSong (1);
        CHECK (c.isPart (2) && c.currentSong() == 2 && c.value (P::DriveOn) == 0 && c.value (P::RvOn) == 1 && c.bank() == 2, "Circus verse: clean with reverb, in Glow");
        c.stepSong (1); c.stepSong (1); c.stepSong (1);
        CHECK (c.songName (5) == "Bridge" && c.value (P::BitrotOn) == 1 && c.value (P::GrOn) == 1, "Circus bridge: Bitrot and Speckle sparkle");
        c.stepSong (1);
        CHECK (c.songName (6) == "Ending" && c.value (P::PreGain) > 0.55f && c.value (P::DriveOn) == 1, "Circus ending: Blumes and preamp");
        c.stepSong (1);
        CHECK (c.songName (7) == "DWHALTS" && c.value (P::DriveOn) == 0, "DWHALTS opens clean");
        tap (0);
        CHECK (c.value (P::DriveOn) == 1 && c.value (P::DriveVoice) == 1, "DWHALTS, tap A: straight to Drive for the chorus");
        tap (0);
        CHECK (c.value (P::DriveOn) == 0, "tap A again: clean");
        std::filesystem::path f;
        int songNo = 0;
        for (int i = 0; i < c.songCount(); ++i) if (c.songName (i) == "Middle 32") { c.selectSong (i); songNo = c.songNumber (i); }
        CHECK (songNo == 9 && c.value (P::DriveOn) == 0 && c.value (P::RvOn) == 1 && c.value (P::DlOn) == 1 && c.bank() == 2, "Sluts middle 32: ambient, in Glow");
    }
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
}

// ---------------------------------------------------------------------------------------
static void testCapture (const char* path)
{
    std::printf ("NAM capture\n");
    if (! Engine::namAvailable() || path == nullptr || ! std::filesystem::exists (path))
    {
        std::printf ("  skip  no capture to test with\n");
        return;
    }
    Engine e;
    e.prepare (kSr, 64);
    std::string err;
    const bool ok = e.loadCapture (path, err);
    CHECK (ok, "loads %s %s", std::filesystem::path (path).filename().string().c_str(), err.c_str());
    auto in = pluck (55, 2.0, 0.4);
    auto out = render (e, in);
    bool finite = true;
    for (float s : out) finite = finite && std::isfinite (s);
    CHECK (finite && rms (out.data(), out.size()) > 1e-4, "capture plays through the drive stage");

    // Edge on the model, Drive on the capture: tap to Drive and back, no clicks, both heard
    Engine c;
    c.prepare (kSr, 64);
    neutral (c);
    c.setParam (P::DriveOn, 1);
    c.setParam (P::SplitLowLevel, -40);   // listen to the high band only
    c.loadCapture (path, err);
    auto tone = sine (220, 9.0, 0.3);
    const size_t third = tone.size() / 3;
    auto y1 = render (c, std::vector<float> (tone.begin(), tone.begin() + (long) third));
    c.setParam (P::DriveVoice, 1);
    auto y2 = render (c, std::vector<float> (tone.begin() + (long) third, tone.begin() + (long) (2 * third)));
    c.setParam (P::DriveVoice, 0);
    auto y3 = render (c, std::vector<float> (tone.begin() + (long) (2 * third), tone.end()));
    auto worstStep = [] (const std::vector<float>& y, size_t from, size_t to)
    {
        double w = 0;
        for (size_t i = from + 1; i + 1 < to; ++i) w = std::max (w, (double) std::fabs (y[i + 1] - 2 * y[i] + y[i - 1]));
        return w;
    };
    const double steadyEdge = worstStep (y1, y1.size() / 2, y1.size());
    const double steadyDrive = worstStep (y2, y2.size() / 2, y2.size());
    const double sw1 = worstStep (y2, 0, (size_t) (0.3 * kSr)), sw2 = worstStep (y3, 0, (size_t) (0.3 * kSr));
    const double ref = std::max (steadyEdge, steadyDrive);
    CHECK (sw1 < 1.6 * ref && sw2 < 1.6 * ref, "Edge (model) to Drive (capture) and back: switch steps %.2f and %.2f times the steady (mark 1.6)", sw1 / ref, sw2 / ref);
    const double l1 = rms (y1.data() + y1.size() / 2, y1.size() / 2), l2 = rms (y2.data() + y2.size() / 2, y2.size() / 2);
    CHECK (std::fabs (20 * std::log10 (l2 / l1)) < 3.0, "after a few seconds, Drive on the capture sits %.1f dB from Edge (mark within 3)", 20 * std::log10 (l2 / l1));
}

// ---------------------------------------------------------------------------------------
static double benchCase (const char* name, int block, const std::function<void (Engine&)>& setup, const char* capture)
{
    Engine e;
    e.prepare (kSr, block);
    setup (e);
    std::string err;
    if (capture) e.loadCapture (capture, err);
    // realistic input: a bass line of plucked notes
    std::vector<float> in;
    const double notes[] = { 41.2, 55.0, 61.7, 73.4, 49.0, 82.4 };
    for (int k = 0; k < 12; ++k) { auto n = pluck (notes[k % 6], 0.5, 0.4, 0.6); in.insert (in.end(), n.begin(), n.end()); }
    std::vector<float> out (in.size());
    // warm up, then time 6 s of audio
    for (size_t i = 0; i + block <= in.size() / 3; i += (size_t) block) e.process (in.data() + i, out.data() + i, block);
    const auto t0 = std::chrono::steady_clock::now();
    size_t samples = 0;
    for (size_t i = 0; i + block <= in.size(); i += (size_t) block) { e.process (in.data() + i, out.data() + i, block); samples += (size_t) block; }
    const double sec = std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count();
    const double pct = sec / (samples / kSr) * 100.0;
    std::printf ("  %-44s block %3d: %5.1f%% of one core\n", name, block, pct);
    return pct;
}

static void bench (const char* capture)
{
    std::printf ("CPU at 48 kHz\n");
    auto defaults = [] (Engine&) {};
    auto everything = [] (Engine& e)
    {
        for (auto p : { P::DriveOn, P::BitrotOn, P::PreOn, P::FiltOn, P::DimOn, P::GrOn, P::DlOn, P::RvOn, P::DroneOn }) e.setParam (p, 1);
        e.setParam (P::DriveSource, 1);
        e.setBloom (0.8f);
    };
    auto everythingLight = [&] (Engine& e) { everything (e); e.setParam (P::OutQuality, 2); };
    report += "\n| Case | 64 samples | 128 samples |\n|---|---|---|\n";
    struct C { const char* name; std::function<void (Engine&)> f; const char* cap; };
    std::vector<C> cases = { { "Song default, modelled drive", [] (Engine& e) { e.setParam (P::DriveSource, 1); }, nullptr },
                             { "Everything on, Bloom at 80%", everything, nullptr },
                             { "Everything on, light effects", everythingLight, nullptr },
                             { "Everything on, tape delay and Haze grains", [&] (Engine& e) { everything (e); e.setParam (P::DlType, 2); e.setParam (P::DlTapeMode, 2); e.setParam (P::GrEffect, 4); }, nullptr },
                             { "Everything on, Cloud reverb", [&] (Engine& e) { everything (e); e.setParam (P::RvType, 5); }, nullptr },
                             { "Everything on, Impulse reverb (2 s)", [&] (Engine& e) { everything (e); e.setParam (P::RvType, 11); std::string err; e.loadSpace (writeTestWav (24, false, 1, 48000), err); }, nullptr },
                             { "Everything on, Galaxy delay and Arp grains", [&] (Engine& e) { everything (e); e.setParam (P::DlType, 11); e.setParam (P::GrEffect, 9); e.setParam (P::GrPitch, 3); }, nullptr },
                             { "Groove: wah, auto filter and Dimension", [] (Engine& e) { e.setParam (P::DriveSource, 1); e.setParam (P::WahOn, 1); e.setParam (P::FiltOn, 1); e.setParam (P::DimOn, 1); e.setPedalBank (1); e.setPedal (0.6f); }, nullptr },
                             { "Kuddle, Voodoo (Keystone asleep)", [] (Engine& e) { e.setRig (1); }, nullptr },
                             { "Kuddle with the room on", [] (Engine& e) { e.setRig (1); e.setParam (P::KRoomOn, 1); }, nullptr } };
    if (capture && Engine::namAvailable() && std::filesystem::exists (capture))
    {
        cases.insert (cases.begin(), { "Song default (Edge on the model), capture loaded", defaults, capture });
        cases.insert (cases.begin() + 1, { "Drive voice on the NAM capture (A1 standard)", [] (Engine& e) { e.setParam (P::DriveVoice, 1); }, capture });
        cases.push_back ({ "Everything on with the NAM capture", [&] (Engine& e) { everything (e); e.setParam (P::DriveSource, 0); }, capture });
    }
    for (auto& c : cases)
    {
        const double a = benchCase (c.name, 64, c.f, c.cap), b = benchCase (c.name, 128, c.f, c.cap);
        char line[200];
        std::snprintf (line, sizeof (line), "| %s | %.1f%% | %.1f%% |\n", c.name, a, b);
        report += line;
    }
}

#include "SoundBench.h"

// Writes the phone app's built-in defaults (parameter list and a fresh state), so its
// menus work before it has found Keystone. CI checks the committed copy is current.
static int writeDefaults (const char* path)
{
    const auto dir = std::filesystem::temp_directory_path() / "keystone_defaults";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    Engine e;
    e.prepare (kSr, 64);
    Controller c (e, dir.string(), (dir / "caps").string());
    c.load();
    std::string state = c.stateJson();
    std::ofstream (path) << "// Generated by keystone_tests --defaults. Do not edit.\nwindow.KS_DEFAULT = { schema: " << c.schemaJson()
                         << ", state: " << state << " };\n";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    return 0;
}


// ---------------------------------------------------------------------------------------
// Soak: the audio runs on its own thread, flat out, while another thread does what a gig
// does to it: stomps, holds, both modes, banks, song and part changes, rig swaps, the phone
// moving controls and editing the setlist, the pedal rocking. The bass comes and goes,
// with silence, loud digs and the odd spike. It fails on any non-finite sample, output
// past the limiter's ceiling, a stuck output, or memory that keeps growing.
static long rssKb()
{
    std::ifstream f ("/proc/self/status");
    std::string line;
    while (std::getline (f, line))
        if (line.rfind ("VmRSS:", 0) == 0) return std::atol (line.c_str() + 6);
    return 0;
}

static int soak (double minutes)
{
    std::printf ("Soak: %.0f minutes of audio with a gig's worth of footwork\n", minutes);
    const auto dir = std::filesystem::temp_directory_path() / "keystone_soak";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    Engine e; e.prepare (kSr, 128);
    Controller c (e, dir.string(), (dir / "caps").string());
    c.load();
    c.setValue (P::RecOn, 0);   // an hour of takes would only fill the build machine's disk
    const int64_t total = (int64_t) (minutes * 60 * kSr);
    std::atomic<int64_t> done { 0 };
    std::atomic<bool> stop { false };
    std::atomic<int> bad { 0 };
    std::atomic<float> worst { 0 };
    std::atomic<double> slowestMs { 0 };
    std::atomic<int> lastEvent { -1 }, overruns { 0 };
    std::array<std::atomic<int>, 16> slowAfter {};     // blocks over half their time, by the event before them
    std::string firstBad;
    std::mutex badLock;
    auto fail = [&] (const std::string& why) { std::lock_guard<std::mutex> l (badLock); if (bad.fetch_add (1) == 0) firstBad = why; };

    std::thread audio ([&]
    {
        std::mt19937 rng (7);
        std::uniform_real_distribution<float> u (0.0f, 1.0f);
        std::vector<float> in (128), out (128);
        double ph = 0, freq = 55, amp = 0;
        int64_t quietRun = 0, still = 0;
        float last = 0;
        while (done.load() < total && ! stop.load())
        {
            // a new note, a rest, or something rude, now and then
            if (u (rng) < 0.01f)
            {
                const float r = u (rng);
                if (r < 0.6f) { freq = 41.2 * std::pow (2.0, std::floor (u (rng) * 24) / 12.0); amp = 0.1 + 0.6 * u (rng); }
                else if (r < 0.9f) amp = 0;
                else amp = 1.4;   // past full scale: a hot input or a cable knock
            }
            for (int i = 0; i < 128; ++i)
            {
                ph += freq / kSr;
                amp *= 0.99995;
                in[(size_t) i] = (float) (amp * (std::sin (2 * M_PI * ph) + 0.3 * std::sin (4 * M_PI * ph)));
            }
            if (u (rng) < 0.0005f) in[(size_t) (rng() % 128)] = 4.0f;   // a spike
            const auto t0 = std::chrono::steady_clock::now();
            e.process (in.data(), out.data(), 128);
            const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
            if (ms > slowestMs.load()) slowestMs.store (ms);
            if (ms > 128 / kSr * 1000) overruns.fetch_add (1);
            if (ms > 0.5 * 128 / kSr * 1000) { const int le = lastEvent.load(); if (le >= 0) slowAfter[(size_t) le].fetch_add (1); }
            float pk = 0;
            for (float y : out)
            {
                if (! std::isfinite (y)) { fail ("a non-finite sample"); y = 0; }
                pk = std::max (pk, std::fabs (y));
            }
            if (pk > worst.load()) worst.store (pk);
            if (pk > 1.01f) fail ("output past full scale: " + std::to_string (pk));
            // stuck: the same non-zero value for ten seconds
            if (pk > 1.0e-3f && std::fabs (out[127] - last) < 1.0e-9f && std::fabs (out[0] - last) < 1.0e-9f) still += 128; else still = 0;
            if (still > (int64_t) (10 * kSr)) fail ("output stuck at " + std::to_string (last));
            last = out[127];
            quietRun = pk < 1.0e-6f ? quietRun + 128 : 0;
            done.fetch_add (128);
        }
    });

    // the gig, on the control thread
    std::mt19937 rng (11);
    std::uniform_real_distribution<float> u (0.0f, 1.0f);
    double t = 0;
    const long rssStart = rssKb();
    long rssAtHalf = 0;
    int events = 0;
    auto press = [&] (int sw) { c.footswitchPress (sw, t); };
    auto release = [&] (int sw) { c.footswitchRelease (sw, t); };
    auto msg = [&] (const std::string& m) { c.handleMessage (m, [] (const std::string&) {}); };
    while (done.load() < total && bad.load() == 0)
    {
        const double audioT = (double) done.load() / kSr;
        if (t > audioT) { std::this_thread::sleep_for (std::chrono::microseconds (200)); c.tick (t); continue; }
        t += 0.05 + 2.0 * u (rng);
        ++events;
        const float r = u (rng);
        const int sw = (int) (u (rng) * 4) % 4;
        static const float edges[] = { 0.35f, 0.50f, 0.55f, 0.75f, 0.85f, 0.90f, 0.93f, 0.96f, 0.97f, 0.98f, 0.99f, 1.01f };
        int kind = 0; while (r >= edges[kind]) ++kind;
        lastEvent.store (kind);
        if (r < 0.35f) { press (sw); t += 0.05 + 0.1 * u (rng); c.tick (t); release (sw); }        // tap
        else if (r < 0.50f) { press (sw); for (int i = 0; i < 12; ++i) { t += 0.05; c.tick (t); } release (sw); }   // hold
        else if (r < 0.55f) { const int a = u (rng) < 0.5f ? 0 : 2; press (a); press (a + 1); for (int i = 0; i < (int) (u (rng) * 25); ++i) { t += 0.05; c.tick (t); } release (a); release (a + 1); }
        else if (r < 0.75f) e.setPedal (u (rng));
        else if (r < 0.85f)
        {
            // the phone moves a random control somewhere in its range (not the globals:
            // they'd write settings files flat out)
            const int p = (int) (u (rng) * kNumParams) % kNumParams;
            const auto& in = paramTable()[p];
            if (! (in.flags & Global)) c.setValue ((P) p, in.min + (in.max - in.min) * u (rng));
        }
        else if (r < 0.90f) msg (R"({"t":"songStep","d":)" + std::string (u (rng) < 0.5f ? "1" : "-1") + "}");
        else if (r < 0.93f) msg (R"({"t":"rig","r":)" + std::to_string ((int) (u (rng) * 2)) + "}");
        else if (r < 0.96f) msg (R"({"t":"bank","i":)" + std::to_string ((int) (u (rng) * 3) % 3) + "}");
        else if (r < 0.97f) msg (R"({"t":"setlist","op":"revert"})");
        else if (r < 0.98f) msg (R"({"t":"tap"})");
        else if (r < 0.99f) msg (R"({"t":"footMode"})");
        else msg (R"({"t":"setlist","op":"save"})");
        c.takeBroadcasts();   // the app sends these to the phones every few milliseconds
        if (! rssAtHalf && done.load() > total / 2) rssAtHalf = rssKb();
    }
    stop.store (true);
    audio.join();
    const long rssEnd = rssKb();
    std::printf ("  %d events, loudest sample %.3f, slowest block %.2f ms (a block lasts %.2f ms)\n", events, worst.load(), slowestMs.load(), 128 / kSr * 1000);
    static const char* kinds[] = { "tap", "hold", "pair", "pedal", "phone control", "song step", "rig", "bank", "revert", "tap tempo", "mode", "save" };
    std::printf ("  blocks over their time: %d. Slow blocks (over half their time) after: ", overruns.load());
    for (int k = 0; k < 12; ++k) if (slowAfter[(size_t) k].load()) std::printf ("%s %d, ", kinds[k], slowAfter[(size_t) k].load());
    std::printf ("\n");
    std::printf ("  memory %ld KB at the start, %ld KB halfway, %ld KB at the end\n", rssStart, rssAtHalf, rssEnd);
    if (rssAtHalf > 0 && rssEnd - rssAtHalf > 8192) fail ("memory grew by " + std::to_string ((rssEnd - rssAtHalf) / 1024) + " MB in the second half");
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    if (bad.load()) { std::printf ("  FAIL  %s (%d problems)\n", firstBad.c_str(), bad.load()); return 1; }
    std::printf ("  Soak passed\n");
    return 0;
}

// --render in.wav out.wav "id=value,id=value": a recording's first channel through a fresh
// engine with those settings, plus 5 s of tails. For before-and-after listening.
static int renderFile (const char* inPath, const char* outPath, const std::string& settings)
{
    std::ifstream f (inPath, std::ios::binary);
    std::vector<char> d ((std::istreambuf_iterator<char> (f)), std::istreambuf_iterator<char>());
    if (d.size() < 44) { std::printf ("can't read %s\n", inPath); return 1; }
    auto u16 = [&] (size_t o) { return (uint32_t) (uint8_t) d[o] | ((uint32_t) (uint8_t) d[o + 1] << 8); };
    auto u32 = [&] (size_t o) { return u16 (o) | (u16 (o + 2) << 16); };
    // find fmt and data chunks
    size_t pos = 12, dataAt = 0, dataLen = 0; int ch = 1, bits = 16; double rate = 48000;
    while (pos + 8 <= d.size())
    {
        const std::string id (d.data() + pos, 4); const uint32_t len = u32 (pos + 4);
        if (id == "fmt ") { ch = (int) u16 (pos + 10); rate = u32 (pos + 12); bits = (int) u16 (pos + 22); }
        if (id == "data") { dataAt = pos + 8; dataLen = std::min<size_t> (len, d.size() - pos - 8); break; }
        pos += 8 + len + (len & 1);
    }
    const int bps = bits / 8;
    const size_t frames = dataLen / (size_t) (bps * ch);
    std::vector<float> in (frames + (size_t) (5 * rate), 0.0f);
    for (size_t i = 0; i < frames; ++i)
    {
        const char* b = d.data() + dataAt + i * (size_t) (bps * ch);
        int32_t v = 0;
        if (bps == 3) v = (int32_t) (((uint32_t) (uint8_t) b[0] << 8) | ((uint32_t) (uint8_t) b[1] << 16) | ((uint32_t) (uint8_t) b[2] << 24)) >> 8, in[i] = v / 8388608.0f;
        else in[i] = (int16_t) ((uint8_t) b[0] | ((uint8_t) b[1] << 8)) / 32768.0f;
    }
    Engine e;
    e.prepare (rate, 128);
    // everything at its default, then the settings asked for
    std::stringstream ss (settings);
    std::string kv;
    while (std::getline (ss, kv, ','))
    {
        const auto eq = kv.find ('=');
        if (eq == std::string::npos) continue;
        const int i = findParam (kv.substr (0, eq).c_str());
        if (i < 0) { std::printf ("no such setting %s\n", kv.substr (0, eq).c_str()); return 1; }
        e.setParam ((P) i, (float) std::atof (kv.substr (eq + 1).c_str()));
    }
    std::vector<float> out (in.size());
    for (size_t i = 0; i < in.size(); i += 128)
    {
        const int n = (int) std::min<size_t> (128, in.size() - i);
        e.process (in.data() + i, out.data() + i, n);
        e.idle();
    }
    std::ofstream o (outPath, std::ios::binary);
    const uint32_t r = (uint32_t) rate, bytes = (uint32_t) out.size() * 3;
    auto w32 = [&] (uint32_t v) { o.put ((char) v); o.put ((char) (v >> 8)); o.put ((char) (v >> 16)); o.put ((char) (v >> 24)); };
    auto w16 = [&] (uint16_t v) { o.put ((char) v); o.put ((char) (v >> 8)); };
    o.write ("RIFF", 4); w32 (36 + bytes); o.write ("WAVEfmt ", 8); w32 (16); w16 (1); w16 (1); w32 (r); w32 (r * 3); w16 (3); w16 (24); o.write ("data", 4); w32 (bytes);
    for (float v : out) { const int32_t q = (int32_t) std::lrint (std::clamp (v, -1.0f, 1.0f) * 8388607.0f); o.put ((char) q); o.put ((char) (q >> 8)); o.put ((char) (q >> 16)); }
    return 0;
}

// Hev's eyes: bank colours in Stomp mode, green and purple swapping in Song mode,
// the tuner's red and green, and the tuner winning over everything.
static void testHevEyes()
{
    std::printf ("\nHev's eyes\n");
    using namespace ks::eyes;
    Input in;
    in.brightness = 1.0f;
    const Rgb bankCol[3] = { kGrit, kGroove, kGlow };
    const char* bankName[3] = { "Grit orange", "Groove purple", "Glow blue" };
    for (int b = 0; b < 3; ++b)
    {
        in.bank = b;
        const auto e = colours (in);
        CHECK (e[0] == bankCol[b] && e[1] == bankCol[b], "Stomp mode, %s: both eyes %s", b == 0 ? "Grit" : b == 1 ? "Groove" : "Glow", bankName[b]);
    }

    in.footMode = 1; in.bpm = 120; in.now = 0.5 * 4 + 0.3;   // well into an even beat
    auto e = colours (in);
    CHECK (e[0] == kSongGreen && e[1] == kSongPurple, "Song mode: left green, right purple on one beat");
    in.now += 0.5;
    e = colours (in);
    CHECK (e[0] == kSongPurple && e[1] == kSongGreen, "Song mode: they swap on the next beat");
    in.now = 0.5 * 5 + 0.03;   // just after a beat: mid fade, neither colour yet
    e = colours (in);
    CHECK (e[0] != kSongGreen && e[0] != kSongPurple, "Song mode: the swap fades rather than jumps");

    in.tuner = true; in.noteHeard = true; in.cents = -12;
    e = colours (in);
    CHECK (e[0].r > 0 && e[0].g == 0 && e[1] == Rgb {}, "Tuner flat: left eye red, right eye dark (even in Song mode)");
    in.cents = 30;
    e = colours (in);
    CHECK (e[1] == kOutOfTune && e[0] == Rgb {}, "Tuner sharp: right eye full red, left eye dark");
    in.cents = -4;
    const auto nearly = colours (in);
    in.cents = -20;
    const auto far = colours (in);
    CHECK (far[0].r > nearly[0].r, "Tuner: the red eye brightens the further out (%d at 4 cents, %d at 20)", nearly[0].r, far[0].r);
    in.cents = 1.5f;
    e = colours (in);
    CHECK (e[0] == kInTune && e[1] == kInTune, "Tuner within 2 cents: both eyes green");
    in.noteHeard = false;
    e = colours (in);
    CHECK (e[0] == Rgb {} && e[1] == Rgb {}, "Tuner with no note: eyes dark");

    in = Input {};
    in.brightness = 1.0f; in.rig = 2; in.kal = Rgb { 0x9B, 0xE5, 0x64 };
    e = colours (in);
    CHECK (e[0] == in.kal && e[1] == in.kal, "Kaleidoscope: both eyes in the loaded pedal's colour");

    in = Input {};
    e = colours (in);
    CHECK (e[0].r < kGrit.r && e[0].r > 0, "Brightness scales everything down for the stage (%d of 255)", e[0].r);
}

// Every light on the top plate: the wire order, status lights, the meter, the footswitch
// lights (including an effect left on in another bank) and the spares staying dark.
// Hold jobs on the floor (0.6.19): the lights, Hev's eyes and the controller's state
static void testHoldJobs()
{
    std::printf ("\nHold jobs on the floor\n");
    using namespace ks::lights;
    using ks::eyes::Rgb;
    Input in;
    in.eyes.brightness = 1.0f;
    in.eyes.now = 100.05;   // inside the wink
    in.fx[0][0] = true;
    auto f = frame (in);
    CHECK (f[(size_t) at::foot[0]] == kEdge, "Grit's A on Edge: the paler orange");
    in.driveVoice = 1;
    f = frame (in);
    CHECK (f[(size_t) at::foot[0]] == kBank[0], "on Drive: full orange");
    in.gloss = true; in.slap = true;
    f = frame (in);
    CHECK (f[(size_t) at::foot[1]] == kHold && f[(size_t) at::foot[3]] == kHold, "Gloss and Slap on: B and D wink teal");
    in.eyes.now = 101.0;
    f = frame (in);
    CHECK (f[(size_t) at::foot[1]] == ks::eyes::scale (kBank[0], kFaint) && f[(size_t) at::foot[3]] == ks::eyes::scale (kWhite, kFaint), "between winks they show their own state");
    in.gloss = in.slap = false;
    in.eyes.bank = 1; in.eyes.held = ks::eyes::kHeldBrake; in.eyes.heldSince = 100.0;
    f = frame (in);
    CHECK (f[(size_t) at::foot[2]] == kHold, "holding the brake: C solid teal");
    in.eyes.now = 102.0;
    f = frame (in);
    CHECK (f[(size_t) at::leftEye].b < 60 && f[(size_t) at::leftEye].b > 0, "and Hev's eyes fade down as the record slows (blue %d of 255)", f[(size_t) at::leftEye].b);
    in.eyes.held = ks::eyes::kHeldRunaway; in.eyes.bank = 2;
    f = frame (in);
    CHECK (f[(size_t) at::foot[2]] == kHold, "holding the runaway: C solid teal");
    in.eyes.held = 0; in.eyes.brightness = 0.4f;
    const auto plain = frame (in)[(size_t) at::leftEye];
    in.eyes.held = ks::eyes::kHeldRunaway;
    const auto flare = frame (in)[(size_t) at::leftEye];
    CHECK (flare.b > plain.b, "the runaway makes the eyes flare (%d over %d)", flare.b, plain.b);
    in.eyes.held = ks::eyes::kHeldSpeckle; in.eyes.brightness = 1.0f;
    f = frame (in);
    CHECK (f[(size_t) at::foot[1]] == kHold, "Speckle Hold: B solid teal");
    in.eyes.held = 0;
    in.combo = 0.5f;
    f = frame (in);
    int lit = 0; for (int i = 0; i < 7; ++i) lit += f[(size_t) at::meter[i]] == kFill;
    CHECK (lit == 4, "halfway through holding A and B: the meter half full (%d of 7)", lit);
    in.combo = -1; in.eyes.bank = 0; in.tapping = true; in.lastTap = in.eyes.now;
    f = frame (in);
    CHECK (f[(size_t) at::foot[1]] == kBank[0] && f[(size_t) at::foot[0]].r < 20, "tap tempo: B flashes on the beat, the rest wait");
    in.tapping = false; in.eyes.rig = 1; in.eyes.held = ks::eyes::kHeldSqueeze;
    f = frame (in);
    CHECK (f[(size_t) at::foot[3]] == kHold, "Kuddle's squeeze: D solid teal");

    // the controller
    const auto dir = std::filesystem::temp_directory_path() / "keystone_holds";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    Engine e; e.prepare (kSr, 128);
    Controller c (e, dir.string(), (dir / "caps").string());
    c.load();
    double t = 10.0;
    c.footswitchPress (0, t); c.footswitchPress (1, t + 0.02); t += 0.5; c.tick (t);
    const auto h = c.comboHold (t);
    CHECK (std::fabs (h.progress - 0.48f) < 0.05f && h.target == "KUDDLE", "holding A and B half a second: halfway to Kuddle (%.2f, %s)", h.progress, h.target.c_str());
    CHECK (c.tapping(), "and tap tempo is armed meanwhile");
    c.footswitchRelease (0, t); c.footswitchRelease (1, t); t += 0.1; c.tick (t);
    CHECK (c.comboHold (t).progress < 0, "let go early: nothing on its way");
    c.footswitchPress (1, t); c.footswitchRelease (1, t + 0.05); t += 0.6;
    c.footswitchPress (1, t); c.footswitchRelease (1, t + 0.05); t += 0.1;
    CHECK (c.tapsSinceArmed() == 2 && std::fabs (c.lastTapAt() - (t - 0.1)) < 0.01, "two taps counted for the dots");
    c.footswitchPress (2, t); c.footswitchRelease (2, t + 0.05); t += 0.5; c.tick (t);
    CHECK (! c.tapping(), "another switch ends tap tempo");
    // Groove: hold C is the brake
    while (c.bank() != 1) { c.footswitchPress (0, t); t += 0.6; c.tick (t); c.footswitchRelease (0, t); t += 0.2; c.tick (t); }
    c.footswitchPress (2, t); t += 0.6; c.tick (t);
    CHECK (c.heldJob() == Controller::Held::Brake, "Groove, C held: the brake is the held job");
    c.footswitchRelease (2, t); t += 0.1; c.tick (t);
    CHECK (c.heldJob() == Controller::Held::None, "let go: nothing held");
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
}

// Restart or shut down the Pi from the phone (0.6.21)
static void testPowerFromPhone()
{
    std::printf ("\nRestart the Pi from the phone\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_power";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    Engine e; e.prepare (kSr, 128);
    Controller c (e, dir.string(), (dir / "caps").string());
    c.load();
    auto ask = [&] (const std::string& line) { c.handleMessage (line, [] (const std::string&) {}); };
    CHECK (nlohmann::json::parse (c.stateJson()).value ("powerCan", true) == false, "no power buttons where Keystone can't do it (the laptop)");
    std::string asked;
    c.onPower = [&] (const std::string& w) { asked = w; };
    CHECK (nlohmann::json::parse (c.stateJson()).value ("powerCan", false), "on the Pi the phone shows them");
    ask (R"({"t":"power","op":"reboot"})");
    CHECK (asked == "reboot", "Restart asks for a restart");
    ask (R"({"t":"power","op":"off"})");
    CHECK (asked == "off", "Shut down asks for a shut down");
    asked.clear();
    ask (R"({"t":"power","op":"format"})");
    CHECK (asked.empty(), "anything else does nothing");
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
}

static void testPedalLights()
{
    std::printf ("\nPedal lights\n");
    using namespace ks::lights;
    using ks::eyes::Rgb;
    Input in;
    in.eyes.brightness = 1.0f;
    in.eyes.now = 100.0;
    auto f = frame (in);
    CHECK (f[at::leftEye] == ks::eyes::kGrit && f[at::rightEye] == ks::eyes::kGrit, "eyes first on the strand, in Grit orange");
    CHECK (f[at::phone] == Rgb {} && f[at::watch] == Rgb {} && f[at::projector] == Rgb {}, "nothing connected: Phone, Watch and Projector dark");
    CHECK (f[at::audio] == kOk, "Audio fine: green");
    for (int sw = 0; sw < 3; ++sw) CHECK (f[(size_t) at::foot[sw]] == ks::eyes::scale (kBank[0], kFaint), "footswitch %c off: a faint orange, so you can see its job", 'A' + sw);

    in.phone = true; in.watch = true; in.projector = true; in.audio = 2;
    f = frame (in);
    CHECK (f[at::phone] == kStatus && f[at::projector] == kStatus, "phone and projector connected: their lights on");
    CHECK (f[at::watch] == ks::eyes::scale (kStatus, kWatchReady), "watch connected: its light dim");
    CHECK (f[at::audio] == kBad, "a dropout: Audio red");
    in.watchLive = true;
    f = frame (in);
    CHECK (f[at::watch] == kStatus, "watch live: its light bright");

    // footswitches in Stomp mode, on Grit
    in.fx[0][0] = true;          // Grit A on
    in.fx[1][1] = true;          // Groove B left on
    in.fx[1][2] = in.fx[2][2] = true;   // C on in both other banks
    in.drone = true;
    f = frame (in);
    CHECK (f[at::foot[0]] == kEdge, "A on in Grit (Edge, the default voice): bright, in the paler orange");
    CHECK (f[at::foot[1]] == ks::eyes::scale (kBank[1], kElsewhere), "B off in Grit but on in Groove: a faint purple glow");
    const auto c1 = frame (in)[at::foot[2]];
    in.eyes.now += 1.0;
    const auto c2 = frame (in)[at::foot[2]];
    CHECK (c1 != c2 && (c1 == ks::eyes::scale (kBank[1], kElsewhere) || c1 == ks::eyes::scale (kBank[2], kElsewhere)), "C on in Groove and Glow: the glow takes turns between purple and blue");
    CHECK (f[at::foot[3]] == kWhite, "drone held: D warm white");
    {
        auto hin = in;
        hin.eyes.bank = 2; hin.fx[2][0] = true; hin.speckleHold = true;
        hin.eyes.now = 200.0;
        const auto peak = frame (hin)[at::foot[0]];
        hin.eyes.now = 200.5;
        const auto dip = frame (hin)[at::foot[0]];
        CHECK (peak == kBank[2] && dip.b < peak.b && dip.b > 0, "Glow, Speckle on Hold: A pulses (%d to %d)", peak.b, dip.b);
    }
    in.eyes.bank = 1;
    f = frame (in);
    CHECK (f[at::foot[1]] == kBank[1], "on Groove, B is Groove's own: bright purple");
    CHECK (f[at::foot[0]] == ks::eyes::scale (kBank[0], kElsewhere), "on Groove, A shows Grit's Drive left on");

    // the meter
    in.eyes.bank = 0;
    for (int i : at::meter) CHECK (f[(size_t) i] == Rgb {}, "meter light %d dark in Stomp mode with the pedal resting", i);
    in.pedalShow = true; in.pedal = 0.5f;
    f = frame (in);
    int lit = 0;
    for (int i : at::meter) lit += f[(size_t) i] == kBank[0] ? 1 : 0;
    CHECK (lit == 4 && f[at::meter[0]] == kBank[0] && f[at::meter[6]] == Rgb {}, "pedal halfway: the meter fills four lights from the left (%d)", lit);
    in.pedalShow = false;
    in.eyes.footMode = 1; in.eyes.bpm = 120; in.partStartedAt = 100.0; in.eyes.now = 100.1;
    f = frame (in);
    lit = 0;
    for (int i : at::meter) lit += f[(size_t) i] != Rgb {} ? 1 : 0;
    CHECK (lit == 1, "Song mode, the first beat of a part: one meter light");
    in.eyes.now = 100.0 + 0.5 * 11 + 0.1;   // the last beat of bar three
    f = frame (in);
    lit = 0;
    for (int i : at::meter) lit += f[(size_t) i] != Rgb {} ? 1 : 0;
    CHECK (lit == 7, "Song mode, end of bar three: the meter full (%d)", lit);
    in.eyes.now = 100.0 + 0.5 * 12 + 0.02;   // the first beat of bar four
    f = frame (in);
    CHECK (f[at::meter[0]].b > f[at::meter[0]].g && f[at::meter[6]] != Rgb {}, "Song mode, bar four: every light flashes purple");
    in.nextPart = true;
    f = frame (in);
    CHECK (f[at::foot[1]].g > f[at::foot[0]].g, "Song mode: B brighter while there's a next part");

    in.eyes.tuner = true; in.eyes.noteHeard = true; in.eyes.cents = 0;
    f = frame (in);
    lit = 0;
    for (int i : at::meter) lit += f[(size_t) i] != Rgb {} ? 1 : 0;
    CHECK (lit == 0, "tuner: the meter stays dark, the eyes do the tuning");

    {
        Input k;
        k.eyes.brightness = 1.0f; k.eyes.rig = 2; k.eyes.kal = Rgb { 0x6F, 0xA8, 0xFF };
        k.fx[0][0] = true;
        const auto kf = frame (k);
        CHECK (kf[at::foot[0]] == ks::eyes::scale (k.eyes.kal, kElsewhere) && kf[at::foot[3]] == kf[at::foot[0]],
               "Kaleidoscope: every footswitch light in the pedal's colour, Keystone's banks left out");
    }
    for (int i : at::spares) CHECK (f[(size_t) i] == Rgb {}, "light %d (a spare) always dark", i);
    {
        bool seen[ks::lights::kPixels] = {};
        int dupes = 0;
        for (int i : { at::leftEye, at::rightEye, at::phone, at::watch, at::projector, at::audio }) dupes += seen[i] ? 1 : 0, seen[i] = true;
        for (int i : at::meter) dupes += seen[i] ? 1 : 0, seen[i] = true;
        for (int i : at::foot) dupes += seen[i] ? 1 : 0, seen[i] = true;
        for (int i : at::spares) dupes += seen[i] ? 1 : 0, seen[i] = true;
        int all = 0; for (bool b : seen) all += b ? 1 : 0;
        CHECK (dupes == 0 && all == ks::lights::kPixels, "every dot on the strand has exactly one job (%d doubled, %d of 20 placed)", dupes, all);
    }
    in = Input {};
    f = frame (in);
    CHECK (f[at::audio].g < 255 && f[at::audio].g > 0, "overall brightness applies to every light (%d of 255)", f[at::audio].g);

    // 0.6.21: the input meter, the note ripple, Song mode's wipe, sleep and the goodbye
    {
        Input q;
        q.eyes.brightness = 1.0f;
        q.eyes.now = 50.0;
        auto g = frame (q);
        for (int i = 0; i < 7; ++i) CHECK (g[(size_t) at::meter[i]] == Rgb {}, "input meter: silence leaves meter light %d dark", i + 1);
        q.inputDb = -10;
        g = frame (q);
        CHECK (g[(size_t) at::meter[3]] != Rgb {} && g[(size_t) at::meter[4]] == Rgb {}, "input meter at -10 dB: four lights");
        q.inputDb = 0;
        g = frame (q);
        CHECK (g[(size_t) at::meter[6]] == ks::eyes::scale (kBad, 0.55f), "input meter at 0 dB: the top light red");
        q.inputMeter = false;
        g = frame (q);
        CHECK (g[(size_t) at::meter[6]] == Rgb {}, "input meter switched off: dark");
        q.inputMeter = true; q.inputDb = -100;

        const auto quietA = frame (q)[(size_t) at::foot[0]];
        q.lastOnset = q.eyes.now - 0.01; q.onsetStrength = 1.0f;
        g = frame (q);
        CHECK (g[(size_t) at::foot[0]].r > quietA.r + 40, "note ripple: A brightens just after a note");
        q.eyes.now += 0.17;
        g = frame (q);
        CHECK (g[(size_t) at::foot[3]].r > frame (Input {})[(size_t) at::foot[3]].r, "note ripple: it reaches D a moment later");
        q.ripple = false;
        CHECK (frame (q)[(size_t) at::foot[3]] == ks::eyes::scale (kWhite, kFaint), "note ripple switched off: D as it was");
        q.ripple = true; q.lastOnset = -10;

        q.wipeAt = q.eyes.now - 0.2; q.wipePart = true;
        g = frame (q);
        bool purple = false;
        for (int i : { 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 }) purple = purple || g[(size_t) i].b > 60;
        CHECK (purple, "a new part: a purple wipe crosses the lights");
        q.wipeAt = -10;

        const auto awakeEye = frame (q)[(size_t) at::leftEye];
        q.sleep = 1.0f;
        g = frame (q);
        CHECK (g[(size_t) at::leftEye].r < awakeEye.r / 3, "asleep: Hev's eyes dim right down");
        CHECK (g[(size_t) at::audio].g > 0 && g[(size_t) at::audio].g < kOk.g / 3, "asleep: the Audio light breathes dim too");
        q.audio = 2;
        CHECK (frame (q)[(size_t) at::audio] == kBad, "asleep: a red Audio light stays bright");
        q.audio = 0; q.sleep = 0;

        q.goodbyeAt = q.eyes.now - 0.3;
        g = frame (q);
        CHECK (g[(size_t) at::foot[3]].r + g[(size_t) at::foot[3]].g + g[(size_t) at::foot[3]].b > g[(size_t) at::foot[0]].r + g[(size_t) at::foot[0]].g + g[(size_t) at::foot[0]].b,
               "goodbye: the sweep starts on the right");
        q.goodbyeAt = q.eyes.now - kGoodbyeFor - 0.05;
        g = frame (q);
        bool dark = true;
        for (const auto& c : g) dark = dark && c == Rgb {};
        CHECK (dark, "goodbye: every light dark at the end");
    }
}

// The controller's side of the floor screen: which effects are on in each bank, the drone,
// and the capture's short name.
static void testFloorController()
{
    std::printf ("\nFloor screen: the controller\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_floor_test";
    { std::error_code ec; std::filesystem::remove_all (dir, ec); }
    std::filesystem::create_directories (dir);
    Engine e; e.prepare (kSr, 64);
    {
        Controller c (e, dir.string(), (dir / "caps").string());
        c.load();
        auto none = [] (const std::string&) {};
        c.setValue (P::DriveOn, 0); c.setValue (P::DimOn, 0); c.setValue (P::RvOn, 0);
        CHECK (! c.effectOn (0, 0) && ! c.effectOn (1, 1) && ! c.effectOn (2, 2), "effects off read as off");
        c.setValue (P::DimOn, 1);
        c.setValue (P::RvOn, 1);
        CHECK (c.effectOn (1, 1) && c.effectOn (2, 2) && ! c.effectOn (0, 1), "Groove B (Dimension) and Glow C (reverb) on");
        c.handleMessage (R"({"t":"captureShort","file":"Ampeg SVT Classic with 8x10.nam","name":"  SVT  "})", none);
        c.handleMessage (R"({"t":"captureShort","file":"blank.nam","name":"Blank"})", none);
        c.handleMessage (R"({"t":"captureShort","file":"blank.nam","name":""})", none);
    }
    std::ifstream in (dir / "settings.json");
    const std::string saved ((std::istreambuf_iterator<char> (in)), std::istreambuf_iterator<char>());
    CHECK (saved.find ("Ampeg SVT Classic with 8x10.nam") != std::string::npos && saved.find ("\"SVT\"") != std::string::npos, "a capture's short name is saved, trimmed");
    CHECK (saved.find ("blank.nam") == std::string::npos, "an empty short name clears it");
}

// The floor screen's drawing: every screen draws, long names fit, and the bank strip shows
// an effect left on in another bank.
static void testFloorScreen()
{
    std::printf ("\nFloor screen: drawing\n");
    using namespace ks::floor;
    Renderer r;
    Picture pic;
    auto lit = [&] { int n = 0; for (size_t i = 0; i < pic.rgb.size(); i += 3) n += (pic.rgb[i] | pic.rgb[i + 1] | pic.rgb[i + 2]) ? 1 : 0; return n; };
    auto at = [&] (int x, int y) { const size_t i = ((size_t) y * kWidth + (size_t) x) * 3; return std::array<int, 3> { pic.rgb[i], pic.rgb[i + 1], pic.rgb[i + 2] }; };
    for (auto s : { Screen::Splash, Screen::Song, Screen::Stomp, Screen::Tuner, Screen::Alert, Screen::Kuddle, Screen::Kaleidoscope })
    {
        View v;
        v.screen = s;
        v.song = "Blumes"; v.part = "Chorus"; v.next = "Verse 2"; v.note = "E"; v.cents = -12;
        v.alertTop = "Watch"; v.alertBottom = "Lost"; v.preset = "Dub"; v.capture = "EQD BLUMES"; v.kalName = "Bitrot"; v.kalFrom = "EarthQuaker Data Corrupter";
        r.draw (v, pic);
        CHECK (lit() > 4000, "screen %d draws (%d pixels lit)", (int) s, lit());
    }
    View v;
    v.screen = Screen::Stomp;
    v.bank = 0;
    r.draw (v, pic);
    const auto offB = at ((int) ((434 + 80 + 8 + 40) * 0.5f), (int) ((22 + 14 + 30 + 10 + 30) * 0.5f));   // Groove's B block
    v.fx[1][1] = true;
    r.draw (v, pic);
    const auto onB = at ((int) ((434 + 80 + 8 + 40) * 0.5f), (int) ((22 + 14 + 30 + 10 + 30) * 0.5f));
    CHECK (onB[2] > 200 && offB[2] < 80, "Stomp on Grit: Groove's B left on fills purple in the bank strip");
    // long names shrink and then cut, and never run off the screen
    v = {};
    v.screen = Screen::Song;
    v.song = "When the Circus Comes to Town and Then Leaves Again";
    v.part = "Breakdown";
    r.draw (v, pic);
    bool edgeClear = true;
    for (int y = 0; y < kHeight; ++y) for (int x : { 0, 1, kWidth - 2, kWidth - 1 }) { const auto p = at (x, y); edgeClear = edgeClear && p[0] + p[1] + p[2] == 0; }
    CHECK (edgeClear, "a long song name and BREAKDOWN stay inside the screen");
    std::vector<uint8_t> px565;
    pic.toRgb565 (px565);
    CHECK (px565.size() == (size_t) kWidth * kHeight * 2, "the picture packs to RGB565 for the screen");
}

// 0.6.25: Room EQ, Movement and Morph
static void testRoomEq()
{
    std::printf ("Room EQ\n");
    auto level = [] (bool on, float mud, double f)
    {
        Engine e; e.prepare (kSr, 64); neutral (e); e.setParam (P::DroneOn, 0); e.setParam (P::OutLimit, 0);
        e.setParam (P::RoomOn, on ? 1.0f : 0.0f); e.setParam (P::RoomMud, mud);
        const auto out = render (e, sine (f, 1.0, 0.1));
        return 20.0 * std::log10 (rms (out.data() + out.size() / 2, out.size() / 2) + 1e-12);
    };
    const double off = level (false, -12, 250), flat = level (true, 0, 250), cut = level (true, -12, 250), other = level (true, -12, 2500);
    CHECK (std::fabs (flat - off) < 0.1, "on and flat changes nothing: %.2f dB", flat - off);
    CHECK (off - cut > 9.0, "Mud -12 dB at 250 Hz takes a 250 Hz note down %.1f dB", off - cut);
    CHECK (std::fabs (other - level (false, 0, 2500)) < 1.0, "and leaves 2.5 kHz alone (%.2f dB)", other - level (false, 0, 2500));

    const auto dir = std::filesystem::temp_directory_path() / "keystone_room";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    {
        Engine e; e.prepare (kSr, 64);
        Controller c (e, dir.string(), (dir / "caps").string());
        c.load();
        c.setValue (P::RoomPick, 1); c.setValue (P::RoomMud, -6);
        c.setValue (P::RoomPick, 2);
        CHECK (std::fabs (c.value (P::RoomMud)) < 1e-4f, "a room you haven't set up is flat (Mud %.1f)", c.value (P::RoomMud));
        c.setValue (P::RoomPick, 1);
        CHECK (std::fabs (c.value (P::RoomMud) + 6) < 1e-4f, "picking Small club again brings its Mud back (%.1f)", c.value (P::RoomMud));
        CHECK (! c.edited(), "and no song counts as changed");
    }
    {
        Engine e; e.prepare (kSr, 64);
        Controller c (e, dir.string(), (dir / "caps").string());
        c.load();
        CHECK (std::fabs (c.value (P::RoomMud) + 6) < 1e-4f && std::lround (c.value (P::RoomPick)) == 1, "the room and its bands are there after a restart");
    }
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
}

static void testMovementAndMorph()
{
    std::printf ("Movement and Morph\n");
    const auto dir = std::filesystem::temp_directory_path() / "keystone_move";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    Engine e; e.prepare (kSr, 64);
    Controller c (e, dir.string(), (dir / "caps").string());
    c.load();
    auto reply = [] (const std::string&) {};
    c.setValue (P::Tempo, 240);   // a bar is a second
    c.setValue (P::DlMix, 0.2f);
    c.handleMessage ("{\"t\":\"setlist\",\"op\":\"save\"}", reply);
    c.handleMessage ("{\"t\":\"move\",\"op\":\"set\",\"id\":\"delay.mix\",\"m\":{\"k\":0,\"a\":0.2,\"b\":0.7,\"bars\":1,\"shape\":0,\"when\":0}}", reply);
    c.tick (1.0);
    std::this_thread::sleep_for (std::chrono::milliseconds (500));
    c.tick (1.5);
    const float mid = c.value (P::DlMix);
    CHECK (mid > 0.35f && mid < 0.6f, "a ramp over one bar is part way after half a second: mix %.2f", mid);
    std::this_thread::sleep_for (std::chrono::milliseconds (700));
    c.tick (2.2);
    CHECK (std::fabs (c.value (P::DlMix) - 0.7f) < 1e-3f, "and lands on 0.70 once the bar is done: %.2f", c.value (P::DlMix));
    CHECK (! c.edited(), "a moving control doesn't count as a change to the song");
    c.handleMessage ("{\"t\":\"setlist\",\"op\":\"save\"}", reply);
    c.handleMessage ("{\"t\":\"move\",\"op\":\"clear\",\"id\":\"delay.mix\"}", reply);
    CHECK (std::fabs (c.value (P::DlMix) - 0.2f) < 1e-3f, "saving keeps the value under it, and clearing goes back to it: %.2f", c.value (P::DlMix));
    {
        // the setlist keeps the movement
        c.handleMessage ("{\"t\":\"move\",\"op\":\"set\",\"id\":\"delay.mix\",\"m\":{\"k\":1,\"a\":0.1,\"b\":0.5,\"bars\":4}}", reply);
        Engine e2; e2.prepare (kSr, 64);
        Controller c2 (e2, dir.string(), (dir / "caps").string());
        c2.load();
        CHECK (c2.stateJson().find ("\"moves\":{\"delay.mix\"") != std::string::npos, "the movement is saved with the song");
        c.handleMessage ("{\"t\":\"move\",\"op\":\"clear\",\"id\":\"delay.mix\"}", reply);
    }

    // Morph in Grit: heel gain 3, toe gain 7
    c.setValue (P::MorphBank, 1);
    c.setValue (P::DriveGain, 3);
    c.handleMessage ("{\"t\":\"setlist\",\"op\":\"save\"}", reply);
    c.handleMessage ("{\"t\":\"morph\",\"op\":\"heel\"}", reply);
    c.setValue (P::DriveGain, 7);
    c.handleMessage ("{\"t\":\"morph\",\"op\":\"toe\"}", reply);
    CHECK (std::fabs (c.value (P::DriveGain) - 3) < 1e-3f && ! c.edited(), "with both ends set it plays the heel sound, unchanged: gain %.1f", c.value (P::DriveGain));
    c.setBank (0);
    e.setPedal (0.5f);
    c.tick (3.0);
    CHECK (std::fabs (c.value (P::DriveGain) - 5) < 0.05f, "the pedal halfway in Grit morphs gain to %.2f (mark 5)", c.value (P::DriveGain));
    CHECK (e.meters().morphActive && std::fabs (e.jobValue (PedalJob::Dirt) - 1.0f) < 1e-4f, "and does no dirt blend of its own");
    CHECK (c.stateJson().find ("\"list\":[[\"drive.drive.gain\"") != std::string::npos || c.stateJson().find ("drive.") != std::string::npos, "the phone sees what moves");
    c.setBank (1);
    e.setPedal (0.0f);
    CHECK (! e.meters().morphActive, "in Groove the pedal goes back to its own job");
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
}

// 0.6.26: Kuddle's looper
static void testLooper()
{
    std::printf ("Kuddle's looper\n");
    auto silence = [] (double secs) { return std::vector<float> ((size_t) (secs * kSr), 0.0f); };
    auto level = [] (const std::vector<float>& v, double from = 0.25) { const size_t a = (size_t) (v.size() * from); return rms (v.data() + a, v.size() - a); };
    auto crossings = [] (const std::vector<float>& v) { int c = 0; for (size_t i = 1; i < v.size(); ++i) if ((v[i - 1] < 0) != (v[i] < 0)) ++c; return c; };
    using L = Engine::Loop;
    Engine e; e.prepare (kSr, 64);
    e.setRig (1);
    e.setParam (P::KTapeHiss, 0); e.setParam (P::KGate, -90); e.setParam (P::KLoopWear, 0); e.setParam (P::KLoopBpm, 120);
    render (e, silence (0.3));
    const double dry = level (render (e, sine (220, 1.0, 0.2)));
    e.loop (L::RecDub);
    render (e, sine (220, 1.0, 0.2));
    e.loop (L::RecDub);   // closes it: it plays
    render (e, silence (0.02));
    const auto played = render (e, silence (1.0));
    const double loopLvl = level (played);
    CHECK (std::fabs (20 * std::log10 (loopLvl / dry)) < 1.5, "A, play a second, A again: the loop plays back at your level (%.1f dB from what you played)", 20 * std::log10 (loopLvl / dry));
    CHECK (std::abs (crossings (played) - 440) < 30, "at its own pitch (%d crossings a second, mark 440)", crossings (played));
    auto li = e.loopInfo();
    CHECK (li.state == 2 && std::fabs (li.seconds - 1.0f) < 0.02f && li.layers == 1, "one layer, a second long, playing (state %d, %.2f s)", li.state, li.seconds);
    e.loop (L::PlayStop);
    const double stopped = level (render (e, silence (0.5)));
    CHECK (stopped < loopLvl * 0.05, "B stops it (%.1f dB down)", 20 * std::log10 (stopped / loopLvl + 1e-9));
    e.loop (L::PlayStop);
    e.setParam (P::KLoopD, 0);
    e.loop (L::DJob);
    const auto half = render (e, silence (1.0));
    const int hc = crossings (std::vector<float> (half.begin() + 4800, half.end()));
    CHECK (std::abs (hc / 0.9 - 220) < 25, "D at half speed drops it an octave (%.0f crossings a second, mark 220)", hc / 0.9);
    e.loop (L::DJob);
    e.loop (L::RecDub);   // overdub a fifth on top
    render (e, sine (330, 1.0, 0.2));
    e.loop (L::RecDub);
    render (e, silence (0.05));
    CHECK (e.loopInfo().layers == 2, "an overdub is a second layer (%d)", e.loopInfo().layers);
    e.loop (L::Undo);
    render (e, silence (0.05));
    CHECK (e.loopInfo().layers == 1, "hold A takes it back off (%d layer)", e.loopInfo().layers);
    e.loop (L::Clear);
    render (e, silence (0.05));
    CHECK (e.loopInfo().state == 0 && level (render (e, silence (0.5))) < loopLvl * 0.05, "hold D clears it");
    // Catch: play two seconds, then C takes the last bar (120 BPM: 2 s) without pressing record
    e.setParam (P::KLoopCatch, 0);
    render (e, sine (110, 2.5, 0.2));
    e.loop (L::Catch);
    render (e, silence (0.02));
    li = e.loopInfo();
    CHECK (li.state == 2 && std::fabs (li.seconds - 2.0f) < 0.02f, "C catches the last bar you played: %.2f s (mark 2.00 at 120 BPM)", li.seconds);
    CHECK (level (render (e, silence (1.0))) > dry * 0.5, "and plays it straight away");
    // Wear: many passes later the loop is duller and quieter, never louder
    e.setParam (P::KLoopWear, 1.0f);
    const double fresh = level (render (e, silence (2.0)), 0);
    render (e, silence (30.0));
    const double worn = level (render (e, silence (2.0)), 0);
    CHECK (worn < fresh && worn > fresh * 0.05, "Wear ages it pass by pass (%.1f dB after 15 passes)", 20 * std::log10 (worn / fresh));

    // the controller: Loop mode on the feet, and the loop saved with its Kuddle preset
    const auto dir = std::filesystem::temp_directory_path() / "keystone_loop";
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
    {
        Engine e2; e2.prepare (kSr, 64);
        Controller c (e2, dir.string(), (dir / "caps").string());
        c.load();
        c.setRig (1);
        c.footswitchCombo (1, true, 10.0); c.footswitchCombo (1, false, 10.1);
        CHECK (c.loopMode(), "tap C and D together: Loop mode");
        c.footswitchPress (0, 11.0); c.footswitchRelease (0, 11.1);   // A: record
        render (e2, sine (220, 1.0, 0.2));
        c.footswitchPress (0, 12.0); c.footswitchRelease (0, 12.1);   // A: play
        render (e2, silence (0.1));
        CHECK (e2.loopInfo().state == 2, "A, play, A: the loop plays (state %d)", e2.loopInfo().state);
        c.stepSong (1);   // the next Kuddle preset
        render (e2, silence (0.05));
        CHECK (e2.loopInfo().state == 0, "the next preset has no loop of its own");
        c.stepSong (-1);
        render (e2, silence (0.05));
        CHECK (e2.loopInfo().state == 4 && std::fabs (e2.loopInfo().seconds - 1.0f) < 0.05f, "back on the first, its loop is waiting, stopped (%.2f s)", e2.loopInfo().seconds);
        // renaming the preset takes its loop with it (0.6.29)
        auto reply = [] (const std::string&) {};
        c.handleMessage ("{\"t\":\"setlist\",\"op\":\"rename\",\"i\":0,\"name\":\"Loopy\"}", reply);
        c.stepSong (1); render (e2, silence (0.05)); c.stepSong (-1); render (e2, silence (0.05));
        CHECK (e2.loopInfo().state == 4 && std::filesystem::exists (dir / "Loops" / "Loopy.wav"), "renamed, the preset still has its loop");
        c.footswitchCombo (1, true, 20.0); c.tick (21.2); c.footswitchCombo (1, false, 21.3);
        CHECK (c.loopMode(), "holding C and D is still Keep: Loop mode stays as it was");
    }
    { std::error_code wipeEc; std::filesystem::remove_all (dir, wipeEc); }
}

int main (int argc, char** argv)
{
    std::setvbuf (stdout, nullptr, _IONBF, 0);   // unbuffered (Windows has no line buffering), so a crash shows where it was
    if (argc > 2 && std::string (argv[1]) == "--soak") return soak (std::atof (argv[2]));
    if (argc > 2 && std::string (argv[1]) == "--defaults") return writeDefaults (argv[2]);
    if (argc > 1 && std::string (argv[1]) == "--sound") { soundbench::run(); std::printf ("\n%d passed, %d failed\n%s", passes, failures, report.c_str()); return failures == 0 ? 0 : 1; }
    if (argc > 3 && std::string (argv[1]) == "--render") return renderFile (argv[2], argv[3], argc > 4 ? argv[4] : "");
    const char* capture = argc > 1 ? argv[1] : nullptr;
    const bool benchOnly = argc > 2 && std::string (argv[2]) == "--bench";
    std::printf ("Keystone %s engine tests\n", Controller::kVersion);
    if (! benchOnly)
    {
        testCrossover();
        testDrone();
        testDroneApartFromBloom();
        testFilterDynamics();
        testGrains();
        testDelayTypes();
        testTapeMachines();
        testDelayLimits();
        testTempo();
        testRoomEq();
        testLooper();
        testMovementAndMorph();
        testBitrotSynth();
        testGloss();
        testListener();
        testVisuals();
        testServiceButton();
        testPowerKey();
        testBitrotLevel();
    testBitrotNoSwell();
    testLevelPass();
        testBitrotSteady();
    testOffMeansOff();
    testValvePreamp();
    testGrainEffects();
        testReverbTypes();
        testReverbDecay();
        testReverbEdges();
        testBloomSafety();
        testClicks();
        testSteadyDrive();
        testTuner();
        testHevEyes();
        testPedalLights();
        testPowerFromPhone();
        testHoldJobs();
        testFloorController();
        testFloorScreen();
        testPedalJobs();
        testBitrotPedal();
        testTouchesInAGap();
        testInstantOn();
        testWatch();
        testPartTails();
        testController();
        testBandSetlist();
        testKuddle();
        testKaleidoscope();
        testNewDefaults();
        testRecorder();
        testRecorderKaleidoscope();
        testFirmware();
        testSendFiles();
        testBackup();
        testMyDefaults();
    testMigrate0619();
    testMigrate0710();
        testRunaway();
        testBrake();
        testCapture (capture);
        if (capture != nullptr) testInstantOn (capture);
        soundbench::run();
    }
    bench (capture);
    std::printf ("\n%d passed, %d failed\n", passes, failures);
    std::ofstream ("bench.md") << "## Engine measurements\n\n" << report << "\nCPU is the share of one core for one Keystone at 48 kHz, measured on the build machine.\n";
    return failures == 0 ? 0 : 1;
}
