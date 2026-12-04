#pragma once
// Konsole modulation: Chorus, Vibe, Phaser, Tremolo, Vibrato, Flanger, Rotary.
#include "Block.h"
#include "KonDsp.h"

namespace ks::kon
{
// the tempo divisions a synced control can pick, in beats
inline const char* kSyncChoices = "Free|1/2|1/4|Dotted 1/8|1/8|1/8 triplet|1/16";
inline double syncBeats (int i)
{
    static const double b[] = { 0, 2, 1, 0.75, 0.5, 1.0 / 3.0, 0.25 };
    return b[std::clamp (i, 0, 6)];
}

// ---------------------------------------------------------------------------------------
// Chorus: a bucket-brigade chorus. The BBD's filters darken the wet side, its sweep is a
// triangle with a little wander so it never sounds metallic, and the mix is the CE-2's 50/50.
// ---------------------------------------------------------------------------------------
inline const BlockDef& chorusDef()
{
    static const BlockDef d { "chorus", "Chorus", Category::Mod, Flow::Insert,
        "Thick and warm, a CE-2 at heart", "Boss CE-2 bucket brigade",
        { { "rate", "Rate", 0.1f, 6, 0.8f, "Hz", PKind::Flip, "", true },
          { "depth", "Depth", 0, 1, 0.55f, "%" },
          { "mix", "Mix", 0, 1, 0.5f, "%" },
          { "tone", "Tone", 0, 1, 0.45f, "%" } },
        0.5f };
    return d;
}

class Chorus final : public Block
{
public:
    Chorus() : Block (chorusDef()) {}
    void prepare (float s, int) override { sr = s; line.prepare ((int) (0.03f * sr)); reset(); }
    void reset() override { line.reset(); pre.reset(); post.reset(); lfo.reset (0.25); wander.reset(); }
    void update (const float* v) override
    {
        rate = v[0]; depth = v[1]; mix = v[2];
        const float fc = 2800.0f + 6000.0f * v[3];
        pre.set (fc, sr); post.set (fc * 1.2f, sr);
    }
    void process (float* io, int n, const Ctx& c) override
    {
        const float base = 0.0068f * sr, sweep = 0.0042f * sr * depth;
        const float a = lfo.tick (rate, n, sr, Wave::Triangle);
        const float b = lfo.shape (Wave::Triangle);
        const float w = wander.tick (0.3f + 0.2f * (float) (c.seed % 7) / 7.0f, n, sr, Wave::Random) * 0.12f;
        for (int i = 0; i < n; ++i)
        {
            const float t = (float) i / (float) n;
            const float m = a + (b - a) * t + w;
            const float x = io[i];
            line.push (fastTanh (pre.lp (x) * 1.1f) / 1.1f);   // the BBD's input stage
            const float wet = post.lp (line.read (base + sweep * (0.5f + 0.5f * m)));
            io[i] = x * (1.0f - mix * 0.5f) + wet * mix;
        }
    }
private:
    float sr = 48000, rate = 0.8f, depth = 0.5f, mix = 0.5f;
    Delay line;
    TptOnePole pre, post;
    Lfo lfo, wander;
};

// ---------------------------------------------------------------------------------------
// Vibe: four phase-shift stages tuned far apart (the Uni-Vibe's mismatched capacitors), each
// moved by a light cell that sees a lamp: quick to brighten, slow to fade. That lopsided
// pulse is the throb. Speed changes glide like the lamp's inertia.
// ---------------------------------------------------------------------------------------
inline const BlockDef& vibeDef()
{
    static const BlockDef d { "vibe", "Vibe", Category::Mod, Flow::Insert,
        "Uni-Vibe throb. Lush, seasick, very Khruangbin", "Shin-ei Uni-Vibe",
        { { "speed", "Speed", 0.4f, 10, 2.2f, "Hz", PKind::Flip, "", true },
          { "intensity", "Intensity", 0, 1, 0.7f, "%" },
          { "mode", "Mode", 0, 1, 0, "", PKind::Choice, "Chorus|Vibrato" },
          { "volume", "Volume", -12, 6, 0, "dB" } },
        0.6f };
    return d;
}

class Vibe final : public Block
{
public:
    Vibe() : Block (vibeDef()) {}
    void prepare (float s, int) override { sr = s; reset(); }
    void reset() override { for (auto& a : ap) a.reset(); lfo.reset(); light = 0; speedNow = speed; pre.reset(); }
    void update (const float* v) override
    {
        speed = v[0]; intensity = v[1]; vibrato = v[2] > 0.5f; vol = dbToGain (v[3]);
        pre.set (25.0f, sr);
    }
    void process (float* io, int n, const Ctx&) override
    {
        speedNow += (speed - speedNow) * (1.0f - std::exp (-(float) n / (0.8f * sr)));
        const float s = 0.5f + 0.5f * lfo.tick (speedNow, n, sr, Wave::Sine);
        // the lamp: brightens quickly, fades slowly
        const float lampA = onePoleCoef (0.012f, sr), lampR = onePoleCoef (0.05f, sr);
        // each stage's capacitor (the original's 15n, 220n, 470p, 4.7n), as corner frequencies at 10k
        static const float corner[] = { 1061.0f, 72.3f, 3386.0f, 338.6f };
        for (int i = 0; i < n; ++i)
        {
            const float target = std::pow (s, 0.6f);
            light = target + (light - target) * (target > light ? lampA : lampR);
            // light cell resistance from about 4k (lit) to 120k (dark); intensity sets the swing
            const float lit = 0.15f + intensity * 0.85f * light;
            const float r = 120.0f * std::pow (4.0f / 120.0f, lit);   // in k
            const float scale = 10.0f / r;
            if ((i & 7) == 0) for (int k = 0; k < 4; ++k) ap[(size_t) k].setFreq (corner[k] * scale, sr);
            float y = pre.hp (io[i]);
            const float x = y;
            for (auto& a : ap) y = a.process (y);
            io[i] = (vibrato ? y : 0.5f * (x + y)) * vol * (vibrato ? 1.0f : 1.2f);
        }
    }
private:
    float sr = 48000, speed = 2, speedNow = 2, intensity = 0.7f, vol = 1, light = 0;
    bool vibrato = false;
    std::array<Allpass1, 4> ap;
    Lfo lfo;
    TptOnePole pre;
};

// ---------------------------------------------------------------------------------------
// Phaser: four or eight stages with a JFET's slight bend, an exponential sweep and gentle
// resonance (a Phase 90, script or block logo)
// ---------------------------------------------------------------------------------------
inline const BlockDef& phaserDef()
{
    static const BlockDef d { "phaser", "Phaser", Category::Mod, Flow::Insert,
        "Slow four-stage swirl for noodly leads", "MXR Phase 90",
        { { "rate", "Rate", 0.05f, 8, 0.5f, "Hz", PKind::Flip, "", true },
          { "depth", "Depth", 0, 1, 0.8f, "%" },
          { "reso", "Resonance", 0, 0.9f, 0.35f, "%" },
          { "stages", "Stages", 0, 1, 0, "", PKind::Choice, "4|8" },
          { "mix", "Mix", 0, 1, 0.5f, "%" },
          { "sync", "Sync", 0, 6, 0, "", PKind::Choice, kSyncChoices, false, false } },
        0.5f, false, false, 0, 2 };
    return d;
}

class Phaser final : public Block
{
public:
    Phaser() : Block (phaserDef()) {}
    void prepare (float s, int) override { sr = s; reset(); }
    void reset() override { for (auto& a : ap) a.reset(); lfo.reset(); fb = 0; }
    void update (const float* v) override { rate = v[0]; depth = v[1]; reso = v[2]; stages = v[3] > 0.5f ? 8 : 4; mix = v[4]; sync = (int) v[5]; }
    void process (float* io, int n, const Ctx& c) override
    {
        float w;
        if (sync > 0) { double ph = c.beat / (syncBeats (sync) * 4.0); ph -= std::floor (ph); lfo.phase = ph; w = lfo.shape (Wave::Triangle); }
        else w = lfo.tick (rate, n, sr, Wave::Triangle);
        const float f = expMap (0.5f + 0.5f * w * depth, 180.0f, 2600.0f);
        for (int k = 0; k < stages; ++k) ap[(size_t) k].setFreq (f * (1.0f + 0.07f * (float) k), sr);
        for (int i = 0; i < n; ++i)
        {
            float y = io[i] + fb * reso;
            for (int k = 0; k < stages; ++k) y = ap[(size_t) k].process (y + 0.02f * y * y);   // the JFET's slight bend
            fb = loopSat (y);
            io[i] = io[i] * (1.0f - mix) + y * mix;
            io[i] *= 1.0f + 2.0f * mix * (1.0f - mix);   // the notches cost most energy at an even mix; fully wet is an allpass and needs nothing
        }
    }
private:
    float sr = 48000, rate = 0.5f, depth = 0.8f, reso = 0.35f, mix = 0.5f, fb = 0;
    int stages = 4, sync = 0;
    std::array<Allpass1, 8> ap;
    Lfo lfo;
};

// ---------------------------------------------------------------------------------------
// Tremolo: bias (the power valves' gain pulsing, a touch of squash), harmonic (lows and highs
// pulsing against each other, the brown Fender sound) or opto (a lamp and a light cell)
// ---------------------------------------------------------------------------------------
inline const BlockDef& tremDef()
{
    static const BlockDef d { "trem", "Tremolo", Category::Mod, Flow::Insert,
        "Bias, harmonic or opto, in time with the song", "Fender bias and harmonic tremolo, Vox opto",
        { { "rate", "Rate", 0.5f, 15, 4.5f, "Hz", PKind::Flip, "", true },
          { "depth", "Depth", 0, 1, 0.6f, "%" },
          { "shape", "Shape", 0, 2, 0, "", PKind::Choice, "Smooth|Triangle|Square" },
          { "mode", "Mode", 0, 2, 0, "", PKind::Choice, "Bias|Harmonic|Opto" },
          { "sync", "Sync", 0, 6, 0, "", PKind::Choice, kSyncChoices, false, false } },
        0.3f };
    return d;
}

class Tremolo final : public Block
{
public:
    Tremolo() : Block (tremDef()) {}
    void prepare (float s, int) override { sr = s; xo.set (780.0f, sr); reset(); }
    void reset() override { xo.reset(); lfo.reset(); cell = 0; }
    void update (const float* v) override { rate = v[0]; depth = v[1]; shape = (int) v[2]; mode = (int) v[3]; sync = (int) v[4]; }
    void process (float* io, int n, const Ctx& c) override
    {
        const Wave w = shape == 0 ? Wave::Sine : shape == 1 ? Wave::Triangle : Wave::SoftSquare;
        double inc;
        if (sync > 0)
        {
            const double cyc = syncBeats (sync);
            double ph = c.beat / cyc; ph -= std::floor (ph);
            lfo.phase = ph;
            inc = (c.bpm / 60.0 / cyc) / sr;
        }
        else inc = rate / sr;
        const float cellK = onePoleCoef (0.006f, sr);
        for (int i = 0; i < n; ++i)
        {
            float s = lfo.shape (mode == 2 ? Wave::Lamp : w);
            lfo.phase += inc; if (lfo.phase >= 1.0) lfo.phase -= 1.0;
            const float x = io[i];
            if (mode == 1)
            {
                float lo, hi;
                xo.split (x, lo, hi);
                const float u = 0.5f + 0.5f * s;
                io[i] = lo * (1.0f - depth * u) + hi * (1.0f - depth * (1.0f - u));
                io[i] *= 1.0f + 0.5f * depth;
            }
            else
            {
                if (mode == 2) { cell = s + (cell - s) * cellK; s = cell; }
                const float g = 1.0f - depth * (0.5f + 0.5f * s);
                float y = x * g;
                if (mode == 0) y = y * (1.0f + 0.08f * depth) - 0.05f * depth * y * std::fabs (y);   // bias: a little squash at the peaks
                io[i] = y * (1.0f + 0.6f * depth);
            }
        }
    }
private:
    float sr = 48000, rate = 4.5f, depth = 0.6f, cell = 0;
    int shape = 0, mode = 0, sync = 0;
    LR4 xo;
    Lfo lfo;
};

// ---------------------------------------------------------------------------------------
// Vibrato: pure pitch wobble, with optional tape wow (the warble Glass Beams live in)
// ---------------------------------------------------------------------------------------
inline const BlockDef& vibratoDef()
{
    static const BlockDef d { "vibrato", "Vibrato", Category::Mod, Flow::Insert,
        "Pitch warble, from subtle to seasick", "Boss VB-2 and tape wow",
        { { "rate", "Rate", 0.1f, 10, 4.0f, "Hz", PKind::Flip, "", true },
          { "depth", "Depth", 0, 1, 0.35f, "%" },
          { "shape", "Shape", 0, 1, 0, "", PKind::Choice, "Sine|Triangle" },
          { "wow", "Wow", 0, 1, 0.2f, "%" } },
        0.4f, false, false, 0, 2 };
    return d;
}

class Vibrato final : public Block
{
public:
    Vibrato() : Block (vibratoDef()) {}
    void prepare (float s, int) override { sr = s; line.prepare ((int) (0.03f * sr)); reset(); }
    void reset() override { line.reset(); lfo.reset(); wow.reset(); }
    void update (const float* v) override { rate = v[0]; depth = v[1]; tri = v[2] > 0.5f; wowAmt = v[3]; }
    void process (float* io, int n, const Ctx&) override
    {
        const float a = lfo.tick (rate, n, sr, tri ? Wave::Triangle : Wave::Sine), b = lfo.shape (tri ? Wave::Triangle : Wave::Sine);
        const float r = wow.tick (0.7f, n, sr, Wave::Random), r2 = wow.shape (Wave::Random);
        const float base = 0.006f * sr, dep = 0.0045f * sr * depth, wd = 0.004f * sr * wowAmt;
        for (int i = 0; i < n; ++i)
        {
            const float t = (float) i / (float) n;
            line.push (io[i]);
            io[i] = line.read (base + dep * (a + (b - a) * t) + wd * (r + (r2 - r) * t));
        }
    }
private:
    float sr = 48000, rate = 4, depth = 0.35f, wowAmt = 0.2f;
    bool tri = false;
    Delay line;
    Lfo lfo, wow;
};

// ---------------------------------------------------------------------------------------
// Flanger: a short swept delay with regeneration either way, tone-shaped in the loop
// ---------------------------------------------------------------------------------------
inline const BlockDef& flangerDef()
{
    static const BlockDef d { "flanger", "Flanger", Category::Mod, Flow::Insert,
        "Jet sweeps for the big build", "Electro-Harmonix Electric Mistress",
        { { "rate", "Rate", 0.03f, 5, 0.25f, "Hz", PKind::Flip, "", true },
          { "depth", "Depth", 0, 1, 0.7f, "%" },
          { "manual", "Manual", 0.3f, 8, 1.5f, "ms", PKind::Flip, "", true },
          { "regen", "Regen", -0.95f, 0.95f, 0.55f, "%" },
          { "mix", "Mix", 0, 1, 0.5f, "%" } },
        0.5f, false, false, 0, 2 };
    return d;
}

class Flanger final : public Block
{
public:
    Flanger() : Block (flangerDef()) {}
    void prepare (float s, int) override { sr = s; line.prepare ((int) (0.03f * sr)); lp.set (7500.0f, sr); reset(); }
    void reset() override { line.reset(); lfo.reset(); fb = 0; lp.reset(); }
    void update (const float* v) override { rate = v[0]; depth = v[1]; manual = v[2]; regen = v[3]; mix = v[4]; }
    void process (float* io, int n, const Ctx&) override
    {
        const float a = lfo.tick (rate, n, sr, Wave::Triangle), b = lfo.shape (Wave::Triangle);
        for (int i = 0; i < n; ++i)
        {
            const float t = (float) i / (float) n;
            const float m = 0.5f + 0.5f * (a + (b - a) * t);
            const float dms = manual * (1.0f - depth * 0.9f * m) + 0.1f;
            const float x = io[i];
            line.push (x + loopSat (lp.lp (fb) * regen));
            const float wet = line.read (dms * 0.001f * sr);
            fb = wet;
            io[i] = x * (1.0f - mix * 0.5f) + wet * mix * 0.9f;
        }
    }
private:
    float sr = 48000, rate = 0.25f, depth = 0.7f, manual = 1.5f, regen = 0.5f, mix = 0.5f, fb = 0;
    Delay line;
    TptOnePole lp;
    Lfo lfo;
};

// ---------------------------------------------------------------------------------------
// Rotary: a horn and a drum spinning up and down at their own rates (the horn is light and
// quick, the drum heavy and slow), each with its Doppler wobble and swirl, the valve preamp
// in front. Footswitch-friendly: Speed flips Slow and Fast, Ramp sets the inertia.
// ---------------------------------------------------------------------------------------
inline const BlockDef& rotaryDef()
{
    static const BlockDef d { "rotary", "Rotary", Category::Mod, Flow::Insert,
        "Spinning speaker, slow to fast", "Leslie 122",
        { { "speed", "Speed", 0, 1, 0, "", PKind::Choice, "Slow|Fast" },
          { "ramp", "Ramp", 0.3f, 6, 1.5f, "s", PKind::Flip, "", true },
          { "drive", "Drive", 0, 1, 0.25f, "%" },
          { "balance", "Balance", 0, 1, 0.5f, "%" } },
        2.0f, true, false, 0, 3 };
    return d;
}

class Rotary final : public Block
{
public:
    Rotary() : Block (rotaryDef()) {}
    void prepare (float s, int) override { sr = s; horn.prepare ((int) (0.01f * sr)); drum.prepare ((int) (0.01f * sr)); xo.set (800.0f, sr); reset(); }
    void reset() override { horn.reset(); drum.reset(); xo.reset(); hPh = dPh = 0; hRate = 0.8f; dRate = 0.67f; }
    void update (const float* v) override { fast = v[0] > 0.5f; ramp = v[1]; drive = v[2]; balance = v[3]; }
    void process (float* io, int n, const Ctx&) override
    {
        const float hT = fast ? 6.8f : 0.8f, dT = fast ? 5.9f : 0.67f;
        hRate += (hT - hRate) * (1.0f - std::exp (-(float) n / (ramp * 0.45f * sr)));
        dRate += (dT - dRate) * (1.0f - std::exp (-(float) n / (ramp * 1.6f * sr)));
        const float pre = 1.0f + 6.0f * drive;
        for (int i = 0; i < n; ++i)
        {
            const float x = fastTanh (io[i] * pre) / std::sqrt (pre);
            float lo, hi;
            xo.split (x, lo, hi);
            hPh += hRate / sr; if (hPh >= 1.0f) hPh -= 1.0f;
            dPh += dRate / sr; if (dPh >= 1.0f) dPh -= 1.0f;
            const float hs = std::sin (2.0f * kPi * hPh), ds = std::sin (2.0f * kPi * dPh);
            horn.push (hi); drum.push (lo);
            // Doppler: the horn's mouth travels about 20 cm, the drum's baffle less
            const float hw = horn.read (0.0012f * sr + 0.00055f * sr * hs);
            const float dw = drum.read (0.0012f * sr + 0.0002f * sr * ds);
            // the horn's beam swings past the mic: a lopsided swirl
            const float hAm = 0.55f + 0.45f * std::pow (0.5f + 0.5f * hs, 1.5f);
            const float dAm = 0.8f + 0.2f * ds;
            io[i] = hw * hAm * (0.6f + 0.8f * balance) + dw * dAm * (1.4f - 0.8f * balance);
        }
    }
private:
    float sr = 48000, ramp = 1.5f, drive = 0.25f, balance = 0.5f, hPh = 0, dPh = 0, hRate = 0.8f, dRate = 0.67f;
    bool fast = false;
    Delay horn, drum;
    LR4 xo;
};
} // namespace ks::kon
