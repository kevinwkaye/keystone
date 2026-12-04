#pragma once
// Konsole (0.7.0): the DSP toolkit every Konsole block is built from.
//
// Everything here is header-only, allocation-free once prepared, and safe on the audio
// thread. The building blocks a boutique pedal needs and a cheap one skips:
//  - polyphase IIR half-band oversampling, 2x, 4x and 8x, so nothing that distorts aliases
//  - first-order antiderivative (ADAA) clippers on top, for the last of the fizz
//  - zero-delay-feedback (TPT) filters that stay stable at any resonance or sweep speed
//  - fractional delay lines with Hermite reads, for clean modulation and pitch bends
//  - LFOs with real shapes (lamp pulse, softened square, random wander)
//  - a minimum-phase FIR for the cabs, from a designed response, with no latency
#include "../Dsp.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

namespace ks::kon
{
constexpr float kPi = 3.14159265358979f;
constexpr double kPiD = 3.14159265358979323846;

inline float fastTanh (float x)
{
    // Pade 7/6, exact to about 1e-4 inside +-4.97 and clamped outside: cheap and smooth
    if (x > 4.97f) return 1.0f;
    if (x < -4.97f) return -1.0f;
    const float x2 = x * x;
    return x * (135135.0f + x2 * (17325.0f + x2 * (378.0f + x2))) / (135135.0f + x2 * (62370.0f + x2 * (3150.0f + x2 * 28.0f)));
}

// ---------------------------------------------------------------------------------------
// Polyphase IIR half-band filters (after Laurent de Soras' HIIR design): two chains of
// first-order allpasses. Elliptic, so a handful of coefficients reach over 100 dB of
// stopband, with a phase response, not a delay: no added latency to speak of.
// ---------------------------------------------------------------------------------------
namespace hb
{
inline double ipowp (double x, long n)
{
    double z = 1.0;
    while (n != 0) { if (n & 1) z *= x; n >>= 1; x *= x; }
    return z;
}
inline void transition (double& k, double& q, double tbw)
{
    k = std::tan ((1.0 - tbw * 2.0) * kPiD / 4.0);
    k *= k;
    const double kk = std::pow (1.0 - k * k, 0.25);
    const double e = 0.5 * (1.0 - kk) / (1.0 + kk);
    const double e2 = e * e, e4 = e2 * e2;
    q = e * (1.0 + e4 * (2.0 + e4 * (15.0 + 150.0 * e4)));
}
inline double accNum (double q, int order, int c)
{
    int i = 0, j = 1;
    double acc = 0, t;
    do { t = ipowp (q, (long) i * (i + 1)) * std::sin ((i * 2 + 1) * c * kPiD / order) * j; acc += t; j = -j; ++i; }
    while (std::fabs (t) > 1e-100 && i < 1000);
    return acc;
}
inline double accDen (double q, int order, int c)
{
    int i = 1, j = -1;
    double acc = 0, t;
    do { t = ipowp (q, (long) i * i) * std::cos (i * 2 * c * kPiD / order) * j; acc += t; j = -j; ++i; }
    while (std::fabs (t) > 1e-100 && i < 1000);
    return acc;
}
// nCoefs allpass coefficients for a half-band filter with transition band tbw (0..0.5 of
// the low rate's Nyquist), interleaved: even ones on path 0, odd ones on path 1
inline std::vector<float> design (int nCoefs, double tbw)
{
    double k, q;
    transition (k, q, tbw);
    const int order = nCoefs * 2 + 1;
    std::vector<float> c ((size_t) nCoefs);
    for (int i = 0; i < nCoefs; ++i)
    {
        const double num = accNum (q, order, i + 1) * std::pow (q, 0.25);
        const double den = accDen (q, order, i + 1) + 0.5;
        const double ww = num / den, w2 = ww * ww;
        const double x = std::sqrt ((1.0 - w2 * k) * (1.0 - w2 / k)) / (1.0 + w2);
        c[(size_t) i] = (float) ((1.0 - x) / (1.0 + x));
    }
    return c;
}
} // namespace hb

// One 2x stage: up() turns a sample into two, down() two into one
class HalfBand
{
public:
    static constexpr int kMax = 12;
    void design (int nCoefs, double tbw)
    {
        n = std::min (nCoefs, kMax);
        const auto c = hb::design (n, tbw);
        for (int i = 0; i < n; ++i) coef[i] = c[(size_t) i];
        reset();
    }
    void reset() { std::fill (std::begin (ux), std::end (ux), 0.0f); std::fill (std::begin (uy), std::end (uy), 0.0f); std::fill (std::begin (dx), std::end (dx), 0.0f); std::fill (std::begin (dy), std::end (dy), 0.0f); }
    void up (float x, float& o0, float& o1)
    {
        float a = x, b = x;
        for (int i = 0; i < n; i += 2) { const float y = (a - uy[i]) * coef[i] + ux[i]; ux[i] = a; uy[i] = y; a = y; }
        for (int i = 1; i < n; i += 2) { const float y = (b - uy[i]) * coef[i] + ux[i]; ux[i] = b; uy[i] = y; b = y; }
        o0 = a; o1 = b;
    }
    float down (float i0, float i1)
    {
        float a = i1, b = i0;
        for (int i = 0; i < n; i += 2) { const float y = (a - dy[i]) * coef[i] + dx[i]; dx[i] = a; dy[i] = undenorm (y); a = y; }
        for (int i = 1; i < n; i += 2) { const float y = (b - dy[i]) * coef[i] + dx[i]; dx[i] = b; dy[i] = undenorm (y); b = y; }
        return 0.5f * (a + b);
    }
private:
    int n = 0;
    float coef[kMax] {};
    float ux[kMax] {}, uy[kMax] {}, dx[kMax] {}, dy[kMax] {};
};

// 1x, 2x, 4x, 8x or 16x. The first stage is the steep one (it guards the audio band); later
// stages only guard what the first already left alone, so they are cheap.
class Oversampler
{
public:
    void prepare (int factor_, int maxBlock)
    {
        factor = factor_ <= 1 ? 1 : factor_ <= 2 ? 2 : factor_ <= 4 ? 4 : factor_ <= 8 ? 8 : 16;
        stages = factor == 1 ? 0 : factor == 2 ? 1 : factor == 4 ? 2 : factor == 8 ? 3 : 4;
        st[0].design (12, 0.0215);   // about 120 dB down, passband to 20.6 kHz at 44.1 or 48 kHz
        st[1].design (6, 0.255);
        st[2].design (4, 0.37);
        st[3].design (3, 0.43);
        buf.assign ((size_t) maxBlock * 16 + 16, 0.0f);
        tmp.assign ((size_t) maxBlock * 16 + 16, 0.0f);
    }
    int ratio() const { return factor; }
    void reset() { for (auto& s : st) s.reset(); }
    // n samples in, n * ratio() out (in data())
    float* up (const float* in, int n)
    {
        if (stages == 0) { std::copy (in, in + n, buf.begin()); return buf.data(); }
        float* src = tmp.data();
        float* dst = buf.data();
        std::copy (in, in + n, src);
        int len = n;
        for (int s = 0; s < stages; ++s)
        {
            for (int i = 0; i < len; ++i) st[s].up (src[i], dst[2 * i], dst[2 * i + 1]);
            len *= 2;
            std::swap (src, dst);
        }
        if (src != buf.data()) std::copy (src, src + len, buf.data());
        return buf.data();
    }
    void down (float* out, int n)
    {
        if (stages == 0) { std::copy (buf.begin(), buf.begin() + n, out); return; }
        float* src = buf.data();
        float* dst = tmp.data();
        int len = n * factor;
        for (int s = stages - 1; s >= 0; --s)
        {
            len /= 2;
            for (int i = 0; i < len; ++i) dst[i] = st[s].down (src[2 * i], src[2 * i + 1]);
            std::swap (src, dst);
        }
        std::copy (src, src + n, out);
    }
    float* data() { return buf.data(); }
private:
    int factor = 1, stages = 0;
    HalfBand st[4];
    std::vector<float> buf, tmp;
};

// ---------------------------------------------------------------------------------------
// Clippers with first-order antiderivative anti-aliasing (ADAA). Each remembers its last
// input and the antiderivative there; close inputs fall back to the plain curve.
// ---------------------------------------------------------------------------------------
struct AdaaTanh
{
    float x1 = 0, F1 = 0;
    static float F (float x) { const float a = std::fabs (x); return a > 12.0f ? a - 0.6931472f : std::log (std::cosh (x)); }
    float process (float x)
    {
        const float Fx = F (x);
        const float d = x - x1;
        const float y = std::fabs (d) < 1.0e-4f ? fastTanh (0.5f * (x + x1)) : (Fx - F1) / d;
        x1 = x; F1 = Fx;
        return y;
    }
    void reset() { x1 = F1 = 0; }
};

// x / (1 + |x|)^(1/k)-like soft knee with a hard ceiling: diodes in a feedback loop
struct AdaaSoft
{
    float x1 = 0, F1 = 0;
    static float f (float x) { return x / (1.0f + std::fabs (x)); }
    static float F (float x) { const float a = std::fabs (x); return a - std::log1p (a); }
    float process (float x)
    {
        const float Fx = F (x);
        const float d = x - x1;
        const float y = std::fabs (d) < 1.0e-4f ? f (0.5f * (x + x1)) : (Fx - F1) / d;
        x1 = x; F1 = Fx;
        return y;
    }
    void reset() { x1 = F1 = 0; }
};

// hard clip at +-1 (op-amp rails, silicon to ground pushed hard)
struct AdaaHard
{
    float x1 = 0, F1 = 0;
    static float f (float x) { return clampf (x, -1.0f, 1.0f); }
    static float F (float x) { const float a = std::fabs (x); return a <= 1.0f ? 0.5f * x * x : a - 0.5f; }
    float process (float x)
    {
        const float Fx = F (x);
        const float d = x - x1;
        const float y = std::fabs (d) < 1.0e-4f ? f (0.5f * (x + x1)) : (Fx - F1) / d;
        x1 = x; F1 = Fx;
        return y;
    }
    void reset() { x1 = F1 = 0; }
};

// a pair of diodes to ground, each side with its own knee (asymmetry, germanium or silicon):
// a smooth exponential-style curve, y = sign * k * (1 - exp(-|x|/k))
struct DiodePair
{
    float kPos = 1.0f, kNeg = 1.0f;
    float x1 = 0, F1 = 0;
    void set (float pos, float neg) { kPos = std::max (0.05f, pos); kNeg = std::max (0.05f, neg); }
    float f (float x) const { return x >= 0 ? kPos * (1.0f - std::exp (-x / kPos)) : -kNeg * (1.0f - std::exp (x / kNeg)); }
    float F (float x) const
    {
        if (x >= 0) return kPos * (x + kPos * std::exp (-x / kPos) - kPos);
        return kNeg * (-x + kNeg * std::exp (x / kNeg) - kNeg);
    }
    float process (float x)
    {
        const float Fx = F (x);
        const float d = x - x1;
        const float y = std::fabs (d) < 1.0e-4f ? f (0.5f * (x + x1)) : (Fx - F1) / d;
        x1 = x; F1 = Fx;
        return y;
    }
    void reset() { x1 = F1 = 0; }
};

// ---------------------------------------------------------------------------------------
// Zero-delay-feedback filters (Zavalishin's TPT forms)
// ---------------------------------------------------------------------------------------
struct TptOnePole
{
    float g = 0, s = 0;
    void set (float f, float sr) { const float w = std::tan (kPi * clampf (f, 5.0f, sr * 0.49f) / sr); g = w / (1.0f + w); }
    float lp (float x) { const float v = (x - s) * g; const float y = v + s; s = undenorm (y + v); return y; }
    float hp (float x) { return x - lp (x); }
    void reset() { s = 0; }
};

struct TptSvf
{
    float g = 0, k = 1.4142f, a1 = 0, a2 = 0, a3 = 0, ic1 = 0, ic2 = 0;
    float lp = 0, bp = 0, hp = 0;
    // res 0..1 (1 = self-oscillation edge)
    void set (float f, float q, float sr)
    {
        g = std::tan (kPi * clampf (f, 5.0f, sr * 0.49f) / sr);
        k = 1.0f / std::max (0.02f, q);
        a1 = 1.0f / (1.0f + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }
    void process (float x)
    {
        const float v3 = x - ic2;
        const float v1 = a1 * ic1 + a2 * v3;
        const float v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = undenorm (2.0f * v1 - ic1);
        ic2 = undenorm (2.0f * v2 - ic2);
        lp = v2; bp = v1; hp = x - k * v1 - v2;
    }
    void reset() { ic1 = ic2 = 0; lp = bp = hp = 0; }
};

// first-order allpass (phaser stages, vibe stages): y = a*x + x1 - a*y1
struct Allpass1
{
    float a = 0, x1 = 0, y1 = 0;
    void setFreq (float f, float sr) { const float t = std::tan (kPi * clampf (f, 10.0f, sr * 0.45f) / sr); a = (t - 1.0f) / (t + 1.0f); }
    float process (float x) { const float y = a * x + x1 - a * y1; x1 = x; y1 = undenorm (y); return y; }
    void reset() { x1 = y1 = 0; }
};

// ---------------------------------------------------------------------------------------
// Delay line: power-of-two ring, integer and Hermite reads
// ---------------------------------------------------------------------------------------
class Delay
{
public:
    void prepare (int maxSamples)
    {
        int size = 1;
        while (size < maxSamples + 4) size <<= 1;
        buf.assign ((size_t) size, 0.0f);
        mask = size - 1;
        pos = 0;
    }
    void reset() { std::fill (buf.begin(), buf.end(), 0.0f); }
    void push (float x) { pos = (pos + 1) & mask; buf[(size_t) pos] = x; }
    float at (int d) const { return buf[(size_t) ((pos - d) & mask)]; }
    // d samples back, fractional, d >= 1
    float read (float d) const
    {
        d = std::max (1.0f, std::min (d, (float) (mask - 3)));
        const int i = (int) d;
        const float f = d - (float) i;
        const float xm1 = at (i - 1), x0 = at (i), x1 = at (i + 1), x2 = at (i + 2);
        const float c1 = 0.5f * (x1 - xm1);
        const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
        const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
        return ((c3 * f + c2) * f + c1) * f + x0;
    }
    int capacity() const { return mask - 3; }
private:
    std::vector<float> buf;
    int mask = 0, pos = 0;
};

// ---------------------------------------------------------------------------------------
// LFO with musical shapes. phase 0..1.
// ---------------------------------------------------------------------------------------
enum class Wave { Sine = 0, Triangle, SoftSquare, Lamp, Saw, Random };

struct Lfo
{
    double phase = 0;
    float rndA = 0, rndB = 0, rndOut = 0;
    Rng rng;
    void reset (double p = 0) { phase = p; }
    // advance by n samples at rate hz, return the value at the start of the block in -1..1
    float tick (float hz, int n, float sr, Wave w)
    {
        const float v = shape (w);
        const double inc = (double) hz * n / sr;
        phase += inc;
        if (phase >= 1.0) { phase -= std::floor (phase); rndA = rndB; rndB = rng.bi(); }
        return v;
    }
    float shape (Wave w) const
    {
        const float p = (float) phase;
        switch (w)
        {
            case Wave::Sine: return std::sin (2.0f * kPi * p);
            case Wave::Triangle: return p < 0.5f ? 4.0f * p - 1.0f : 3.0f - 4.0f * p;
            case Wave::SoftSquare: return fastTanh (6.0f * std::sin (2.0f * kPi * p)) * 1.0f;   // a square with its corners rounded: no clicks
            case Wave::Lamp:
            {
                // an incandescent lamp driven by a sine: quick to brighten, slow to fade, so
                // the light cells see a lopsided pulse (the Uni-Vibe's throb)
                const float s = 0.5f + 0.5f * std::sin (2.0f * kPi * p);
                const float lit = std::pow (s, 0.55f);
                return 2.0f * lit - 1.0f;
            }
            case Wave::Saw: return 2.0f * p - 1.0f;
            case Wave::Random:
            {
                const float t = smoothstep (p);
                return rndA + (rndB - rndA) * t;
            }
        }
        return 0.0f;
    }
};

// ---------------------------------------------------------------------------------------
// Envelope follower with separate attack and release (peak), and a level detector
// ---------------------------------------------------------------------------------------
struct EnvFollow
{
    float env = 0, att = 0, rel = 0;
    void set (float attackS, float releaseS, float sr) { att = onePoleCoef (attackS, sr); rel = onePoleCoef (releaseS, sr); }
    float process (float x)
    {
        const float a = std::fabs (x);
        const float c = a > env ? att : rel;
        env = undenorm (a + (env - a) * c);
        return env;
    }
    void reset() { env = 0; }
};

// ---------------------------------------------------------------------------------------
// Radix-2 FFT (for designing cabinets at prepare time, never on the audio thread)
// ---------------------------------------------------------------------------------------
inline void fft (std::vector<std::complex<double>>& a, bool inverse)
{
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i)
    {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap (a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1)
    {
        const double ang = 2.0 * kPiD / (double) len * (inverse ? 1.0 : -1.0);
        const std::complex<double> wl (std::cos (ang), std::sin (ang));
        for (size_t i = 0; i < n; i += len)
        {
            std::complex<double> w (1.0);
            for (size_t j = 0; j < len / 2; ++j)
            {
                const auto u = a[i + j], v = a[i + j + len / 2] * w;
                a[i + j] = u + v;
                a[i + j + len / 2] = u - v;
                w *= wl;
            }
        }
    }
    if (inverse) for (auto& x : a) x /= (double) n;
}

// A minimum-phase impulse response from a magnitude response (dB at each FFT bin up to
// Nyquist), by the real cepstrum. Minimum phase puts all the energy up front: a cab IR with
// no pre-ring and no latency.
inline std::vector<float> minimumPhase (const std::vector<double>& magDb, int nFft, int taps)
{
    std::vector<std::complex<double>> c ((size_t) nFft);
    const int half = nFft / 2;
    for (int i = 0; i <= half; ++i)
    {
        const double lm = std::log (std::max (1.0e-9, std::pow (10.0, magDb[(size_t) i] / 20.0)));
        c[(size_t) i] = lm;
        if (i > 0 && i < half) c[(size_t) (nFft - i)] = lm;
    }
    fft (c, true);   // real cepstrum
    for (int i = 1; i < half; ++i) { c[(size_t) i] *= 2.0; c[(size_t) (nFft - i)] = 0.0; }
    for (int i = half + 1; i < nFft; ++i) c[(size_t) i] = 0.0;
    fft (c, false);
    for (auto& x : c) x = std::exp (x);
    fft (c, true);
    std::vector<float> h ((size_t) taps);
    for (int i = 0; i < taps; ++i)
    {
        // a gentle half-Hann on the last eighth so the truncation never rings
        const int fadeStart = taps - taps / 8;
        const double w = i < fadeStart ? 1.0 : 0.5 * (1.0 + std::cos (kPiD * (i - fadeStart) / (double) (taps - fadeStart)));
        h[(size_t) i] = (float) (c[(size_t) i].real() * w);
    }
    return h;
}

// Direct-form FIR, four accumulators so the compiler vectorises it: zero latency
class Fir
{
public:
    void set (const std::vector<float>& h)
    {
        taps = (int) h.size();
        coef.assign (h.rbegin(), h.rend());   // reversed, so the inner loop reads both forwards
        hist.assign ((size_t) taps * 2, 0.0f);
        pos = 0;
    }
    void reset() { std::fill (hist.begin(), hist.end(), 0.0f); }
    float process (float x)
    {
        hist[(size_t) pos] = hist[(size_t) (pos + taps)] = x;
        pos = (pos + 1) % taps;
        const float* hs = hist.data() + pos;
        const float* c = coef.data();
        float a0 = 0, a1 = 0, a2 = 0, a3 = 0;
        int i = 0;
        for (; i + 3 < taps; i += 4) { a0 += hs[i] * c[i]; a1 += hs[i + 1] * c[i + 1]; a2 += hs[i + 2] * c[i + 2]; a3 += hs[i + 3] * c[i + 3]; }
        for (; i < taps; ++i) a0 += hs[i] * c[i];
        return (a0 + a1) + (a2 + a3);
    }
    int length() const { return taps; }
private:
    int taps = 0, pos = 0;
    std::vector<float> coef, hist;
};

// Biquad in double precision: for low, narrow filters (hum notches) where float coefficients
// near the unit circle would wander
struct BiquadD
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    void reset() { z1 = z2 = 0; }
    float process (float xf)
    {
        const double x = xf;
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return (float) y;
    }
    void peak (double f, double q, double db, double sr)
    {
        const double A = std::pow (10.0, db / 40.0), w = 2.0 * kPiD * f / sr, al = std::sin (w) / (2.0 * q), cw = std::cos (w);
        const double a0 = 1.0 + al / A;
        b0 = (1.0 + al * A) / a0; b1 = -2.0 * cw / a0; b2 = (1.0 - al * A) / a0; a1 = -2.0 * cw / a0; a2 = (1.0 - al / A) / a0;
    }
};

// soft ceiling for feedback loops: linear to 0.5, then rounds over towards 1.0
inline float loopSat (float x)
{
    const float a = std::fabs (x);
    if (a < 0.5f) return x;
    const float t = (a - 0.5f) * 2.0f;
    return std::copysign (0.5f + 0.5f * fastTanh (t), x);
}

// exponential map of a 0..1 control onto lo..hi (frequencies, times)
inline float expMap (float t, float lo, float hi) { return lo * std::pow (hi / lo, clampf (t, 0.0f, 1.0f)); }
} // namespace ks::kon
