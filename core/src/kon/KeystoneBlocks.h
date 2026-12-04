#pragma once
// Konsole (0.7.2): Keystone's own delay and reverb as blocks. They're the very engines the
// band rig runs (the TimeLine-style delay with its twelve machines, the BigSky-style reverb
// with its twelve spaces), fed a guitar instead of a bass. Both hand back only the wet, the
// way every Konsole tail block does, so Konsole keeps the dry and lets the tails ring out.
#include "Block.h"
#include "Weird.h"   // keystoneDefaults()
#include "../Delay.h"
#include "../Reverb.h"

namespace ks::kon
{
// ---------------------------------------------------------------------------------------
// Keystone delay
// ---------------------------------------------------------------------------------------
inline const BlockDef& ksDelayDef()
{
    static const BlockDef d { "ksdelay", "Keystone delay", Category::Delay, Flow::Tail,
        "Keystone's own delay: twelve machines in one", "Strymon TimeLine",
        { { "type", "Type", 0, 11, 0, "", PKind::Choice, "Digital|Bucket|Tape|Dual|Pattern|Reverse|Ice|Swell|Trem|Filter|Lo-fi|Galaxy" },
          { "sync", "Time", 0, 8, 2, "", PKind::Choice, "Free|1/4|1/8.|1/8|1/2|1/4.|1/4T|1/8T|1/16" },
          { "time", "Free time", 40, 1500, 420, "ms", PKind::Flip, "", true },
          { "feedback", "Repeats", 0, 0.95f, 0.38f, "%" },
          { "mix", "Mix", 0, 1, 0.35f, "%" },
          { "tone", "Filter", 0, 1, 0.3f, "%" },
          { "grit", "Grit", 0, 1, 0.2f, "%", PKind::Flip, "", false, false },
          { "mod", "Mod depth", 0, 1, 0.2f, "%", PKind::Flip, "", false, false },
          { "modspeed", "Mod speed", 0.1f, 8, 0.6f, "Hz", PKind::Flip, "", true, false },
          { "duck", "Duck", 0, 1, 0.3f, "%", PKind::Flip, "", false, false },
          { "lowcut", "Low cut", 20, 500, 140, "Hz", PKind::Flip, "", true, false },
          { "wow", "Wow and flutter", 0, 1, 0.35f, "%", PKind::Flip, "", false, false },
          { "age", "Tape age", 0, 1, 0.4f, "%", PKind::Flip, "", false, false },
          { "pattern", "Pattern", 0, 3, 0, "", PKind::Choice, "Gallop|Triplet|Shuffle|Cascade", false, false },
          { "second", "Second head", 0, 3, 1, "", PKind::Choice, "Half|Two thirds|Three quarters|Dotted", false, false },
          { "ice", "Ice interval", 0, 2, 0, "", PKind::Choice, "Octave|Fifth|Oct + 5th", false, false } },
        2.0f, false, false, 12.0f, 3 };
    return d;
}

class KsDelay final : public Block
{
public:
    KsDelay() : Block (ksDelayDef()) {}
    void prepare (float s, int) override { v = keystoneDefaults(); dl.prepare (s); dirty = true; }
    void reset() override { dl.reset(); dirty = true; }
    void update (const float* p) override
    {
        v[(size_t) P::DlOn] = 1;
        v[(size_t) P::DlType] = p[0]; v[(size_t) P::DlSync] = p[1]; v[(size_t) P::DlTime] = p[2];
        v[(size_t) P::DlFeedback] = p[3]; v[(size_t) P::DlMix] = p[4]; v[(size_t) P::DlTone] = p[5];
        v[(size_t) P::DlGrit] = p[6]; v[(size_t) P::DlMod] = p[7]; v[(size_t) P::DlModSpeed] = p[8];
        v[(size_t) P::DlDuck] = p[9]; v[(size_t) P::DlLowCut] = p[10]; v[(size_t) P::DlWow] = p[11];
        v[(size_t) P::DlTapeAge] = p[12]; v[(size_t) P::DlPattern] = p[13]; v[(size_t) P::DlDualRatio] = p[14];
        v[(size_t) P::DlIceInterval] = p[15];
        dirty = true;
    }
    void process (float* io, int n, const Ctx& c) override
    {
        const float bpm = (float) c.bpm;
        if (dirty || bpm != v[(size_t) P::Tempo] || c.hold != held)
        {
            v[(size_t) P::Tempo] = bpm;
            v[(size_t) P::DlHold] = c.hold ? 1.0f : 0.0f;   // hold D: the repeats go on forever
            held = c.hold;
            dl.update (v, 0.0f, false, false, false);
            dirty = false;
        }
        for (int i = 0; i < n; ++i) io[i] = dl.process (io[i]);
    }
private:
    ks::Delay dl;
    Vals v {};
    bool dirty = true, held = false;
};

// ---------------------------------------------------------------------------------------
// Keystone reverb
// ---------------------------------------------------------------------------------------
inline const BlockDef& ksReverbDef()
{
    static const BlockDef d { "ksreverb", "Keystone reverb", Category::Reverb, Flow::Tail,
        "Keystone's own reverb: twelve spaces in one", "Strymon BigSky",
        { { "type", "Type", 0, 11, 1, "", PKind::Choice, "Room|Hall|Plate|Spring|Chamber|Cloud|Bloom|Chorale|Shimmer|Magneto|Nonlinear|Impulse" },
          { "decay", "Decay", 0.3f, 20, 3.5f, "s", PKind::Flip, "", true },
          { "pre", "Pre-delay", 0, 250, 20, "ms" },
          { "mix", "Mix", 0, 1, 0.3f, "%" },
          { "damp", "Darkness", 0, 1, 0.45f, "%" },
          { "size", "Size", 0, 1, 0.6f, "%" },
          { "lowcut", "Low cut", 20, 500, 150, "Hz", PKind::Flip, "", true, false },
          { "mod", "Mod", 0, 1, 0.3f, "%", PKind::Flip, "", false, false },
          { "diffusion", "Diffusion", 0, 1, 0.7f, "%", PKind::Flip, "", false, false },
          { "shimmer", "Shimmer", 0, 1, 0, "%", PKind::Flip, "", false, false },
          { "interval", "Interval", 0, 2, 0, "", PKind::Choice, "Octave|Fifth|Oct + 5th", false, false },
          { "springs", "Springs", 0, 2, 1, "", PKind::Choice, "One|Two|Three", false, false },
          { "drip", "Drip", 0, 1, 0.5f, "%", PKind::Flip, "", false, false },
          { "swell", "Swell", 0, 2, 0, "s", PKind::Flip, "", false, false },
          { "duck", "Duck", 0, 1, 0.1f, "%", PKind::Flip, "", false, false },
          { "grit", "Grit", 0, 1, 0, "%", PKind::Flip, "", false, false } },
        3.0f, false, false, 25.0f, 3 };
    return d;
}

class KsReverb final : public Block
{
public:
    KsReverb() : Block (ksReverbDef()) {}
    void prepare (float s, int) override { v = keystoneDefaults(); rv.prepare (s); dirty = true; }
    void reset() override { rv.reset(); dirty = true; }
    void update (const float* p) override
    {
        v[(size_t) P::RvOn] = 1;
        v[(size_t) P::RvType] = p[0]; v[(size_t) P::RvDecay] = p[1]; v[(size_t) P::RvPredelay] = p[2];
        v[(size_t) P::RvMix] = p[3]; v[(size_t) P::RvDamp] = p[4]; v[(size_t) P::RvSize] = p[5];
        v[(size_t) P::RvLowCut] = p[6]; v[(size_t) P::RvMod] = p[7]; v[(size_t) P::RvDiffusion] = p[8];
        v[(size_t) P::RvShimmer] = p[9]; v[(size_t) P::RvInterval] = p[10]; v[(size_t) P::RvSprings] = p[11];
        v[(size_t) P::RvTension] = p[12]; v[(size_t) P::RvSwell] = p[13]; v[(size_t) P::RvDuck] = p[14];
        v[(size_t) P::RvGrit] = p[15];
        dirty = true;
    }
    void process (float* io, int n, const Ctx& c) override
    {
        if (dirty || c.hold != held)
        {
            v[(size_t) P::RvFreeze] = c.hold ? 1.0f : 0.0f;   // hold D: the tail freezes
            v[(size_t) P::Tempo] = (float) c.bpm;
            held = c.hold;
            rv.update (v, 0.0f, false, false, false, false);
            dirty = false;
        }
        for (int i = 0; i < n; ++i) io[i] = rv.process (io[i]);
    }
private:
    ks::Reverb rv;
    Vals v {};
    bool dirty = true, held = false;
};
} // namespace ks::kon
