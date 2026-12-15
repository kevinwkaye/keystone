#pragma once
// Konsole amps: the NAM capture and the Simple amp.
//
// The Simple amp is a real circuit-shaped amp, not three EQ bands and a tanh: triode stages
// that clip harder on one side and shift their own bias as you dig in, coupling-cap roll-offs
// between them, the actual Fender or Marshall tone stack (all three pots interacting, from
// Yeh and Smith's analysis), and a push-pull power stage with supply sag, presence and
// resonance. The NAM block plays any capture, hit at the level it was captured at and
// loudness-matched, with the same EQ after it; with no capture loaded it falls back to the
// Simple amp so it's never silent: Crunch, or the voice (and the cab) a starter preset asks
// for while it waits for its capture.
#include "Block.h"
#include "Cabs.h"
#include "KonDsp.h"
#include "../Drive.h"   // CaptureSlot (NAM handover to the audio thread)

#include <atomic>
#include <mutex>
#include <string>

namespace ks::kon
{
// ---------------------------------------------------------------------------------------
// The FMV tone stack (bass, mid, treble), third order, bilinear transform
// ---------------------------------------------------------------------------------------
class ToneStack
{
public:
    enum class Kind { Fender, Marshall };
    void set (Kind k, float bass, float mid, float treble, float fs)
    {
        double R1, R2, R3, R4, C1, C2, C3;
        if (k == Kind::Fender) { R1 = 250e3; R2 = 1e6; R3 = 25e3; R4 = 56e3; C1 = 250e-12; C2 = 20e-9; C3 = 20e-9; }
        else { R1 = 220e3; R2 = 1e6; R3 = 22e3; R4 = 33e3; C1 = 470e-12; C2 = 22e-9; C3 = 22e-9; }
        const double t = clampf (treble, 0.0f, 1.0f);
        const double m = clampf (mid, 0.0f, 1.0f);
        const double l = std::pow (clampf (bass, 0.0f, 1.0f), 2.0);   // the bass pot is audio taper
        const double b1 = t * C1 * R1 + m * C3 * R3 + l * (C1 * R2 + C2 * R2) + (C1 * R3 + C2 * R3);
        const double b2 = t * (C1 * C2 * R1 * R4 + C1 * C3 * R1 * R4) - m * m * (C1 * C3 * R3 * R3 + C2 * C3 * R3 * R3)
                        + m * (C1 * C3 * R1 * R3 + C1 * C3 * R3 * R3 + C2 * C3 * R3 * R3) + l * (C1 * C2 * R1 * R2 + C1 * C2 * R2 * R4 + C1 * C3 * R2 * R4)
                        + l * m * (C1 * C3 * R2 * R3 + C2 * C3 * R2 * R3) + (C1 * C2 * R1 * R3 + C1 * C2 * R3 * R4 + C1 * C3 * R3 * R4);
        const double b3 = l * m * (C1 * C2 * C3 * R1 * R2 * R3 + C1 * C2 * C3 * R2 * R3 * R4) - m * m * (C1 * C2 * C3 * R1 * R3 * R3 + C1 * C2 * C3 * R3 * R3 * R4)
                        + m * (C1 * C2 * C3 * R1 * R3 * R3 + C1 * C2 * C3 * R3 * R3 * R4) + t * C1 * C2 * C3 * R1 * R3 * R4 - t * m * C1 * C2 * C3 * R1 * R3 * R4
                        + t * l * C1 * C2 * C3 * R1 * R2 * R4;
        const double a1 = (C1 * R1 + C1 * R3 + C2 * R3 + C2 * R4 + C3 * R4) + m * C3 * R3 + l * (C1 * R2 + C2 * R2);
        const double a2 = m * (C1 * C3 * R1 * R3 - C2 * C3 * R3 * R4 + C1 * C3 * R3 * R3 + C2 * C3 * R3 * R3) + l * m * (C1 * C3 * R2 * R3 + C2 * C3 * R2 * R3)
                        - m * m * (C1 * C3 * R3 * R3 + C2 * C3 * R3 * R3) + l * (C1 * C2 * R2 * R4 + C1 * C2 * R1 * R2 + C1 * C3 * R2 * R4 + C2 * C3 * R2 * R4)
                        + (C1 * C2 * R1 * R4 + C1 * C3 * R1 * R4 + C1 * C2 * R3 * R4 + C1 * C2 * R1 * R3 + C1 * C3 * R3 * R4 + C2 * C3 * R3 * R4);
        const double a3 = l * m * (C1 * C2 * C3 * R1 * R2 * R3 + C1 * C2 * C3 * R2 * R3 * R4) - m * m * (C1 * C2 * C3 * R1 * R3 * R3 + C1 * C2 * C3 * R3 * R3 * R4)
                        + m * (C1 * C2 * C3 * R3 * R3 * R4 + C1 * C2 * C3 * R1 * R3 * R3 - C1 * C2 * C3 * R1 * R3 * R4) + l * C1 * C2 * C3 * R1 * R2 * R4
                        + C1 * C2 * C3 * R1 * R3 * R4;
        const double c = 2.0 * fs, c2 = c * c, c3 = c2 * c;
        const double B0 = -b1 * c - b2 * c2 - b3 * c3, B1 = -b1 * c + b2 * c2 + 3 * b3 * c3, B2 = b1 * c + b2 * c2 - 3 * b3 * c3, B3 = b1 * c - b2 * c2 + b3 * c3;
        const double A0 = -1 - a1 * c - a2 * c2 - a3 * c3, A1 = -3 - a1 * c + a2 * c2 + 3 * a3 * c3, A2 = -3 + a1 * c + a2 * c2 - 3 * a3 * c3, A3 = -1 + a1 * c - a2 * c2 + a3 * c3;
        nb[0] = B0 / A0; nb[1] = B1 / A0; nb[2] = B2 / A0; nb[3] = B3 / A0;
        na[0] = A1 / A0; na[1] = A2 / A0; na[2] = A3 / A0;
    }
    void reset() { z[0] = z[1] = z[2] = 0; }
    float process (float xf)
    {
        const double x = xf;
        const double y = nb[0] * x + z[0];
        z[0] = nb[1] * x - na[0] * y + z[1];
        z[1] = nb[2] * x - na[1] * y + z[2];
        z[2] = nb[3] * x - na[2] * y;
        return (float) y;
    }
private:
    double nb[4] { 1, 0, 0, 0 }, na[3] {}, z[3] {};
};

// One triode gain stage: soft grid conduction on top, a harder cutoff below, a bias that
// shifts as the grid conducts (the coupling cap charging), the plate inverting, and the
// cathode bypass cap's low end lift. Runs oversampled.
struct Triode
{
    float gain = 30, bias = 0, biasRec = 0.9999f, shift = 0;
    TptOnePole couple, cathode;
    bool bright = false;
    void prepare (float osr, float hp, float cathodeHz) { couple.set (hp, osr); cathode.set (cathodeHz, osr); biasRec = onePoleCoef (0.05f, osr); }
    void reset() { couple.reset(); cathode.reset(); shift = 0; }
    float process (float x)
    {
        x = couple.hp (x);
        // the cathode bypass cap: full gain above its corner, a little less below
        const float lo = cathode.lp (x);
        float v = (x - lo + lo * 0.55f) * gain * 0.25f + bias + shift;
        // grid conduction pulls the bias down while it lasts
        if (v > 0.3f) shift -= (v - 0.3f) * 0.002f;
        shift *= biasRec;
        const float y = v >= 0 ? fastTanh (v) : -(1.0f - std::exp (std::max (-30.0f, v) * 1.6f)) / 1.6f;
        return -y;   // the plate inverts
    }
};

inline const BlockDef& simpleAmpDef()
{
    static const BlockDef d { "amp", "Simple amp", Category::Amp, Flow::Insert,
        "A light, real-feeling amp that isn't a capture", "Fender blackface clean, Marshall crunch and lead",
        { { "gain", "Gain", 0, 1, 0.45f, "%" },
          { "bass", "Bass", 0, 1, 0.5f, "%" },
          { "mid", "Mid", 0, 1, 0.5f, "%" },
          { "treble", "Treble", 0, 1, 0.6f, "%" },
          { "presence", "Presence", 0, 1, 0.5f, "%" },
          { "master", "Master", -24, 12, 0, "dB" },
          { "voice", "Voice", 0, 2, 1, "", PKind::Choice, "Clean|Crunch|Heavy" },
          { "sag", "Sag", 0, 1, 0.4f, "%", PKind::Flip, "", false, false } },
        3.5f };
    return d;
}

class SimpleAmp final : public Block
{
public:
    SimpleAmp() : Block (simpleAmpDef()) {}
    void prepare (float s, int mb) override
    {
        sr = s;
        os.prepare (8, mb);
        osr = sr * 8.0f;
        level.setTime (0.03f, sr);
        configure();
        reset();
    }
    void reset() override
    {
        os.reset();
        for (auto& t : stages) t.reset();
        stack.reset(); pres.reset(); reso.reset(); otHp.reset(); otLp.reset(); inHp.reset(); supply = 0;
        level.reset (levelT);
    }
    void update (const float* v) override
    {
        gainK = v[0];
        voice = std::clamp ((int) v[6], 0, 2);
        sag = v[7];
        stack.set (voice == 0 ? ToneStack::Kind::Fender : ToneStack::Kind::Marshall, v[1], v[2], v[3], osr);
        pres.highShelf (3500.0f, -4.0f + 10.0f * v[4], osr);
        configure();
        static const float trim[] = { 4.0f, -2.0f, -5.0f };
        levelT = dbToGain (v[5] + trim[voice]);
        level.set (levelT);
    }
    void process (float* io, int n, const Ctx&) override
    {
        for (int i = 0; i < n; ++i) io[i] = inHp.hp (io[i]);
        float* u = os.up (io, n);
        const int m = n * 8;
        const int nStages = voice == 0 ? 2 : voice == 1 ? 3 : 4;
        const float sagK = onePoleCoef (0.12f, osr);
        for (int i = 0; i < m; ++i)
        {
            float x = u[i] * inGain;
            if (voice == 0)
            {
                x = stages[0].process (x);
                x = stack.process (x) * 3.0f;   // Fender: the stack after V1
                x = stages[1].process (x);
            }
            else
            {
                for (int s = 0; s < nStages; ++s) x = stages[(size_t) s].process (x) * (s == nStages - 1 ? 1.0f : 0.5f);
                x = stack.process (x) * 3.0f;   // Marshall: the stack after the preamp
            }
            // push-pull power stage with supply sag: loud passages pull the rails down
            const float drive = pa * x;
            supply = std::fabs (drive) > supply ? std::fabs (drive) + (supply - std::fabs (drive)) * 0.995f : std::fabs (drive) + (supply - std::fabs (drive)) * sagK;
            const float head = 1.0f - sag * 0.35f * clampf (supply - 0.5f, 0.0f, 1.0f);
            float y = head * fastTanh (reso.process (drive) / head);
            y = pres.process (y);
            u[i] = otLp.lp (otHp.hp (y));
        }
        os.down (io, n);
        for (int i = 0; i < n; ++i) io[i] *= level.next();
    }
private:
    void configure()
    {
        if (osr <= 0) return;
        inHp.set (60.0f, sr);
        // gain staging per voice: Clean stays clean until you dig in, Heavy saturates early
        static const float g0[] = { 18.0f, 26.0f, 30.0f };
        const float g = gainK * gainK;
        inGain = voice == 0 ? 0.5f + 2.5f * g : voice == 1 ? 0.6f + 5.0f * g : 1.0f + 9.0f * g;
        for (int s = 0; s < 4; ++s)
        {
            auto& t = stages[(size_t) s];
            t.gain = g0[voice] * (s == 0 ? 1.0f : 0.85f);
            t.bias = voice == 0 ? -0.15f : -0.35f - 0.05f * (float) s;
            t.prepare (osr, voice == 2 ? 140.0f + 40.0f * (float) s : 30.0f + 30.0f * (float) s, voice == 0 ? 120.0f : 300.0f);
        }
        pa = voice == 0 ? 0.5f : 0.8f;
        reso.lowShelf (110.0f, voice == 2 ? 3.0f : 1.5f, osr);
        otHp.set (voice == 2 ? 70.0f : 50.0f, osr);
        otLp.set (9000.0f, osr);
    }
    float sr = 48000, osr = 0, gainK = 0.45f, inGain = 1, pa = 0.7f, sag = 0.4f, supply = 0, levelT = 1;
    int voice = 1;
    Oversampler os;
    std::array<Triode, 4> stages;
    ToneStack stack;
    Biquad pres, reso;
    TptOnePole otHp, otLp, inHp;
    Smoothed level;
};

// ---------------------------------------------------------------------------------------
// NAM capture
// ---------------------------------------------------------------------------------------
std::atomic<float>& interfaceDbu();   // the interface's full scale in dBu (Konsole setup), Catalogue.cpp

inline const BlockDef& namDef()
{
    static const BlockDef d { "nam", "NAM capture", Category::Amp, Flow::Insert,
        "Any amp or pedal capture from TONE3000", "Neural Amp Modeler",
        { { "input", "Input", -12, 12, 0, "dB" },
          { "bass", "Bass", -12, 12, 0, "dB" },
          { "mid", "Mid", -12, 12, 0, "dB" },
          { "treble", "Treble", -12, 12, 0, "dB" },
          { "presence", "Presence", -12, 12, 0, "dB" },
          { "level", "Level", -24, 12, 0, "dB" } },
        14.0f, true, true };
    return d;
}

class NamAmp final : public Block
{
public:
    NamAmp() : Block (namDef()) {}
    ~NamAmp() override = default;
    void prepare (float s, int mb) override
    {
        sr = s;
        maxBlock = mb;
        fallback.prepare (s, mb);
        standCabSim.prepare (s, mb);
        standNow = -1;
        followStandIn();
        insBuf.assign ((size_t) mb, 0.0);
        outsBuf.assign ((size_t) mb, 0.0);
        inG.setTime (0.03f, sr); outG.setTime (0.03f, sr);
        reset();
    }
    void reset() override { bass.reset(); mid.reset(); treble.reset(); pres.reset(); fallback.reset(); standCabSim.reset(); }
    void update (const float* v) override
    {
        userIn = v[0];
        bass.lowShelf (120.0f, v[1], sr);
        mid.peak (650.0f, 0.7f, v[2], sr);
        treble.highShelf (2800.0f, v[3], sr);
        pres.highShelf (5500.0f, v[4], sr);
        userOut = v[5];
    }
    void process (float* io, int n, const Ctx& c) override
    {
#ifdef KEYSTONE_WITH_NAM
        auto* m = slot.take();
        if (m != nullptr)
        {
            inG.set (dbToGain (userIn + inCal.load (std::memory_order_relaxed)));
            outG.set (dbToGain (userOut + outCal.load (std::memory_order_relaxed)));
            for (int i = 0; i < n; ++i) insBuf[(size_t) i] = (NAM_SAMPLE) (io[i] * inG.next());
            NAM_SAMPLE* ins[] = { insBuf.data() };
            NAM_SAMPLE* outs[] = { outsBuf.data() };
            m->process (ins, outs, n);
            for (int i = 0; i < n; ++i)
            {
                float y = (float) outsBuf[(size_t) i];
                if (! std::isfinite (y)) y = 0.0f;
                io[i] = pres.process (treble.process (mid.process (bass.process (y)))) * outG.next();
            }
            return;
        }
#endif
        (void) c;
        // no capture yet: the Simple amp stands in, so the block always sounds like an amp
        followStandIn();
        for (int i = 0; i < n; ++i) io[i] *= dbToGain (userIn);
        fallback.process (io, n, c);
        if (standNow >= 3) standCabSim.process (io, n, c);
        for (int i = 0; i < n; ++i) io[i] = pres.process (treble.process (mid.process (bass.process (io[i])))) * dbToGain (userOut);
    }
    std::string status() const override
    {
        std::lock_guard<std::mutex> l (nameLock);
        if (! name.empty()) return name;
        return waiting.empty() ? std::string ("No capture: the Simple amp stands in") : "Waiting for " + waiting;
    }
    // control thread: what plays until the capture arrives. voice 0 clean, 1 crunch, 2 heavy;
    // withCab when the capture it's waiting for includes one (the preset has no cab block then)
    void setStandIn (int voice, bool withCab, const std::string& waitingFor)
    {
        standIn.store (std::clamp (voice, 0, 2) + (withCab ? 3 : 0), std::memory_order_relaxed);
        std::lock_guard<std::mutex> l (nameLock);
        waiting = waitingFor;
    }
    // a capture known to include its cab (TONE3000's own files don't always say so)
    void markCab() { cab.store (true); }
    // control thread: load a .nam file. True when it's in (the audio thread picks it up).
    bool load (const std::string& path, std::string& error);
    void unload();
    bool hasCab() const { return cab.load(); }
    std::string file() const { std::lock_guard<std::mutex> l (nameLock); return path_; }
    float measuredCostPct() const { return measured.load(); }
    // housekeeping thread
    void idle() override { slot.collect(); }
private:
    // audio thread (and prepare): the stand-in's voice, set when the preset changes it
    void followStandIn()
    {
        const int want = standIn.load (std::memory_order_relaxed);
        if (want == standNow) return;
        standNow = want;
        const int voice = want % 3;
        float fv[kMaxParams] {};
        for (size_t i = 0; i < fallback.def.params.size(); ++i) fv[i] = fallback.def.params[i].def;
        fv[6] = (float) voice;
        if (want != 1)   // plain Crunch is the stand-in there has always been
        {
            static const float gain[] = { 0.4f, 0.45f, 0.45f };
            fv[0] = gain[voice];
        }
        fallback.update (fv);
        float cv[kMaxParams] {};
        cv[0] = voice == 0 ? 0.0f : 2.0f; cv[1] = 0.5f; cv[2] = 0.1f;
        standCabSim.update (cv);
    }
    float sr = 48000;
    int maxBlock = 512;
    float userIn = 0, userOut = 0;
    std::atomic<int> standIn { 1 };
    int standNow = -1;
#ifdef KEYSTONE_WITH_NAM
    std::vector<NAM_SAMPLE> insBuf, outsBuf;
#else
    std::vector<double> insBuf, outsBuf;
#endif
    Smoothed inG, outG;
    Biquad bass, mid, treble, pres;
    SimpleAmp fallback;
    Cab standCabSim;
    ks::CaptureSlot slot;
    std::atomic<float> inCal { 0 }, outCal { 0 }, measured { 0 };
    std::atomic<bool> cab { false };
    mutable std::mutex nameLock;
    std::string name, path_, waiting;
};
} // namespace ks::kon
