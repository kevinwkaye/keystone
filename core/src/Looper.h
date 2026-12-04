#pragma once
// Kuddle's looper (0.6.26). Records what Kuddle puts out and plays it back on top.
//
//   A: record, then overdub (press again to play). Hold A: undo the last layer.
//   B: play or stop.
//   C: Catch. Kuddle is always listening, so this grabs the last 1, 2 or 4 bars you played,
//      cut to the preset's tempo. No need to hit record in time.
//   D: half speed, reverse or tape stop (Looper page picks). Hold D: clear.
//
// Wear ages the loop every pass, as Kuddle's tape would: the top end dulls, it wobbles and the
// odd moment drops out. Dropper mutes the odd beat and Scrambler shuffles beats. The Melt pedal
// darkens and dips the loop. Additive records those changes into the loop as you overdub.
//
// Everything allocates in prepare(). The control thread asks for actions with request(); the
// audio thread picks them up at the start of each block, so nothing waits on a lock.
#include "Dsp.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <vector>

namespace ks
{
class Looper
{
public:
    enum State { Empty = 0, Recording, Playing, Overdubbing, Stopped };
    enum Command { RecDub = 1, PlayStop = 2, Catch = 4, DJob = 8, Clear = 16, Undo = 32 };
    struct Settings
    {
        float bpm = 90, catchBars = 2;
        int speed = 1;            // 0 half, 1 normal, 2 double, 3 free
        float freeSpeed = 1;
        int dDoes = 0;            // 0 half speed, 1 reverse, 2 tape stop
        float wear = 0.3f, dropper = 0, scramble = 0, levelDb = 0;
        bool meltOn = true, additive = false;
        float melt = 0;           // Kuddle's pedal, 0 open to 1 melted
    };
    static constexpr double kMaxSeconds = 32.0;
    static constexpr int kUndo = 6;

    void prepare (float sampleRate)
    {
        sr = sampleRate;
        maxLen = (int) (kMaxSeconds * sr);
        buf.assign ((size_t) maxLen, 0.0f);
        hist.assign ((size_t) maxLen, 0.0f);
        for (auto& u : undo) u.assign ((size_t) maxLen, 0.0f);
        undoLen.fill (0);
        undoCount = undoHead = 0;
        histPos = histFilled = 0;
        len = 0; pos = 0; state = Empty; passes = 0;
        tone.reset(); toneSet = -1;
        dTog = false; tape = 1; dropGain = 1; scrOffset = 0; lastBeat = -1; dropout = 0; wowPhase = 0;
        pending.store (0);
        publish();
    }

    void request (int cmd) { pending.fetch_or (cmd); }

    // a loop from a saved file (the control thread): it waits, stopped, until the next block
    void load (const std::vector<float>& audio)
    {
        if (loading.load()) return;
        incoming.assign (audio.begin(), audio.begin() + (long) std::min<size_t> (audio.size(), (size_t) maxLen));
        loading.store (true);
    }
    // the loop as it is, for saving (the control thread). Only while nothing writes into it.
    bool copyOut (std::vector<float>& out) const
    {
        const int st = stateNow.load();
        if (st == Recording || st == Overdubbing) return false;
        const int n = lenNow.load();
        out.assign (buf.begin(), buf.begin() + n);
        return true;
    }

    // ---- what the phone and the floor show ----
    int stateNow_() const { return stateNow.load(); }
    float lengthSeconds() const { return (float) lenNow.load() / sr; }
    float position() const { return posNow.load(); }
    int layers() const { return layersNow.load(); }
    bool effectOn() const { return dNow.load(); }
    int changes() const { return changed.load(); }   // goes up each time the loop itself changes

    // one block: in is what Kuddle puts out, the loop's own sound is added into out
    void process (const float* in, float* out, int n, const Settings& set)
    {
        if (loading.exchange (false))
        {
            len = (int) incoming.size();
            std::copy (incoming.begin(), incoming.end(), buf.begin());
            pos = 0; passes = 0; state = len > 0 ? Stopped : Empty; undoCount = 0;   // loading isn't a change to save
        }
        const int cmd = pending.exchange (0);
        if (cmd) commands (cmd, set);

        const float beatLen = 60.0f / std::max (30.0f, set.bpm) * sr;
        const float speed = set.speed == 0 ? 0.5f : set.speed == 2 ? 2.0f : set.speed == 3 ? clampf (set.freeSpeed, 0.25f, 2.0f) : 1.0f;
        const float dSpeed = dTog && set.dDoes == 0 ? 0.5f : 1.0f;
        const float dir = dTog && set.dDoes == 1 ? -1.0f : 1.0f;
        const bool tapeStop = dTog && set.dDoes == 2;
        const float tapeStep = 1.0f / ((tapeStop ? 0.7f : 0.35f) * sr);
        const float gainLevel = dbToGain (set.levelDb);
        const float age = std::min (1.0f, (float) passes * set.wear * 0.06f);
        const float meltAmt = set.meltOn ? clampf (set.melt, 0.0f, 1.0f) : 0.0f;
        const float cutoff = 16000.0f * (1.0f - 0.85f * age) * (1.0f - 0.8f * meltAmt) + 300.0f;
        if (std::fabs (cutoff - toneSet) > 5.0f) { tone.setLowPass (cutoff, sr); toneSet = cutoff; }
        const float meltGain = 1.0f - 0.5f * meltAmt;
        const float wowDepth = age * 0.0025f * sr;
        const float dropStep = 1.0f / (0.004f * sr);

        for (int i = 0; i < n; ++i)
        {
            const float x = in[i];
            hist[(size_t) histPos] = x;
            if (++histPos >= maxLen) histPos = 0;
            histFilled = std::min (histFilled + 1, maxLen);

            if (state == Recording)
            {
                buf[(size_t) len] = x;
                if (++len >= maxLen) closeRecording();   // full: it plays
                continue;
            }
            if (state != Playing && state != Overdubbing) continue;

            // tape stop slows to a halt, then starts again with a spin up
            tape += tapeStop ? -tapeStep : tapeStep;
            tape = clampf (tape, 0.0f, 1.0f);

            // beats, counted from the loop's start: Dropper and Scrambler decide at each one
            const int beat = (int) (pos / beatLen);
            if (beat != lastBeat)
            {
                lastBeat = beat;
                dropWant = rng.uni() < set.dropper ? 0.0f : 1.0f;
                const int beats = std::max (1, (int) (len / beatLen));
                scrOffset = rng.uni() < set.scramble ? (float) ((int) (rng.uni() * beats) - beat) * beatLen : 0.0f;
            }
            dropGain += clampf (dropWant - dropGain, -dropStep, dropStep);

            // Wear: a slow wobble and the odd dropout, more each pass
            wowPhase += 0.6f / sr;
            if (wowPhase >= 1.0f) wowPhase -= 1.0f;
            if (dropout <= 0 && age > 0.0f && rng.uni() < age * 0.15f / (0.05f * sr)) dropout = (int) ((0.03f + 0.05f * rng.uni()) * sr);
            float wearGain = 1.0f;
            if (dropout > 0) { --dropout; wearGain = 0.3f; }

            const double at = pos + scrOffset + wowDepth * std::sin (kTwoPi * wowPhase);
            const float raw = read (at);
            const float shaped = tone.lp (raw) * wearGain * meltGain * dropGain;
            const float heard = shaped * tape;
            out[i] += heard * gainLevel;

            if (state == Overdubbing)
            {
                const int w = wrap ((int) pos);
                // Additive prints what you hear into the loop; otherwise the loop stays as it was
                buf[(size_t) w] = (set.additive ? shaped : buf[(size_t) w]) + x;
            }

            pos += (double) speed * dSpeed * dir * tape;
            if (pos >= len) { pos -= len; ++passes; }
            else if (pos < 0) { pos += len; ++passes; }
        }
        publish();
    }

private:
    float sr = 48000;
    int maxLen = 0, len = 0, histPos = 0, histFilled = 0;
    double pos = 0;
    State state = Empty;
    int passes = 0;
    std::vector<float> buf, hist, incoming;
    std::array<std::vector<float>, kUndo> undo;
    std::array<int, kUndo> undoLen {};
    int undoCount = 0, undoHead = 0;
    OnePole tone;
    float toneSet = -1;
    bool dTog = false;
    float tape = 1, dropGain = 1, dropWant = 1, scrOffset = 0, wowPhase = 0;
    int lastBeat = -1, dropout = 0;
    Rng rng;
    int changedCount = 0;
    std::atomic<int> pending { 0 }, stateNow { 0 }, lenNow { 0 }, layersNow { 0 }, changed { 0 };
    std::atomic<float> posNow { 0 };
    std::atomic<bool> dNow { false }, loading { false };

    int wrap (int i) const { return len > 0 ? ((i % len) + len) % len : 0; }
    float read (double at) const
    {
        if (len <= 0) return 0.0f;
        double p = std::fmod (at, (double) len);
        if (p < 0) p += len;
        const int i0 = (int) p;
        const float f = (float) (p - i0);
        const int i1 = i0 + 1 >= len ? 0 : i0 + 1;
        return buf[(size_t) i0] + (buf[(size_t) i1] - buf[(size_t) i0]) * f;
    }
    void pushUndo()
    {
        if (len <= 0) return;
        std::copy (buf.begin(), buf.begin() + len, undo[(size_t) undoHead].begin());
        undoLen[(size_t) undoHead] = len;
        undoHead = (undoHead + 1) % kUndo;
        undoCount = std::min (undoCount + 1, kUndo);
    }
    bool popUndo()
    {
        if (undoCount == 0) return false;
        undoHead = (undoHead + kUndo - 1) % kUndo;
        --undoCount;
        len = undoLen[(size_t) undoHead];
        std::copy (undo[(size_t) undoHead].begin(), undo[(size_t) undoHead].begin() + len, buf.begin());
        if (pos >= len) pos = 0;
        return true;
    }
    // a short fade at both ends of a fresh loop, so the join never clicks
    void edges()
    {
        const int f = std::min (len / 4, (int) (0.004f * sr));
        for (int i = 0; i < f; ++i)
        {
            const float g = (float) i / (float) f;
            buf[(size_t) i] *= g;
            buf[(size_t) (len - 1 - i)] *= g;
        }
    }
    void closeRecording()
    {
        if (len < (int) (0.1f * sr)) { len = 0; state = Empty; return; }   // a stray double tap
        edges();
        pos = 0; passes = 0; lastBeat = -1;
        state = Playing;
        ++changedCount;
    }
    void commands (int cmd, const Settings& set)
    {
        if (cmd & Undo)
        {
            // a layer just started by the same press: drop it, then the layer before
            if (state == Recording) { len = 0; state = Empty; }
            else
            {
                if (state == Overdubbing) { popUndo(); state = Playing; }
                if (popUndo()) ++changedCount;
                if (len <= 0) state = Empty;
            }
            return;
        }
        if (cmd & Clear) { pushUndo(); len = 0; pos = 0; state = Empty; ++changedCount; return; }
        if (cmd & Catch)
        {
            const int want = (int) (set.catchBars * 4.0f * 60.0f / std::max (30.0f, set.bpm) * sr);
            const int n = std::min ({ want, histFilled, maxLen });
            if (n < (int) (0.1f * sr)) return;
            pushUndo();
            for (int i = 0; i < n; ++i) buf[(size_t) i] = hist[(size_t) ((histPos - n + i + maxLen) % maxLen)];
            len = n;
            edges();
            pos = 0; passes = 0; lastBeat = -1; tape = 1;
            state = Playing;
            ++changedCount;
        }
        if (cmd & RecDub)
        {
            if (state == Empty) { len = 0; state = Recording; undoCount = 0; }
            else if (state == Recording) closeRecording();
            else if (state == Playing || state == Stopped) { pushUndo(); state = Overdubbing; }
            else if (state == Overdubbing) { state = Playing; ++changedCount; }
        }
        if (cmd & PlayStop)
        {
            if (state == Recording) closeRecording();
            else if (state == Playing || state == Overdubbing) { if (state == Overdubbing) ++changedCount; state = Stopped; pos = 0; lastBeat = -1; }
            else if (state == Stopped) { state = Playing; tape = 1; }
        }
        if (cmd & DJob) dTog = ! dTog;
    }
    void publish()
    {
        stateNow.store ((int) state);
        lenNow.store (len);
        posNow.store (len > 0 ? (float) (pos / len) : 0.0f);
        layersNow.store (len > 0 ? undoCount + 1 + (state == Overdubbing ? 0 : 0) : 0);
        dNow.store (dTog);
        changed.store (changedCount);
    }
};
} // namespace ks
