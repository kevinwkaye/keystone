#pragma once
// Konsole pitch: Sub octave, Octave up, Whammy, Detune.
//
// The shifter under them reads a delay line with two heads, half a window apart, and sizes
// its window to a whole, even number of the note's cycles (the Divebomb lesson), so the two
// heads always land in step: no warble or grain flutter on a held note, and steady sines
// stay steady. The window only changes when a head wraps, so it never jumps.
#include "Block.h"
#include "KonDsp.h"

namespace ks::kon
{
// the note's period, from a quarter-rate copy, about 85 times a second
class PeriodFinder
{
public:
    void prepare (float s) { sr = s; dec = std::max (1, (int) std::lround (sr / 12000.0f)); buf.assign (kWin * 2, 0.0f); reset(); }
    void reset() { std::fill (buf.begin(), buf.end(), 0.0f); pos = 0; cnt = 0; acc = 0; period = 0; lp.reset(); since = 0; }
    void push (float x)
    {
        acc += lp.lp (x);
        if (++cnt < dec) return;
        const float y = acc / (float) dec;
        acc = 0; cnt = 0;
        buf[(size_t) pos] = buf[(size_t) (pos + kWin)] = y;
        pos = (pos + 1) % kWin;
        if (++since >= kHop) { since = 0; analyse(); }
    }
    // in samples at the full rate, 0 when there's no clear note
    float samples() const { return period; }
    void setCutoff () { lp.set (1000.0f, sr); }
private:
    static constexpr int kWin = 512, kHop = 128;
    void analyse()
    {
        const float* w = buf.data() + pos;
        const float rate = sr / (float) dec;
        const int minLag = std::max (2, (int) (rate / 1000.0f)), maxLag = std::min (kWin / 2 - 1, (int) (rate / 55.0f));
        float energy = 0;
        for (int i = 0; i < kWin / 2; ++i) energy += w[i] * w[i];
        if (energy < 1e-6f) { period = 0; return; }
        // cumulative mean normalised difference (YIN), first dip under 0.15
        float run = 0, best = 1, bestLag = 0;
        for (int lag = 1; lag <= maxLag; ++lag)
        {
            float d = 0;
            for (int i = 0; i < kWin / 2; i += 2) { const float e = w[i] - w[i + lag]; d += e * e; }
            run += d;
            const float cm = run > 0 ? d * (float) lag / run : 1;
            if (lag >= minLag && cm < best) { best = cm; bestLag = (float) lag; }
            if (lag >= minLag && cm < 0.15f) { bestLag = (float) lag; best = cm; break; }
        }
        period = best < 0.35f ? bestLag * (float) dec : 0.0f;
    }
    float sr = 48000;
    int dec = 4, pos = 0, cnt = 0, since = 0;
    float acc = 0, period = 0;
    std::vector<float> buf;
    TptOnePole lp;
};

class Shifter
{
public:
    void prepare (float s, float minWindowMs)
    {
        sr = s;
        line.prepare ((int) (0.25f * sr));
        minW = minWindowMs * 0.001f * sr;
        w = minW;
        reset();
    }
    void reset() { line.reset(); ph = 0; wNext = w = minW; }
    void setRatio (float r) { ratio = clampf (r, 0.25f, 4.0f); }
    // period: the note's cycle in samples (0: unknown)
    void setPeriod (float p)
    {
        if (p <= 0) { wNext = minW; return; }
        float k = std::ceil (minW / (2.0f * p)) * 2.0f;   // an even number of cycles
        wNext = std::min (k * p, 0.2f * sr);
    }
    float process (float x)
    {
        line.push (x);
        const float slope = std::fabs (1.0f - ratio);
        if (slope < 1e-5f) return line.read (2.0f);
        ph += slope / w;
        if (ph >= 1.0f) { ph -= 1.0f; w = wNext; }   // a new window only when the first head wraps
        float out = 0;
        for (int h = 0; h < 2; ++h)
        {
            float p = ph + 0.5f * (float) h;
            if (p >= 1.0f) p -= 1.0f;
            const float d = 2.0f + (ratio < 1.0f ? p : 1.0f - p) * w;
            const float g = std::sin (kPi * p);
            out += line.read (d) * g * g;
        }
        return out;
    }
private:
    float sr = 48000, ratio = 1, ph = 0, w = 1000, wNext = 1000, minW = 1000;
    Delay line;
};

// ---------------------------------------------------------------------------------------
// Sub octave: single notes like an OC-2 (a divider on the note's own cycle, so it tracks
// instantly and stays locked) or chords through the shifter
// ---------------------------------------------------------------------------------------
inline const BlockDef& subDef()
{
    static const BlockDef d { "sub", "Sub octave", Category::Pitch, Flow::Insert,
        "An octave down for weight", "Boss OC-2 and EHX POG",
        { { "sub", "Sub", 0, 1, 0.7f, "%" },
          { "dry", "Dry", 0, 1, 1, "%" },
          { "tone", "Tone", 0, 1, 0.4f, "%" },
          { "mode", "Mode", 0, 1, 0, "", PKind::Choice, "Single note|Chords" } },
        0.6f, false, false, 0, 2 };
    return d;
}

class SubOctave final : public Block
{
public:
    SubOctave() : Block (subDef()) {}
    void prepare (float s, int) override
    {
        sr = s;
        shift.prepare (sr, 50.0f); shift.setRatio (0.5f);
        finder.prepare (sr); finder.setCutoff();
        pre1.set (260.0f, sr); pre2.set (260.0f, sr);
        env.set (0.004f, 0.08f, sr);
        reset();
    }
    void reset() override { shift.reset(); finder.reset(); pre1.reset(); pre2.reset(); tone1.reset(); tone2.reset(); env.reset(); state = 1; armed = true; }
    void update (const float* v) override
    {
        subL = v[0]; dryL = v[1]; chords = v[3] > 0.5f;
        const float fc = 120.0f + 900.0f * v[2] * v[2];
        tone1.set (fc, sr); tone2.set (fc, sr);
    }
    void process (float* io, int n, const Ctx&) override
    {
        for (int i = 0; i < n; ++i)
        {
            const float x = io[i];
            float sub;
            if (chords)
            {
                finder.push (x);
                if ((i & 63) == 0) shift.setPeriod (finder.samples());
                sub = shift.process (x);
            }
            else
            {
                const float f = pre2.lp (pre1.lp (x));
                const float e = env.process (f);
                // a Schmitt-triggered flip-flop: flips once per cycle, so the square is an octave down
                const float th = e * 0.25f;
                if (armed && f > th) { state = -state; armed = false; }
                else if (! armed && f < -th) armed = true;
                sub = (float) state * e * 2.2f;
            }
            io[i] = x * dryL + tone2.lp (tone1.lp (sub)) * subL * 1.6f;
        }
    }
private:
    float sr = 48000, subL = 0.7f, dryL = 1;
    bool chords = false, armed = true;
    int state = 1;
    Shifter shift;
    PeriodFinder finder;
    TptOnePole pre1, pre2, tone1, tone2;
    EnvFollow env;
};

// ---------------------------------------------------------------------------------------
// Octave up
// ---------------------------------------------------------------------------------------
inline const BlockDef& octupDef()
{
    static const BlockDef d { "octup", "Octave up", Category::Pitch, Flow::Insert,
        "A clean octave above, chords too", "EHX POG",
        { { "up", "Up", 0, 1, 0.6f, "%" },
          { "dry", "Dry", 0, 1, 1, "%" },
          { "tone", "Tone", 0, 1, 0.6f, "%" } },
        0.8f, false, false, 0, 3 };
    return d;
}

class OctaveUp final : public Block
{
public:
    OctaveUp() : Block (octupDef()) {}
    void prepare (float s, int) override { sr = s; shift.prepare (sr, 30.0f); shift.setRatio (2.0f); finder.prepare (sr); finder.setCutoff(); reset(); }
    void reset() override { shift.reset(); finder.reset(); tone.reset(); }
    void update (const float* v) override { up = v[0]; dry = v[1]; tone.set (2500.0f + 9000.0f * v[2], sr); }
    void process (float* io, int n, const Ctx&) override
    {
        for (int i = 0; i < n; ++i)
        {
            finder.push (io[i]);
            if ((i & 63) == 0) shift.setPeriod (finder.samples());
            io[i] = io[i] * dry + tone.lp (shift.process (io[i])) * up;
        }
    }
private:
    float sr = 48000, up = 0.6f, dry = 1;
    Shifter shift;
    PeriodFinder finder;
    TptOnePole tone;
};

// ---------------------------------------------------------------------------------------
// Whammy: the expression pedal bends to the interval and back, smoothly
// ---------------------------------------------------------------------------------------
inline const BlockDef& whammyDef()
{
    static const BlockDef d { "whammy", "Whammy", Category::Pitch, Flow::Insert,
        "Bend up to two octaves on the pedal", "DigiTech Whammy",
        { { "pos", "Position", 0, 1, 0, "%" },
          { "interval", "Interval", 0, 5, 4, "", PKind::Choice, "-1 oct|-5th|+4th|+5th|+1 oct|+2 oct" },
          { "dry", "Dry", 0, 1, 0, "%" } },
        0.9f, true, false, 0, 3 };
    return d;
}

class Whammy final : public Block
{
public:
    Whammy() : Block (whammyDef()) {}
    void prepare (float s, int) override { sr = s; shift.prepare (sr, 35.0f); finder.prepare (sr); finder.setCutoff(); posS.setTime (0.01f, sr); reset(); }
    void reset() override { shift.reset(); finder.reset(); posS.reset (pos); }
    void update (const float* v) override
    {
        pos = v[0];
        static const float semis[] = { -12, -7, 5, 7, 12, 24 };
        st = semis[std::clamp ((int) v[1], 0, 5)];
        dry = v[2];
    }
    void process (float* io, int n, const Ctx& c) override
    {
        posS.set (c.expr >= 0.0f ? c.expr : pos);
        for (int i = 0; i < n; ++i)
        {
            if ((i & 7) == 0) shift.setRatio (std::pow (2.0f, st * posS.next() / 12.0f)); else posS.next();
            finder.push (io[i]);
            if ((i & 63) == 0) shift.setPeriod (finder.samples());
            io[i] = io[i] * dry + shift.process (io[i]);
        }
    }
private:
    float sr = 48000, pos = 0, st = 12, dry = 0;
    Shifter shift;
    PeriodFinder finder;
    Smoothed posS;
};

// ---------------------------------------------------------------------------------------
// Detune: two voices either side, offset a little in time so they thicken without flanging
// ---------------------------------------------------------------------------------------
inline const BlockDef& detuneDef()
{
    static const BlockDef d { "detune", "Detune", Category::Pitch, Flow::Insert,
        "Thickens chords into a wall", "Eventide micro-pitch",
        { { "cents", "Cents", 3, 25, 9, "" },
          { "mix", "Mix", 0, 1, 0.45f, "%" } },
        0.6f, false, false, 0, 2 };
    return d;
}

class Detune final : public Block
{
public:
    Detune() : Block (detuneDef()) {}
    void prepare (float s, int) override { sr = s; a.prepare (sr, 45.0f); b.prepare (sr, 52.0f); da.prepare ((int) (0.02f * sr)); db.prepare ((int) (0.02f * sr)); reset(); }
    void reset() override { a.reset(); b.reset(); da.reset(); db.reset(); }
    void update (const float* v) override { a.setRatio (std::pow (2.0f, v[0] / 1200.0f)); b.setRatio (std::pow (2.0f, -v[0] / 1200.0f)); mix = v[1]; }
    void process (float* io, int n, const Ctx&) override
    {
        for (int i = 0; i < n; ++i)
        {
            const float x = io[i];
            da.push (a.process (x)); db.push (b.process (x));
            const float wet = 0.5f * (da.at ((int) (0.007f * sr)) + db.at ((int) (0.012f * sr)));
            io[i] = x * (1.0f - 0.4f * mix) + wet * mix * 1.2f;
        }
    }
private:
    float sr = 48000, mix = 0.45f;
    Shifter a, b;
    Delay da, db;
};
} // namespace ks::kon
