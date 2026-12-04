#pragma once
// Konsole delays: Tape echo, Analog, Digital, Reverse, Lo-fi.
//
// Every one is a Tail block: switched off it stops listening and its repeats ring out. The
// feedback runs through filters and a soft ceiling, so even past self-oscillation it stays
// musical and can never run away. Changing the time bends the pitch (tape and analog) or
// crossfades between two heads (digital), never clicks. Ducking pulls the repeats down
// while you play and lets them bloom in the gaps. Hold (footswitch D) keeps the repeats
// going forever while it's held.
#include "Block.h"
#include "KonDsp.h"
#include "Mods.h"   // syncBeats, kSyncChoices

namespace ks::kon
{
class DelayCore
{
public:
    void prepare (float s, float maxSec)
    {
        sr = s;
        line.prepare ((int) (maxSec * sr) + 16);
        duckEnv.set (0.004f, 0.25f, sr);
        reset();
    }
    void reset() { line.reset(); hp.reset(); lp.reset(); duckEnv.reset(); fb = 0; xfade = 1; dNow = dOld = dTarget; }
    void setTarget (float samples, bool glide)
    {
        samples = clampf (samples, 2.0f, (float) line.capacity() - 4.0f);
        if (glide) { dTarget = samples; return; }
        if (std::fabs (samples - dTarget) > 0.001f * sr) { dOld = dNow; dTarget = dNow = samples; xfade = 0; }
    }
    float sr = 48000, dTarget = 18000, dNow = 18000, dOld = 18000, xfade = 1, fb = 0;
    Delay line;
    TptOnePole hp, lp;
    EnvFollow duckEnv;
};

// tempo-synced time in samples, or the free time in ms
inline float delaySamples (const Ctx& c, int sync, float ms)
{
    if (sync > 0) return (float) (syncBeats (sync) * 60.0 / std::max (30.0, c.bpm) * c.sr);
    return ms * 0.001f * c.sr;
}

// ---------------------------------------------------------------------------------------
// Tape echo (Space Echo): up to three playback heads, saturating, darkening, wow and flutter,
// an Age control for how worn the tape is, optional hiss
// ---------------------------------------------------------------------------------------
inline const BlockDef& tapeDef()
{
    static const BlockDef d { "tape", "Tape echo", Category::Delay, Flow::Tail,
        "Warm, wobbly repeats that saturate", "Roland RE-201 Space Echo",
        { { "time", "Time", 40, 1200, 420, "ms", PKind::Flip, "", true },
          { "feedback", "Feedback", 0, 1.1f, 0.42f, "%" },
          { "mix", "Mix", 0, 1, 0.35f, "%" },
          { "wow", "Wow", 0, 1, 0.3f, "%" },
          { "age", "Age", 0, 1, 0.4f, "%" },
          { "heads", "Heads", 0, 2, 0, "", PKind::Choice, "Single|Double|Triple" },
          { "sync", "Sync", 0, 6, 0, "", PKind::Choice, kSyncChoices, false, false },
          { "duck", "Duck", 0, 1, 0, "%", PKind::Flip, "", false, false },
          { "hiss", "Hiss", 0, 1, 0.1f, "%", PKind::Flip, "", false, false } },
        0.8f, false, false, 8.0f };
    return d;
}

class TapeEcho final : public Block
{
public:
    TapeEcho() : Block (tapeDef()) {}
    void prepare (float s, int) override { sr = s; core.prepare (sr, 2.6f); reset(); }
    void reset() override { core.reset(); wow.reset(); flut.reset(); sat.reset(); }
    void update (const float* v) override
    {
        ms = v[0]; feedback = v[1]; mix = v[2]; wowAmt = v[3]; age = v[4]; heads = (int) v[5]; sync = (int) v[6]; duck = v[7]; hiss = v[8];
        core.lp.set (6500.0f - 4000.0f * age, sr);
        core.hp.set (90.0f + 60.0f * age, sr);
    }
    void process (float* io, int n, const Ctx& c) override
    {
        core.setTarget (delaySamples (c, sync, ms), true);
        const float w0 = wow.tick (0.55f, n, sr, Wave::Random), f0 = flut.tick (6.3f, n, sr, Wave::Sine);
        const float glide = 1.0f - std::exp (-1.0f / (0.25f * sr));   // the motor catching up: pitch bends
        const float drive = 1.0f + 2.5f * age;
        const float fbg = c.hold ? 1.0f : feedback;
        for (int i = 0; i < n; ++i)
        {
            core.dNow += (core.dTarget - core.dNow) * glide;
            const float mod = (w0 * 0.0022f * wowAmt + f0 * 0.00025f * wowAmt) * sr;
            const float d = core.dNow + mod;
            float r1 = core.line.read (d), y = r1;
            if (heads >= 1) y = 0.65f * y + 0.55f * core.line.read (d * 0.5f);
            if (heads >= 2) y += 0.45f * core.line.read (d * (1.0f / 3.0f));
            const float in = c.hold ? 0.0f : io[i];
            float wr = in + core.lp.lp (core.hp.hp (r1)) * fbg;
            wr = sat.process (wr * drive) / drive * (1.0f + 0.1f * age);   // tape saturation
            wr = loopSat (wr);
            if (hiss > 0) wr += (rng.bi() * 0.0006f) * hiss;
            core.line.push (wr);
            const float de = core.duckEnv.process (io[i]);
            const float dg = 1.0f - duck * clampf (de * 6.0f, 0.0f, 0.85f);
            io[i] = y * mix * dg;
        }
    }
private:
    float sr = 48000, ms = 420, feedback = 0.4f, mix = 0.35f, wowAmt = 0.3f, age = 0.4f, duck = 0, hiss = 0.1f;
    int heads = 0, sync = 0;
    DelayCore core;
    Lfo wow, flut;
    AdaaTanh sat;
    Rng rng;
};

// ---------------------------------------------------------------------------------------
// Analog (Memory Man): bucket-brigade repeats that darken as they fade, a gentle chorus on
// them, up to about 600 ms
// ---------------------------------------------------------------------------------------
inline const BlockDef& analogDef()
{
    static const BlockDef d { "analog", "Analog", Category::Delay, Flow::Tail,
        "Dark repeats that melt away", "Electro-Harmonix Deluxe Memory Man",
        { { "time", "Time", 30, 600, 330, "ms", PKind::Flip, "", true },
          { "feedback", "Feedback", 0, 1.05f, 0.45f, "%" },
          { "mix", "Mix", 0, 1, 0.35f, "%" },
          { "mod", "Mod", 0, 1, 0.3f, "%" },
          { "sync", "Sync", 0, 6, 0, "", PKind::Choice, kSyncChoices, false, false },
          { "duck", "Duck", 0, 1, 0, "%", PKind::Flip, "", false, false } },
        0.6f, false, false, 6.0f, 2 };
    return d;
}

class AnalogDelay final : public Block
{
public:
    AnalogDelay() : Block (analogDef()) {}
    void prepare (float s, int) override { sr = s; core.prepare (sr, 1.2f); core.lp.set (2800.0f, sr); core.hp.set (70.0f, sr); reset(); }
    void reset() override { core.reset(); lfo.reset(); sat.reset(); }
    void update (const float* v) override { ms = v[0]; feedback = v[1]; mix = v[2]; mod = v[3]; sync = (int) v[4]; duck = v[5]; }
    void process (float* io, int n, const Ctx& c) override
    {
        core.setTarget (std::min (delaySamples (c, sync, ms), 0.6f * sr), true);
        const float m0 = lfo.tick (0.45f, n, sr, Wave::Triangle);
        const float glide = 1.0f - std::exp (-1.0f / (0.12f * sr));
        const float fbg = c.hold ? 1.0f : feedback;
        for (int i = 0; i < n; ++i)
        {
            core.dNow += (core.dTarget - core.dNow) * glide;
            const float y = core.lp.lp (core.line.read (core.dNow + m0 * mod * 0.002f * sr));
            const float in = c.hold ? 0.0f : io[i];
            core.line.push (loopSat (sat.process ((in + core.hp.hp (y) * fbg) * 1.3f) / 1.3f));
            const float dg = 1.0f - duck * clampf (core.duckEnv.process (io[i]) * 6.0f, 0.0f, 0.85f);
            io[i] = y * mix * dg;
        }
    }
private:
    float sr = 48000, ms = 330, feedback = 0.45f, mix = 0.35f, mod = 0.3f, duck = 0;
    int sync = 0;
    DelayCore core;
    Lfo lfo;
    AdaaTanh sat;
};

// ---------------------------------------------------------------------------------------
// Digital: clean repeats, the dotted eighth ready for Explosions in the Sky style picking.
// Two heads crossfade when the time changes, so a new tempo never clicks.
// ---------------------------------------------------------------------------------------
inline const BlockDef& digitalDef()
{
    static const BlockDef d { "digital", "Digital", Category::Delay, Flow::Tail,
        "Clean, precise repeats in time", "TC 2290 and the Strymon digital mode",
        { { "time", "Time", 20, 2000, 375, "ms", PKind::Flip, "", true },
          { "feedback", "Feedback", 0, 1.05f, 0.38f, "%" },
          { "mix", "Mix", 0, 1, 0.35f, "%" },
          { "duck", "Duck", 0, 1, 0.3f, "%" },
          { "sync", "Sync", 0, 6, 3, "", PKind::Choice, kSyncChoices },
          { "tone", "Tone", 0, 1, 0.75f, "%", PKind::Flip, "", false, false },
          { "mod", "Mod", 0, 1, 0, "%", PKind::Flip, "", false, false } },
        0.4f, false, false, 10.0f };
    return d;
}

class DigitalDelay final : public Block
{
public:
    DigitalDelay() : Block (digitalDef()) {}
    void prepare (float s, int) override { sr = s; core.prepare (sr, 2.6f); reset(); }
    void reset() override { core.reset(); lfo.reset(); }
    void update (const float* v) override
    {
        ms = v[0]; feedback = v[1]; mix = v[2]; duck = v[3]; sync = (int) v[4]; mod = v[6];
        core.lp.set (2500.0f + 15000.0f * v[5] * v[5], sr);
        core.hp.set (40.0f, sr);
    }
    void process (float* io, int n, const Ctx& c) override
    {
        core.setTarget (delaySamples (c, sync, ms), false);
        const float m0 = lfo.tick (0.3f, n, sr, Wave::Sine) * mod * 0.0015f * sr;
        const float step = 1.0f / (0.05f * sr);
        const float fbg = c.hold ? 1.0f : feedback;
        for (int i = 0; i < n; ++i)
        {
            float y = core.line.read (core.dNow + m0);
            if (core.xfade < 1.0f)
            {
                const float o = core.line.read (core.dOld + m0);
                y = o + (y - o) * core.xfade;
                core.xfade = std::min (1.0f, core.xfade + step);
            }
            y = core.lp.lp (y);
            const float in = c.hold ? 0.0f : io[i];
            core.line.push (loopSat (in + core.hp.hp (y) * fbg));
            const float dg = 1.0f - duck * clampf (core.duckEnv.process (io[i]) * 6.0f, 0.0f, 0.85f);
            io[i] = y * mix * dg;
        }
    }
private:
    float sr = 48000, ms = 375, feedback = 0.38f, mix = 0.35f, duck = 0.3f, mod = 0;
    int sync = 3;
    DelayCore core;
    Lfo lfo;
};

// ---------------------------------------------------------------------------------------
// Reverse: each chunk of what you played comes back backwards, windowed so the edges never
// click, chunks in time with the song
// ---------------------------------------------------------------------------------------
inline const BlockDef& reverseDef()
{
    static const BlockDef d { "reverse", "Reverse", Category::Delay, Flow::Tail,
        "Everything you play, backwards", "Backwards tape",
        { { "time", "Time", 150, 2000, 600, "ms", PKind::Flip, "", true },
          { "feedback", "Feedback", 0, 0.9f, 0.3f, "%" },
          { "mix", "Mix", 0, 1, 0.45f, "%" },
          { "sync", "Sync", 0, 6, 2, "", PKind::Choice, kSyncChoices } },
        0.4f, false, false, 6.0f, 2 };
    return d;
}

class ReverseDelay final : public Block
{
public:
    ReverseDelay() : Block (reverseDef()) {}
    void prepare (float s, int) override { sr = s; line.prepare ((int) (4.5f * sr)); reset(); }
    void reset() override { line.reset(); ph = 0; fb = 0; }
    void update (const float* v) override { ms = v[0]; feedback = v[1]; mix = v[2]; sync = (int) v[3]; }
    void process (float* io, int n, const Ctx& c) override
    {
        const float L = clampf (delaySamples (c, sync, ms), 0.1f * sr, 2.0f * sr);
        for (int i = 0; i < n; ++i)
        {
            const float in = c.hold ? 0.0f : io[i];
            line.push (in + fb * (c.hold ? 1.0f : feedback));
            // two readers half a chunk apart, each sweeping backwards through the last chunk
            float y = 0;
            for (int h = 0; h < 2; ++h)
            {
                float p = ph + 0.5f * (float) h;
                if (p >= 1.0f) p -= 1.0f;
                const float d = 2.0f * p * L + 2.0f;   // the read point runs back at twice the speed
                const float g = std::sin (kPi * p);
                y += line.read (d) * g * g;
            }
            ph += 1.0f / L;
            if (ph >= 1.0f) ph -= 1.0f;
            fb = loopSat (y);
            io[i] = y * mix;
        }
    }
private:
    float sr = 48000, ms = 600, feedback = 0.3f, mix = 0.45f, ph = 0, fb = 0;
    int sync = 2;
    Delay line;
};

// ---------------------------------------------------------------------------------------
// Lo-fi: crushed, warbly repeats that get grittier as they go (without turning into noise)
// ---------------------------------------------------------------------------------------
inline const BlockDef& lofiDef()
{
    static const BlockDef d { "lofi", "Lo-fi", Category::Delay, Flow::Tail,
        "Crushed, warbly, darkening repeats", "Cassette and cheap samplers",
        { { "time", "Time", 40, 1500, 450, "ms", PKind::Flip, "", true },
          { "feedback", "Feedback", 0, 1, 0.45f, "%" },
          { "mix", "Mix", 0, 1, 0.35f, "%" },
          { "crush", "Crush", 0, 1, 0.4f, "%" },
          { "warble", "Warble", 0, 1, 0.4f, "%" },
          { "sync", "Sync", 0, 6, 0, "", PKind::Choice, kSyncChoices, false, false } },
        0.4f, false, false, 6.0f, 3 };
    return d;
}

class LofiDelay final : public Block
{
public:
    LofiDelay() : Block (lofiDef()) {}
    void prepare (float s, int) override { sr = s; core.prepare (sr, 2.0f); core.hp.set (180.0f, sr); reset(); }
    void reset() override { core.reset(); lfo.reset(); hold = 0; holdCnt = 0; }
    void update (const float* v) override
    {
        ms = v[0]; feedback = v[1]; mix = v[2]; crush = v[3]; warble = v[4]; sync = (int) v[5];
        core.lp.set (4500.0f - 3000.0f * crush, sr);
    }
    void process (float* io, int n, const Ctx& c) override
    {
        core.setTarget (delaySamples (c, sync, ms), true);
        const float w0 = lfo.tick (1.1f, n, sr, Wave::Random) * warble * 0.004f * sr;
        const int down = 1 + (int) (crush * 5.0f);
        const float steps = std::pow (2.0f, 12.0f - 7.0f * crush);
        const float glide = 1.0f - std::exp (-1.0f / (0.2f * sr));
        for (int i = 0; i < n; ++i)
        {
            core.dNow += (core.dTarget - core.dNow) * glide;
            float y = core.lp.lp (core.line.read (core.dNow + w0));
            if (++holdCnt >= down) { holdCnt = 0; hold = std::round (y * steps) / steps; }
            y = y + (hold - y) * crush;
            const float in = c.hold ? 0.0f : io[i];
            core.line.push (loopSat (in + core.hp.hp (y) * (c.hold ? 1.0f : feedback)));
            io[i] = y * mix;
        }
    }
private:
    float sr = 48000, ms = 450, feedback = 0.45f, mix = 0.35f, crush = 0.4f, warble = 0.4f, hold = 0;
    int sync = 0, holdCnt = 0;
    DelayCore core;
    Lfo lfo;
};
} // namespace ks::kon
