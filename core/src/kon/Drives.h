#pragma once
// Konsole drives: Screamer, Klone, Rat, Muff, Face, Octave fuzz.
//
// Each one follows its circuit: the filtering before the clipping, the clipping itself
// (where the diodes sit, what they are, what limits the op-amp), and the filtering after.
// That shaping around the clipper is most of what makes a pedal sound like itself. Signal
// levels are in volts (the guitar at full scale is about a volt), so the clipping happens
// where it would in the pedal and the guitar's volume knob cleans things up as it should.
// All of them run oversampled (4x for the overdrives, 8x for the fuzzes) with ADAA clippers.
#include "Block.h"
#include "KonDsp.h"

namespace ks::kon
{
namespace drv
{
// audio-taper pot, 0..1 travel to 0..1 resistance (about 10% at noon)
inline float audioTaper (float t) { t = clampf (t, 0.0f, 1.0f); return (std::pow (10.0f, 2.0f * t) - 1.0f) / 99.0f; }
// a little of the block's own character: component tolerances from its seed, +-amount
inline float tol (uint32_t seed, int which, float amount)
{
    uint32_t h = seed * 2654435761u + (uint32_t) which * 40503u;
    h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
    return 1.0f + amount * (((float) (h & 0xffff) / 32767.5f) - 1.0f);
}
} // namespace drv

// common skeleton: an oversampled core in a class that subclasses fill in
class DriveBase : public Block
{
public:
    using Block::Block;
    void prepare (float s, int mb) override { sr = s; os.prepare (ratio(), mb); osr = sr * (float) os.ratio(); level.setTime (0.03f, sr); prepareCore(); reset(); }
    void reset() override { os.reset(); dcIn.reset(); dcOut.reset(); resetCore(); level.reset (levelT); }
    void process (float* io, int n, const Ctx& c) override
    {
        if (c.seed != seed) { seed = c.seed; seedChanged(); }
        for (int i = 0; i < n; ++i) io[i] = dcIn.hp (io[i]);
        float* u = os.up (io, n);
        coreBlock (u, n * os.ratio());
        os.down (io, n);
        for (int i = 0; i < n; ++i) io[i] = dcOut.hp (io[i]) * level.next();
    }
protected:
    virtual int ratio() const { return 4; }
    virtual void prepareCore() {}
    virtual void resetCore() {}
    virtual void seedChanged() {}
    virtual void coreBlock (float* u, int m) = 0;
    void setLevel (float db) { levelT = dbToGain (db); level.set (levelT); }
    void prepareDc() { dcIn.set (12.0f, sr); dcOut.set (14.0f, sr); }
    float sr = 48000, osr = 192000, levelT = 1;
    uint32_t seed = 0;
    Oversampler os;
    TptOnePole dcIn, dcOut;
    Smoothed level;
};

// ---------------------------------------------------------------------------------------
// Screamer (TS808): gain only above about 720 Hz (the 4.7k and 47 nF to ground), soft
// symmetrical clipping from the diodes in the feedback loop, the 51 pF cap closing the top
// as gain rises, then the passive 723 Hz roll-off with its active treble control.
// ---------------------------------------------------------------------------------------
inline const BlockDef& screamerDef()
{
    static const BlockDef d { "screamer", "Screamer", Category::Drive, Flow::Insert,
        "Mid push into a dirty amp", "Ibanez TS808",
        { { "drive", "Drive", 0, 1, 0.45f, "%" },
          { "tone", "Tone", 0, 1, 0.5f, "%" },
          { "level", "Level", -24, 12, 0, "dB" } },
        1.4f };
    return d;
}

class Screamer final : public DriveBase
{
public:
    Screamer() : DriveBase (screamerDef()) {}
    void update (const float* v) override
    {
        const float rDrive = 500e3f * drv::audioTaper (v[0]);
        gain = (51e3f + rDrive) / 4.7e3f;   // the clipping loop's gain above 720 Hz
        fbLp.set (1.0f / (2.0f * kPi * (51e3f + rDrive) * 51e-12f), osr);
        const float t = v[1];
        treble = 0.12f + 1.9f * t * t;
        setLevel (v[2] - 19.0f);
    }
protected:
    void prepareCore() override { prepareDc(); hp720.set (720.0f, osr); lp723.set (723.0f, osr); top.set (9000.0f, osr); seedChanged(); }
    void resetCore() override { hp720.reset(); fbLp.reset(); clip.reset(); lp723.reset(); top.reset(); }
    void seedChanged() override { vd = 0.55f * drv::tol (seed, 1, 0.04f); }
    void coreBlock (float* u, int m) override
    {
        for (int i = 0; i < m; ++i)
        {
            const float x = u[i];
            const float v = fbLp.lp (hp720.hp (x) * gain);
            const float y = x + vd * clip.process (v / vd);
            const float lo = lp723.lp (y);
            u[i] = top.lp (lo + (y - lo) * treble);
        }
    }
private:
    float gain = 20, treble = 0.6f, vd = 0.55f;
    TptOnePole hp720, fbLp, lp723, top;
    AdaaTanh clip;
};

// ---------------------------------------------------------------------------------------
// Klone (Klon Centaur): a clean path and a germanium-clipped path, blended by the dual-gang
// gain pot, so low gain stays clear with the dirt tucked underneath. Lots of headroom
// (the charge pump), a mid hump in the dirty side, an active treble shelf after.
// ---------------------------------------------------------------------------------------
inline const BlockDef& kloneDef()
{
    static const BlockDef d { "klone", "Klone", Category::Drive, Flow::Insert,
        "Transparent grit, clean and dirty blended", "Klon Centaur",
        { { "gain", "Gain", 0, 1, 0.35f, "%" },
          { "treble", "Treble", 0, 1, 0.5f, "%" },
          { "output", "Output", -24, 12, 0, "dB" } },
        1.4f, false, false, 0, 2 };
    return d;
}

class Klone final : public DriveBase
{
public:
    Klone() : DriveBase (kloneDef()) {}
    void update (const float* v) override
    {
        const float g = v[0];
        clean = 1.0f - 0.72f * g;
        dirtyGain = 3.0f + 70.0f * drv::audioTaper (g);
        dirtyMix = 0.25f + 0.9f * g;
        shelf.highShelf (1800.0f, -9.0f + 18.0f * v[1], osr);
        setLevel (v[2] - 13.0f - 4.0f * g);
    }
protected:
    void prepareCore() override
    {
        prepareDc();
        dHp.set (400.0f, osr);   // the dirty side starts above the low end
        dLp.set (5500.0f, osr);
        hump.peak (1000.0f, 0.8f, 4.0f, osr);
        diodes.set (0.32f, 0.36f);   // 1N34A germanium: low, soft, not quite symmetrical
    }
    void resetCore() override { dHp.reset(); dLp.reset(); hump.reset(); diodes.reset(); shelf.reset(); }
    void coreBlock (float* u, int m) override
    {
        for (int i = 0; i < m; ++i)
        {
            const float x = u[i];
            const float d = diodes.process (hump.process (dLp.lp (dHp.hp (x) * dirtyGain)));
            u[i] = shelf.process (x * clean + d * dirtyMix * 1.6f);
        }
    }
private:
    float clean = 0.75f, dirtyGain = 8, dirtyMix = 0.5f;
    TptOnePole dHp, dLp;
    Biquad hump, shelf;
    DiodePair diodes;
};

// ---------------------------------------------------------------------------------------
// Rat: the LM308 doing all the work. Gain set by Distortion against two RC legs (most of it
// above 60 Hz, more above 1.5 kHz), limited by the op-amp's gain-bandwidth and its slow
// slew rate (the Rat's rasp), its rails, then hard silicon to ground and the Filter's low
// pass from 32 kHz down to 475 Hz.
// ---------------------------------------------------------------------------------------
inline const BlockDef& ratDef()
{
    static const BlockDef d { "rat", "Rat", Category::Drive, Flow::Insert,
        "Thick, raspy distortion", "ProCo Rat",
        { { "dist", "Distortion", 0, 1, 0.5f, "%" },
          { "filter", "Filter", 0, 1, 0.4f, "%" },
          { "volume", "Volume", -24, 12, 0, "dB" } },
        1.8f, false, false, 0, 2 };
    return d;
}

class Rat final : public DriveBase
{
public:
    Rat() : DriveBase (ratDef()) {}
    void update (const float* v) override
    {
        rDist = 100e3f * drv::audioTaper (v[0]) + 50.0f;
        const float gMax = 1.0f + rDist / 43.0f;
        gbw.set (clampf (1.0e6f / gMax, 300.0f, 30000.0f), osr);
        fbCap.set (1.0f / (2.0f * kPi * rDist * 100e-12f), osr);
        const float rf = 1.5e3f + 100e3f * v[1] * v[1];
        filt.set (1.0f / (2.0f * kPi * rf * 3.3e-9f), osr);
        setLevel (v[2] - 29.0f);
    }
protected:
    int ratio() const override { return 16; }   // the slew limit is a hard corner: it needs the room
    void prepareCore() override
    {
        prepareDc();
        hp1.set (1539.0f, osr);   // 47 ohms and 2.2 uF
        hp2.set (60.5f, osr);     // 560 ohms and 4.7 uF
        maxStep = 0.3e6f / osr;   // 0.3 V/us
        diodes.set (0.6f, 0.6f);  // 1N914 to ground
    }
    void resetCore() override { hp1.reset(); hp2.reset(); gbw.reset(); fbCap.reset(); filt.reset(); rails.reset(); diodes.reset(); last = 0; }
    void coreBlock (float* u, int m) override
    {
        for (int i = 0; i < m; ++i)
        {
            const float x = u[i];
            const float boost = rDist * (hp1.hp (x) / 47.0f + hp2.hp (x) / 560.0f);
            float o = x + gbw.lp (fbCap.lp (boost));
            o = 4.5f * rails.process (o / 4.5f);                       // the rails
            o = last + maxStep * fastTanh ((o - last) / maxStep);       // slew limit, rounded at the corner
            last = o;
            u[i] = filt.lp (diodes.process (o));
        }
    }
private:
    float rDist = 50e3f, maxStep = 1, last = 0;
    TptOnePole hp1, hp2, gbw, fbCap, filt;
    AdaaHard rails;
    DiodePair diodes;
};

// ---------------------------------------------------------------------------------------
// Muff: input booster, two clipping stages in series (diodes and transistors, each with its
// own low and high roll-off), the tone stack's mid scoop, and the recovery stage. Ram's Head
// or Green Russian values, a Tight switch for low tunings, and a little sputter as notes die.
// ---------------------------------------------------------------------------------------
inline const BlockDef& muffDef()
{
    static const BlockDef d { "muff", "Muff", Category::Drive, Flow::Insert,
        "The wall of fuzz", "Electro-Harmonix Big Muff Pi (Ram's Head and Green Russian)",
        { { "sustain", "Sustain", 0, 1, 0.65f, "%" },
          { "tone", "Tone", 0, 1, 0.5f, "%" },
          { "volume", "Volume", -24, 12, 0, "dB" },
          { "mids", "Mids", 0, 2, 0, "", PKind::Choice, "Scoop|Flat|Push" },
          { "tight", "Tight", 0, 1, 0, "", PKind::Toggle, "", false, false },
          { "variant", "Version", 0, 1, 1, "", PKind::Choice, "Ram's Head|Russian", false, false },
          { "sputter", "Sputter", 0, 1, 0.2f, "%", PKind::Flip, "", false, false } },
        2.2f };
    return d;
}

class Muff final : public DriveBase
{
public:
    Muff() : DriveBase (muffDef()) {}
    void update (const float* v) override
    {
        sustain = 1.5f + 60.0f * drv::audioTaper (v[0]);
        tone = v[1];
        mids = (int) v[3];
        tight = v[4] > 0.5f;
        russian = v[5] > 0.5f;
        sputter = v[6];
        setLevel (v[2] - 34.0f);
        configure();
    }
protected:
    int ratio() const override { return 8; }
    void prepareCore() override { prepareDc(); env.set (0.002f, 0.08f, osr); configure(); }
    void resetCore() override
    {
        hpIn.reset(); hp1.reset(); hp2.reset(); lp1.reset(); lp2.reset(); toneLp.reset(); toneHp.reset(); c1.reset(); c2.reset(); midBand.reset(); env.reset(); out.reset();
    }
    void seedChanged() override { configure(); }
    void configure()
    {
        const float t1 = drv::tol (seed, 1, 0.05f), t2 = drv::tol (seed, 2, 0.05f), t3 = drv::tol (seed, 3, 0.04f);
        // Russian: fuller bass and a gentler scoop; Ram's Head: more bite and gain
        hpIn.set ((tight ? 130.0f : russian ? 30.0f : 45.0f) * t1, osr);
        hp1.set ((tight ? 160.0f : russian ? 65.0f : 95.0f) * t2, osr);
        hp2.set ((tight ? 150.0f : russian ? 55.0f : 85.0f) * t3, osr);
        lp1.set ((russian ? 3000.0f : 3600.0f) * t1, osr);
        lp2.set ((russian ? 2800.0f : 3400.0f) * t2, osr);
        toneLp.set ((russian ? 520.0f : 408.0f) * t3, osr);
        toneHp.set (russian ? 1300.0f : 1600.0f, osr);
        midBand.peak (1000.0f, 0.7f, mids == 2 ? 5.0f : 0.0f, osr);
        out.set (6500.0f, osr);
        c1.set (0.55f, 0.62f * t1);
        c2.set (0.58f * t2, 0.55f);
        stageGain = russian ? 26.0f : 34.0f;
    }
    void coreBlock (float* u, int m) override
    {
        const float flat = mids == 1 ? 0.6f : 0.0f;
        for (int i = 0; i < m; ++i)
        {
            float x = hpIn.hp (u[i]) * 3.0f;                         // input booster
            const float e = env.process (x);
            // sputter: as a note dies the transistors' bias drifts and they start to gate
            const float starve = sputter * clampf (1.0f - e * 25.0f, 0.0f, 1.0f) * 0.08f;
            x = c1.process (lp1.lp (hp1.hp (x * sustain)) - starve);
            x = c2.process (lp2.lp (hp2.hp (x * stageGain)) - starve * 0.5f);
            // the tone stack: low pass and high pass blended by Tone, the scoop between
            const float lo = toneLp.lp (x), hi = toneHp.hp (x);
            float y = lo * (1.0f - tone) + hi * tone * 1.6f;
            y += (x - lo - hi) * flat;                                // Flat puts the mids back
            y = midBand.process (y);
            u[i] = out.lp (y) * 2.2f;                                // recovery stage
        }
    }
private:
    float sustain = 10, tone = 0.5f, sputter = 0.2f, stageGain = 30;
    int mids = 0;
    bool tight = false, russian = true;
    TptOnePole hpIn, hp1, hp2, lp1, lp2, toneLp, toneHp, out;
    Biquad midBand;
    DiodePair c1, c2;
    EnvFollow env;
};

// ---------------------------------------------------------------------------------------
// Face (germanium Fuzz Face): two transistors in feedback, asymmetric and soft, with a bias
// that shifts as you dig in. Small signals stay nearly linear, so rolling back the guitar's
// volume cleans it right up; Bias starves it into sputter.
// ---------------------------------------------------------------------------------------
inline const BlockDef& faceDef()
{
    static const BlockDef d { "face", "Face", Category::Drive, Flow::Insert,
        "Soft fuzz that cleans up with your volume knob", "Dallas Arbiter Fuzz Face (germanium)",
        { { "fuzz", "Fuzz", 0, 1, 0.8f, "%" },
          { "volume", "Volume", -24, 12, 0, "dB" },
          { "bias", "Bias", 0, 1, 0.5f, "%" } },
        1.6f, false, false, 0, 2 };
    return d;
}

class Face final : public DriveBase
{
public:
    Face() : DriveBase (faceDef()) {}
    void update (const float* v) override
    {
        gain = 6.0f + 110.0f * std::pow (v[0], 1.6f);
        bias = (v[2] - 0.5f) * 0.5f;
        tr.set (0.35f - std::min (0.0f, bias) * 0.6f, 0.9f + std::max (0.0f, bias) * 0.8f);
        setLevel (v[1] - 33.0f);
    }
protected:
    int ratio() const override { return 8; }
    void prepareCore() override { prepareDc(); inLp.set (5200.0f, osr); outLp.set (7500.0f, osr); dc.set (25.0f, osr); env.set (0.004f, 0.25f, osr); }
    void resetCore() override { inLp.reset(); outLp.reset(); dc.reset(); env.reset(); tr.reset(); }
    void coreBlock (float* u, int m) override
    {
        for (int i = 0; i < m; ++i)
        {
            const float x = inLp.lp (u[i]);
            const float e = env.process (x);
            const float shift = bias - 0.25f * std::min (1.0f, e * gain * 0.5f);   // bias drifts as you dig in: the bloom
            const float y = tr.process (x * gain + shift) - tr.f (shift);
            u[i] = outLp.lp (dc.hp (y)) * 1.4f;
        }
    }
private:
    float gain = 50, bias = 0;
    TptOnePole inLp, outLp, dc;
    EnvFollow env;
    DiodePair tr;
};

// ---------------------------------------------------------------------------------------
// Octave fuzz (Octavia): the signal driven hard, then full-wave rectified for the octave up,
// blended with the plain fuzz so chords don't turn to mush. The octave is strongest on
// single notes high up the neck, as on the real thing.
// ---------------------------------------------------------------------------------------
inline const BlockDef& octfuzzDef()
{
    static const BlockDef d { "octfuzz", "Octave fuzz", Category::Drive, Flow::Insert,
        "Fuzz with a ghostly upper octave", "Roger Mayer Octavia",
        { { "fuzz", "Fuzz", 0, 1, 0.7f, "%" },
          { "volume", "Volume", -24, 12, 0, "dB" },
          { "octave", "Octave", 0, 1, 0.7f, "%" } },
        1.6f, false, false, 0, 2 };
    return d;
}

class OctFuzz final : public DriveBase
{
public:
    OctFuzz() : DriveBase (octfuzzDef()) {}
    void update (const float* v) override { gain = 4.0f + 60.0f * v[0] * v[0]; oct = v[2]; setLevel (v[1] - 26.5f); }
protected:
    int ratio() const override { return 8; }
    void prepareCore() override { prepareDc(); pre.set (1400.0f, osr); dc.set (40.0f, osr); outLp.set (6000.0f, osr); clipB.set (0.5f, 0.6f); }
    void resetCore() override { pre.reset(); dc.reset(); outLp.reset(); clipA.reset(); clipB.reset(); }
    void coreBlock (float* u, int m) override
    {
        for (int i = 0; i < m; ++i)
        {
            const float x = clipA.process (pre.lp (u[i]) * gain);
            const float rect = dc.hp (std::fabs (x)) * 2.0f;
            const float y = clipB.process ((x * (1.0f - oct) + rect * oct) * 2.0f);
            u[i] = outLp.lp (y);
        }
    }
private:
    float gain = 30, oct = 0.7f;
    TptOnePole pre, dc, outLp;
    AdaaTanh clipA;
    DiodePair clipB;
};
} // namespace ks::kon
