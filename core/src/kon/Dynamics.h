#pragma once
// Konsole dynamics: Optical comp, Studio comp, Gate, Swell, Boost, Hum filter.
#include "Block.h"
#include "KonDsp.h"

namespace ks::kon
{
// ---------------------------------------------------------------------------------------
// Optical comp: a feedback compressor around a light cell. The cell lights quickly (about
// 10 ms) and lets go in two stages, a fast half and a slow half that gets slower the longer
// it has been squeezing. That's why an LA-2A or a Dyna-style opto never pumps on a held
// chord: the release follows what you played.
// ---------------------------------------------------------------------------------------
inline const BlockDef& opticalDef()
{
    static const BlockDef d { "optical", "Optical comp", Category::Dynamics, Flow::Insert,
        "Slow, smooth squash for clean noodling", "LA-2A and Dyna Comp style light cell",
        { { "squeeze", "Peak reduction", 0, 1, 0.45f, "%" },
          { "gain", "Gain", -6, 18, 0, "dB" },
          { "mix", "Mix", 0, 1, 1, "%" },
          { "emph", "Emphasis", 0, 1, 0.3f, "%", PKind::Flip, "", false, false } },
        0.6f };
    return d;
}

class OpticalComp final : public Block
{
public:
    OpticalComp() : Block (opticalDef()) {}
    void prepare (float s, int) override
    {
        sr = s;
        att = onePoleCoef (0.010f, sr);
        relFast = onePoleCoef (0.060f, sr);
        detRel = onePoleCoef (0.030f, sr);
        reset();
    }
    void reset() override { light = 0; fast = slow = 0; memory = 0; det = 0; lastOut = 0; sc.reset(); mk.reset (1.0f); }
    void update (const float* v) override
    {
        thrDb = -12.0f - 30.0f * v[0];                    // the more squeeze, the lower the threshold
        makeDb = v[1] + 6.0f + 0.42f * (-12.0f - thrDb);         // most of the lost level comes back on its own
        mix = v[2];
        sc.set (40.0f + 1200.0f * v[3] * v[3], sr);       // emphasis: the low strings push it less
        mk.setTime (0.03f, sr);
        mk.set (dbToGain (makeDb));
    }
    void process (float* io, int n, const Ctx&) override
    {
        for (int i = 0; i < n; ++i)
        {
            const float x = io[i];
            // feedback: the cell sees the output, as in the original
            const float s = sc.hp (lastOut);
            const float a = std::fabs (s);
            det = a > det ? a : a + (det - a) * detRel;
            const float over = std::max (0.0f, gainToDb (det + 1e-9f) - thrDb);
            const float want = over * 0.75f;              // a soft, high ratio that becomes limiting
            // the cell lights in about 10 ms and lets go in two stages: a fast half and a
            // slow half, the slow one slower the longer the cell has been lit (its memory)
            memory += ((light > 0.5f ? 1.0f : 0.0f) - memory) * 0.00002f;
            const float relSlow = onePoleCoef (0.5f + 4.5f * memory, sr);
            fast = want > fast ? want + (fast - want) * att : want + (fast - want) * relFast;
            slow = want > slow ? want + (slow - want) * att : want + (slow - want) * relSlow;
            light = 0.55f * fast + 0.45f * slow;
            const float g = dbToGain (-light);
            lastOut = x * g;                              // the cell sees the squeezed sound before make-up
            const float y = lastOut * mk.next();
            io[i] = x + (y - x) * mix;
        }
    }
private:
    float sr = 48000, att = 0, relFast = 0, detRel = 0;
    float thrDb = -25, makeDb = 0, mix = 1;
    float light = 0, fast = 0, slow = 0, memory = 0, det = 0, lastOut = 0;
    TptOnePole sc;
    Smoothed mk;
};

// ---------------------------------------------------------------------------------------
// Studio comp: a fast FET-style feed-forward compressor with real ratios (4, 8, 12, 20 and
// All, the buttons-in mode), program-dependent release and a touch of colour when driven.
// ---------------------------------------------------------------------------------------
inline const BlockDef& studioDef()
{
    static const BlockDef d { "studio", "Studio comp", Category::Dynamics, Flow::Insert,
        "Fast and punchy, keeps fuzz chords even", "1176 and Cali76 style FET",
        { { "input", "Input", 0, 1, 0.45f, "%" },
          { "output", "Output", -12, 12, 0, "dB" },
          { "attack", "Attack", 0.02f, 0.8f, 0.2f, "ms", PKind::Flip, "", true },
          { "release", "Release", 50, 1100, 250, "ms", PKind::Flip, "", true },
          { "ratio", "Ratio", 0, 4, 0, "", PKind::Choice, "4|8|12|20|All" },
          { "mix", "Mix", 0, 1, 1, "%" },
          { "sclow", "Sidechain low cut", 20, 300, 90, "Hz", PKind::Flip, "", true, false } },
        0.5f, false, false, 0, 2 };
    return d;
}

class StudioComp final : public Block
{
public:
    StudioComp() : Block (studioDef()) {}
    void prepare (float s, int) override { sr = s; reset(); }
    void reset() override { env = 0; gr = 0; sc.reset(); colour.reset(); }
    void update (const float* v) override
    {
        thr = -10.0f - 32.0f * v[0];
        outG = dbToGain (v[1] - 3.2f + 0.35f * (-10.0f - thr));
        att = onePoleCoef (v[2] * 0.001f * 2.0f, sr);
        rel = onePoleCoef (v[3] * 0.001f, sr);
        static const float ratios[] = { 4, 8, 12, 20, 30 };
        ratioIdx = std::clamp ((int) v[4], 0, 4);
        ratio = ratios[ratioIdx];
        mix = v[5];
        sc.set (v[6], sr);
    }
    void process (float* io, int n, const Ctx&) override
    {
        const float slope = 1.0f - 1.0f / ratio;
        for (int i = 0; i < n; ++i)
        {
            const float x = io[i];
            const float a = std::fabs (sc.hp (x));
            env = a > env ? a + (env - a) * att : a + (env - a) * rel;
            const float over = gainToDb (env + 1e-9f) - thr;
            // soft knee 6 dB; All mode has a little overshoot, like the real trick
            float want = over <= -3.0f ? 0.0f : over >= 3.0f ? over * slope : (over + 3.0f) * (over + 3.0f) / 12.0f * slope;
            if (ratioIdx == 4) want *= 1.08f;
            gr = want > gr ? want : want + (gr - want) * rel;
            float y = x * dbToGain (-gr);
            // FET colour: a little even harmonic when it's working hard
            y = y + 0.04f * std::min (1.0f, gr / 12.0f) * (y * y - colour.lp (y * y));
            y *= outG;
            io[i] = x + (y - x) * mix;
        }
    }
private:
    float sr = 48000, thr = -24, outG = 1, att = 0, rel = 0, ratio = 4, mix = 1, env = 0, gr = 0;
    int ratioIdx = 0;
    TptOnePole sc, colour;
};

// ---------------------------------------------------------------------------------------
// Gate: listens to the guitar as it came in (before any fuzz), like an ISP Decimator, so it
// follows your hands and not the fuzz's hiss. Hysteresis, a hold and a release in dB, so it
// never chatters on a fading note.
// ---------------------------------------------------------------------------------------
inline const BlockDef& gateDef()
{
    static const BlockDef d { "gate", "Gate", Category::Dynamics, Flow::Insert,
        "Tightens the wall between chugs", "ISP Decimator style, keyed from the guitar",
        { { "thresh", "Threshold", -80, -30, -58, "dB" },
          { "release", "Release", 20, 1200, 160, "ms", PKind::Flip, "", true },
          { "range", "Range", -90, 0, -70, "dB" },
          { "listen", "Listens to", 0, 1, 0, "", PKind::Choice, "Guitar|Here" } },
        0.2f };
    return d;
}

class Gate final : public Block
{
public:
    Gate() : Block (gateDef()) {}
    void prepare (float s, int) override { sr = s; det.set (0.0005f, 0.012f, sr); reset(); }
    void reset() override { det.reset(); gDb = 0; open = true; holdLeft = 0; }
    void update (const float* v) override
    {
        thrOpen = v[0];
        thrClose = v[0] - 6.0f;
        relDbPerSample = 60.0f / (v[1] * 0.001f * sr);   // falls 60 dB over the release
        range = v[2];
        useKey = v[3] < 0.5f;
    }
    void process (float* io, int n, const Ctx& c) override
    {
        const float* k = useKey && c.key != nullptr ? c.key : io;
        const int hold = (int) (0.03f * sr);
        const float attDb = 90.0f / (0.0008f * sr);      // opens in under a millisecond
        for (int i = 0; i < n; ++i)
        {
            const float e = gainToDb (det.process (k[i]) + 1e-9f);
            if (e > thrOpen) { open = true; holdLeft = hold; }
            else if (e < thrClose) { if (holdLeft > 0) --holdLeft; else open = false; }
            const float target = open ? 0.0f : range;
            gDb = target > gDb ? std::min (target, gDb + attDb) : std::max (target, gDb - relDbPerSample);
            io[i] *= dbToGain (gDb);
        }
    }
private:
    float sr = 48000, thrOpen = -58, thrClose = -64, relDbPerSample = 0.01f, range = -70, gDb = 0;
    bool open = true, useKey = true;
    int holdLeft = 0;
    EnvFollow det;
};

// ---------------------------------------------------------------------------------------
// Swell: automatic volume swells on every new note (a Slow Gear), chords and legato too
// ---------------------------------------------------------------------------------------
inline const BlockDef& swellDef()
{
    static const BlockDef d { "swell", "Swell", Category::Dynamics, Flow::Insert,
        "Violin swells on every note, no volume pedal", "Boss Slow Gear",
        { { "sense", "Sensitivity", 0, 1, 0.6f, "%" },
          { "rise", "Rise", 0.05f, 3.0f, 0.6f, "s", PKind::Flip, "", true },
          { "curve", "Curve", 0, 2, 1, "", PKind::Choice, "Straight|Smooth|Late" } },
        0.2f, false, false, 0, 2 };
    return d;
}

class Swell final : public Block
{
public:
    Swell() : Block (swellDef()) {}
    void prepare (float s, int) override
    {
        sr = s; fastE.set (0.001f, 0.02f, sr); slowE.set (0.02f, 0.15f, sr);
        duck = 1.0f - std::exp (-1.0f / (0.006f * sr));   // a restart fades the old note out over ~6 ms
        reset();
    }
    void reset() override { fastE.reset(); slowE.reset(); pos = 1; since = 1 << 30; peak = 0; dipped = true; out = 1; }
    void update (const float* v) override { sense = v[0]; rise = v[1]; curve = (int) v[2]; }
    void process (float* io, int n, const Ctx& c) override
    {
        const float step = 1.0f / (rise * sr);
        const float* k = c.key != nullptr ? c.key : io;
        const float thr = 1.6f + 2.0f * (1.0f - sense);
        const int afterRise = (int) ((rise + 0.15f) * sr);
        for (int i = 0; i < n; ++i)
        {
            const float f = fastE.process (k[i]), s = slowE.process (k[i]);
            peak = std::max (peak, s);
            if (s < 0.35f * peak || s < 0.0005f) dipped = true;   // the last note has died away
            // a new note: the fast envelope jumps well above the slow one. Straight after a
            // note has faded that's enough; while one still rings it has to be a clear new
            // pick once the swell has finished, so a strum's later strings and a ringing
            // chord's beating never restart it
            const float ratio = f / (s + 1e-5f);
            const bool onset = f > 0.002f && since > (int) (0.06f * sr)
                            && ((dipped && ratio > thr) || (since > afterRise && ratio > thr * 1.3f));
            if (onset) { pos = 0; since = 0; peak = s; dipped = false; }
            ++since;
            pos = std::min (1.0f, pos + step);
            const float g = curve == 0 ? pos : curve == 1 ? smoothstep (pos) : pos * pos * pos;
            out = g < out ? out + (g - out) * duck : g;   // down smoothly, up with the swell
            io[i] *= out;
        }
    }
private:
    float sr = 48000, sense = 0.6f, rise = 0.6f, pos = 1, peak = 0, out = 1, duck = 0.003f;
    int curve = 1, since = 1 << 30;
    bool dipped = true;
    EnvFollow fastE, slowE;
};

// ---------------------------------------------------------------------------------------
// Boost: clean level, or an EP Booster style preamp with its low-mid warmth and a soft top
// ---------------------------------------------------------------------------------------
inline const BlockDef& boostDef()
{
    static const BlockDef d { "boost", "Boost", Category::Dynamics, Flow::Insert,
        "A clean push in level, or a warm preamp", "Xotic EP Booster",
        { { "gain", "Gain", 0, 20, 6, "dB" },
          { "bright", "Bright", 0, 1, 0.3f, "%" },
          { "char", "Character", 0, 1, 0, "", PKind::Choice, "Clean|Preamp" } },
        0.3f };
    return d;
}

class Boost final : public Block
{
public:
    Boost() : Block (boostDef()) {}
    void prepare (float s, int mb) override { sr = s; os.prepare (4, mb); reset(); }
    void reset() override { os.reset(); clip.reset(); clean.reset(); shelf.reset(); warm.reset(); g.reset (gainT); }
    void update (const float* v) override
    {
        gainT = dbToGain (v[0]);
        g.setTime (0.02f, sr); g.set (gainT);
        shelf.highShelf (2500, -2.0f + 6.0f * v[1], sr);
        preamp = v[2] > 0.5f;
        warm.peak (180, 0.7f, preamp ? 2.0f : 0.0f, sr);
    }
    void process (float* io, int n, const Ctx&) override
    {
        for (int i = 0; i < n; ++i) io[i] = warm.process (shelf.process (io[i])) * g.next();
        float* u = os.up (io, n);
        if (! preamp)
            for (int i = 0; i < n * 4; ++i) u[i] = 2.0f * clean.process (u[i] * 0.5f);   // clean, then a gentle round-over far above playing level
        else
            for (int i = 0; i < n * 4; ++i) { const float x = u[i] * 0.8f + 0.06f; u[i] = (clip.process (x) - 0.06f * 0.94f) * 1.25f; }
        os.down (io, n);
    }
private:
    float sr = 48000, gainT = 2;
    bool preamp = false;
    Oversampler os;
    AdaaSoft clip;
    AdaaTanh clean;
    Biquad shelf, warm;
    Smoothed g;
};

// ---------------------------------------------------------------------------------------
// Hum filter: narrow notches on mains hum and its harmonics (odd ones strongest, as single
// coils give them), working hardest in the gaps where hum is heard and easing off while you
// play, so a note that sits near 150 or 250 Hz keeps its body.
// ---------------------------------------------------------------------------------------
inline const BlockDef& humDef()
{
    static const BlockDef d { "hum", "Hum filter", Category::Dynamics, Flow::Insert,
        "Takes the mains hum out of single coils", "Notch bank with playing-aware depth",
        { { "mains", "Mains", 0, 1, 0, "", PKind::Choice, "50 Hz|60 Hz" },
          { "depth", "Depth", 0, 1, 1, "%" },
          { "upto", "Harmonics", 0, 2, 1, "", PKind::Choice, "Up to 3rd|Up to 7th|Up to 11th" },
          { "smart", "Ease off while playing", 0, 1, 1, "", PKind::Toggle } },
        0.4f };
    return d;
}

class HumFilter final : public Block
{
public:
    HumFilter() : Block (humDef()) {}
    void prepare (float s, int) override { sr = s; play.set (0.002f, 0.12f, sr); reset(); }
    void reset() override { for (auto& b : notch) b.reset(); play.reset(); depthNow = 1; }
    void update (const float* v) override
    {
        base = v[0] < 0.5f ? 50.0f : 60.0f;
        depth = v[1];
        static const int count[] = { 3, 7, 11 };
        nOn = count[std::clamp ((int) v[2], 0, 2)];
        smart = v[3] > 0.5f;
        for (int h = 1; h <= kH; ++h)
        {
            // odd harmonics fully, even ones (less from single coils) half as deep
            const float cut = (h % 2 == 1 ? -40.0f : -20.0f);
            notch[(size_t) h - 1].peak (base * (float) h, 35.0f, cut, sr);
        }
    }
    void process (float* io, int n, const Ctx& c) override
    {
        const float* k = c.key != nullptr ? c.key : io;
        for (int i = 0; i < n; ++i)
        {
            const float lvl = play.process (k[i]);
            const float want = smart ? clampf (1.0f - (gainToDb (lvl + 1e-9f) + 50.0f) / 20.0f, 0.15f, 1.0f) : 1.0f;
            depthNow += (want - depthNow) * 0.001f;
            float y = io[i];
            for (int h = 0; h < nOn && h < kH; ++h) y = notch[(size_t) h].process (y);
            io[i] = io[i] + (y - io[i]) * depth * depthNow;
        }
    }
private:
    static constexpr int kH = 11;
    float sr = 48000, base = 50, depth = 1, depthNow = 1;
    int nOn = 7;
    bool smart = true;
    std::array<BiquadD, kH> notch;
    EnvFollow play;
};
} // namespace ks::kon
