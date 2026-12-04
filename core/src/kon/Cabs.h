#pragma once
// Konsole cab: three cabinets and a microphone, as minimum-phase FIRs (about 21 ms, no
// latency), designed from each speaker's response: the box's low resonance (open back rolls
// off sooner), the cone's mid peaks and breakup, the steep top, and the small irregularities
// a real cone has. Bright moves the mic from off-axis to the dust cap. Room adds the first
// few reflections. All sizes are loudness-matched.
#include "Block.h"
#include "KonDsp.h"

namespace ks::kon
{
inline const BlockDef& cabDef()
{
    static const BlockDef d { "cab", "Cab", Category::Cab, Flow::Insert,
        "The speaker and the mic", "1x12 open back, 2x12, 4x12 V30",
        { { "size", "Size", 0, 2, 2, "", PKind::Choice, "Small|Medium|Big" },
          { "bright", "Bright", 0, 1, 0.5f, "%" },
          { "room", "Room", 0, 1, 0.1f, "%" } },
        1.2f };
    return d;
}

class Cab final : public Block
{
public:
    static constexpr int kSteps = 5;   // Bright in five steps, crossfaded
    Cab() : Block (cabDef()) {}
    void prepare (float s, int) override
    {
        sr = s;
        taps = std::clamp ((int) std::lround (1024.0 * sr / 48000.0), 256, 2048);
        for (int z = 0; z < 3; ++z)
            for (int b = 0; b < kSteps; ++b) irs[(size_t) z][(size_t) b] = design (z, (float) b / (kSteps - 1));
        hist.assign ((size_t) taps * 2, 0.0f);
        pos = 0;
        curIr = nextIr = &irs[2][2];
        roomLine.prepare ((int) (0.02f * sr) + 8);
        roomLp.set (3200.0f, sr);
        roomG.setTime (0.05f, sr);
        reset();
    }
    void reset() override { std::fill (hist.begin(), hist.end(), 0.0f); roomLine.reset(); roomLp.reset(); fade = 1; roomG.reset (roomT); }
    void update (const float* v) override
    {
        const int z = std::clamp ((int) v[0], 0, 2);
        const int b = std::clamp ((int) std::lround (v[1] * (kSteps - 1)), 0, kSteps - 1);
        if (z != size || b != bright)
        {
            // crossfade to the new IR over 30 ms (both read the same input history)
            if (fade < 1.0f) curIr = nextIr;
            nextIr = &irs[(size_t) z][(size_t) b];
            fade = 0;
            size = z; bright = b;
        }
        roomT = v[2] * 0.45f;
        roomG.set (roomT);
    }
    void process (float* io, int n, const Ctx&) override
    {
        const float step = 1.0f / (0.03f * sr);
        static const float tapsMs[] = { 2.1f, 3.7f, 5.3f, 7.9f, 11.3f, 14.2f };
        static const float tapG[] = { 0.42f, 0.33f, 0.27f, 0.2f, 0.15f, 0.11f };
        for (int i = 0; i < n; ++i)
        {
            hist[(size_t) pos] = hist[(size_t) (pos + taps)] = io[i];
            pos = (pos + 1) % taps;
            float y;
            if (fade < 1.0f)
            {
                const float a = dot (*curIr), b = dot (*nextIr);
                fade = std::min (1.0f, fade + step);
                y = a + (b - a) * fade;
                if (fade >= 1.0f) curIr = nextIr;
            }
            else y = dot (*curIr);
            roomLine.push (y);
            float r = 0;
            for (int t = 0; t < 6; ++t) r += roomLine.at ((int) (tapsMs[t] * 0.001f * sr)) * tapG[t];
            io[i] = y + roomLp.lp (r) * roomG.next();
        }
    }
private:
    // dB response of one cab at frequency f
    static double response (int z, double f, double bright)
    {
        auto peak = [f] (double fc, double db, double q) { const double r = std::log2 (f / fc) * q * 1.4; return db / (1.0 + r * r); };
        double d = 0;
        // the box: a resonant high pass, open back rolling off sooner
        const double fl[] = { 95, 82, 72 }, ql[] = { 0.75, 1.0, 1.35 };
        const double w = f / fl[z];
        const double w2 = w * w;
        d += 10.0 * std::log10 ((w2 * w2) / ((1.0 - w2) * (1.0 - w2) + w2 / (ql[z] * ql[z])));
        if (z == 0) d += 10.0 * std::log10 (std::min (1.0, (f * f) / (110.0 * 110.0)) + 1e-9) * 0.5;   // open back cancels the lows
        if (z == 0) { d += peak (900, -1.5, 1.0) + peak (2200, 3.0, 1.5) + peak (3300, 2.0, 2.5) + peak (5000, -4.0, 2.0); }
        else if (z == 1) { d += peak (700, 1.0, 1.0) + peak (1800, 3.0, 1.2) + peak (2800, 4.0, 2.0) + peak (4200, 2.0, 3.0); }
        else { d += peak (180, 2.0, 1.0) + peak (500, -2.0, 1.0) + peak (1400, 1.5, 1.5) + peak (2600, 6.0, 2.0) + peak (3600, 3.0, 3.0) + peak (4800, -3.0, 3.0); }
        // the top: steep above the cone's limit, which moves up as the mic moves onto the cap
        const double fcs[] = { 5600, 6000, 5200 };
        const double fc = fcs[z] * (0.82 + 0.38 * bright);
        const double r = f / fc;
        d -= 10.0 * std::log10 (1.0 + std::pow (r, 8.0));
        if (f > 8000) d -= 12.0 * std::log2 (f / 8000.0);
        // the mic: off-axis is darker from 1.5 kHz up
        const double sh = (-6.0 + 9.0 * bright);
        d += sh / (1.0 + std::pow (1500.0 / f, 2.0));
        // a real cone's small irregularities above 1 kHz
        if (f > 900)
        {
            const double lf = std::log2 (f);
            d += (1.1 * std::sin (lf * 9.7 + z * 1.3) + 0.6 * std::sin (lf * 23.1 + z * 0.7)) * std::min (1.0, (f - 900.0) / 1500.0);
        }
        return d;
    }
    // newest sample last in the history window; the IR is stored reversed
    float dot (const std::vector<float>& rev) const
    {
        const float* h = hist.data() + pos;
        const float* c = rev.data();
        float a0 = 0, a1 = 0, a2 = 0, a3 = 0;
        int i = 0;
        for (; i + 3 < taps; i += 4) { a0 += h[i] * c[i]; a1 += h[i + 1] * c[i + 1]; a2 += h[i + 2] * c[i + 2]; a3 += h[i + 3] * c[i + 3]; }
        for (; i < taps; ++i) a0 += h[i] * c[i];
        return (a0 + a1) + (a2 + a3);
    }
    std::vector<float> design (int z, float bright) const
    {
        const int nfft = 16384;
        std::vector<double> mag ((size_t) nfft / 2 + 1);
        double acc = 0;
        int cnt = 0;
        for (int i = 0; i <= nfft / 2; ++i)
        {
            const double f = std::max (1.0, (double) i * sr / nfft);
            mag[(size_t) i] = std::max (-120.0, response (z, f, bright));
            if (f > 200 && f < 2500) { acc += mag[(size_t) i]; ++cnt; }
        }
        const double norm = cnt ? acc / cnt : 0;   // loudness-match the cabs on the guitar's band
        for (auto& m : mag) m -= norm;
        auto h = minimumPhase (mag, nfft, taps);
        return std::vector<float> (h.rbegin(), h.rend());
    }
    float sr = 48000, roomT = 0.05f, fade = 1;
    int taps = 1024, size = 2, bright = 2;
    std::array<std::array<std::vector<float>, kSteps>, 3> irs;
    std::vector<float> hist;
    int pos = 0;
    const std::vector<float>* curIr = nullptr;
    const std::vector<float>* nextIr = nullptr;
    Delay roomLine;
    TptOnePole roomLp;
    Smoothed roomG;
};
} // namespace ks::kon
