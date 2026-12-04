#pragma once
// Konsole weird: Speckle, Bitrot, Gloss pad and Freeze.
//
// Speckle, Bitrot and Gloss are the very engines Keystone runs (and Speckle the one that
// nulls against the plugin), so they sound the same here, just fed a guitar.
#include "Block.h"
#include "KonDsp.h"
#include "../Modules.h"
#include "../Grains.h"
#include "../Gloss.h"
#include "../bit/BitrotEngine.h"

namespace ks::kon
{
// Keystone's parameter defaults, for the engines that read them
inline const Vals& keystoneDefaults()
{
    static const Vals v = []
    {
        Vals d {};
        for (int i = 0; i < kNumParams; ++i) d[(size_t) i] = info ((P) i).def;
        return d;
    }();
    return v;
}

// ---------------------------------------------------------------------------------------
// Speckle: the Hologram Microcosm's granular effects (Keystone's own Speckle engine)
// ---------------------------------------------------------------------------------------
inline const BlockDef& speckleDef()
{
    static const BlockDef d { "speckle", "Speckle", Category::Weird, Flow::Tail,
        "Granular loops, glitches and clouds", "Hologram Electronics Microcosm",
        { { "effect", "Effect", 0, 10, 0, "", PKind::Choice, "Mosaic|Seq|Glide|Haze|Tunnel|Strum|Blocks|Interrupt|Arp|Pattern|Warp" },
          { "variant", "Variation", 0, 3, 2, "", PKind::Choice, "A|B|C|D" },
          { "activity", "Activity", 0, 1, 0.9f, "%" },
          { "repeats", "Repeats", 0, 1, 0.5f, "%" },
          { "space", "Space", 0, 1, 0.4f, "%" },
          { "mix", "Mix", 0, 1, 0.5f, "%" },
          { "shape", "Shape", 0, 1, 0.5f, "%", PKind::Flip, "", false, false },
          { "time", "Time", 0, 8, 6, "", PKind::Choice, "1 bar|1/2|1/4 dot|1/4|1/4 trip|1/8 dot|1/8|1/8 trip|1/16", false, false },
          { "filter", "Filter", 0, 1, 1, "%", PKind::Flip, "", false, false },
          { "reverse", "Reverse", 0, 1, 0, "", PKind::Toggle, "", false, false },
          { "pitch", "Pitch", 0, 4, 0, "", PKind::Choice, "Off|Octave|Oct + 5th|2 octaves|Scatter", false, false } },
        6.0f, true, false, 8.0f };
    return d;
}

class SpeckleBlock final : public Block
{
public:
    SpeckleBlock() : Block (speckleDef()) {}
    void prepare (float s, int) override { sr = s; v = keystoneDefaults(); gr.prepare (sr); }
    void reset() override { gr.reset(); }
    void update (const float* p) override
    {
        v[(size_t) P::GrOn] = 1;
        v[(size_t) P::GrEffect] = p[0]; v[(size_t) P::GrVariant] = p[1]; v[(size_t) P::GrActivity] = p[2];
        v[(size_t) P::GrRepeats] = p[3]; v[(size_t) P::GrSpace] = p[4]; v[(size_t) P::GrMix] = 1.0f;
        mix = p[5];
        v[(size_t) P::GrContour] = p[6]; v[(size_t) P::GrSubdiv] = p[7]; v[(size_t) P::GrFilter] = p[8];
        v[(size_t) P::GrRev] = p[9]; v[(size_t) P::GrPitch] = p[10];
        dirty = true;
    }
    void process (float* io, int n, const Ctx& c) override
    {
        const float bpm = (float) c.bpm;
        if (dirty || bpm != v[(size_t) P::Tempo] || c.hold != held)
        {
            v[(size_t) P::Tempo] = bpm;
            v[(size_t) P::GrHold] = c.hold ? 1.0f : 0.0f;
            held = c.hold;
            gr.update (v, 0, false, false);
            dirty = false;
        }
        // Tail: io is the input; the wet comes back (Speckle's own mix law: full wet by halfway)
        const float wetG = std::min (1.0f, 2.0f * mix) * 1.0f;
        for (int i = 0; i < n; ++i) io[i] = gr.process (io[i], 1.0f) * wetG;
    }
private:
    float sr = 48000, mix = 0.5f;
    bool dirty = true, held = false;
    Vals v {};
    Grains gr;
};

// ---------------------------------------------------------------------------------------
// Bitrot: the tracking glitch synth after the EarthQuaker Data Corrupter, set up for guitar
// ---------------------------------------------------------------------------------------
inline const BlockDef& bitrotDef()
{
    static const BlockDef d { "bitrot", "Bitrot", Category::Weird, Flow::Insert,
        "A tracking square-wave synth that corrupts", "EarthQuaker Devices Data Corrupter",
        { { "square", "Square", 0, 1, 0.5f, "%" },
          { "sub", "Sub", 0, 1, 0.35f, "%" },
          { "osc", "Oscillator", 0, 1, 0.5f, "%" },
          { "dry", "Dry", 0, 1, 0.5f, "%" },
          { "corrupt", "Corrupt", 0, 1, 0.25f, "%" },
          { "level", "Level", 0, 1, 0.5f, "%" },
          { "harmonic", "Harmonic", 0, 7, 1, "", PKind::Choice, "x1|x2|x3|x4|x5|x6|x7|x8", false, false },
          { "divide", "Divide by", 0, 7, 0, "", PKind::Choice, "2|3|4|5|6|7|8|9", false, false },
          { "fm", "Modulator", 0, 1, 0, "", PKind::Choice, "Glide|Vibrato", false, false },
          { "rate", "Rate", 0, 1, 0.6f, "%", PKind::Flip, "", false, false },
          { "depth", "Depth", 0, 1, 0.3f, "%", PKind::Flip, "", false, false } },
        3.0f, false, false, 0, 3 };
    return d;
}

class BitrotBlock final : public Block
{
public:
    BitrotBlock() : Block (bitrotDef()) {}
    void prepare (float s, int mb) override { eng.prepare (s); right.assign ((size_t) mb, 0.0f); dryBuf.assign ((size_t) mb, 0.0f); }
    void reset() override {}
    void update (const float* v) override
    {
        p.square = v[0]; p.sub = v[1]; p.osc = v[2]; p.dry = 0.0f; dry = v[3]; p.corrupt = v[4]; p.level = v[5];
        p.oscInterval = (int) v[6]; p.subInterval = (int) v[7]; p.fmMode = (int) v[8]; p.rate = v[9]; p.depth = v[10];
        p.input = 0;   // guitar
        p.trackComp = true;
        p.floor = true;
    }
    void process (float* io, int n, const Ctx&) override
    {
        std::copy (io, io + n, dryBuf.begin());
        std::copy (io, io + n, right.begin());
        eng.process (io, right.data(), n, p);
        for (int i = 0; i < n; ++i) io[i] = io[i] * 1.6f + dryBuf[(size_t) i] * dry;
    }
private:
    float dry = 0.5f;
    bit::BitrotEngine eng;
    bit::EngineParams p;
    std::vector<float> right, dryBuf;
};

// ---------------------------------------------------------------------------------------
// Gloss pad: Keystone's lush pad that follows whole notes
// ---------------------------------------------------------------------------------------
inline const BlockDef& glossDef()
{
    static const BlockDef d { "gloss", "Gloss pad", Category::Weird, Flow::Tail,
        "A lush pad that follows your notes", "Keystone's Gloss",
        { { "voice", "Voice", 0, 2, 0, "", PKind::Choice, "Warm|Hollow|Soft" },
          { "plays", "Plays", 0, 5, 1, "", PKind::Choice, "Octave up|Octave and fifth|Open sus2|Unison|Fifth up|Two octaves" },
          { "swell", "Swell", 20, 4000, 700, "ms", PKind::Flip, "", true },
          { "level", "Level", 0, 1, 0.3f, "%" },
          { "bright", "Brightness", 200, 8000, 1800, "Hz", PKind::Flip, "", true, false },
          { "spread", "Spread", 0, 1, 0.5f, "%", PKind::Flip, "", false, false },
          { "ring", "When you stop", 0, 1, 0, "", PKind::Choice, "Fades away|Rings on", false, false } },
        2.5f, false, false, 8.0f, 3 };
    return d;
}

class GlossBlock final : public Block
{
public:
    GlossBlock() : Block (glossDef()) {}
    void prepare (float s, int mb) override { v = keystoneDefaults(); g.prepare (s); out.assign ((size_t) mb, 0.0f); }
    void reset() override { g.reset(); }
    void update (const float* p) override
    {
        v[(size_t) P::GlossOn] = 1;
        v[(size_t) P::GlossVoice] = p[0]; v[(size_t) P::GlossPlays] = p[1]; v[(size_t) P::GlossSwell] = p[2];
        v[(size_t) P::GlossLevel] = p[3]; v[(size_t) P::GlossBright] = p[4]; v[(size_t) P::GlossSpread] = p[5]; v[(size_t) P::GlossRing] = p[6];
        g.update (v);
    }
    void process (float* io, int n, const Ctx&) override
    {
        g.process (io, out.data(), n);
        for (int i = 0; i < n; ++i) io[i] = out[(size_t) i];
    }
private:
    Vals v {};
    Gloss g;
    std::vector<float> out;
};

// ---------------------------------------------------------------------------------------
// Freeze: hold a chord for as long as you like. Three windowed grains read a captured
// moment at staggered points and lengths, through a little diffusion, so the sustain is
// endless and never clicks or loops audibly. Works from footswitch D (Hold) or its toggle.
// ---------------------------------------------------------------------------------------
inline const BlockDef& freezeDef()
{
    static const BlockDef d { "freeze", "Freeze", Category::Weird, Flow::Tail,
        "Hold a chord forever (hold D)", "EHX Freeze and Superego",
        { { "level", "Level", 0, 1, 0.7f, "%" },
          { "fadein", "Fade in", 0.02f, 3, 0.25f, "s", PKind::Flip, "", true },
          { "fadeout", "Fade out", 0.05f, 8, 1.5f, "s", PKind::Flip, "", true },
          { "latch", "Latch", 0, 1, 0, "", PKind::Toggle } },
        0.6f, false, false, 8.0f, 2 };
    return d;
}

class Freeze final : public Block
{
public:
    Freeze() : Block (freezeDef()) {}
    void prepare (float s, int) override
    {
        sr = s;
        hist.prepare ((int) (1.0f * sr));
        len = (int) (0.45f * sr);
        buf.assign ((size_t) len, 0.0f);
        for (int k = 0; k < 3; ++k) ap[(size_t) k].prepare ((int) (0.03f * sr));
        reset();
    }
    void reset() override { hist.reset(); std::fill (buf.begin(), buf.end(), 0.0f); for (auto& a : ap) a.reset(); g = 0; on = false; std::fill (std::begin (ph), std::end (ph), 0.0f); }
    void update (const float* v) override { level = v[0]; fin = v[1]; fout = v[2]; latch = v[3] > 0.5f; }
    void process (float* io, int n, const Ctx& c) override
    {
        const bool want = c.hold || latch;
        if (want && ! on)
        {
            // capture the last moment (the input history keeps listening even while frozen)
            for (int i = 0; i < len; ++i) buf[(size_t) i] = hist.at (len - i);
            ph[0] = 0.0f; ph[1] = 0.37f; ph[2] = 0.71f;
        }
        on = want;
        const float up = 1.0f - std::exp (-1.0f / (fin * sr)), dn = 1.0f - std::exp (-1.0f / (fout * sr));
        static const float rate[] = { 1.0f / 0.41f, 1.0f / 0.37f, 1.0f / 0.43f };
        static const float dl[] = { 7.3f, 11.1f, 17.9f };
        for (int i = 0; i < n; ++i)
        {
            hist.push (io[i]);
            g += ((on ? 1.0f : 0.0f) - g) * (on ? up : dn);
            float y = 0;
            if (g > 1e-5f)
                for (int k = 0; k < 3; ++k)
                {
                    ph[k] += rate[k] / sr * 0.85f;
                    if (ph[k] >= 1.0f) ph[k] -= 1.0f;
                    const float pos = ph[k] * (float) (len - 2);
                    const int ip = (int) pos;
                    const float f = pos - (float) ip;
                    const float s = buf[(size_t) ip] + (buf[(size_t) ip + 1] - buf[(size_t) ip]) * f;
                    const float w = std::sin (kPi * ph[k]);
                    // a short allpass per grain smears the phase so the grains never comb
                    const float d = ap[(size_t) k].at ((int) (dl[k] * 0.001f * sr));
                    const float x = s * w * w;
                    const float o = -0.5f * x + d;
                    ap[(size_t) k].push (x + 0.5f * o);
                    y += o;
                }
            io[i] = y * g * level * 0.9f;
        }
    }
private:
    float sr = 48000, level = 0.7f, fin = 0.25f, fout = 1.5f, g = 0;
    float ph[3] {};
    bool on = false, latch = false;
    int len = 1;
    Delay hist;
    std::vector<float> buf;
    std::array<Delay, 3> ap;
};
} // namespace ks::kon
