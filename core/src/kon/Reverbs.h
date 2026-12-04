#pragma once
// Konsole reverbs: Spring, Plate, Room, Hall, Cloud, Shimmer.
//
// The rooms are an eight-line feedback delay network (fast Hadamard mixing, so every line
// feeds every other evenly), with diffusion in front for density, a little modulation inside
// so tails never ring metallic, and Jot's absorption filters so the lows and highs can decay
// at their own rates. Hold (footswitch D) or Freeze makes the tail infinite. The spring is
// its own model: springs as dispersive delay loops, which gives the drip and the boing.
#include "Block.h"
#include "KonDsp.h"
#include "Mods.h"
#include "Pitch.h"   // Shifter (shimmer)

namespace ks::kon
{
class Fdn
{
public:
    static constexpr int N = 8;
    void prepare (float s, float maxScale)
    {
        sr = s;
        for (int k = 0; k < N; ++k) lines[(size_t) k].prepare ((int) (kBase[k] * 0.001f * maxScale * sr) + 64);
        for (int k = 0; k < 4; ++k) diff[(size_t) k].prepare ((int) (kDiff[k] * 0.001f * maxScale * sr) + 8);
        pre.prepare ((int) (0.6f * sr));
        reset();
    }
    void reset()
    {
        for (auto& l : lines) l.reset();
        for (auto& d : diff) d.reset();
        pre.reset();
        std::fill (std::begin (z), std::end (z), 0.0f);
        for (int k = 0; k < N; ++k) mod[(size_t) k].reset ((double) k / N);
    }
    // scale: delay lengths, t60 in seconds (mid), low and high multipliers on it
    void set (float scale_, float t60, float lowMul, float highMul, float modDepth_, float diffusion_)
    {
        scale = scale_;
        modDepth = modDepth_;
        diffusion = diffusion_;
        for (int k = 0; k < N; ++k)
        {
            len[k] = kBase[k] * 0.001f * scale * sr;
            const float gdc = std::pow (10.0f, -3.0f * len[k] / (std::max (0.1f, t60 * lowMul) * sr));
            const float gny = std::pow (10.0f, -3.0f * len[k] / (std::max (0.05f, t60 * highMul) * sr));
            p[k] = (gdc - gny) / (gdc + gny);
            gain[k] = gdc * (1.0f - p[k]);
        }
        for (int k = 0; k < 4; ++k) dLen[k] = (int) (kDiff[k] * 0.001f * std::max (0.4f, scale) * sr);
    }
    void setPredelay (float samples) { preD = clampf (samples, 0.0f, 0.58f * sr); }
    float process (float in, bool freeze)
    {
        pre.push (in);
        float x = preD >= 1.0f ? pre.read (preD) : in;
        // input diffusion: four Schroeder allpasses
        for (int k = 0; k < 4; ++k)
        {
            const float g = 0.5f + 0.25f * diffusion;
            const float d = diff[(size_t) k].at (dLen[k]);
            const float y = -g * x + d;
            diff[(size_t) k].push (x + g * y);
            x = y;
        }
        float o[N];
        for (int k = 0; k < N; ++k)
        {
            const float m = k < 4 ? modS[k] * modDepth * 0.0012f * sr : 0.0f;
            o[k] = m != 0.0f ? lines[(size_t) k].read (len[k] + m) : lines[(size_t) k].at ((int) len[k]);
        }
        float y[N];
        for (int k = 0; k < N; ++k)
        {
            if (freeze) y[k] = o[k];
            else { z[k] = undenorm (gain[k] * o[k] + p[k] * z[k]); y[k] = z[k]; }
        }
        hadamard (y);
        const float inG = freeze ? 0.0f : 0.35f;
        for (int k = 0; k < N; ++k) lines[(size_t) k].push (y[k] + x * inG * ((k & 1) ? -1.0f : 1.0f));
        return (o[0] - o[1] + o[2] - o[3] + o[4] - o[5] + o[6] - o[7]) * 0.35f;
    }
    // once per audio block
    void tickMod (int n)
    {
        for (int k = 0; k < 4; ++k) modS[k] = mod[(size_t) k].tick (0.13f + 0.07f * (float) k, n, sr, Wave::Sine);
    }
private:
    static void hadamard (float* v)
    {
        for (int h = 1; h < N; h *= 2)
            for (int i = 0; i < N; i += h * 2)
                for (int j = i; j < i + h; ++j) { const float a = v[j], b = v[j + h]; v[j] = a + b; v[j + h] = a - b; }
        const float s = 0.35355339f;   // 1 / sqrt(8)
        for (int k = 0; k < N; ++k) v[k] *= s;
    }
    static constexpr float kBase[N] = { 43.3f, 51.7f, 59.9f, 67.3f, 73.1f, 81.7f, 89.3f, 97.1f };
    static constexpr float kDiff[4] = { 4.7f, 3.6f, 12.7f, 9.3f };
    float sr = 48000, scale = 1, modDepth = 0.3f, diffusion = 0.7f, preD = 0;
    float len[N] {}, p[N] {}, gain[N] {}, z[N] {}, modS[4] {};
    int dLen[4] {};
    std::array<Delay, N> lines;
    std::array<Delay, 4> diff;
    std::array<Lfo, N> mod;
    Delay pre;
};

// shared shape of the FDN rooms: a Tail block with tone and mix
class RoomBase : public Block
{
public:
    using Block::Block;
    void prepare (float s, int) override { sr = s; fdn.prepare (sr, maxScale()); lo.set (90.0f, sr); reset(); }
    void reset() override { fdn.reset(); hi.reset(); lo.reset(); }
protected:
    virtual float maxScale() const { return 1.6f; }
    float sr = 48000;
    Fdn fdn;
    TptOnePole hi, lo;
};

inline const char* kPreSync = "Free|1/2|1/4|Dotted 1/8|1/8|1/8 triplet|1/16";

// ---------------------------------------------------------------------------------------
// Hall: big, smooth and long, lows and highs decaying at their own rates
// ---------------------------------------------------------------------------------------
inline const BlockDef& hallDef()
{
    static const BlockDef d { "hall", "Hall", Category::Reverb, Flow::Tail,
        "Smooth, long and wide", "Strymon BigSky Hall, Lexicon 224",
        { { "decay", "Decay", 0.4f, 20, 4.5f, "s", PKind::Flip, "", true },
          { "size", "Size", 0, 1, 0.7f, "%" },
          { "pre", "Pre-delay", 0, 250, 30, "ms" },
          { "mix", "Mix", 0, 1, 0.35f, "%" },
          { "tone", "High decay", 0.1f, 1, 0.55f, "x" },
          { "low", "Low decay", 0.5f, 2, 1.1f, "x", PKind::Flip, "", false, false },
          { "mod", "Mod", 0, 1, 0.35f, "%", PKind::Flip, "", false, false },
          { "presync", "Pre-delay sync", 0, 6, 0, "", PKind::Choice, kPreSync, false, false } },
        1.6f, false, false, 20.0f };
    return d;
}

class Hall final : public RoomBase
{
public:
    Hall() : RoomBase (hallDef()) {}
    void update (const float* v) override
    {
        fdn.set (0.7f + 0.8f * v[1], v[0], v[5], v[4], v[6], 0.75f);
        preMs = v[2]; mix = v[3]; preSync = (int) v[7];
        hi.set (7000.0f + 6000.0f * v[4], sr);
    }
    void process (float* io, int n, const Ctx& c) override
    {
        fdn.setPredelay (preSync > 0 ? (float) (syncBeats (preSync) * 60.0 / c.bpm * sr) : preMs * 0.001f * sr);
        fdn.tickMod (n);
        for (int i = 0; i < n; ++i) io[i] = hi.lp (lo.hp (fdn.process (io[i], c.hold))) * mix * 1.6f;
    }
private:
    float preMs = 30, mix = 0.35f;
    int preSync = 0;
};

// ---------------------------------------------------------------------------------------
// Plate: bright and dense straight away
// ---------------------------------------------------------------------------------------
inline const BlockDef& plateDef()
{
    static const BlockDef d { "plate", "Plate", Category::Reverb, Flow::Tail,
        "Bright, dense shimmer straight away", "EMT 140",
        { { "decay", "Decay", 0.3f, 8, 2.4f, "s", PKind::Flip, "", true },
          { "pre", "Pre-delay", 0, 150, 12, "ms" },
          { "damp", "Damping", 0, 1, 0.3f, "%" },
          { "mix", "Mix", 0, 1, 0.3f, "%" } },
        1.4f, false, false, 8.0f, 2 };
    return d;
}

class Plate final : public RoomBase
{
public:
    Plate() : RoomBase (plateDef()) {}
    void update (const float* v) override
    {
        fdn.set (0.42f, v[0], 0.9f, 0.85f - 0.6f * v[2], 0.25f, 1.0f);
        fdn.setPredelay (v[1] * 0.001f * sr);
        mix = v[3];
        hi.set (12000.0f - 7000.0f * v[2], sr);
    }
    void process (float* io, int n, const Ctx& c) override
    {
        fdn.tickMod (n);
        for (int i = 0; i < n; ++i) io[i] = hi.lp (lo.hp (fdn.process (io[i], c.hold))) * mix * 1.7f;
    }
private:
    float mix = 0.3f;
};

// ---------------------------------------------------------------------------------------
// Room: a real room's early reflections, then a short tail
// ---------------------------------------------------------------------------------------
inline const BlockDef& roomDef()
{
    static const BlockDef d { "room", "Room", Category::Reverb, Flow::Tail,
        "A small live room around the amp", "Studio live room",
        { { "size", "Size", 0, 1, 0.4f, "%" },
          { "decay", "Decay", 0.2f, 3, 0.8f, "s", PKind::Flip, "", true },
          { "early", "Early/Late", 0, 1, 0.5f, "%" },
          { "mix", "Mix", 0, 1, 0.25f, "%" } },
        1.2f, false, false, 3.0f, 2 };
    return d;
}

class Room final : public RoomBase
{
public:
    Room() : RoomBase (roomDef()) {}
    void prepare (float s, int mb) override { RoomBase::prepare (s, mb); er.prepare ((int) (0.06f * s)); erLp.set (5000.0f, s); }
    void reset() override { RoomBase::reset(); er.reset(); }
    void update (const float* v) override
    {
        size = v[0];
        fdn.set (0.18f + 0.35f * v[0], v[1], 1.0f, 0.5f, 0.2f, 0.8f);
        early = v[2]; mix = v[3];
        hi.set (8000.0f, sr);
    }
    void process (float* io, int n, const Ctx& c) override
    {
        static const float tms[] = { 3.1f, 5.7f, 8.3f, 11.9f, 15.1f, 19.7f, 23.3f };
        static const float tg[] = { 0.7f, -0.55f, 0.45f, -0.38f, 0.3f, -0.25f, 0.2f };
        fdn.tickMod (n);
        for (int i = 0; i < n; ++i)
        {
            er.push (io[i]);
            float e = 0;
            for (int t = 0; t < 7; ++t) e += er.at ((int) (tms[t] * (0.5f + size) * 0.001f * sr)) * tg[t];
            const float late = fdn.process (io[i], c.hold);
            io[i] = (erLp.lp (e) * (1.0f - early) * 1.2f + hi.lp (lo.hp (late)) * early * 1.8f) * mix;
        }
    }
private:
    float size = 0.4f, early = 0.5f, mix = 0.25f;
    Delay er;
    TptOnePole erLp;
};

// ---------------------------------------------------------------------------------------
// Cloud: huge and diffuse, notes bloom into it slowly (a long diffusion chain in front)
// ---------------------------------------------------------------------------------------
inline const BlockDef& cloudDef()
{
    static const BlockDef d { "cloud", "Cloud", Category::Reverb, Flow::Tail,
        "Huge, slow-blooming ambience", "Strymon BigSky Cloud",
        { { "decay", "Decay", 2, 30, 10, "s", PKind::Flip, "", true },
          { "diffusion", "Diffusion", 0, 1, 0.8f, "%" },
          { "swell", "Swell", 0, 1, 0.5f, "%" },
          { "mix", "Mix", 0, 1, 0.4f, "%" } },
        2.0f, false, false, 30.0f, 2 };
    return d;
}

class Cloud final : public RoomBase
{
public:
    Cloud() : RoomBase (cloudDef()) {}
    void prepare (float s, int mb) override
    {
        RoomBase::prepare (s, mb);
        for (int k = 0; k < 6; ++k) smear[(size_t) k].prepare ((int) (0.2f * s));
    }
    void reset() override { RoomBase::reset(); for (auto& d : smear) d.reset(); }
    void update (const float* v) override
    {
        fdn.set (1.4f, v[0], 1.0f, 0.45f, 0.6f, v[1]);
        swell = v[2]; mix = v[3];
        hi.set (7500.0f, sr);
    }
    void process (float* io, int n, const Ctx& c) override
    {
        static const float sms[] = { 31.0f, 47.0f, 61.0f, 83.0f, 103.0f, 131.0f };
        fdn.tickMod (n);
        const int stages = 2 + (int) (swell * 4.0f);
        for (int i = 0; i < n; ++i)
        {
            float x = io[i];
            for (int k = 0; k < stages; ++k)
            {
                const float d = smear[(size_t) k].at ((int) (sms[k] * 0.001f * sr));
                const float g = 0.62f;
                const float y = -g * x + d;
                smear[(size_t) k].push (x + g * y);
                x = y;
            }
            io[i] = hi.lp (lo.hp (fdn.process (x, c.hold))) * mix * 1.8f;
        }
    }
private:
    float swell = 0.5f, mix = 0.4f;
    std::array<Delay, 6> smear;
};

// ---------------------------------------------------------------------------------------
// Shimmer: a hall with a clean pitch shifter in its loop, so the tail climbs in octaves
// ---------------------------------------------------------------------------------------
inline const BlockDef& shimmerDef()
{
    static const BlockDef d { "shimmer", "Shimmer", Category::Reverb, Flow::Tail,
        "A tail that climbs in octaves", "Strymon BigSky Shimmer, Eventide",
        { { "decay", "Decay", 1, 20, 7, "s", PKind::Flip, "", true },
          { "shimmer", "Shimmer", 0, 1, 0.5f, "%" },
          { "interval", "Interval", 0, 2, 0, "", PKind::Choice, "+1 oct|+5th|+2 oct" },
          { "tone", "Tone", 0, 1, 0.5f, "%" },
          { "mix", "Mix", 0, 1, 0.4f, "%" } },
        3.0f, true, false, 20.0f, 3 };
    return d;
}

class Shimmer final : public RoomBase
{
public:
    Shimmer() : RoomBase (shimmerDef()) {}
    void prepare (float s, int mb) override { RoomBase::prepare (s, mb); shift.prepare (s, 80.0f); fbHp.set (300.0f, s); fbLp.set (6000.0f, s); }
    void reset() override { RoomBase::reset(); shift.reset(); fb = 0; fbHp.reset(); fbLp.reset(); }
    void update (const float* v) override
    {
        fdn.set (1.2f, v[0], 0.9f, 0.6f, 0.45f, 0.85f);
        amount = v[1];
        static const float ratios[] = { 2.0f, 1.5f, 4.0f };
        shift.setRatio (ratios[std::clamp ((int) v[2], 0, 2)]);
        hi.set (4000.0f + 9000.0f * v[3], sr);
        mix = v[4];
    }
    void process (float* io, int n, const Ctx& c) override
    {
        fdn.tickMod (n);
        for (int i = 0; i < n; ++i)
        {
            const float wet = fdn.process (io[i] + fb * amount * 0.55f, c.hold);
            fb = fbLp.lp (fbHp.hp (shift.process (wet)));
            io[i] = hi.lp (lo.hp (wet)) * mix * 1.7f;
        }
    }
private:
    float amount = 0.5f, mix = 0.4f, fb = 0;
    Shifter shift;
    TptOnePole fbHp, fbLp;
};

// ---------------------------------------------------------------------------------------
// Spring: two or three springs, each a dispersive delay loop (a long chain of allpasses
// stretches the lows into the chirp, the "drip"), driven by the Dwell, darkened by the tank
// ---------------------------------------------------------------------------------------
inline const BlockDef& springDef()
{
    static const BlockDef d { "spring", "Spring", Category::Reverb, Flow::Tail,
        "Drip and boing from a real tank", "Fender 6G15 spring reverb",
        { { "dwell", "Dwell", 0, 1, 0.5f, "%" },
          { "mix", "Mix", 0, 1, 0.35f, "%" },
          { "tone", "Tone", 0, 1, 0.5f, "%" },
          { "springs", "Springs", 0, 1, 1, "", PKind::Choice, "2|3" },
          { "decay", "Decay", 0.8f, 5, 2.4f, "s", PKind::Flip, "", true, false } },
        1.8f, false, false, 6.0f };
    return d;
}

class Spring final : public Block
{
public:
    static constexpr int kAp = 60;
    Spring() : Block (springDef()) {}
    void prepare (float s, int) override
    {
        sr = s;
        for (int k = 0; k < 3; ++k) loop[(size_t) k].prepare ((int) (0.08f * sr));
        dc.set (120.0f, sr);
        reset();
    }
    void reset() override
    {
        for (auto& sp : ap) for (auto& a : sp) a = { 0, 0 };
        for (auto& l : loop) l.reset();
        for (auto& lp : tank) lp.reset();
        fb.fill (0); dc.reset(); toneF.reset(); mod.reset(); drive.reset();
    }
    void update (const float* v) override
    {
        dwell = 0.3f + 4.0f * v[0] * v[0];
        mix = v[1];
        toneF.highShelf (2200.0f, -8.0f + 12.0f * v[2], sr);
        n3 = v[3] > 0.5f;
        decay = v[4];
        for (int k = 0; k < 3; ++k)
        {
            len[k] = (kLen[k] * 0.001f) * sr;
            g[k] = std::pow (10.0f, -3.0f * (kLen[k] * 0.001f) / decay);
            tank[(size_t) k].set (4200.0f - 500.0f * (float) k, sr);
        }
    }
    void process (float* io, int n, const Ctx& c) override
    {
        const float m0 = mod.tick (0.9f, n, sr, Wave::Random) * 0.0004f * sr;
        const int springs = n3 ? 3 : 2;
        for (int i = 0; i < n; ++i)
        {
            const float in = c.hold ? 0.0f : dc.hp (drive.process (io[i] * dwell) / std::sqrt (dwell));
            float out = 0;
            for (int k = 0; k < springs; ++k)
            {
                float x = in + fb[(size_t) k] * (c.hold ? 0.999f : g[k]);
                // dispersion: the chain of first-order allpasses
                auto& chain = ap[(size_t) k];
                const float a = -0.62f + 0.03f * (float) k;
                for (int j = 0; j < kAp; ++j)
                {
                    const float y = a * x + chain[(size_t) j].first - a * chain[(size_t) j].second;
                    chain[(size_t) j] = { x, undenorm (y) };
                    x = y;
                }
                loop[(size_t) k].push (x);
                const float y = tank[(size_t) k].lp (loop[(size_t) k].read (len[k] + m0 * (float) (k + 1)));
                fb[(size_t) k] = y;
                out += y;
            }
            io[i] = toneF.process (out) * mix * (n3 ? 0.9f : 1.1f);
        }
    }
private:
    static constexpr float kLen[3] = { 36.7f, 41.3f, 47.9f };
    float sr = 48000, dwell = 1, mix = 0.35f, decay = 2.4f;
    bool n3 = true;
    float len[3] {}, g[3] {};
    std::array<std::array<std::pair<float, float>, kAp>, 3> ap {};
    std::array<Delay, 3> loop;
    std::array<TptOnePole, 3> tank;
    std::array<float, 3> fb {};
    TptOnePole dc;
    Biquad toneF;
    Lfo mod;
    AdaaTanh drive;
};
} // namespace ks::kon
