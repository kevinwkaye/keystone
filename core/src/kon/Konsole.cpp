#include "Konsole.h"
#include "KalPedals.h"

#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>

namespace ks::kon
{
namespace
{
double nowSec() { return std::chrono::duration<double> (std::chrono::steady_clock::now().time_since_epoch()).count(); }
uint32_t hashSeed (const std::string& s)
{
    uint32_t h = 2166136261u;
    for (char c : s) { h ^= (uint8_t) c; h *= 16777619u; }
    return h ? h : 1;
}
} // namespace

// ---------------------------------------------------------------------------------------
// One block in the grid with everything around it: its controls (gliding to scene
// values), movement, expression, on and off (click-free, tails ring out), sleep, and the
// CPU it really costs.
// ---------------------------------------------------------------------------------------
struct Konsole::Slot
{
    std::string uid, type;
    const BlockDef* def = nullptr;
    std::unique_ptr<Block> blk;
    int section = Pre;
    int np = 0;
    uint32_t seed = 1;

    // control thread writes, audio thread reads
    std::array<std::atomic<float>, kMaxParams> target {}, glide {};
    std::atomic<uint32_t> seq { 1 };
    std::atomic<bool> onWant { true };
    std::atomic<float> offAfter { 0 };
    std::atomic<uint32_t> onSeq { 1 };
    std::array<std::atomic<int>, kMaxParams> mKind {}, mShape {}, mMode {};
    std::array<std::atomic<float>, kMaxParams> mA {}, mB {}, mBars {};
    std::atomic<uint32_t> mSeq { 1 };
    std::atomic<int> exprIdx { -1 };
    std::atomic<float> exprLo { 0 }, exprHi { 1 };
    // audio thread writes, anyone reads
    std::atomic<float> cost { 0 };
    std::atomic<bool> asleepNow { true }, onNow { false };

    // audio thread only
    float cur[kMaxParams] {}, stepv[kMaxParams] {}, sent[kMaxParams] {};
    int remain[kMaxParams] {};
    uint32_t seen = 0, onSeen = 0, mvSeen = 0, epochSeen = 0;
    bool fresh = true, want = true, asleep = true;
    int64_t offCount = -1, quiet = 0;
    Smoothed gain;
    Move mv[kMaxParams];
    double rampStart = 0;
    float playS[kMaxParams] {};
    std::vector<float> dry, wet;
    float costEma = 0;

    void prepare (double sr, int maxBlock)
    {
        blk->prepare ((float) sr, maxBlock);
        dry.assign ((size_t) maxBlock, 0.0f);
        wet.assign ((size_t) maxBlock, 0.0f);
        gain.setTime (def->flow == Flow::Insert ? 0.004f : 0.006f, (float) sr);   // about 15 to 20 ms to land
    }
};

struct Konsole::Graph
{
    uint64_t gen = 0;
    std::vector<Slot*> sec[4];
    int alignA = 0, alignB = 0;   // extra delay on each lane so both arrive together
    bool lanes = false;           // either lane has a block: otherwise one straight path
};

struct Konsole::Audio
{
    std::vector<float> a, b, tmp, key;
    LR4 split;
    float splitHzNow = -1;
    Delay alignA, alignB;
    Smoothed inG, outG, flip, mute, exprS;
    float blendNow = 0.5f, blendStep = 0;
    int blendRemain = 0;
    float blendSeenTarget = -1;
    DcBlock dc;
    // output limiter: instant attack, soft knee, 120 ms release, ceiling -0.5 dBFS
    float limEnv = 1.0f, limRel = 0;
    // playing level
    EnvFollow env;
    float avg = 0.05f;
    double beat = 0;
    float pkA = 0, pkB = 0;
    ks::Looper looper;
    std::vector<float> loopOut;
};

Konsole::Konsole() : au (std::make_unique<Audio>()) {}

Konsole::~Konsole()
{
    delete pending.exchange (nullptr);
    delete retired.exchange (nullptr);
    delete current;
}

void Konsole::prepare (double sampleRate, int maxBlock_)
{
    std::lock_guard<std::mutex> l (ctl);
    sr = sampleRate;
    maxBlock = std::max (16, maxBlock_);
    auto& d = *au;
    d.a.assign ((size_t) maxBlock, 0.0f);
    d.b.assign ((size_t) maxBlock, 0.0f);
    d.tmp.assign ((size_t) maxBlock, 0.0f);
    d.key.assign ((size_t) maxBlock, 0.0f);
    d.loopOut.assign ((size_t) maxBlock, 0.0f);
    d.looper.prepare ((float) sr);
    d.alignA.prepare ((int) (sr * 0.1));
    d.alignB.prepare ((int) (sr * 0.1));
    d.inG.setTime (0.02f, (float) sr); d.inG.reset (dbToGain (inDb.load()));
    d.outG.setTime (0.02f, (float) sr); d.outG.reset (dbToGain (outDb.load()));
    d.flip.setTime (0.01f, (float) sr); d.flip.reset (flipB.load() ? -1.0f : 1.0f);
    d.mute.setTime (0.01f, (float) sr); d.mute.reset (1.0f);
    d.exprS.setTime (0.015f, (float) sr); d.exprS.reset (0.5f);
    d.dc.prepare ((float) sr);
    d.limRel = onePoleCoef (0.12f, (float) sr);
    d.env.set (0.003f, 0.25f, (float) sr);
    for (auto& [uid, s] : slots) s->prepare (sr, maxBlock);
    reset();
}

void Konsole::setPedalHost (int slot, PedalHost* h) { if (slot >= 0 && slot < kMaxPedals) pedalHosts[(size_t) slot].store (h); }

void Konsole::loop (int cmd) { au->looper.request (cmd); }
void Konsole::setLoop (const LoopSettings& l)
{
    loopRec.store (l.records); loopCatch.store (l.catchBars); loopSpeed.store (l.speed); loopFree.store (l.freeSpeed);
    loopD.store (l.dDoes); loopWear.store (l.wear); loopDrop.store (l.dropper); loopScr.store (l.scramble);
    loopLvl.store (l.levelDb); loopAdd.store (l.additive); loopMelt.store (l.pedalMelts);
}
LoopInfo Konsole::loopInfo() const
{
    const auto& l = au->looper;
    return { l.stateNow_(), l.lengthSeconds(), l.position(), l.layers(), l.effectOn(), l.changes() };
}
bool Konsole::loopCopy (std::vector<float>& out) const { return au->looper.copyOut (out); }
void Konsole::loopLoad (const std::vector<float>& audio) { au->looper.load (audio); }

void Konsole::reset()
{
    auto& d = *au;
    d.split.reset();
    d.alignA.reset();
    d.alignB.reset();
    d.dc.reset();
    d.limEnv = 1.0f;
    d.env.reset();
    if (current) for (auto& sec : current->sec) for (auto* s : sec) { s->blk->reset(); s->asleep = true; }
}

// ---------------------------------------------------------------------------------------
// control thread
// ---------------------------------------------------------------------------------------
void Konsole::offer (Graph* g)
{
    // the audio thread takes it on its next block; a graph it never saw is simply replaced
    if (Graph* old = pending.exchange (g)) delete old;
}

void Konsole::collect()
{
    delete retired.exchange (nullptr);
    const uint64_t applied = appliedGen.load();
    for (auto it = doomed.begin(); it != doomed.end();)
    {
        if (it->first <= applied) it = doomed.erase (it);
        else ++it;
    }
}

void Konsole::idle()
{
    std::lock_guard<std::mutex> l (ctl);
    collect();
    for (auto& [uid, s] : slots) s->blk->idle();
    for (auto& [g, s] : doomed) s->blk->idle();
}

void Konsole::apply (const RigSpec& spec)
{
    std::lock_guard<std::mutex> l (ctl);
    collect();
    const uint64_t g = ++gen;
    std::map<std::string, std::unique_ptr<Slot>> next;
    auto* graph = new Graph();
    graph->gen = g;
    int pedalSlot = 0;
    for (const auto& b : spec.blocks)
    {
        const BlockDef* def = findDef (b.type);
        if (def == nullptr || b.uid.empty() || next.count (b.uid)) continue;
        std::unique_ptr<Slot> s;
        auto it = slots.find (b.uid);
        if (it != slots.end() && it->second->type == b.type) { s = std::move (it->second); slots.erase (it); }
        else
        {
            s = std::make_unique<Slot>();
            s->uid = b.uid; s->type = b.type; s->def = def;
            s->blk = makeBlock (b.type);
            s->np = std::min ((int) def->params.size(), kMaxParams);
            s->seed = hashSeed (b.uid + b.type);
            s->prepare (sr, maxBlock);
        }
        s->section = std::clamp (b.section, 0, 3);
        if (auto* kb = dynamic_cast<KalBlock*> (s->blk.get()))
        {
            kb->setHost (pedalSlot < kMaxPedals ? pedalHosts[(size_t) pedalSlot].load() : nullptr);
            ++pedalSlot;
        }
        for (int i = 0; i < s->np; ++i)
        {
            const auto& p = def->params[(size_t) i];
            s->target[(size_t) i].store (clampf (b.v[(size_t) i], p.min, p.max));
            s->glide[(size_t) i].store (0);
            const Move& m = b.moves[(size_t) i];
            s->mKind[(size_t) i].store (m.kind); s->mA[(size_t) i].store (m.a); s->mB[(size_t) i].store (m.b);
            s->mBars[(size_t) i].store (m.bars); s->mShape[(size_t) i].store (m.shape); s->mMode[(size_t) i].store (m.mode);
        }
        s->exprIdx.store (b.uid == spec.exprUid && ! spec.exprBlend ? spec.exprParam : -1);
        s->exprLo.store (spec.exprLo); s->exprHi.store (spec.exprHi);
        s->seq.fetch_add (1);
        s->mSeq.fetch_add (1);
        s->onWant.store (b.on); s->offAfter.store (0); s->onSeq.fetch_add (1);
        graph->sec[s->section].push_back (s.get());
        next[b.uid] = std::move (s);
    }
    for (auto& [uid, s] : slots) doomed.emplace_back (g, std::move (s));
    slots = std::move (next);

    int latA = 0, latB = 0;
    for (auto* s : graph->sec[LaneA]) latA += s->blk->latency();
    for (auto* s : graph->sec[LaneB]) latB += s->blk->latency();
    graph->alignA = std::max (0, latB - latA);
    graph->alignB = std::max (0, latA - latB);
    graph->lanes = ! graph->sec[LaneA].empty() || ! graph->sec[LaneB].empty();

    splitMode.store (std::clamp (spec.splitMode, 0, 2));
    splitHz.store (clampf (spec.splitHz, 80.0f, 2000.0f));
    flipB.store (spec.flipB);
    blendTarget.store (clampf (spec.blend, 0.0f, 1.0f)); blendGlide.store (0);
    exprBlend.store (spec.exprBlend);
    inDb.store (spec.inputDb); outDb.store (spec.outputDb);
    moveEpoch.fetch_add (1);
    offer (graph);
}

void Konsole::setValue (const std::string& uid, int param, float value, float glideSec)
{
    std::lock_guard<std::mutex> l (ctl);
    auto it = slots.find (uid);
    if (it == slots.end() || param < 0 || param >= it->second->np) return;
    auto& s = *it->second;
    const auto& p = s.def->params[(size_t) param];
    s.target[(size_t) param].store (clampf (value, p.min, p.max));
    s.glide[(size_t) param].store (std::max (0.0f, glideSec));
    s.seq.fetch_add (1);
}

void Konsole::setOn (const std::string& uid, bool on, float afterSec)
{
    std::lock_guard<std::mutex> l (ctl);
    auto it = slots.find (uid);
    if (it == slots.end()) return;
    it->second->onWant.store (on);
    it->second->offAfter.store (on ? 0.0f : std::max (0.0f, afterSec));
    it->second->onSeq.fetch_add (1);
}

void Konsole::setMove (const std::string& uid, int param, const Move& m)
{
    std::lock_guard<std::mutex> l (ctl);
    auto it = slots.find (uid);
    if (it == slots.end() || param < 0 || param >= it->second->np) return;
    auto& s = *it->second;
    const auto i = (size_t) param;
    s.mKind[i].store (m.kind); s.mA[i].store (m.a); s.mB[i].store (m.b); s.mBars[i].store (std::max (0.25f, m.bars));
    s.mShape[i].store (m.shape); s.mMode[i].store (m.mode);
    s.mSeq.fetch_add (1);
}

void Konsole::restartMoves() { moveEpoch.fetch_add (1); }

void Konsole::setSplit (int mode, float hz, bool flip)
{
    splitMode.store (std::clamp (mode, 0, 2));
    splitHz.store (clampf (hz, 80.0f, 2000.0f));
    flipB.store (flip);
}

void Konsole::setBlend (float laneA, float glideSec) { blendGlide.store (std::max (0.0f, glideSec)); blendTarget.store (clampf (laneA, 0.0f, 1.0f)); }

void Konsole::setExpression (bool blend, const std::string& uid, int param, float lo, float hi)
{
    std::lock_guard<std::mutex> l (ctl);
    exprBlend.store (blend);
    for (auto& [u, s] : slots)
    {
        s->exprIdx.store (! blend && u == uid ? param : -1);
        s->exprLo.store (lo); s->exprHi.store (hi);
    }
}

void Konsole::setLevels (float inputDb, float outputDb) { inDb.store (clampf (inputDb, -24.0f, 24.0f)); outDb.store (clampf (outputDb, -40.0f, 12.0f)); }
void Konsole::setTempo (double bpm) { bpmNow.store (std::clamp (bpm, 30.0, 300.0)); }
void Konsole::resetBeat() { beatReset.store (true); }

void Konsole::setExpr (float pos01)
{
    const float prev = exprPos.exchange (clampf (pos01, 0.0f, 1.0f));
    if (std::fabs (prev - pos01) > 0.004f) exprMovedAt.store (nowSec());
}

Block* Konsole::block (const std::string& uid)
{
    std::lock_guard<std::mutex> l (ctl);
    auto it = slots.find (uid);
    return it == slots.end() ? nullptr : it->second->blk.get();
}

std::vector<BlockCost> Konsole::costs() const
{
    auto& self = const_cast<Konsole&> (*this);
    std::lock_guard<std::mutex> l (self.ctl);
    std::vector<BlockCost> out;
    for (const auto& [uid, s] : slots)
        out.push_back ({ uid, s->type, s->cost.load(), s->onNow.load(), s->asleepNow.load() });
    return out;
}

float Konsole::totalCost() const
{
    float t = 0;
    for (const auto& c : costs()) if (! c.asleep) t += c.pct;
    return t;
}

// ---------------------------------------------------------------------------------------
// audio thread
// ---------------------------------------------------------------------------------------
namespace
{
float rampShape (float p, int shape)
{
    p = clampf (p, 0.0f, 1.0f);
    if (shape == 1) return smoothstep (p);   // swell
    if (shape == 2) return p * p * p;        // late rush
    return p;
}

void runSlot (Konsole::Slot& s, float* io, int n, const Ctx& c0, uint32_t epoch, float playLevel, double sr)
{
    // ---- controls: scene glides ----
    const uint32_t sq = s.seq.load (std::memory_order_acquire);
    if (sq != s.seen)
    {
        s.seen = sq;
        for (int i = 0; i < s.np; ++i)
        {
            const float t = s.target[(size_t) i].load (std::memory_order_relaxed);
            const float gl = s.glide[(size_t) i].load (std::memory_order_relaxed);
            const bool continuous = s.def->params[(size_t) i].kind == PKind::Flip;
            if (s.fresh || gl <= 0.0f || ! continuous) { s.cur[i] = t; s.remain[i] = 0; }
            else
            {
                s.remain[i] = std::max (1, (int) (gl * sr));
                s.stepv[i] = (t - s.cur[i]) / (float) s.remain[i];
            }
        }
    }
    for (int i = 0; i < s.np; ++i)
        if (s.remain[i] > 0)
        {
            const int k = std::min (n, s.remain[i]);
            s.cur[i] += s.stepv[i] * (float) k;
            s.remain[i] -= k;
            if (s.remain[i] <= 0) s.cur[i] = s.target[(size_t) i].load (std::memory_order_relaxed);
        }

    // ---- movement and the expression pedal ----
    const uint32_t ms = s.mSeq.load (std::memory_order_acquire);
    if (ms != s.mvSeen)
    {
        s.mvSeen = ms;
        for (int i = 0; i < s.np; ++i)
        {
            Move& m = s.mv[i];
            m.kind = s.mKind[(size_t) i].load(); m.a = s.mA[(size_t) i].load(); m.b = s.mB[(size_t) i].load();
            m.bars = std::max (0.25f, s.mBars[(size_t) i].load()); m.shape = s.mShape[(size_t) i].load(); m.mode = s.mMode[(size_t) i].load();
        }
        s.rampStart = c0.beat;
    }
    if (epoch != s.epochSeen) { s.epochSeen = epoch; s.rampStart = c0.beat; }

    float v[kMaxParams];
    const int ex = s.exprIdx.load (std::memory_order_relaxed);
    for (int i = 0; i < s.np; ++i)
    {
        const auto& p = s.def->params[(size_t) i];
        float x = s.cur[i];
        const Move& m = s.mv[i];
        if (m.kind == 1)
        {
            const double beats = std::max (0.25, (double) m.bars * 4.0);
            double ph = (c0.beat - s.rampStart) / beats;
            if (m.mode == 1) ph -= std::floor (ph);
            else if (m.mode == 2) { ph = std::fmod (ph, 2.0); if (ph > 1.0) ph = 2.0 - ph; }
            x = m.a + (m.b - m.a) * rampShape ((float) ph, m.shape);
        }
        else if (m.kind == 2)
        {
            const double beats = std::max (0.25, (double) m.bars * 4.0);
            double ph = c0.beat / beats;
            ph -= std::floor (ph);
            Lfo l; l.phase = ph;
            const float w = l.shape ((Wave) std::clamp (m.shape, 0, 4));
            x = m.a + (m.b - m.a) * (0.5f + 0.5f * w);
        }
        else if (m.kind == 3)
        {
            static const float secs[] = { 0.02f, 0.2f, 1.5f };
            const float k = std::exp (-(float) n / (secs[std::clamp (m.mode, 0, 2)] * (float) sr));
            const float norm = clampf ((playLevel - 0.3f) / 1.3f, 0.0f, 1.0f);
            s.playS[i] = norm + (s.playS[i] - norm) * k;
            x = m.a + (m.b - m.a) * s.playS[i];
        }
        if (i == ex && c0.expr >= 0.0f)
        {
            const float lo = s.exprLo.load (std::memory_order_relaxed), hi = s.exprHi.load (std::memory_order_relaxed);
            const float t = lo + (hi - lo) * c0.expr;
            x = p.log && p.min > 0 ? p.min * std::pow (p.max / p.min, t) : p.min + (p.max - p.min) * t;
        }
        v[i] = clampf (x, p.min, p.max);
    }
    bool changed = s.fresh;
    for (int i = 0; i < s.np && ! changed; ++i) changed = std::fabs (v[i] - s.sent[i]) > 1.0e-6f * (1.0f + std::fabs (v[i]));
    if (changed) { s.blk->update (v); std::memcpy (s.sent, v, sizeof (float) * (size_t) s.np); }
    s.fresh = false;

    // ---- on and off ----
    const uint32_t os = s.onSeq.load (std::memory_order_acquire);
    if (os != s.onSeen)
    {
        s.onSeen = os;
        const bool w = s.onWant.load();
        const float after = s.offAfter.load();
        if (w) { s.want = true; s.offCount = -1; }
        else if (after > 0.0f) s.offCount = (int64_t) (after * sr);
        else { s.want = false; s.offCount = -1; }
    }
    if (s.offCount >= 0) { s.offCount -= n; if (s.offCount < 0) s.want = false; }
    s.gain.set (s.want ? 1.0f : 0.0f);
    s.onNow.store (s.want, std::memory_order_relaxed);

    Ctx c = c0;
    c.seed = s.seed;
    const auto t0 = std::chrono::steady_clock::now();
    bool ran = false;
    if (s.def->flow == Flow::Insert)
    {
        if (! s.want && s.gain.current() < 1.0e-4f) { s.gain.reset (0.0f); s.asleep = true; }
        else
        {
            if (s.asleep) { s.blk->reset(); s.asleep = false; }
            ran = true;
            if (s.want && s.gain.current() > 0.9999f && s.gain.target >= 1.0f)
            {
                s.gain.reset (1.0f);
                s.blk->process (io, n, c);
            }
            else
            {
                std::memcpy (s.dry.data(), io, sizeof (float) * (size_t) n);
                s.blk->process (io, n, c);
                for (int i = 0; i < n; ++i) { const float g = s.gain.next(); io[i] = s.dry[(size_t) i] + (io[i] - s.dry[(size_t) i]) * g; }
            }
        }
    }
    else
    {
        if (s.want && s.asleep) { s.blk->reset(); s.asleep = false; s.quiet = 0; }
        if (! s.asleep)
        {
            ran = true;
            for (int i = 0; i < n; ++i) s.wet[(size_t) i] = io[i] * s.gain.next();
            s.blk->process (s.wet.data(), n, c);
            float pk = 0;
            for (int i = 0; i < n; ++i) { io[i] += s.wet[(size_t) i]; pk = std::max (pk, std::fabs (s.wet[(size_t) i])); }
            const bool silentIn = ! s.want && s.gain.current() < 1.0e-5f;
            s.quiet = silentIn && pk < 3.0e-6f ? s.quiet + n : 0;
            if (s.quiet > (int64_t) ((s.def->tailSec + 0.3f) * sr) || (silentIn && s.quiet > (int64_t) (0.5 * sr) && c.hold == false && s.def->tailSec <= 0))
            { s.asleep = true; s.gain.reset (0.0f); }
        }
    }
    s.asleepNow.store (s.asleep, std::memory_order_relaxed);
    if (ran)
    {
        const double ns = (double) std::chrono::duration_cast<std::chrono::nanoseconds> (std::chrono::steady_clock::now() - t0).count();
        const float pct = (float) (100.0 * ns / ((double) n / sr * 1.0e9));
        s.costEma += (pct - s.costEma) * (s.costEma == 0 ? 1.0f : 0.02f);
        s.cost.store (s.costEma, std::memory_order_relaxed);
    }
}
} // namespace

void Konsole::process (const float* in, float* out, int numSamples)
{
    // take a new layout if one is waiting (and the last one has been collected)
    if (retired.load (std::memory_order_acquire) == nullptr)
        if (Graph* g = pending.exchange (nullptr, std::memory_order_acq_rel))
        {
            retired.store (current, std::memory_order_release);
            current = g;
            appliedGen.store (g->gen, std::memory_order_release);
        }
    auto& d = *au;
    const ScopedFlushDenormals nd;
    const Graph* g = current;
    if (beatReset.exchange (false)) d.beat = 0;
    const uint32_t epoch = moveEpoch.load (std::memory_order_relaxed);
    int done = 0;
    // the looper hears the signal and adds its loop on top
    auto runLoop = [&] (float* sig, int n, const Ctx& c)
    {
        ks::Looper::Settings ls;
        ls.bpm = (float) c.bpm;
        ls.catchBars = loopCatch.load (std::memory_order_relaxed);
        ls.speed = loopSpeed.load (std::memory_order_relaxed);
        ls.freeSpeed = loopFree.load (std::memory_order_relaxed);
        ls.dDoes = loopD.load (std::memory_order_relaxed);
        ls.wear = loopWear.load (std::memory_order_relaxed);
        ls.dropper = loopDrop.load (std::memory_order_relaxed);
        ls.scramble = loopScr.load (std::memory_order_relaxed);
        ls.levelDb = loopLvl.load (std::memory_order_relaxed);
        ls.additive = loopAdd.load (std::memory_order_relaxed);
        ls.meltOn = loopMelt.load (std::memory_order_relaxed) && c.expr >= 0.0f;
        ls.melt = std::max (0.0f, c.expr);
        float* lo = d.loopOut.data();
        std::fill (lo, lo + n, 0.0f);
        d.looper.process (sig, lo, n, ls);
        for (int i = 0; i < n; ++i) sig[i] += lo[i];
    };

    while (done < numSamples)
    {
        const int n = std::min (maxBlock, numSamples - done);
        const float* x = in + done;
        float* y = out + done;
        done += n;

        Ctx c;
        c.sr = (float) sr;
        c.bpm = bpmNow.load (std::memory_order_relaxed);
        c.beat = d.beat;
        const float ep = exprPos.load (std::memory_order_relaxed);
        c.expr = ep;
        c.exprMoving = nowSec() - exprMovedAt.load (std::memory_order_relaxed) < 0.5;
        c.hold = holdOn.load (std::memory_order_relaxed);
        d.beat += (double) n * c.bpm / 60.0 / sr;

        // in, and how hard you're playing
        d.inG.set (dbToGain (inDb.load (std::memory_order_relaxed)));
        float* a = d.a.data();
        float* b = d.b.data();
        float envPk = 0;
        for (int i = 0; i < n; ++i)
        {
            a[i] = d.dc.process (x[i]) * d.inG.next();
            d.key[(size_t) i] = a[i];
            envPk = std::max (envPk, d.env.process (a[i]));
        }
        if (envPk > 0.003f) d.avg += (envPk - d.avg) * (float) n / (float) (2.0 * sr);
        c.playLevel = envPk / std::max (0.003f, d.avg);
        c.key = d.key.data();

        if (g != nullptr)
        {
            for (auto* s : g->sec[Pre]) runSlot (*s, a, n, c, epoch, c.playLevel, sr);

            // blend, gliding when a scene asks
            const float bt = exprBlend.load (std::memory_order_relaxed) && ep >= 0.0f ? ep : blendTarget.load (std::memory_order_relaxed);
            if (bt != d.blendSeenTarget)
            {
                d.blendSeenTarget = bt;
                const float gl = exprBlend.load() && ep >= 0.0f ? 0.015f : blendGlide.load();
                d.blendRemain = std::max (1, (int) (std::max (0.01f, gl) * sr));
                d.blendStep = (bt - d.blendNow) / (float) d.blendRemain;
            }

            if (g->lanes)
            {
                const int mode = splitMode.load (std::memory_order_relaxed);
                const float hz = splitHz.load (std::memory_order_relaxed);
                if (hz != d.splitHzNow) { d.split.set (hz, (float) sr); d.splitHzNow = hz; }
                for (int i = 0; i < n; ++i)
                {
                    float lo, hi;
                    d.split.split (a[i], lo, hi);   // runs always, so switching modes never clicks the filter state
                    if (mode == 0) b[i] = a[i];
                    else if (mode == 1) { b[i] = lo; a[i] = hi; }
                    else { b[i] = hi; a[i] = lo; }
                }
                for (auto* s : g->sec[LaneA]) runSlot (*s, a, n, c, epoch, c.playLevel, sr);
                for (auto* s : g->sec[LaneB]) runSlot (*s, b, n, c, epoch, c.playLevel, sr);
                d.flip.set (flipB.load (std::memory_order_relaxed) ? -1.0f : 1.0f);
                float pkA = 0, pkB = 0;
                for (int i = 0; i < n; ++i)
                {
                    d.alignA.push (a[i]);
                    d.alignB.push (b[i]);
                    const float la = g->alignA > 0 ? d.alignA.at (g->alignA) : a[i];
                    const float lb = (g->alignB > 0 ? d.alignB.at (g->alignB) : b[i]) * d.flip.next();
                    if (d.blendRemain > 0) { d.blendNow += d.blendStep; --d.blendRemain; }
                    const float bl = clampf (d.blendNow, 0.0f, 1.0f);
                    float ga, gb;
                    if (mode == 0) { ga = std::sqrt (bl); gb = std::sqrt (1.0f - bl); }   // equal power: two different sounds
                    else { ga = std::min (1.0f, 2.0f * bl); gb = std::min (1.0f, 2.0f * (1.0f - bl)); }   // balance: the crossover sums flat at 50
                    a[i] = la * ga + lb * gb;
                    pkA = std::max (pkA, std::fabs (la));
                    pkB = std::max (pkB, std::fabs (lb));
                }
                d.pkA = std::max (pkA, d.pkA * 0.9f);
                d.pkB = std::max (pkB, d.pkB * 0.9f);
                peakA.store (d.pkA, std::memory_order_relaxed);
                peakB.store (d.pkB, std::memory_order_relaxed);
            }
            else
            {
                if (d.blendRemain > 0) { const int k = std::min (n, d.blendRemain); d.blendNow += d.blendStep * (float) k; d.blendRemain -= k; }
            }
            blendShown.store (d.blendNow, std::memory_order_relaxed);

            if (loopRec.load (std::memory_order_relaxed) == 1) runLoop (a, n, c);   // before the Post blocks: they shape the loop too
            for (auto* s : g->sec[Post]) runSlot (*s, a, n, c, epoch, c.playLevel, sr);
            if (loopRec.load (std::memory_order_relaxed) == 0) runLoop (a, n, c);   // what you hear
        }
        else runLoop (a, n, c);

        // out: level, a soft safety limiter, the tuner's mute
        d.outG.set (dbToGain (outDb.load (std::memory_order_relaxed)));
        d.mute.set (muteOn.load (std::memory_order_relaxed) ? 0.0f : 1.0f);
        const float ceil = 0.944f;   // -0.5 dBFS
        for (int i = 0; i < n; ++i)
        {
            float s = a[i] * d.outG.next();
            if (! std::isfinite (s)) s = 0.0f;
            const float pk = std::fabs (s);
            const float want = pk > ceil ? ceil / pk : 1.0f;
            d.limEnv = want < d.limEnv ? want : want + (d.limEnv - want) * d.limRel;
            s *= d.limEnv;
            s = std::fabs (s) > 0.9f ? std::copysign (0.9f + 0.1f * fastTanh ((std::fabs (s) - 0.9f) * 10.0f), s) : s;
            y[i] = s * d.mute.next();
        }
    }
}
} // namespace ks::kon
