#pragma once
// Keystone DSP modules. Each one is plain C++ that runs on the audio thread:
// coefficients are updated once per block from the parameter snapshot, the work is
// per sample. Nothing allocates after prepare().

#include "bit/BitrotEngine.h"
#include "Dsp.h"
#include "keystone/Params.h"

#include <array>

namespace ks
{
using Vals = std::array<float, kNumParams>;
inline float V (const Vals& v, P p) { return v[(size_t) p]; }
inline int Vi (const Vals& v, P p) { return (int) std::lround (v[(size_t) p]); }
inline bool Vb (const Vals& v, P p) { return v[(size_t) p] > 0.5f; }

// ---------------------------------------------------------------------------------------
// How loud Kevin is playing, learnt from note peaks (the Quack and Speckle lessons):
// halfway towards a louder note, a third of the way towards a softer one, holding
// through silence. A swell's peak is where it levels off.
// Brushing the strings between songs isn't playing (0.7.17, as in Kuddle): anything 20 dB
// under your level is ignored until a dozen come in a row with no real note, so a bass turned
// right down is still learnt. A note far over the level sets it at once.
struct PlayLevel
{
    static constexpr float kTouch = 0.1f, kFloor = 2.0e-3f, kJump = 3.0f;
    static constexpr int kTouches = 12;
    int touches = 0;
    float level = 0.05f;           // linear peak of a typical note
    float riseMax = 0, env = 0, holdLeft = 0;
    float att = 0, rel = 0, holdSamples = 0, stallSamples = 0, sinceRise = 0;
    bool rising = false;

    void prepare (float sr, float holdSec = 0.045f)
    {
        att = onePoleCoef (0.002f, sr);
        rel = onePoleCoef (0.12f, sr);
        holdSamples = holdSec * sr;
        stallSamples = 0.25f * sr;
        reset();
    }
    void reset() { level = 0.05f; riseMax = env = holdLeft = sinceRise = 0; rising = false; touches = 0; }

    // returns the smoothed envelope
    float process (float x)
    {
        const float a = std::fabs (x);
        if (a >= env) { env = a + (env - a) * att; holdLeft = holdSamples; }
        else if (holdLeft > 0) holdLeft -= 1;
        else env = a + (env - a) * rel;
        env = undenorm (env);

        if (env > level * kJump) { level = env / kJump; touches = 0; }
        if (env > riseMax * 1.02f && env > 1.0e-4f)
        {
            riseMax = env;
            rising = true;
            sinceRise = 0;
        }
        else if (rising)
        {
            sinceRise += 1;
            if (env < riseMax * 0.7f || sinceRise > stallSamples)
            {
                learn (riseMax);
                rising = false;
                riseMax = env;
            }
        }
        else riseMax = std::min (riseMax, env * 1.0f + 1.0e-6f);
        return env;
    }
    void learn (float peak)
    {
        if (peak < kFloor) return;   // hum, hiss and handling (about -54 dBFS)
        if (peak < level * kTouch && ++touches < kTouches) return;
        touches = 0;
        level += (peak - level) * (peak > level ? 0.5f : 0.333f);
    }
    // Quiet means 23 dB under the playing level, with a floor near -94 dBFS.
    float quietThreshold() const { return std::max (level * 0.0708f, 2.0e-5f); }
};

// ---------------------------------------------------------------------------------------
// Low band: tight shelf, weight, light compression with slap mode.
class LowBand
{
public:
    void prepare (float sr_)
    {
        sr = sr_;
        slapMix.setTime (0.05f, sr);
        onMix.setTime (0.02f, sr);
        detAtt = onePoleCoef (0.012f, sr);
        gainGlide = onePoleCoef (0.004f, sr);
        reset();
    }
    void reset() { shelf.reset(); weight.reset(); env = 0; gainDb = 0; slapMix.reset (0); onMix.reset (1); grSmooth = 0; }

    void update (const Vals& v)
    {
        const float tight = V (v, P::SplitTight), w = V (v, P::SplitWeight);
        if (tight != lastTight) { shelf.lowShelf (45.0f, tight, sr, 0.7f); lastTight = tight; }
        if (w != lastWeight) { weight.peak (80.0f, 0.8f, w, sr); lastWeight = w; }
        amount = V (v, P::CompAmount);
        slapAmount = V (v, P::CompSlapAmount);
        relSec = V (v, P::CompRelease) * 0.001f;
        slapMix.set (Vb (v, P::CompSlap) ? 1.0f : 0.0f);
        onMix.set (Vb (v, P::CompOn) ? 1.0f : 0.0f);
    }

    float process (float x)
    {
        x = weight.process (shelf.process (x));

        const float s = slapMix.next(), on = onMix.next();
        // normal: gentle; slap: firm and fast
        const float thr = lerp (-14.0f - 16.0f * amount, -16.0f - 18.0f * slapAmount, s);
        const float ratio = lerp (1.5f + 2.5f * amount, 3.0f + 5.0f * slapAmount, s);
        const float att = lerp (detAtt, onePoleCoef (0.002f, sr), s);
        const float rel = onePoleCoef (lerp (relSec, relSec * 0.6f, s), sr);

        const float p = x * x;
        env = p > env ? p + (env - p) * att : p + (env - p) * rel;
        env = undenorm (env);
        const float lvl = 10.0f * std::log10 (env + 1.0e-12f);
        // soft knee, 6 dB wide
        const float over = lvl - thr;
        float gr = 0;
        if (over > 3.0f) gr = over * (1.0f - 1.0f / ratio);
        else if (over > -3.0f) gr = (over + 3.0f) * (over + 3.0f) / 12.0f * (1.0f - 1.0f / ratio);
        const float makeup = lerp (0.5f, 0.62f, s) * std::max (0.0f, (-8.0f - thr)) * (1.0f - 1.0f / ratio);
        // glide the gain itself, so a change of settings (slap on) never steps it
        const float gDb = (makeup - gr) * on;
        gainDb = gDb + (gainDb - gDb) * gainGlide;
        grSmooth = gr * on;
        return x * dbToGain (gainDb);
    }
    float reduction() const { return grSmooth; }

private:
    float sr = 48000;
    Biquad shelf, weight;
    float lastTight = 99, lastWeight = 99;
    float amount = 0.35f, slapAmount = 0.7f, relSec = 0.15f;
    float env = 0, detAtt = 0, grSmooth = 0, gainDb = 0, gainGlide = 0;
    Smoothed slapMix, onMix;
};

// ---------------------------------------------------------------------------------------
// Mono-voiced dimension: two short modulated delays with LFOs a quarter cycle apart, so
// the movement survives in mono (the real one's movement comes from stereo and cancels).
class MonoDimension
{
public:
    void prepare (float sr_)
    {
        sr = sr_;
        line.prepare ((int) (0.03f * sr));
        bbd.setLowPass (7000.0f, sr);
        mixS.setTime (0.03f, sr);
        powAvg = onePoleCoef (0.3f, sr);
        makeupGlide = 1.0f - onePoleCoef (0.5f, sr);
        reset();
    }
    void reset() { line.reset(); bbd.reset(); phase = 0; mixS.reset (0); inPow = outPow = 0; makeup = 1; }

    void setMode (int mode)   // 0..3 = modes 1..4
    {
        static const float rates[4] = { 0.28f, 0.45f, 0.55f, 0.8f };
        static const float depths[4] = { 0.35f, 0.6f, 1.1f, 1.6f };
        mode = std::max (0, std::min (3, mode));
        rate = rates[mode];
        depth = depths[mode] * 0.001f * sr;
    }
    void setMix (float m) { mixS.set (m); }

    float process (float x)
    {
        line.push (x);
        phase += rate / sr;
        if (phase >= 1.0f) phase -= 1.0f;
        const float ta = tri (phase), tb = tri (phase + 0.25f);
        const float a = line.hermite (baseA * 0.001f * sr + depth * ta);
        const float b = line.hermite (baseB * 0.001f * sr + depth * tb);
        const float wet = bbd.lp (0.5f * (a + b));
        const float m = mixS.next();
        const float y = x * (1.0f - 0.35f * m) + wet * 0.85f * m;
        // On the bottom end the 6.5 to 9.5 ms delays sit half a cycle out from notes around
        // 60 Hz, so the wet partly cancels the dry: about 2 dB quieter at half mix. A slow
        // power match (0.5.5) brings it back to the level you played, up to 6 dB
        inPow = x * x + (inPow - x * x) * powAvg;
        outPow = y * y + (outPow - y * y) * powAvg;
        const float want = inPow > 1.0e-7f && outPow > 1.0e-9f ? clampf (std::sqrt (inPow / outPow), 1.0f, 2.0f) : makeup;
        makeup += (want - makeup) * makeupGlide;
        return y * (1.0f + (makeup - 1.0f) * std::min (1.0f, m * 4.0f));
    }

private:
    static float tri (float p) { p -= std::floor (p); return p < 0.5f ? 4.0f * p - 1.0f : 3.0f - 4.0f * p; }
    float sr = 48000, phase = 0, rate = 0.45f, depth = 20;
    const float baseA = 6.5f, baseB = 9.5f;
    float inPow = 0, outPow = 0, makeup = 1, powAvg = 0.9999f, makeupGlide = 0.0001f;
    DelayLine line;
    OnePole bbd;
    Smoothed mixS;
};

// ---------------------------------------------------------------------------------------
// Bitrot: Kevin's own Bitrot plugin engine (a modulated monophonic PLL, after the Data
// Corrupter), vendored in core/src/bit. It hears the whole bass and plays a square wave,
// a divided sub and a multiplied oscillator back from it. Its own gate follows how loud
// you play, so it stops dead between notes rather than tracking hiss.
class Bitrot
{
public:
    void prepare (double sampleRate)
    {
        eng.prepare (sampleRate);
        right.assign (kChunk, 0.0f);
        sr = (float) sampleRate;
        lpA.reset(); lpB.reset();
        sweepMix.setTime (0.02f, sr); sweepMix.reset (0.0f);
        hzNow = std::log (6000.0f);
        hzGlide = onePoleCoef (0.012f, sr);
        // 0.6.19: a dip in the low mids on the synth alone, so its square's harmonics don't
        // pile up where the kick and the guitars sit (the drummer heard mud at rehearsal)
        tidy.peak (kTidyHz, 0.8f, kTidyDb, sr);
        tidy.reset();
    }
    void reset() { /* the engine clears itself in prepare */ }
    void update (const Vals& v)
    {
        p.square = V (v, P::BitrotSquare);
        p.sub = V (v, P::BitrotSub);
        p.osc = V (v, P::BitrotOsc);
        p.dry = 0.0f;   // Keystone blends the clean bass itself (Clean bass)
        p.level = V (v, P::BitrotVol);
        p.subInterval = Vi (v, P::BitrotSubInt);
        p.subRoot = Vi (v, P::BitrotSubRoot);
        p.subMix = Vi (v, P::BitrotSubMix);
        p.floor = Vb (v, P::BitrotFloor);
        p.floorHz = Vi (v, P::BitrotFloorHz);
        p.oscInterval = Vi (v, P::BitrotOscInt);
        p.oscRoot = Vi (v, P::BitrotOscRoot);
        p.bend = V (v, P::BitrotBend);
        p.fmMode = Vi (v, P::BitrotFm);
        p.rate = V (v, P::BitrotFmRate);
        p.depth = V (v, P::BitrotFmDepth);
        p.corrupt = V (v, P::BitrotCorrupt);
        p.gate = V (v, P::BitrotGate);
        p.input = 1;   // bass
        p.trackComp = true;
    }
    // in place, mono: buf holds the whole bass in, the synth out
    void process (float* buf, int n)
    {
        for (int at = 0; at < n; at += kChunk)
        {
            const int m = std::min (kChunk, n - at);
            std::copy (buf + at, buf + at + m, right.begin());
            eng.process (buf + at, right.data(), m, p);
        }
        for (int i = 0; i < n; ++i) buf[i] = tidy.process (buf[i]);
    }
    float lock() const { return eng.uiLock.load (std::memory_order_relaxed); }
    bool sounding() const { return eng.gate(); }   // its gate is open: a note is playing

    // The pedal's filter (Rev, Sweep): a resonant low-pass on the synth alone. Two state
    // variable stages, the second carrying the resonance, so it closes steeply and rings at
    // the cutoff. Peak 0 is flat, 50% rings about 11 dB, full about 17 (0.7.16: at 50% it used
    // to sit 6 dB under, so there was no resonance to hear). It eases off below 400 Hz so the
    // closed end never booms. Fades in and out over 20 ms, so switching it never clicks.
    void setSweep (bool on, float cutoffHz, float peak)
    {
        sweepMix.set (on ? 1.0f : 0.0f);
        hzWant = std::log (clampf (cutoffHz, 40.0f, 12000.0f));
        qWant = std::pow (10.0f, std::pow (clampf (peak, 0.0f, 1.0f), 0.5f));
    }
    void sweep (float* buf, int n)
    {
        if (sweepMix.target <= 0.0f && sweepMix.current() < 1.0e-4f) { lpA.reset(); lpB.reset(); hzNow = hzWant; qNow = qWant; return; }
        for (int at = 0; at < n; at += kCoefEvery)
        {
            const int m = std::min (kCoefEvery, n - at);
            for (int i = 0; i < m; ++i) { hzNow = hzWant + (hzNow - hzWant) * hzGlide; qNow = qWant + (qNow - qWant) * hzGlide; }
            const float f = std::exp (hzNow);
            const float q = 1.0f + (qNow - 1.0f) * clampf (f / 400.0f, 0.0f, 1.0f);
            lpA.set (f, (2.0f - 1.4142f) / 1.9f, sr);
            lpB.set (f, (2.0f - 1.0f / q) / 1.9f, sr);
            const float trim = 1.0f / (1.0f + 0.04f * (q - 1.0f));   // the ring adds level: give a little back
            for (int i = at; i < at + m; ++i)
            {
                float a, b, c, e;
                lpA.process (buf[i], a, b);
                lpB.process (a, c, e);
                const float w = sweepMix.next();
                buf[i] += (c * trim - buf[i]) * w;
            }
        }
    }

private:
    static constexpr int kChunk = 256;
    static constexpr int kCoefEvery = 16;
    static constexpr float kTidyHz = 250.0f, kTidyDb = -4.0f;
    Biquad tidy;
    float sr = 48000.0f, hzWant = 8.7f, hzNow = 8.7f, hzGlide = 0.0f, qWant = 1.0f, qNow = 1.0f;
    Svf lpA, lpB;
    Smoothed sweepMix;
    bit::BitrotEngine eng;
    bit::EngineParams p;
    std::vector<float> right;
};

// ---------------------------------------------------------------------------------------
// Envelope filter, from Quack's engine: the sweep follows each note against the playing
// level learnt from note peaks, glides through two one-pole stages, held 45 ms for bass.
class EnvFilter
{
public:
    void prepare (float sr_)
    {
        sr = sr_;
        det.prepare (sr, 0.045f);
        glideA = glideB = std::log (600.0f);
        glide = onePoleCoef (0.012f, sr);
        mixS.setTime (0.02f, sr);
        envAvg = onePoleCoef (0.15f, sr);   // average power over about a note
        makeupGlide = 1.0f - onePoleCoef (0.25f, sr);
        reset();
    }
    void reset() { svf.reset(); det.reset(); env = 0; mixS.reset (1); counter = 0; }
    void update (const Vals& v)
    {
        manual = Vi (v, P::FiltMode) == 1;
        bandPass = Vi (v, P::FiltType) == 1;
        down = Vi (v, P::FiltDir) == 1;
        sens = V (v, P::FiltSens);
        lo = V (v, P::FiltLow);
        hi = std::max (lo * 1.2f, V (v, P::FiltHigh));
        res = V (v, P::FiltQ);
        pos = V (v, P::FiltPos);
        relCoef = onePoleCoef (0.04f + 0.36f * (1.0f - V (v, P::FiltSpeed)), sr);
        mixS.set (V (v, P::FiltMix));
    }
    // the pedal wah: a resonant band-pass swept by the pedal from Heel to Toe
    void updateWah (const Vals& v, float pedal)
    {
        manual = true;
        bandPass = true;
        down = false;
        lo = V (v, P::WahLow);
        hi = std::max (lo * 1.5f, V (v, P::WahHigh));
        res = V (v, P::WahQ);
        pos = clampf (pedal, 0.0f, 1.0f);
        relCoef = onePoleCoef (0.2f, sr);
        mixS.set (V (v, P::WahMix));
    }
    float process (float x)
    {
        const float e = det.process (x);
        env = e > env ? e : e + (env - e) * relCoef;   // det already holds and attacks
        float p;
        if (manual) p = pos;
        else
        {
            const float rel = env / std::max (det.level, 1.0e-4f);
            p = clampf (std::pow (rel, 0.6f) * (0.4f + 1.2f * sens), 0.0f, 1.0f);
            if (down) p = 1.0f - p;
        }
        const float target = std::log (lo) + (std::log (hi) - std::log (lo)) * p;
        glideA = target + (glideA - target) * glide;
        glideB = glideA + (glideB - glideA) * glide;
        if ((counter++ & 7) == 0) svf.set (std::exp (glideB), 0.15f + 0.8f * res, sr);
        float l, b;
        svf.process (x, l, b);
        float wet = bandPass ? b * (1.0f + 1.5f * res) : l;
        // a band-pass drops the fundamental, so bring the wet back to the level you played.
        // Matched on power, not peaks (0.5.5): a resonant band-pass is far peakier than the
        // bass going in, so matching peaks left it about 8 dB quieter than you played. Up to
        // 20 dB of make-up: a band-pass from 200 Hz takes most of a low E away
        const float px = x * x, pw = wet * wet;
        inEnv = px + (inEnv - px) * envAvg;
        wetEnv = pw + (wetEnv - pw) * envAvg;
        const float want = inEnv > 1.0e-6f && wetEnv > 1.0e-12f ? clampf (std::sqrt (inEnv / wetEnv), 1.0f, 10.0f) : 1.0f;
        makeup += (want - makeup) * makeupGlide;
        wet *= makeup;
        wet = std::tanh (wet * 1.5f) / 1.5f;   // resonant peaks rounded off, not spiking the amp
        const float m = mixS.next();
        return x * (1.0f - m) + wet * m;
    }
    float position() const { return glideB; }   // log Hz
    float position01() const { return (glideB - std::log (lo)) / std::max (1.0e-3f, std::log (hi) - std::log (lo)); }

private:
    float sr = 48000;
    Svf svf;
    PlayLevel det;
    float env = 0, relCoef = 0, glide = 0, glideA = 0, glideB = 0;
    bool manual = false, bandPass = false, down = false;
    float sens = 0.5f, lo = 300, hi = 2200, res = 0.5f, pos = 0.5f;
    float inEnv = 0, wetEnv = 0, makeup = 2.5f, envAvg = 0.9999f, makeupGlide = 0.0001f;
    unsigned counter = 0;
    Smoothed mixS;
};

// ---------------------------------------------------------------------------------------
// Output limiter: fast peak limiter at -1 dBFS plus a soft ceiling for anything faster.
class Limiter
{
public:
    void prepare (float sr)
    {
        att = onePoleCoef (0.0003f, sr);
        rel = onePoleCoef (0.12f, sr);
        gain = 1;
    }
    float process (float x, bool on)
    {
        const float ceiling = 0.891f;   // -1 dBFS
        const float a = std::fabs (x);
        const float want = a > ceiling ? ceiling / a : 1.0f;
        gain = want < gain ? want + (gain - want) * att : want + (gain - want) * rel;
        float y = on ? x * gain : x;
        // soft ceiling: transparent below 0.9, never past 0.98. The knee sits above where
        // the limiter settles (0.891), so held notes never ride the curve and only the
        // fastest transients touch it (0.5.5: at 0.85 a held, limited note was clipped
        // gently every cycle, folding aliasing back about 70 dB down)
        const float ay = std::fabs (y);
        if (ay > 0.9f) y = std::copysign (0.9f + 0.08f * std::tanh ((ay - 0.9f) / 0.08f), y);
        return y;
    }
    float reductionDb() const { return -gainToDb (gain); }

private:
    float att = 0, rel = 0, gain = 1;
};
} // namespace ks
