#include "keystone/Engine.h"

#include "Ambient.h"
#include "Delay.h"
#include "Reverb.h"
#include "Analysis.h"
#include "Drive.h"
#include "Drone.h"
#include "Grains.h"
#include "Gloss.h"
#include "Valve.h"
#include "Modules.h"
#include "KuddleEngine.h"
#include "Recorder.h"
#include "Looper.h"
#include "kon/Konsole.h"

#include <chrono>
#include <filesystem>
#include <thread>
#include <cstdio>
#include <cstring>
#include <mutex>

#ifdef KEYSTONE_WITH_NAM
#include "NAM/activations.h"
#include "NAM/get_dsp.h"
#endif

namespace ks
{
// Bitrot on at Level 40%: about as loud as the sound going into it (0.6.19; the synth's own
// energy lands it level at this step). It was +3 dB, which ran loud notes into the output's
// ceiling, so the limiter rode the level (Kevin, rehearsal 2 Dec)
static constexpr float kBitStep = 0.85f;
// Bitrot's level: how long the first playing after switching on takes to land it, and how
// slowly it follows your playing after that
static constexpr float kBitSettleSec = 1.5f, kBitHoldSec = 4.0f;
// Bitrot lands at its level the moment it goes on, rather than starting quiet and swelling up
// over a second or two (0.7.10). It tracks and learns your level all the time, on or off, so the
// match is ready before you stomp; the make-up (which needs to hear it on) learns in tens of
// milliseconds the first time, then holds what it learnt from one switch-on to the next.
static constexpr float kBitWarmSec = 0.12f, kBitWarmTau = 0.015f;
// Dynamics at 100%: the synth's level moves this many dB for each dB you play harder
static constexpr float kBitDynMax = 1.0f;
// Room EQ (0.6.25): one EQ after everything, on every song, for the room you're playing in.
// Low cut (12 dB/octave, off at 20 Hz), Bass shelf at 80 Hz, Mud peak (150 to 500 Hz), Bite
// peak at 1.2 kHz, Top shelf at 5 kHz. Off fades it out over 30 ms, so nothing clicks.
struct RoomEq
{
    Biquad hp, bass, mud, bite, top;
    Smoothed mix;
    float last[6] = { -1, -1, -1, -1, -1, -1 };
    float sr = 48000;
    void prepare (float s) { sr = s; mix.setTime (0.03f, s); mix.reset (0); for (auto& l : last) l = -1; for (auto* b : { &hp, &bass, &mud, &bite, &top }) b->reset(); }
    void update (const Vals& v)
    {
        mix.set (Vb (v, P::RoomOn) ? 1.0f : 0.0f);
        const float now[6] = { V (v, P::RoomLowCut), V (v, P::RoomBass), V (v, P::RoomMud), V (v, P::RoomMudHz), V (v, P::RoomBite), V (v, P::RoomTop) };
        if (std::equal (now, now + 6, last)) return;
        hp.highPass (now[0], 0.707f, sr);
        bass.lowShelf (80.0f, now[1], sr);
        mud.peak (now[3], 1.1f, now[2], sr);
        bite.peak (1200.0f, 0.9f, now[4], sr);
        top.highShelf (5000.0f, now[5], sr);
        std::copy (now, now + 6, last);
    }
    bool active() const { return mix.target > 0.0f || mix.current() > 1.0e-5f; }
    float process (float x)
    {
        const float m = mix.next();
        if (m < 1.0e-5f) return x;
        float y = x;
        if (last[0] > 21.0f) y = hp.process (y);
        y = top.process (bite.process (mud.process (bass.process (y))));
        return x + (y - x) * m;
    }
};

struct Engine::Impl
{
    float sr = 48000;
    int maxBlock = 512;
    Vals v {};

    DcBlock dc;
    LR4 split;
    Biquad subCut1, subCut2;
    float lastSubCut = -1;
    Smoothed wetLevel;
    std::vector<float> fullBuf;
    DelayLine lowAlign;            // lines the low band up with the high band's latency
    LowBand low;
    Drone drone;
    Drive drive;
    CaptureSlot capture;
    Bitrot bitrot;
    Preamp preamp;
    OutputIron iron;
    EnvFilter filter;
    EnvFilter wah;                 // the pedal wah, its own filter so it stacks with the envelope one
    // the wah's level against the whole sound, the way ears weigh it (0.7.10): before and after,
    // bottom end included, so it comes in at the level you were playing at
    Biquad earPreHp, earPreShelf, earPostHp, earPostShelf;
    float wahPre = 0, wahPost = 0, wahTrim = 1, wahAvg = 0.0001f, wahGlide = 0.0001f;
    // Speckle adds its grains on top of your sound: this brings the whole sound back to the level
    // you were playing at while it's on, without changing its own balance (0.7.10)
    Biquad spkPreHp, spkPreShelf, spkPostHp, spkPostShelf;
    float spkPre = 0, spkPost = 0, spkTrim = 1;
    std::atomic<bool> spkKeep { true };
    Biquad flPreHp, flPreShelf, flPostHp, flPostShelf;   // the envelope filter on the whole bass, the same way
    float flPre = 0, flPost = 0, flTrim = 1;
    MonoDimension dim;
    Grains grains;
    Delay delay;
    Reverb reverb;
    std::mutex spaceLock;
    std::string spacePath, spaceName;
    Biquad paHp, paLp;
    Limiter limiter;
    RoomEq roomKs, roomKud;
    Looper looper;            // Kuddle's (0.6.26)
    std::vector<float> kudMono, loopOut;   // Keystone before its limiter, Kuddle on its way out
    VinylBrake brake;
    PlayLevel play;

    Smoothed lowLevel, highLevel, outLevel, tunerGate, bitrotOn, preOn, filtOn, dimOn, wahOn, volume;
    Smoothed bloomS;
    std::vector<float> lowBuf, highBuf, cleanBuf, droneBuf, synthBuf, lowMul, synthG;
    Smoothed bitrotClean;
    // Bitrot's synth, matched to the sound reaching it (after the drive by default), then
    // stepped up like a gain stage: at Level 40% switching it on is +3 dB (0.5.1)
    float bitPowIn = 0, bitPowSy = 0, bitMatch = 1, bitAvg = 0.0005f, bitTrim = 1;
    float bitPostPow = 0;   // the sound after the preamp, for Bitrot placed there
    // the step up is held at the preamp's output, so the valve can't squash it back: the
    // preamp's gain is learnt while Bitrot is off, and a make-up gain after it lands the step
    double bitRefAcc = 0, bitOutAcc = 0;
    float bitRefS = 0, bitOutS = 0, bitDryGain = 1, bitMake = 1;
    std::vector<float> bitG;
    // Gloss (0.6.1): its voice, and after the preamp its gain and how much clean it keeps
    Gloss gloss;
    Smoothed glossOn, glossClean;
    std::vector<float> glossBuf, glossG, glossKeep, glossSend, bitKeep;
    bool glossWasOn = false;
    DelayLine bitLow;   // the bottom end, lined up with the drive for Bitrot's reference
    bool bitFresh = true, bitMakeFresh = true, bitWasOn = false;
    float bitWarm = 0, bitOnSec = 0;
    // Bitrot's level lands quickly when you switch it on, then holds steady: it learns only
    // while its own gate is open and, once settled, over several seconds, so it no longer
    // rides each note or sinks in the gaps between phrases (0.5.3)
    bool bitSounding = false;
    float bitSettle = 0, bitAvgSlow = 0.0001f;
    float bitPeakIn = 0, bitPeakFall = 0.99999f;   // recent playing level, so a ringing tail isn't learnt
    // Dynamics (0.6.19): the synth follows how hard you play. An envelope of the clean bass
    // against its learnt playing level scales the synth note by note, so a
    // soft note stays soft instead of coming up to the synth's one level
    float bitEnv = 0, bitEnvAvg = 0, bitEnvAtt = 0, bitEnvRel = 0;
    float bitRefPeak = 0;                          // the same for the make-up, per block
    float bitPedal = 0; bool bitPedalFresh = true;   // Bitrot's pedal job, glided
    float wRev = 0, wCut = 1; bool watchFresh = true, bitHold = false;   // the watch on Bitrot

    // tuner: input decimated by 4 into a ring, analysed on the housekeeping thread
    Biquad tunerLp1, tunerLp2;
    std::vector<float> tunerRing;
    std::atomic<int> tunerPos { 0 };
    int decim = 0;
    std::atomic<bool> tunerOn { false };
    std::atomic<int> tunerMidi { -1 };
    std::atomic<float> tunerCents { 0 }, tunerFreq { 0 };
    double tunerSmoothCents = 0;
    int tunerLastMidi = -1;
    std::chrono::steady_clock::time_point lastTunerRun {};
    // the listener (0.6.1): followers on the raw bass and the top band, note starts, and the
    // note itself from the tuner's ring on the housekeeping thread
    Follower lsLevel, lsHigh;
    OnsetDetector lsOnset;
    float lsPlay = 0.05f, lsPlayFall = 0.9999f;
    std::atomic<float> lsLevelOut { 0 }, lsHighOut { 0 }, lsOnsetStrength { 0 };
    std::atomic<int> lsOnsets { 0 }, lsNotePc { -1 };
    std::atomic<float> lsNoteClarity { 0 };
    std::chrono::steady_clock::time_point lastListenRun {};
    void listen (float raw, float high)
    {
        const float e = lsLevel.process (raw);
        const float hi = lsHigh.process (high);
        lsPlay = std::max (std::max (lsPlay * lsPlayFall, e), 1.0e-3f);
        if (lsOnset.process (raw, lsPlay))
        {
            lsOnsetStrength.store (clampf (lsOnset.strength, 0.0f, 2.0f), std::memory_order_relaxed);
            lsOnsets.fetch_add (1, std::memory_order_relaxed);
        }
        lsE = e; lsHi = hi;
    }
    float lsE = 0, lsHi = 0;

    // the last n samples of the tuner's ring into buf (oldest first); returns their peak
    double snapshot (std::vector<float>& buf, int n)
    {
        buf.resize ((size_t) n);
        const int end = tunerPos.load (std::memory_order_acquire);
        double peak = 0;
        for (int i = 0; i < n; ++i)
        {
            buf[(size_t) i] = tunerRing[(size_t) ((end - n + 1 + i) & 8191)];
            peak = std::max (peak, (double) std::fabs (buf[(size_t) i]));
        }
        return peak;
    }
    std::vector<float> tunerBuf, listenBuf;   // the housekeeping thread's, kept between runs

    // Kuddle
    kud::Engine kuddle;
    std::vector<float> kudL, kudR;
    Smoothed rigMix, ksIn;
    int64_t ksQuiet = 0;       // samples Keystone has been silent while Kuddle plays

    // the tuner hears the bass at a quarter of the rate, whichever rig is playing
    void feedTuner (float raw)
    {
        const float t = tunerLp2.process (tunerLp1.process (raw));
        if (++decim >= 4)
        {
            decim = 0;
            const int p = (tunerPos.load (std::memory_order_relaxed) + 1) & 8191;
            tunerRing[(size_t) p] = t;
            tunerPos.store (p, std::memory_order_release);
        }
    }
    bool kuddleRunning = false;
    // Konsole (0.7.0): the guitar rig, running only while it's heard
    kon::Konsole konsole;
    Smoothed konMix;
    bool konRunning = false;
    std::vector<float> konOut;
    std::atomic<float> kudGr { 0 };

    // tails ring over a part change: a short window in which delay and reverb switched
    // off keep their tails instead of fading them out
    std::atomic<int> spillRequests { 0 };
    int spillSeen = 0;
    int64_t spillLeft = 0;

    // meters
    std::atomic<float> inPeak { 0 }, outPeak { 0 }, outRms { 0 }, limRed { 0 };
    std::atomic<bool> clipped { false }, light { false };
    float inPk = 0, outPk = 0, outMs = 0;

    // light mode in Auto: drop effects quality before adding latency
    float loadHigh = 0, loadLow = 0;
    bool autoLight = false;

    std::string capName;
    mutable std::mutex capLock;
    std::atomic<bool> haveCapture { false };
};

Engine::Engine() : impl (std::make_unique<Impl>())
{
    for (int i = 0; i < kNumParams; ++i) values[(size_t) i].store (paramTable()[i].def);
    resetPedalJobs();
}

Engine::~Engine() = default;

bool Engine::namAvailable()
{
#ifdef KEYSTONE_WITH_NAM
    return true;
#else
    return false;
#endif
}

int Engine::latencySamples() const { return Drive::kLatency + Preamp::kLatency; }

void Engine::prepare (double sampleRate, int maxBlockSize)
{
    sr = sampleRate;
    auto& d = *impl;
    d.sr = (float) sampleRate;
    if (auto* r = recorder.load()) r->setRate (sampleRate);
    d.maxBlock = std::max (16, maxBlockSize);
    const float s = d.sr;
    d.dc.prepare (s); d.dc.reset();
    d.split.freq = -1;
    d.split.set (100, s);
    d.split.reset();
    d.lastSubCut = -1;
    d.wetLevel.setTime (0.03f, s); d.wetLevel.reset (1);
    d.fullBuf.assign ((size_t) d.maxBlock, 0.0f);
    d.lowAlign.prepare (Drive::kLatency + Preamp::kLatency + 4);
    d.bitLow.prepare (Drive::kLatency + 4);
    d.low.prepare (s);
    d.drone.prepare (s);
    d.drive.prepare (s, d.maxBlock);
    d.bitrot.prepare (s);
    d.bitAvg = 1.0f - std::exp (-1.0f / (0.3f * (float) s)); d.bitAvgSlow = 1.0f - std::exp (-1.0f / (kBitHoldSec * (float) s)); d.bitSettle = 0; d.bitSounding = false; d.bitPeakIn = 0; d.bitRefPeak = 0; d.bitPeakFall = std::exp (-1.0f / (3.0f * (float) s)); d.bitEnv = d.bitEnvAvg = 0; d.bitEnvAtt = 1.0f - std::exp (-1.0f / (0.005f * (float) s)); d.bitEnvRel = 1.0f - std::exp (-1.0f / (0.12f * (float) s)); d.bitPowIn = d.bitPowSy = 0; d.bitMatch = 1; d.bitPostPow = 0; d.bitRefS = d.bitOutS = 0; d.bitDryGain = 1; d.bitMake = 1; d.bitWarm = d.bitOnSec = 0; d.bitFresh = d.bitMakeFresh = true; d.bitWasOn = false;
    d.preamp.prepare (s);
    d.iron.prepare (s);
    d.filter.prepare (s);
    d.wah.prepare (s);
    for (auto* b : { &d.earPreHp, &d.earPostHp }) { b->highPass (38.0f, 0.5f, (float) s); b->reset(); }
    for (auto* b : { &d.earPreShelf, &d.earPostShelf }) { b->highShelf (1500.0f, 4.0f, (float) s); b->reset(); }
    d.wahPre = d.wahPost = 0; d.wahTrim = 1;
    for (auto* b : { &d.spkPreHp, &d.spkPostHp }) { b->highPass (38.0f, 0.5f, (float) s); b->reset(); }
    for (auto* b : { &d.spkPreShelf, &d.spkPostShelf }) { b->highShelf (1500.0f, 4.0f, (float) s); b->reset(); }
    d.spkPre = d.spkPost = 0; d.spkTrim = 1;
    for (auto* b : { &d.flPreHp, &d.flPostHp }) { b->highPass (38.0f, 0.5f, (float) s); b->reset(); }
    for (auto* b : { &d.flPreShelf, &d.flPostShelf }) { b->highShelf (1500.0f, 4.0f, (float) s); b->reset(); }
    d.flPre = d.flPost = 0; d.flTrim = 1;
    d.wahAvg = 1.0f - std::exp (-1.0f / (0.4f * (float) s)); d.wahGlide = 1.0f - std::exp (-1.0f / (0.6f * (float) s));
    d.kuddle.prepare (s, d.maxBlock);
    d.kudL.assign ((size_t) d.maxBlock, 0.0f);
    d.kudR.assign ((size_t) d.maxBlock, 0.0f);
    d.rigMix.setTime (0.05f, s); d.rigMix.reset (rigNow.load() == 1 ? 1.0f : 0.0f);
    d.ksIn.setTime (0.05f, s); d.ksIn.reset (rigNow.load() == 0 ? 1.0f : 0.0f);
    d.kuddleRunning = false;
    d.konsole.prepare (sampleRate, d.maxBlock);
    d.konMix.setTime (0.05f, s); d.konMix.reset (rigNow.load() == 3 ? 1.0f : 0.0f);
    d.konRunning = false;
    d.konOut.assign ((size_t) d.maxBlock, 0.0f);
    d.ksQuiet = 0;
    d.dim.prepare (s);
    d.grains.prepare (s);
    d.delay.prepare (s);
    d.reverb.prepare (s);
    {
        // an impulse built for the old rate: build it again for this one
        std::string path;
        { std::lock_guard<std::mutex> l (d.spaceLock); path = d.spacePath; }
        if (! path.empty())
        {
            std::vector<float> h;
            std::string err;
            if (readWavMono (path, s, h, err) && d.reverb.convolver().offer (d.reverb.convolver().build (h)))
            {
                d.reverb.block();
                d.reverb.convolver().collect();
            }
        }
    }
    d.paHp.highPass (45, 0.707f, s);
    d.paLp.lowPass (5500, 0.707f, s);
    d.limiter.prepare (s);
    d.roomKs.prepare ((float) s); d.roomKud.prepare ((float) s);
    d.looper.prepare ((float) s);
    d.kudMono.assign ((size_t) d.maxBlock, 0.0f); d.loopOut.assign ((size_t) d.maxBlock, 0.0f);
    d.brake.prepare ((float) s);
    d.play.prepare (s, 0.045f);
    for (auto* sm : { &d.lowLevel, &d.highLevel, &d.outLevel, &d.tunerGate, &d.bitrotOn, &d.preOn, &d.filtOn, &d.dimOn, &d.wahOn })
        sm->setTime (0.015f, s);
    d.volume.setTime (0.012f, s); d.volume.reset (1);
    d.wahOn.reset (0);
    d.bloomS.setTime (0.02f, s);
    d.lowLevel.reset (1); d.highLevel.reset (1); d.outLevel.reset (1); d.tunerGate.reset (1);
    d.bitrotOn.reset (0); d.preOn.reset (1); d.filtOn.reset (0); d.dimOn.reset (1);
    d.bloomS.reset (job[3].value.load());
    d.lowBuf.assign ((size_t) d.maxBlock, 0.0f);
    d.highBuf.assign ((size_t) d.maxBlock, 0.0f);
    d.cleanBuf.assign ((size_t) d.maxBlock, 0.0f);
    d.droneBuf.assign ((size_t) d.maxBlock, 0.0f);
    d.synthBuf.assign ((size_t) d.maxBlock, 0.0f);
    d.lowMul.assign ((size_t) d.maxBlock, 1.0f);
    d.synthG.assign ((size_t) d.maxBlock, 0.0f);
    d.bitG.assign ((size_t) d.maxBlock, 0.0f);
    d.glossBuf.assign ((size_t) d.maxBlock, 0.0f);
    d.glossG.assign ((size_t) d.maxBlock, 0.0f);
    d.glossKeep.assign ((size_t) d.maxBlock, 1.0f);
    d.glossSend.assign ((size_t) d.maxBlock, 0.0f);
    d.bitKeep.assign ((size_t) d.maxBlock, 1.0f);
    d.gloss.prepare ((float) s);
    d.glossOn.setTime (0.015f, (float) s); d.glossOn.reset (0);
    d.glossClean.setTime (0.03f, (float) s); d.glossClean.reset (0.5f);
    d.bitrotClean.setTime (0.03f, s); d.bitrotClean.reset (0.5f);
    d.tunerLp1.lowPass (2000, 0.54f, s);
    d.tunerLp2.lowPass (2000, 1.31f, s);
    d.tunerRing.assign (8192, 0.0f);
    d.lsLevel.set (0.002f, 0.12f, (float) s);
    d.lsHigh.set (0.002f, 0.12f, (float) s);
    d.lsOnset.prepare ((float) s, 1.2f);   // the picture can take a few more than the synth
    d.lsPlayFall = onePoleCoef (5.0f, (float) s);
    d.tunerPos = 0;
    d.inPk = d.outPk = d.outMs = 0;
}

void Engine::setParam (P p, float value)
{
    const auto& inf = info (p);
    values[(size_t) p].store (clampf (value, inf.min, inf.max), std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------------------
// The expression pedal's jobs
// ---------------------------------------------------------------------------------------
int Engine::pedalTarget() const
{
    switch (pedalBank.load())
    {
        case 0: return getParam (P::BitrotOn) > 0.5f && getParam (P::BitrotPedal) > 0.5f ? (int) PedalJob::Bitrot : (int) PedalJob::Dirt;
        case 1: return getParam (P::WahOn) > 0.5f ? (int) PedalJob::Wah : (int) PedalJob::Volume;
        default: return (int) PedalJob::Bloom;
    }
}

void Engine::setRig (int r) { rigNow.store (r >= 1 && r <= 3 ? r : 0); }
kon::Konsole& Engine::konsole() { return impl->konsole; }

bool Engine::tunerMuting() const { return impl->tunerOn.load() && getParam (P::TunerMute) > 0.5f; }
void Engine::setMelt (float pos) { meltPos.store (clampf (pos, 0.0f, 1.0f)); }

void Engine::setPedal (float pos)
{
    pos = clampf (pos, 0.0f, 1.0f);
    if (rigNow.load() == 1) { meltPos.store (pos); lastPedal.store (pos); return; }   // Kuddle: the Melt sweep
    if (rigNow.load() == 2) return;   // Kaleidoscope: the pedal belongs to the loaded plugin
    if (rigNow.load() == 3) { impl->konsole.setExpr (pos); lastPedal.store (pos); return; }   // Konsole: blend, wah, whammy or a control
    if (morphing()) { morphPos.store (pos); lastPedal.store (pos); return; }   // Morph: the controller blends
    const int t = pedalTarget();
    auto& j = job[(size_t) t];
    const float last = lastPedal.load();
    // the pedal has just started working for this job (bank change, or wah switched in
    // or out): a job it set earlier waits for the pedal to come back to it
    if (lastTarget.exchange (t) != t) j.caught.store (false);
    const bool waits = t == (int) PedalJob::Volume || j.active.load();
    if (! waits) { j.value.store (pos); j.active.store (true); j.caught.store (true); }
    else
    {
        if (! j.caught.load())
        {
            const float v = j.value.load();
            const bool crossed = last >= 0 && (last - v) * (pos - v) <= 0.0f;
            if (crossed || std::fabs (pos - v) < 0.03f) j.caught.store (true);
        }
        if (j.caught.load()) { j.value.store (pos); j.active.store (true); }
    }
    lastPedal.store (pos);
}

void Engine::loop (Loop cmd) { impl->looper.request ((int) cmd); }
Engine::LoopInfo Engine::loopInfo() const
{
    const auto& l = impl->looper;
    return { l.stateNow_(), l.lengthSeconds(), l.position(), l.layers(), l.effectOn(), l.changes() };
}
bool Engine::loopCopy (std::vector<float>& out) const { return impl->looper.copyOut (out); }
void Engine::loopLoad (const std::vector<float>& audio) { impl->looper.load (audio); }

bool Engine::morphing() const
{
    const int mb = (int) std::lround (getParam (P::MorphBank));
    return rigNow.load() == 0 && mb > 0 && mb - 1 == pedalBank.load();
}

void Engine::setPedalBank (int bank) { pedalBank.store (std::clamp (bank, 0, 2)); }

void Engine::resetPedalJobs()
{
    for (auto& j : job) { j.active.store (false); j.caught.store (false); }
    morphPos.store (-1.0f);   // a new song or part starts on its heel sound until the pedal moves
    job[(size_t) PedalJob::Dirt].value.store (1.0f);
    job[(size_t) PedalJob::Wah].value.store (0.5f);
    job[(size_t) PedalJob::Volume].value.store (1.0f);
    job[(size_t) PedalJob::Bitrot].value.store (0.0f);
    lastTarget.store (-1);
}

void Engine::setJob (PedalJob which, float v)
{
    auto& j = job[(size_t) which];
    j.value.store (clampf (v, 0.0f, 1.0f));
    j.active.store (true);
    j.caught.store (false);   // the pedal catches up with what the phone set
    if ((int) which == pedalTarget()) lastTarget.store ((int) which);
}

void Engine::releaseJob (PedalJob which)
{
    auto& j = job[(size_t) which];
    j.active.store (false);
    j.caught.store (false);
    lastTarget.store (-1);
}

void Engine::action (Action a)
{
    auto& d = *impl;
    switch (a)
    {
        case Action::DroneCapture: d.drone.requestCapture(); break;
        case Action::DroneClear: d.drone.requestClear(); break;
        case Action::TunerOn: d.tunerOn.store (true); break;
        case Action::TunerOff: d.tunerOn.store (false); break;
        case Action::TunerToggle: d.tunerOn.store (! d.tunerOn.load()); break;
        case Action::Spill: d.spillRequests.fetch_add (1); break;
    }
}

Meters Engine::meters() const
{
    auto& d = *impl;
    Meters m;
    m.inPeak = d.inPeak.load();
    m.outPeak = d.outPeak.load();
    m.outRms = d.outRms.load();
    m.droneLayers = d.drone.layerCount();
    m.listenLevel = d.lsLevelOut.load (std::memory_order_relaxed);
    m.listenHigh = d.lsHighOut.load (std::memory_order_relaxed);
    m.onsets = d.lsOnsets.load (std::memory_order_relaxed);
    m.onsetStrength = d.lsOnsetStrength.load (std::memory_order_relaxed);
    m.notePc = d.lsNotePc.load (std::memory_order_relaxed);
    m.morphActive = morphing();
    m.morph = morphPos.load();
    m.noteClarity = d.lsNoteClarity.load (std::memory_order_relaxed);
    m.droneSwelling = d.drone.swelling();
    m.grainsActivity = d.grains.activityLevel();
    m.limiterReduction = d.limRed.load();
    m.tunerOn = d.tunerOn.load();
    m.tunerMidi = d.tunerMidi.load();
    m.tunerCents = d.tunerCents.load();
    m.tunerFreq = d.tunerFreq.load();
    m.clipped = d.clipped.exchange (false);
    m.bloom = job[3].value.load();
    m.pedalBank = pedalBank.load();
    m.pedalTarget = pedalTarget();
    m.pedal = lastPedal.load();
    m.dirt = job[0].value.load(); m.dirtActive = job[0].active.load();
    m.wah = job[1].value.load(); m.wahActive = job[1].active.load();
    m.volume = job[2].value.load(); m.volumeActive = job[2].active.load();
    m.bloomActive = job[3].active.load();
    m.bitrot = job[4].value.load(); m.bitrotActive = job[4].active.load();
    m.rig = rigNow.load();
    m.melt = meltPos.load();
    m.kuddleSqueezeDb = d.kudGr.load();
    {
        const auto& j = job[(size_t) m.pedalTarget];
        m.waiting = (m.pedalTarget == 2 || j.active.load()) && ! j.caught.load();
    }
    m.cpuLoad = cpuLoad.load();
    m.light = d.light.load();
    return m;
}

void Engine::record (const float* dry, const float* out, int n)
{
    if (auto* r = recorder.load()) r->push (dry, out, n);
}

void Engine::process (const float* in, float* out, int numSamples)
{
    auto& d = *impl;
    const ScopedFlushDenormals noDenormals;
    int done = 0;
    while (done < numSamples)
    {
        const int n = std::min (d.maxBlock, numSamples - done);
        const float* x = in + done;
        float* y = out + done;
        done += n;

        // ---- parameter snapshot, once per block ----
        for (int i = 0; i < kNumParams; ++i) d.v[(size_t) i] = values[(size_t) i].load (std::memory_order_relaxed);
        const Vals& v = d.v;

        // light mode: forced, or Auto from the host's CPU reading
        const int q = Vi (v, P::OutQuality);
        const float load = cpuLoad.load();
        const float blockSec = (float) n / d.sr;
        if (load > 0.7f) { d.loadHigh += blockSec; d.loadLow = 0; }
        else if (load < 0.45f) { d.loadLow += blockSec; d.loadHigh = 0; }
        if (d.loadHigh > 2.0f) d.autoLight = true;
        if (d.loadLow > 10.0f) d.autoLight = false;
        const bool light = q == 2 || (q == 0 && d.autoLight);
        d.light.store (light);

        // bloom zones: heel to halfway brings in grains, halfway to toe the wash.
        // The drone is not on the sweep: footswitch D and the Drone page run it.
        const bool bloomOn = job[3].active.load();
        d.bloomS.set (job[3].value.load());
        const float bl = d.bloomS.target;
        const float z2 = clampf (bl * 2.0f, 0.0f, 1.0f);
        const float z3 = clampf ((bl - 0.5f) * 2.0f, 0.0f, 1.0f);
        const bool heelBack = bloomOn && bl < 0.02f;
        const bool cutTails = Vi (v, P::BloomTails) == 0;

        // ---- the other pedal jobs ----
        // dirt blend: heel clean, the drive fully in by halfway, Bitrot from "joins at" to
        // its full level at the toe. A job the pedal hasn't taken plays the saved sound.
        const float dirt = job[0].active.load() ? job[0].value.load() : 1.0f;
        const float driveMix = clampf (dirt * 2.0f, 0.0f, 1.0f);
        const float bitAt = V (v, P::PedalBitrotAt);
        // Bitrot's own pedal job (Pedal does, not Blend): Bitrot plays at its full level and
        // the pedal works one of its configurations; the drive stays where the blend left it
        const int bitPedal = Vi (v, P::BitrotPedal);
        const bool bitOwnsPedal = bitPedal > 0;
        const float bitMix = bitOwnsPedal ? 1.0f : clampf ((dirt - bitAt) / std::max (0.05f, 1.0f - bitAt), 0.0f, 1.0f);
        {
            // a job the pedal hasn't taken plays the saved sound
            const bool bpOn = bitOwnsPedal && job[4].active.load();
            if (bpOn)
            {
                // glide over the pedal's steps (about 20 ms), so sweeps don't zip
                const float target = job[4].value.load();
                if (d.bitPedalFresh) { d.bitPedal = target; d.bitPedalFresh = false; }
                d.bitPedal += (target - d.bitPedal) * (1.0f - std::exp (-(float) n / (0.02f * d.sr)));
            }
            else d.bitPedalFresh = true;
            const float bp = d.bitPedal;
            auto set = [&] (P p, float x) { d.v[(size_t) p] = x; };
            const bool rev = bitPedal == 1 || bitPedal == 3, sweep = bitPedal == 2 || bitPedal == 3;
            // the watch on Sweep or Rev and sweep: Rev rises and the filter closes from where
            // they were, each on its own glide
            const bool wb = bitOwnsPedal && sweep && watchBit.load();
            const float a = 1.0f - std::exp (-(float) n / (0.02f * d.sr));
            if (wb)
            {
                if (d.watchFresh) { d.wRev = watchRev.load(); d.wCut = watchCut.load(); d.watchFresh = false; }
                d.wRev += (watchRev.load() - d.wRev) * a;
                d.wCut += (watchCut.load() - d.wCut) * a;
            }
            else d.watchFresh = true;
            // the level match holds still while the watch is working Bitrot, so a gesture
            // isn't followed by the level swelling back
            d.bitHold = bitOwnsPedal && watchMoving.load();
            // Rev bends the oscillator, so with the oscillator turned off (Kevin's saved default
            // since 0.7.10) it had nothing to bend and the pedal did nothing. The oscillator now
            // rises with the rev: the heel is the song's sound, the toe has it at the loudest
            // voice's level (0.7.11)
            auto revOsc = [&] (float r)
            {
                const float o = V (v, P::BitrotOsc);
                const float top = std::max ({ V (v, P::BitrotSquare), V (v, P::BitrotSub), 0.3f });
                if (o < top) set (P::BitrotOsc, o + (top - o) * std::sqrt (clampf (r, 0.0f, 1.0f)));
            };
            if (wb)
            {
                const float b0 = V (v, P::BitrotBend);
                if (bitPedal == 3) { set (P::BitrotBend, b0 + (1.0f - b0) * d.wRev); revOsc (d.wRev); }
                d.bitrot.setSweep (d.wCut < 0.995f, 150.0f * std::pow (40.0f, d.wCut), V (v, P::BitrotPeak));
            }
            if (bpOn && rev && ! wb)
            {
                // heel: the song's own Bend; toe: three octaves up
                const float b0 = V (v, P::BitrotBend);
                set (P::BitrotBend, b0 + (1.0f - b0) * bp);
                revOsc (bp);
            }
            if (bpOn && bitPedal == 4) set (P::BitrotCorrupt, bp);   // heel tight, toe wild
            if (bpOn && bitPedal == 5)
            {
                // heel the sub alone, the square in the middle, the oscillator at the toe,
                // equal power, at the loudest of the song's three voice levels
                const float top = std::max ({ V (v, P::BitrotSquare), V (v, P::BitrotSub), V (v, P::BitrotOsc), 0.3f });
                const float x = bp * 2.0f;
                set (P::BitrotSub, top * std::sqrt (clampf (1.0f - x, 0.0f, 1.0f)));
                set (P::BitrotSquare, top * std::sqrt (clampf (1.0f - std::fabs (x - 1.0f), 0.0f, 1.0f)));
                set (P::BitrotOsc, top * std::sqrt (clampf (x - 1.0f, 0.0f, 1.0f)));
            }
            // Sweep: a resonant low-pass on the synth alone, 150 Hz at the heel to 6 kHz at the toe
            if (! wb) d.bitrot.setSweep (bpOn && sweep, 150.0f * std::pow (40.0f, bp), V (v, P::BitrotPeak));
        }
        const float wahPos = job[1].active.load() ? job[1].value.load() : 0.5f;
        float volGain = 1.0f;
        if (job[2].active.load())
        {
            // a volume pedal's taper: -24 dB at a quarter, -12 dB at halfway; the heel is
            // silent, or the song's floor
            const float vp = job[2].value.load();
            volGain = vp * vp;
            const float floorDb = V (v, P::PedalVolFloor);
            if (floorDb > -59.5f) volGain = std::max (volGain, dbToGain (floorDb));
        }
        d.volume.set (volGain);
        // the second preamp blend, flipped to by tap C in Grit
        if (Vb (v, P::PreFlip)) d.v[(size_t) P::PreBlend] = V (v, P::PreBlendB);

        // tails ring over a part change: the window stays open for a quarter of a second
        const int sr2 = d.spillRequests.load();
        if (sr2 != d.spillSeen) { d.spillSeen = sr2; d.spillLeft = (int64_t) (0.25f * d.sr); }
        const bool spillWindow = d.spillLeft > 0;
        d.spillLeft = std::max<int64_t> (0, d.spillLeft - n);

        // ---- module updates ----
        const float splitF = V (v, P::SplitFreq);
        d.split.set (splitF, d.sr);
        // the full sound path: the whole bass with only the sub cut (4th order, so it sums
        // with the bottom end within 2 dB)
        const float subCut = V (v, P::SplitSubCut);
        if (std::fabs (subCut - d.lastSubCut) > 0.1f)
        {
            d.subCut1.highPass (subCut, 0.5412f, d.sr);
            d.subCut2.highPass (subCut, 1.3066f, d.sr);
            if (d.lastSubCut < 0) { d.subCut1.reset(); d.subCut2.reset(); }
            d.lastSubCut = subCut;
        }
        d.wetLevel.set (V (v, P::SplitWetLevel));
        const bool dimLow = Vi (v, P::DimPath) == 0;
        d.low.update (v);
        d.drone.update (v, d.play.level);
        d.drone.block (n);
        d.drive.update (v, bloomOn, bl, subCut, d.haveCapture.load(), driveMix);
        auto* cap = d.capture.take();
        d.bitrot.update (v);
        d.gloss.update (v);
        d.glossOn.set (Vb (v, P::GlossOn) ? 1.0f : 0.0f);
        d.glossClean.set (V (v, P::GlossClean));
        d.preamp.update (v, d.play.level);
        d.iron.set (V (v, P::OutIron));
        d.filter.update (v);
        d.wah.updateWah (v, wahPos);
        d.wahOn.set (Vb (v, P::WahOn) ? 1.0f : 0.0f);
        d.dim.setMode (Vi (v, P::DimMode));
        d.dim.setMix (V (v, P::DimMix));
        d.grains.update (v, z2, bloomOn, light);
        const bool braking = brakeHeld.load();
        // runaway: up over a second and a half, down in a third of a second
        {
            const float blockSec = (float) n / d.sr;
            runAmt = runawayHeld.load() ? std::min (1.0f, runAmt + blockSec / 1.5f) : std::max (0.0f, runAmt - blockSec / 0.35f);
            runawayNow.store (runAmt);
        }
        d.delay.update (v, z3, bloomOn, heelBack, cutTails, spillWindow, runAmt);
        d.reverb.update (v, z3, bloomOn, heelBack, cutTails, light, spillWindow, runAmt);
        d.reverb.block();
        d.lowLevel.set (dbToGain (V (v, P::SplitLowLevel)));
        d.highLevel.set (dbToGain (V (v, P::SplitHighLevel)));
        d.outLevel.set (dbToGain (V (v, P::OutLevel)));
        d.roomKs.update (v); d.roomKud.update (v);
        d.bitrotOn.set (Vb (v, P::BitrotOn) ? bitMix : 0.0f);
        {
            // with the watch on and the pedal Bitrot's own, Bitrot is all you hear
            const float keep = Vi (v, P::BitrotPedal) > 0 && watchOn.load() ? 0.0f : V (v, P::BitrotClean);
            d.bitrotClean.set (keep);
            // Level is a gain stage after the drive: at 40% the clean you keep plus the synth
            // come out as loud as the sound going in, higher Level steps it up
            d.bitTrim = std::sqrt (std::max (kBitStep * kBitStep - keep * keep, 0.25f)) * V (v, P::BitrotVol) / 0.4f;
        }
        d.preOn.set (Vb (v, P::PreOn) ? 1.0f : 0.0f);
        d.filtOn.set (Vb (v, P::FiltOn) ? 1.0f : 0.0f);
        d.dimOn.set (Vb (v, P::DimOn) ? 1.0f : 0.0f);
        const bool tuning = d.tunerOn.load();
        d.tunerGate.set (tuning && Vb (v, P::TunerMute) ? 0.0f : 1.0f);
        const int bitrotPlace = Vi (v, P::BitrotPlace);
        const bool bitrotFirst = bitrotPlace == 0;
        const bool limitOn = Vb (v, P::OutLimit);
        const bool pa = Vi (v, P::OutVoicing) == 1;

        // ---- Keystone ----
        // While Kuddle plays and Keystone's tails have died away, Keystone sleeps: only the
        // tuner and the input meter still hear the bass, so the two rigs never cost double.
        const bool ksAsleep = rigNow.load() != 0 && d.ksQuiet > (int64_t) (0.5f * d.sr);
        if (ksAsleep)
        {
            for (int i = 0; i < n; ++i)
            {
                const float raw = d.dc.process (x[i]);
                d.inPk = std::max (d.inPk * 0.9995f, std::fabs (raw));
                d.feedTuner (raw);
                d.listen (raw, raw);
                y[i] = 0.0f;
            }
        }
        else
        {
            // ---- split ----
            for (int i = 0; i < n; ++i)
            {
                // the tuner and the input meter hear the bass whichever rig is playing; Keystone's
                // chain stops hearing it while Kuddle plays, so its tails ring out
                const float raw = d.dc.process (x[i]);
                const float s = raw * d.ksIn.next();
                d.cleanBuf[(size_t) i] = s;
                d.inPk = std::max (d.inPk * 0.9995f, std::fabs (raw));
                d.play.process (s);
                float lo, hi;
                d.split.split (s, lo, hi);
                d.listen (raw, hi);
                d.lowBuf[(size_t) i] = d.low.process (lo);
                const float full = d.subCut2.process (d.subCut1.process (s));
                d.highBuf[(size_t) i] = full;
                // Speckle's input: the bass exactly as the interface gives it, as Kaleidoscope
                // hands it to the Speckle plugin (no DC blocker, no sub cut)
                d.fullBuf[(size_t) i] = x[i] * d.ksIn.current();
                d.droneBuf[(size_t) i] = d.drone.process (s);
                d.feedTuner (raw);
            }

            // ---- high band: Bitrot (if first), drive, Bitrot, preamp ----
            float* hb = d.highBuf.data();
            // Bitrot hears the whole bass (high band plus low band) and plays its synth into the
            // high band; Clean bass sets how much of the clean signal, low band included, stays
            float* lm = d.lowMul.data();
            std::fill (lm, lm + n, 1.0f);
            float* sg = d.synthG.data();
            std::fill (sg, sg + n, 0.0f);
            float* bg = d.bitG.data();
            std::fill (bg, bg + n, 0.0f);
            d.bitRefAcc = d.bitOutAcc = 0;
            auto runBitrot = [&]()
            {
                // the dry level at Bitrot's place, on or off, for the step up (after the preamp,
                // that's measured in the loop below)
                if (bitrotPlace != 2)
                {
                    const float ll = d.lowLevel.current();
                    const int lag = bitrotFirst ? 0 : Drive::kLatency;
                    for (int i = 0; i < n; ++i)
                    {
                        d.bitLow.push (d.lowBuf[(size_t) i]);
                        const float r = hb[i] + d.bitLow.at (lag) * ll;
                        d.bitRefAcc += (double) r * r;
                    }
                }
                // off, it still tracks and learns your level, unheard, so switching on is instant
                const bool active = Vb (v, P::BitrotOn) || d.bitrotOn.current() > 1.0e-4f;
                if (Vb (v, P::BitrotOn) && ! d.bitWasOn) d.bitMakeFresh = true;   // switched on: measure afresh
                d.bitWasOn = Vb (v, P::BitrotOn);
                float* sy = d.synthBuf.data();
                for (int i = 0; i < n; ++i) sy[i] = d.cleanBuf[(size_t) i];   // the whole bass, sub included, so it tracks the fundamental
                d.bitrot.process (sy, n);
                // the level it matches: the sound at its own place in the chain, bottom end included,
                // so after the drive it matches the drive, not the clean bass
                const float ll = d.lowLevel.current();
                const bool post = bitrotPlace == 2;
                auto refPow = [&] (int i)
                {
                    if (post) return d.bitPostPow;
                    const float lo = d.lowBuf[(size_t) i] * ll;
                    return hb[i] * hb[i] + lo * lo;
                };
                // only learn while Bitrot's own gate is open: between notes the synth is silent
                // and the bass is down to hiss, and learning there pulled the next phrase down
                d.bitSounding = d.bitrot.sounding();
                if (d.bitFresh && d.bitSounding)
                {
                    // just switched on: start from this block's levels, so it lands level at once
                    double pi = 0, ps = 0;
                    for (int i = 0; i < n; ++i) { pi += (double) refPow (i); ps += (double) sy[i] * sy[i]; }
                    d.bitPowIn = (float) (pi / n); d.bitPowSy = (float) (ps / n);
                    if (d.bitPowIn > 1.0e-6f && d.bitPowSy > 1.0e-8f) d.bitMatch = clampf (std::sqrt (d.bitPowIn / d.bitPowSy), 0.05f, 4.0f);
                    d.bitFresh = false;
                }
                // settling: the first moments of playing find the level quickly; after that it
                // holds, following only slow changes in how hard you play
                const bool settling = d.bitSettle < kBitSettleSec;
                const bool warm = d.bitWarm < kBitWarmSec;
                const float warmRate = 1.0f - std::exp (-1.0f / (kBitWarmTau * d.sr));
                const float powRate = warm ? warmRate : d.bitAvg;
                const float matchRate = warm ? warmRate : settling ? d.bitAvg * 0.25f : d.bitAvgSlow;
                const bool learn = d.bitSounding && ! d.bitHold;
                const float dyn = V (v, P::BitrotDyn) * kBitDynMax;
                for (int i = 0; i < n; ++i)
                {
                    // how hard you're playing now against how hard you usually play, from the
                    // clean bass: after the drive your dynamics are already squashed
                    const float r = std::fabs (d.cleanBuf[(size_t) i]);
                    d.bitEnv += (r - d.bitEnv) * (r > d.bitEnv ? d.bitEnvAtt : d.bitEnvRel);
                    if (learn && (settling || d.bitEnv > d.bitEnvAvg * 0.5f))
                        d.bitEnvAvg += (d.bitEnv - d.bitEnvAvg) * (settling || d.bitEnvAvg <= 0 ? d.bitAvg : d.bitAvgSlow);
                    const float dg = dyn > 0 && d.bitEnvAvg > 1.0e-5f ? std::pow (clampf (d.bitEnv / d.bitEnvAvg, 0.02f, 3.0f), dyn) : 1.0f;
                    const float q = sy[i];
                    if (learn)
                    {
                        d.bitPowIn += (refPow (i) - d.bitPowIn) * powRate;
                        d.bitPowSy += (q * q - d.bitPowSy) * powRate;
                        d.bitPeakIn = std::max (d.bitPowIn, d.bitPeakIn * d.bitPeakFall);
                        // the synth holds full level through a note while the bass dies away, so
                        // only learn near how hard you're playing, never from a fading tail
                        const bool playing = settling || d.bitPowIn > d.bitPeakIn * 0.25f;
                        if (playing && d.bitPowIn > 1.0e-6f && d.bitPowSy > 1.0e-8f)
                        {
                            const float want = clampf (std::sqrt (d.bitPowIn / d.bitPowSy), 0.05f, 4.0f);
                            d.bitMatch += (want - d.bitMatch) * matchRate;
                        }
                    }
                    sy[i] = q * d.bitMatch * d.bitTrim * dg;
                }
                if (d.bitSounding) { d.bitSettle += (float) n / d.sr; d.bitWarm += (float) n / d.sr; }
                // the pedal's sweep goes after the level match, so the match can't undo it
                d.bitrot.sweep (sy, n);
                if (! active) { for (int i = 0; i < n; ++i) d.bitrotOn.next(); return; }
                for (int i = 0; i < n; ++i)
                {
                    const float g = d.bitrotOn.next();
                    const float keep = 1.0f - g * (1.0f - d.bitrotClean.next());
                    lm[i] *= keep;
                    d.bitKeep[(size_t) i] = keep;
                    bg[i] = g;
                    // after the preamp, the synth joins the full sound later, untouched by the valve
                    if (bitrotPlace == 2) { sg[i] = g; continue; }
                    hb[i] = hb[i] * keep + sy[i] * g;
                }
            };
            // Gloss: into the drive, after it, or after the preamp (0.6.1). It hears the clean
            // bass, so the drive and Bitrot never confuse its crossings.
            const int glossPlace = Vi (v, P::GlossPlace);
            float* gg = d.glossG.data();
            std::fill (gg, gg + n, 0.0f);
            float* gs = d.glossSend.data();
            std::fill (gs, gs + n, 0.0f);
            auto runGloss = [&]()
            {
                // switched off, the pad keeps playing until its own fade has finished, so it
                // leaves a tail; the clean bass comes back at once (0.6.11)
                const bool on = Vb (v, P::GlossOn);
                d.gloss.setEnabled (on);
                const bool active = on || d.glossOn.current() > 1.0e-4f || (d.glossWasOn && d.gloss.sounding());
                if (! active)
                {
                    for (int i = 0; i < n; ++i) { d.glossOn.next(); d.glossClean.next(); }
                    if (d.glossWasOn) { d.gloss.reset(); d.glossWasOn = false; }
                    return;
                }
                d.glossWasOn = true;
                float* gy = d.glossBuf.data();
                d.gloss.process (d.cleanBuf.data(), gy, n);
                for (int i = 0; i < n; ++i)
                {
                    const float g = d.glossOn.next();
                    const float keep = 1.0f - g * (1.0f - d.glossClean.next());
                    lm[i] *= keep;
                    gs[i] = gy[i];   // the pad on its own, for To reverb
                    if (glossPlace == 2) { gg[i] = 1.0f; d.glossKeep[(size_t) i] = keep; continue; }
                    hb[i] = hb[i] * keep + gy[i];
                }
            };
            if (bitrotFirst) runBitrot();
            if (glossPlace == 0) runGloss();
            d.drive.process (hb, d.lowBuf.data(), n, cap);
            if (! bitrotFirst) runBitrot();
            if (glossPlace != 0) runGloss();

            float playLevel = d.play.level;
            const bool filtHigh = Vi (v, P::FiltRange) == 1;
            for (int i = 0; i < n; ++i)
            {
                d.lowAlign.push (d.lowBuf[(size_t) i]);
                // bottom end dry, lined up with the full sound
                const float lowA = d.lowAlign.at (Drive::kLatency + Preamp::kLatency);
                const float llNow = d.lowLevel.current();
                float h = hb[i];
                const float pg = d.preOn.next();
                h = d.preamp.process (h, pg);   // always the same latency, on or off
                {
                    // what Bitrot after the preamp matches: this sound, bottom end included
                    const float r = h + lowA * llNow;
                    d.bitPostPow += (r * r - d.bitPostPow) * d.bitAvg * 8.0f;
                }
                if (bitrotPlace == 2)
                {
                    const float r = h + lowA * llNow;
                    d.bitRefAcc += (double) r * r;
                }
                if (sg[i] > 0.0f) h = h * d.bitKeep[(size_t) i] + d.synthBuf[(size_t) i] * sg[i];
                if (gg[i] > 0.0f) h = h * d.glossKeep[(size_t) i] + d.glossBuf[(size_t) i] * gg[i];
                {
                    const float r = h + lowA * llNow * lm[i];
                    d.bitOutAcc += (double) r * r;
                }
                // Bitrot's make-up, after the preamp and before everything else
                const float mk = 1.0f + bg[i] * (d.bitMake - 1.0f);
                h *= mk;
                const float fg = filtHigh ? d.filtOn.next() : 0.0f;
                if (fg > 1.0e-4f) h = h + (d.filter.process (h) - h) * fg;
                // the pedal wah on the full sound, so the bottom end stays solid under it
                const float wg = d.wahOn.next();
                if (wg > 1.0e-4f)
                {
                    const float lows = lowA * llNow * lm[i];
                    const float pre = d.earPreShelf.process (d.earPreHp.process (h + lows));
                    h = h + (d.wah.process (h) * d.wahTrim - h) * wg;
                    const float post = d.earPostShelf.process (d.earPostHp.process (h + lows));
                    if (wg > 0.99f)
                    {
                        d.wahPre += (pre * pre - d.wahPre) * d.wahAvg;
                        d.wahPost += (post * post - d.wahPost) * d.wahAvg;
                        if (d.wahPre > 1.0e-7f && d.wahPost > 1.0e-10f)
                        {
                            const float want = clampf (d.wahTrim * std::sqrt (d.wahPre / d.wahPost), 0.25f, 4.0f);
                            d.wahTrim += (want - d.wahTrim) * d.wahGlide;
                        }
                    }
                }
                const float dg = d.dimOn.next();
                if (! dimLow && dg > 1.0e-4f) h = h + (d.dim.process (h) - h) * dg;
                // the volume pedal sits before the ambient section, so tails ring as you pull back
                const float vg = d.volume.next();
                h *= d.highLevel.next() * vg;

                // ---- ambient ----
                // Speckle takes the clean bass exactly as it comes in (no sub cut), the same
                // signal Kaleidoscope gives the Speckle plugin, so the two sound the same (0.6.4)
                const float grainSrc = d.fullBuf[(size_t) i] * vg;
                const float gr = d.grains.process (grainSrc, playLevel);
                const float dr = d.droneBuf[(size_t) i];
                const float droneSend = dr * V (v, P::DroneSend);
                // To reverb (0.6.7): the pad goes into the reverb wetter than the bass
                const float padSend = d.glossSend[(size_t) i] * V (v, P::GlossSend) * vg;
                float dl = 0, rv = 0;
                if (d.delay.active()) dl = d.delay.process (h + gr);
                if (d.reverb.active() || droneSend != 0.0f) rv = d.reverb.process (h + gr + dl + droneSend + padSend);

                // ---- sum, mono out ----
                // bottom end dry, bottom end wet (Dimension), full sound
                float bottom = lowA * d.lowLevel.next() * vg;
                const float wl = d.wetLevel.next();
                if (dimLow && dg > 1.0e-4f) bottom += (d.dim.process (lowA) - lowA) * dg * wl;
                bottom *= mk;
                float core = bottom * lm[i] + h;
                if (! filtHigh)
                {
                    // the envelope filter on the whole bass, so it sweeps the note you play
                    const float wg = d.filtOn.next();
                    if (wg > 1.0e-4f)
                    {
                        // kept at the level you were playing at, as ears weigh it (0.7.10)
                        const float pre = d.flPreShelf.process (d.flPreHp.process (core));
                        core = core + (d.filter.process (core) * d.flTrim - core) * wg;
                        const float post = d.flPostShelf.process (d.flPostHp.process (core));
                        if (wg > 0.99f)
                        {
                            d.flPre += (pre * pre - d.flPre) * d.wahAvg;
                            d.flPost += (post * post - d.flPost) * d.wahAvg;
                            if (d.flPre > 1.0e-7f && d.flPost > 1.0e-10f)
                                d.flTrim += (clampf (d.flTrim * std::sqrt (d.flPre / d.flPost), 0.25f, 4.0f) - d.flTrim) * d.wahGlide;
                        }
                    }
                }
                const float without = core + dr * wl + dl + rv;   // how it would sound with no Speckle
                // Speckle's Mix works as on the plugin: past halfway it takes the dry down
                core *= d.grains.dryGain();
                // Speckle joins after Iron, as Kaleidoscope's pedal does, so the transformer
                // never colours it
                float o = core + dr * wl + dl + rv;
                o = d.iron.process (o) + gr;
                {
                    // level kept with Speckle on, as ears weigh it: only ever down, and back to
                    // where it was over a second once it's off
                    const bool spkOn = Vb (v, P::GrOn) && d.spkKeep.load (std::memory_order_relaxed);
                    const float pre = d.spkPreShelf.process (d.spkPreHp.process (without));
                    const float post = d.spkPostShelf.process (d.spkPostHp.process (o));
                    float want = 1.0f;
                    if (spkOn)
                    {
                        d.spkPre += (pre * pre - d.spkPre) * d.wahAvg;
                        d.spkPost += (post * post - d.spkPost) * d.wahAvg;
                        want = d.spkPre > 1.0e-7f && d.spkPost > 1.0e-10f ? clampf (std::sqrt (d.spkPre / d.spkPost), 0.5f, 1.0f) : d.spkTrim;
                    }
                    d.spkTrim += (want - d.spkTrim) * d.wahGlide;
                    o *= d.spkTrim;
                }
                o *= d.outLevel.next();
                if (pa) o = d.paLp.process (d.paHp.process (o));
                o *= d.tunerGate.next();
                o = d.brake.process (o, braking);
                o = d.roomKs.process (o);
                if (std::fabs (o) > 0.99f) d.clipped.store (true);
                o = d.limiter.process (o, limitOn);
                y[i] = o;
            }
            // ---- Bitrot's step up ----
            // Off: learn how the preamp changes the level. On: set the make-up so the sound
            // after the preamp sits Level's step over what it would be with Bitrot off.
            {
                // just switched on and playing: learn in tens of milliseconds, so the step lands at
                // once instead of swelling in over the first second (0.7.10)
                const bool onNow = d.bitrotOn.current() > 0.5f && d.bitSounding;
                const bool warm = onNow && d.bitOnSec < kBitWarmSec;
                const float a = 1.0f - std::exp (-(float) n / ((warm ? kBitWarmTau : 0.3f) * d.sr));
                // the make-up holds steady once it has settled, like the match before it, and keeps
                // what it learnt for the next time Bitrot goes on
                const float aMake = d.bitOnSec < kBitSettleSec ? a : 1.0f - std::exp (-(float) n / (kBitHoldSec * 1.5f * d.sr));
                const float ref = (float) (d.bitRefAcc / n), out = (float) (d.bitOutAcc / n);
                // the level heard with Bitrot off says nothing about the level with it on: each
                // switch-on measures from its first block that sounds
                if (onNow && d.bitMakeFresh && ref > 1.0e-6f) { d.bitRefS = ref; d.bitOutS = out; d.bitMakeFresh = false; }
                if (onNow) d.bitOnSec += (float) n / d.sr;
                const bool sounding = ref > 1.0e-6f;   // only while a note sounds
                // with Bitrot on, only while its gate is open, so a ringing tail with the synth
                // shut can't skew what the make-up aims at
                if (sounding && (d.bitrotOn.current() < 1.0e-3f || d.bitSounding))
                {
                    d.bitRefS += (ref - d.bitRefS) * a;
                    d.bitOutS += (out - d.bitOutS) * a;
                }
                const float g = d.bitrotOn.current();
                d.bitRefPeak = std::max (d.bitRefS, d.bitRefPeak * std::exp (-(float) n / (3.0f * d.sr)));
                const bool playing = d.bitSettle < kBitSettleSec || d.bitRefS > d.bitRefPeak * 0.25f;
                if (sounding && g < 1.0e-3f && d.bitRefS > 1.0e-7f)
                    d.bitDryGain += (clampf (d.bitOutS / d.bitRefS, 0.01f, 100.0f) - d.bitDryGain) * a;
                else if (sounding && d.bitSounding && playing && g > 0.5f && ! d.bitHold && d.bitOutS > 1.0e-8f)
                {
                    const float lv = V (v, P::BitrotVol) / 0.4f;
                    const float target = kBitStep * kBitStep * lv * lv * d.bitDryGain * d.bitRefS;
                    const float want = clampf (std::sqrt (target / d.bitOutS), 0.25f, 4.0f);
                    d.bitMake += (want - d.bitMake) * aMake;
                }
            }

            // asleep once Kuddle has the bass and nothing is left ringing
            float pk = 0;
            for (int i = 0; i < n; ++i) pk = std::max (pk, std::fabs (y[i]));
            d.ksQuiet = rigNow.load() != 0 && d.ksIn.current() < 1.0e-6f && pk < 1.0e-5f ? d.ksQuiet + n : 0;
        }

        // ---- Kuddle: runs while it's heard, crossfaded with Keystone ----
        const bool kudWanted = rigNow.load() == 1;
        d.rigMix.set (kudWanted ? 1.0f : 0.0f);
        d.ksIn.set (rigNow.load() == 0 ? 1.0f : 0.0f);   // Kuddle or Kaleidoscope: Keystone's tails ring out
        const bool kudHeard = kudWanted || d.rigMix.current() > 1.0e-4f;
        if (kudHeard)
        {
            if (! d.kuddleRunning) { d.kuddle.reset(); d.kuddleRunning = true; }
            kud::Params kp;
            kp.inGainDb = V (v, P::KInGain); kp.gateDb = V (v, P::KGate);
            kp.muteOn = Vb (v, P::KMuteOn); kp.foam = V (v, P::KFoam); kp.thump = V (v, P::KThump); kp.strings = Vi (v, P::KStrings);
            kp.wahOn = Vb (v, P::KWahOn); kp.wahManual = Vi (v, P::KWahMode) == 1; kp.wahSense = V (v, P::KWahSense); kp.wahRange = Vi (v, P::KWahRange);
            kp.wahSpeed = V (v, P::KWahSpeed); kp.wahPeak = V (v, P::KWahPeak); kp.wahPos = V (v, P::KWahPos);
            kp.diDrive = V (v, P::KDiDrive); kp.diAir = V (v, P::KDiAir); kp.diSag = V (v, P::KDiSag); kp.diLowCut = V (v, P::KDiLowCut);
            kp.optoOn = Vb (v, P::KOptoOn); kp.optoSqueeze = V (v, P::KOptoSqueeze); kp.optoFast = Vi (v, P::KOptoSpeed) == 1;
            kp.optoBlend = V (v, P::KOptoBlend); kp.optoHoldDb = V (v, P::KOptoHold); kp.squeeze = squeezeHeld.load();
            kp.tapeOn = Vb (v, P::KTapeOn); kp.tapePush = V (v, P::KTapePush); kp.tapeWow = V (v, P::KTapeWow);
            kp.tapeFlutter = V (v, P::KTapeFlutter); kp.tapeBump = V (v, P::KTapeBump); kp.tapeHiss = V (v, P::KTapeHiss);
            kp.toneOn = Vb (v, P::KToneOn); kp.bassDb = V (v, P::KBass); kp.bassHz = V (v, P::KBassHz); kp.midsDb = V (v, P::KMids);
            kp.midsHz = V (v, P::KMidsHz); kp.trebleKHz = V (v, P::KTreble) * 0.001f;
            kp.roomOn = Vb (v, P::KRoomOn); kp.roomType = Vi (v, P::KRoomType); kp.roomSize = V (v, P::KRoomSize);
            kp.roomDecay = V (v, P::KRoomDecay); kp.roomPreMs = V (v, P::KRoomPre); kp.roomMix = V (v, P::KRoomMix);
            kp.melt = meltPos.load(); kp.meltWorksWah = Vb (v, P::KMeltWah);
            kp.reachMute = V (v, P::KReachMute); kp.reachTape = V (v, P::KReachTape); kp.reachTreble = V (v, P::KReachTreble); kp.reachRoom = V (v, P::KReachRoom);
            kp.outDb = V (v, P::KOutput);
            kp.mute = tuning && Vb (v, P::TunerMute);
            d.kuddle.setParams (kp);
            d.kuddle.process (x, d.kudL.data(), d.kudR.data(), n);
            d.kudGr.store (d.kuddle.optoReductionDb());
            // the looper hears what Kuddle puts out and plays its loop on top (0.6.26)
            for (int i = 0; i < n; ++i) { d.kudMono[(size_t) i] = 0.5f * (d.kudL[(size_t) i] + d.kudR[(size_t) i]); d.loopOut[(size_t) i] = 0.0f; }
            {
                Looper::Settings ls;
                static const float bars[] = { 1, 2, 4 };
                ls.catchBars = bars[std::clamp (Vi (v, P::KLoopCatch), 0, 2)];
                ls.bpm = V (v, P::KLoopBpm); ls.speed = Vi (v, P::KLoopSpeed); ls.freeSpeed = V (v, P::KLoopFree); ls.dDoes = Vi (v, P::KLoopD);
                ls.wear = V (v, P::KLoopWear); ls.dropper = V (v, P::KLoopDropper); ls.scramble = V (v, P::KLoopScramble); ls.levelDb = V (v, P::KLoopLevel);
                ls.meltOn = Vb (v, P::KLoopMelt); ls.additive = Vb (v, P::KLoopAdd); ls.melt = meltPos.load();
                d.looper.process (d.kudMono.data(), d.loopOut.data(), n, ls);
            }
            for (int i = 0; i < n; ++i)
            {
                const float k = d.rigMix.next();
                // Keystone's input has already faded, so what's left of it is its tails
                y[i] += d.roomKud.process (d.kudMono[(size_t) i] + d.loopOut[(size_t) i]) * k;   // mono out, through the Room EQ
            }
        }
        else d.kuddleRunning = false;

        // ---- Konsole (0.7.0): runs while it's heard, crossfaded like Kuddle ----
        const bool konWanted = rigNow.load() == 3;
        d.konMix.set (konWanted ? 1.0f : 0.0f);
        if (konWanted || d.konMix.current() > 1.0e-4f)
        {
            if (! d.konRunning) { d.konsole.reset(); d.konRunning = true; }
            d.konsole.setMute (tuning && Vb (v, P::TunerMute));
            d.konsole.process (x, d.konOut.data(), n);
            for (int i = 0; i < n; ++i) y[i] += d.konOut[(size_t) i] * d.konMix.next();
        }
        else d.konRunning = false;
        for (int i = 0; i < n; ++i)
        {
            const float o = y[i];
            d.outPk = std::max (d.outPk * 0.9995f, std::fabs (o));
            d.outMs += (o * o - d.outMs) * 0.0005f;
        }
        if (! hostRecords.load (std::memory_order_relaxed))
            if (auto* r = recorder.load()) r->push (x, y, n);   // the dry bass as it came in, and what goes out
        d.inPeak.store (d.inPk);
        d.lsLevelOut.store (d.lsE / d.lsPlay, std::memory_order_relaxed);
        d.lsHighOut.store (d.lsHi / d.lsPlay, std::memory_order_relaxed);
        d.outPeak.store (d.outPk);
        d.outRms.store (std::sqrt (d.outMs));
        d.limRed.store (d.limiter.reductionDb());
    }
}

void Engine::setSpeckleLevelKeep (bool on) { impl->spkKeep.store (on, std::memory_order_relaxed); }

void Engine::idle()
{
    auto& d = *impl;
    d.drone.analyse (d.play.level);
    d.capture.collect();
    d.konsole.idle();
    d.reverb.convolver().collect();

    // the listener's note, about 25 times a second while the projector reacts (0.6.1)
    if (listening.load() && std::chrono::steady_clock::now() - d.lastListenRun > std::chrono::milliseconds (40))
    {
        d.lastListenRun = std::chrono::steady_clock::now();
        const int n = 1024;   // 85 ms at 12 kHz: over three cycles of low E
        const double peak = d.snapshot (d.listenBuf, n);
        double clarity = 0;
        const double f = peak < 2.0e-3 ? 0.0 : yinPitch (d.listenBuf.data(), n, d.sr / 4.0, 36.0, 1000.0, clarity);
        if (f > 0 && clarity > 0.6)
        {
            const int midi = (int) std::lround (69.0 + 12.0 * std::log2 (f / 440.0));
            d.lsNotePc.store (((midi % 12) + 12) % 12);
            d.lsNoteClarity.store ((float) clarity);
        }
        else { d.lsNotePc.store (-1); d.lsNoteClarity.store (0); }
    }

    // tuner, about 20 times a second while it's on
    if (! d.tunerOn.load()) { d.tunerMidi.store (-1); return; }
    const auto now = std::chrono::steady_clock::now();
    if (now - d.lastTunerRun < std::chrono::milliseconds (45)) return;
    d.lastTunerRun = now;
    const int n = 2048;   // 170 ms at 12 kHz: three cycles of low B at 31 Hz
    const double peak = d.snapshot (d.tunerBuf, n);
    if (peak < 2.0e-3) { d.tunerMidi.store (-1); d.tunerLastMidi = -1; return; }
    double clarity = 0;
    const double f = yinPitch (d.tunerBuf.data(), n, d.sr / 4.0, 28.0, 1000.0, clarity);
    if (f <= 0 || clarity < 0.75) return;   // keep the last reading through a brief unclear patch
    const auto r = nameNote (f, getParam (P::TunerRef));
    if (r.midi != d.tunerLastMidi) { d.tunerSmoothCents = r.cents; d.tunerLastMidi = r.midi; }
    else d.tunerSmoothCents += (r.cents - d.tunerSmoothCents) * 0.5;
    d.tunerMidi.store (r.midi);
    d.tunerCents.store ((float) d.tunerSmoothCents);
    d.tunerFreq.store ((float) f);
}

// a file's name for the phone: no folder, and no extension when it's the expected one (any case)
static std::string displayName (const std::string& path, const char* ext)
{
    const auto slash = path.find_last_of ("/\\");
    std::string name = slash == std::string::npos ? path : path.substr (slash + 1);
    const size_t e = std::strlen (ext);
    if (name.size() > e)
    {
        std::string tail = name.substr (name.size() - e);
        for (auto& c : tail) c = (char) std::tolower ((unsigned char) c);
        if (tail == ext) name.resize (name.size() - e);
    }
    return name;
}

bool Engine::loadCapture (const std::string& path, std::string& error)
{
#ifdef KEYSTONE_WITH_NAM
    try
    {
        nam::activations::Activation::enable_fast_tanh();
        auto model = nam::get_dsp (std::filesystem::path (std::u8string (path.begin(), path.end())));
        if (model == nullptr) { error = "That file isn't a capture Keystone can read"; return false; }
        if (model->NumInputChannels() != 1 || model->NumOutputChannels() != 1) { error = "Only mono captures are supported"; return false; }
        model->Reset (sr, impl->maxBlock);
        // hand it over; wait while a previous swap is still in flight
        auto* raw = model.release();
        for (int i = 0; i < 200; ++i)
        {
            if (impl->capture.offer (raw))
            {
                std::lock_guard<std::mutex> l (impl->capLock);
                impl->capName = displayName (path, ".nam");
                impl->haveCapture.store (true);
                return true;
            }
            impl->capture.collect();
            std::this_thread::sleep_for (std::chrono::milliseconds (10));
        }
        delete raw;
        error = "The engine is busy, try again";
        return false;
    }
    catch (const std::exception& e)
    {
        error = std::string ("Couldn't load the capture: ") + e.what();
        return false;
    }
#else
    (void) path;
    error = "This build has no capture support";
    return false;
#endif
}

void Engine::clearCapture()
{
    impl->haveCapture.store (false);
    for (int i = 0; i < 200 && ! impl->capture.offer (CaptureSlot::clearMarker()); ++i)
    {
        impl->capture.collect();
        std::this_thread::sleep_for (std::chrono::milliseconds (10));
    }
    std::lock_guard<std::mutex> l (impl->capLock);
    impl->capName.clear();
}

std::string Engine::captureName() const
{
    std::lock_guard<std::mutex> l (impl->capLock);
    return impl->capName;
}

bool Engine::hasCapture() const { return impl->haveCapture.load(); }

bool Engine::loadSpace (const std::string& path, std::string& error)
{
    auto& d = *impl;
    Convolver::Impulse* imp = nullptr;
    if (! path.empty())
    {
        std::vector<float> h;
        if (! readWavMono (path, d.sr, h, error)) return false;
        imp = d.reverb.convolver().build (h);
    }
    for (int i = 0; i < 300; ++i)
    {
        if (d.reverb.convolver().offer (imp))
        {
            std::lock_guard<std::mutex> l (d.spaceLock);
            d.spacePath = path;
            d.spaceName = displayName (path, ".wav");
            return true;
        }
        d.reverb.convolver().collect();
        std::this_thread::sleep_for (std::chrono::milliseconds (10));
    }
    delete imp;
    error = "Keystone is busy, try again";
    return false;
}

std::string Engine::spaceName() const
{
    std::lock_guard<std::mutex> l (impl->spaceLock);
    return impl->spaceName;
}
} // namespace ks
