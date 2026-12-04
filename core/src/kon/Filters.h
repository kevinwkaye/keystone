#pragma once
// Konsole filters: Envelope filter, Wah, Auto wah, EQ.
#include "Block.h"
#include "KonDsp.h"

namespace ks::kon
{
// ---------------------------------------------------------------------------------------
// Envelope filter (Mu-Tron III): a zero-delay state-variable filter, stable at any
// resonance, swept by an envelope with its own attack and release, saturating gently inside
// ---------------------------------------------------------------------------------------
inline const BlockDef& envfiltDef()
{
    static const BlockDef d { "envfilt", "Envelope filter", Category::Filter, Flow::Insert,
        "Quack and funk that follows your picking", "Musitronics Mu-Tron III",
        { { "sense", "Sensitivity", 0, 1, 0.6f, "%" },
          { "range", "Range", 0, 1, 0.5f, "%" },
          { "reso", "Resonance", 0, 1, 0.55f, "%" },
          { "mode", "Mode", 0, 2, 1, "", PKind::Choice, "Low pass|Band pass|High pass" },
          { "dir", "Direction", 0, 1, 0, "", PKind::Choice, "Up|Down" },
          { "attack", "Attack", 1, 60, 6, "ms", PKind::Flip, "", true, false },
          { "release", "Release", 30, 800, 180, "ms", PKind::Flip, "", true, false } },
        0.5f, false, false, 0, 2 };
    return d;
}

class EnvFilter final : public Block
{
public:
    EnvFilter() : Block (envfiltDef()) {}
    void prepare (float s, int) override { sr = s; reset(); }
    void reset() override { svf.reset(); env.reset(); }
    void update (const float* v) override
    {
        sense = v[0]; range = v[1]; q = 0.6f + 11.0f * v[2] * v[2]; mode = (int) v[3]; down = v[4] > 0.5f;
        env.set (v[5] * 0.001f, v[6] * 0.001f, sr);
    }
    void process (float* io, int n, const Ctx&) override
    {
        const float lo = expMap (range, 120.0f, 500.0f), hi = lo * 12.0f;
        for (int i = 0; i < n; ++i)
        {
            float e = clampf (env.process (io[i]) * (2.0f + 40.0f * sense * sense), 0.0f, 1.0f);
            if (down) e = 1.0f - e;
            if ((i & 3) == 0) svf.set (lo * std::pow (hi / lo, e), q, sr);
            svf.process (fastTanh (io[i] * 1.2f) / 1.2f);
            const float y = mode == 0 ? svf.lp : mode == 1 ? svf.bp * 1.4f : svf.hp;
            io[i] = y;
        }
    }
private:
    float sr = 48000, sense = 0.6f, range = 0.5f, q = 3;
    int mode = 1;
    bool down = false;
    TptSvf svf;
    EnvFollow env;
};

// ---------------------------------------------------------------------------------------
// Wah: the inductor's resonant peak swept on a log taper. It switches itself on when the
// expression pedal moves and off when the pedal rests at the heel (no toe switch needed).
// ---------------------------------------------------------------------------------------
inline const BlockDef& wahDef()
{
    static const BlockDef d { "wah", "Wah", Category::Filter, Flow::Insert,
        "On the expression pedal, on by itself", "Dunlop Cry Baby, Vox V846",
        { { "pos", "Position", 0, 1, 0.5f, "%" },
          { "range", "Range", 0, 2, 1, "", PKind::Choice, "Low|Classic|High" },
          { "q", "Q", 0, 1, 0.5f, "%" },
          { "voice", "Voice", 0, 2, 0, "", PKind::Choice, "Cry Baby|Vox|Fuzz friendly" },
          { "auto", "Pedal switches it", 0, 1, 1, "", PKind::Toggle, "", false, false } },
        0.3f, false, false, 0, 2 };
    return d;
}

class Wah final : public Block
{
public:
    Wah() : Block (wahDef()) {}
    void prepare (float s, int) override { sr = s; engage.setTime (0.02f, sr); posS.setTime (0.012f, sr); reset(); }
    void reset() override { svf.reset(); engage.reset (autoMode ? 0.0f : 1.0f); restAt = 0; posS.reset (pos); }
    void update (const float* v) override
    {
        pos = v[0];
        static const float lows[] = { 330, 430, 560 }, his[] = { 1300, 1650, 2300 };
        const int r = std::clamp ((int) v[1], 0, 2);
        fLo = lows[r]; fHi = his[r];
        voice = (int) v[3];
        q = (voice == 1 ? 3.0f : voice == 2 ? 2.2f : 4.5f) * (0.6f + 0.8f * v[2]);
        autoMode = v[4] > 0.5f;
        bassKeep = voice == 1 ? 0.35f : voice == 2 ? 0.5f : 0.2f;
    }
    void process (float* io, int n, const Ctx& c) override
    {
        float p = pos;
        bool on = true;
        if (c.expr >= 0.0f)
        {
            p = c.expr;
            if (autoMode)
            {
                // at rest at the heel for most of a second: off
                if (c.expr < 0.03f && ! c.exprMoving) restAt += n; else restAt = 0;
                on = restAt < (int) (0.8f * sr);
            }
        }
        engage.set (on ? 1.0f : 0.0f);
        posS.set (p);
        for (int i = 0; i < n; ++i)
        {
            const float pp = posS.next();
            if ((i & 3) == 0) svf.set (fLo * std::pow (fHi / fLo, pp), q, sr);
            const float x = io[i];
            svf.process (x);
            const float wet = (svf.bp * 2.2f + svf.lp * bassKeep) * 0.3f;
            io[i] = x + (wet - x) * engage.next();
        }
    }
private:
    float sr = 48000, pos = 0.5f, fLo = 430, fHi = 1650, q = 4.5f, bassKeep = 0.2f;
    int voice = 0, restAt = 0;
    bool autoMode = true;
    TptSvf svf;
    Smoothed engage, posS;
};

// ---------------------------------------------------------------------------------------
// Auto wah: the wah's filter swept by a tempo-synced LFO
// ---------------------------------------------------------------------------------------
inline const char* kAutoSync = "Free|1/2|1/4|Dotted 1/8|1/8|1/8 triplet|1/16";
inline const BlockDef& autowahDef()
{
    static const BlockDef d { "autowah", "Auto wah", Category::Filter, Flow::Insert,
        "A wah that rocks on its own, in time", "Tempo-synced sweep",
        { { "rate", "Rate", 0.1f, 10, 2, "Hz", PKind::Flip, "", true },
          { "range", "Range", 0, 1, 0.6f, "%" },
          { "q", "Q", 0, 1, 0.5f, "%" },
          { "shape", "Shape", 0, 2, 0, "", PKind::Choice, "Smooth|Triangle|Random" },
          { "sync", "Sync", 0, 6, 4, "", PKind::Choice, kAutoSync } },
        0.3f, false, false, 0, 3 };
    return d;
}

class AutoWah final : public Block
{
public:
    AutoWah() : Block (autowahDef()) {}
    void prepare (float s, int) override { sr = s; reset(); }
    void reset() override { svf.reset(); lfo.reset(); }
    void update (const float* v) override { rate = v[0]; range = v[1]; q = 1.5f + 6.0f * v[2]; shape = (int) v[3]; sync = (int) v[4]; }
    void process (float* io, int n, const Ctx& c) override
    {
        static const double beats[] = { 0, 2, 1, 0.75, 0.5, 1.0 / 3.0, 0.25 };
        const Wave w = shape == 0 ? Wave::Sine : shape == 1 ? Wave::Triangle : Wave::Random;
        float s;
        if (sync > 0) { double ph = c.beat / beats[std::clamp (sync, 1, 6)]; ph -= std::floor (ph); lfo.phase = ph; s = lfo.shape (w); }
        else s = lfo.tick (rate, n, sr, w);
        const float f = expMap (0.5f + 0.5f * s * (0.3f + 0.7f * range), 380.0f, 2200.0f);
        svf.set (f, q, sr);
        for (int i = 0; i < n; ++i) { svf.process (io[i]); io[i] = (svf.bp * 2.0f + svf.lp * 0.25f) * 0.32f; }
    }
private:
    float sr = 48000, rate = 2, range = 0.6f, q = 4;
    int shape = 0, sync = 4;
    TptSvf svf;
    Lfo lfo;
};

// ---------------------------------------------------------------------------------------
// EQ: the same bands as Room EQ (bass, mud, mids, presence) plus low and high cut
// ---------------------------------------------------------------------------------------
inline const BlockDef& eqDef()
{
    static const BlockDef d { "eq", "EQ", Category::Filter, Flow::Insert,
        "Bass, mud, mids, presence, low and high cut", "Studio parametric",
        { { "bass", "Bass", -12, 12, 0, "dB" },
          { "mud", "Mud", -12, 12, 0, "dB" },
          { "mids", "Mids", -12, 12, 0, "dB" },
          { "midhz", "Mids at", 300, 3000, 800, "Hz", PKind::Flip, "", true },
          { "presence", "Presence", -12, 12, 0, "dB" },
          { "lowcut", "Low cut", 20, 300, 20, "Hz", PKind::Flip, "", true },
          { "highcut", "High cut", 2000, 20000, 20000, "Hz", PKind::Flip, "", true },
          { "mudhz", "Mud at", 150, 500, 250, "Hz", PKind::Flip, "", true, false } },
        0.3f, false, false, 0, 2 };
    return d;
}

class Eq final : public Block
{
public:
    Eq() : Block (eqDef()) {}
    void prepare (float s, int) override { sr = s; reset(); }
    void reset() override { for (auto& b : bands) b.reset(); }
    void update (const float* v) override
    {
        bands[0].lowShelf (100.0f, v[0], sr);
        bands[1].peak (v[7], 1.0f, v[1], sr);
        bands[2].peak (v[3], 0.9f, v[2], sr);
        bands[3].highShelf (5000.0f, v[4], sr);
        bands[4].highPass (v[5], 0.707f, sr);
        bands[5].lowPass (std::min (v[6], sr * 0.45f), 0.707f, sr);
        cutHigh = v[6] < 19000.0f;
        cutLow = v[5] > 21.0f;
    }
    void process (float* io, int n, const Ctx&) override
    {
        for (int i = 0; i < n; ++i)
        {
            float x = io[i];
            for (int b = 0; b < 4; ++b) x = bands[(size_t) b].process (x);
            if (cutLow) x = bands[4].process (x);
            if (cutHigh) x = bands[5].process (x);
            io[i] = x;
        }
    }
private:
    float sr = 48000;
    bool cutLow = false, cutHigh = false;
    std::array<Biquad, 6> bands;
};
} // namespace ks::kon
