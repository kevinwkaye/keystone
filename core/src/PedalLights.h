#pragma once
// Every light on the pedal's top plate, from one Input: Hev's two eyes (HevEyes.h),
// four status lights, a meter of seven and one light above each footswitch. The lights
// are one strand of WS2812 dots, so the result is a frame in the order the wire visits
// them under the lid:
//
//   0 left eye, 1 right eye, 2 Phone, 3 Watch, 4 Projector, 5 Audio,
//   6 meter 7, 7 footswitch D, 8 meter 6, 9 meter 5, 10 footswitch C, 11 meter 4,
//   12 meter 3, 13 footswitch B, 14 meter 2, 15 meter 1, 16 footswitch A,
//   17 to 19 spares coiled underneath (always off)
//
// Meter 1 is the left of the seven. Since housing v1.2 (0.6.18) the meter is 20 mm a light
// and B sits between meter 3 and meter 2, so no hidden spacer is needed between A and B.
//
// What they show:
//   Phone      on while a phone is connected
//   Watch      dim while a watch is connected, bright while it's live (C held in Grit)
//   Projector  on while the projector's HDMI is connected
//   Audio      green fine, amber busy or hot, red a dropout or no audio
//   Meter      the expression pedal's (or the watch's) amount, filling from the left in
//              the bank's colour. In Song mode otherwise a four-bar phrase counter from
//              the moment the part was picked: green filling over the first three bars,
//              purple flashing on every beat of the fourth. Off in the tuner.
//   Footswitch Stomp mode: A to C in the bank's colour, bright when the effect is on and
//              faint when it's off. When it's off here but on in another bank, a faint
//              glow in that bank's colour instead (both other banks: they take turns).
//              Glow's A (Speckle) pulses slowly while Speckle's Hold is on.
//              D warm white when the drone is held. Grit's A paler for Edge, full for
//              Drive (0.6.19). Song mode: A and C faint green, B
//              green while there's a next part, D the drone. Tuner: all faint white, as
//              any tap leaves it. Kuddle: amber, bright for each switch's effect when on.
//
//   Hold jobs (0.6.19), teal for all of them:
//              a latched one on (Gloss on Grit's B, Slap on D) winks teal for a moment
//              every two seconds over the switch's own state; one that runs only while
//              held (brake or runaway on C, Speckle Hold on B, watch live on C, Kuddle's
//              squeeze on D) is solid teal. Holding A and B (or Kuddle's C and D) fills the
//              meter white over the second it takes. Tap tempo: everything dims but B,
//              which flashes on the tempo you've tapped, and the meter flashes with it.
//
// Pure logic, no hardware: PixelLink sends the frame to the Pixel Trinkey.

#include "HevEyes.h"

#include <array>
#include <cmath>

namespace ks::lights
{
using eyes::Rgb;
constexpr int kPixels = 20;
using Frame = std::array<Rgb, kPixels>;

// where each light sits on the strand
namespace at
{
    constexpr int leftEye = 0, rightEye = 1, phone = 2, watch = 3, projector = 4, audio = 5;
    constexpr int meter[7] = { 15, 14, 12, 11, 9, 8, 6 };   // meter 1 (left) to meter 7
    constexpr int foot[4] = { 16, 13, 10, 7 };              // A, B, C, D
    constexpr int spares[3] = { 17, 18, 19 };
}

constexpr Rgb kStatus  { 0, 200, 120 };
constexpr Rgb kOk      { 0, 255, 0 };
constexpr Rgb kBusy    { 255, 120, 0 };
constexpr Rgb kBad     { 255, 0, 0 };
constexpr Rgb kWhite   { 255, 200, 140 };   // warm, like the screen's cream
constexpr Rgb kHold    { 0, 255, 160 };     // every hold job (0.6.19)
constexpr Rgb kEdge    { 255, 140, 60 };    // Grit's A on Edge: paler than Drive's orange
constexpr Rgb kFill    { 255, 243, 228 };   // the meter filling during a two-switch hold
constexpr double kWinkEvery = 2.0, kWinkFor = 0.15;
constexpr Rgb kBank[3] = { eyes::kGrit, eyes::kGroove, eyes::kGlow };

constexpr float kFaint = 0.06f;      // an effect that's off: just enough to see the job
constexpr float kElsewhere = 0.22f;  // on in another bank
constexpr float kWatchReady = 0.25f;

struct Input
{
    eyes::Input eyes;                 // rig, foot mode, bank, tuner, tempo, now, brightness
    bool phone = false, watch = false, watchLive = false, projector = false;
    int audio = 0;                    // 0 fine, 1 busy or hot, 2 a dropout or no audio
    bool pedalShow = false;           // the pedal (or the watch) is working its job
    float pedal = 0;                  // and its amount, 0..1
    double partStartedAt = 0;         // Song mode's phrase counter starts here (same clock as now)
    bool fx[3][3] {};                 // [bank][A to C] effect on
    bool drone = false;
    bool speckleHold = false;         // Speckle's Hold: Glow's A pulses while Speckle is on
    bool nextPart = false;            // Song mode: B has a part to go to
    bool kuddle[4] {};                // Kuddle: Mute, Auto wah, Room, Tape on
    // hold jobs (0.6.19)
    bool gloss = false, slap = false;
    int driveVoice = 0;               // Grit's A: 0 Edge, 1 Drive
    bool tapping = false;             // tap tempo armed
    double lastTap = -10;             // the last tap, same clock as now
    float combo = -1;                 // a two-switch hold on its way, 0..1; -1 none
    // 0.6.21
    bool inputMeter = true;           // Stomp: the meter shows your input level when it has nothing else to show
    float inputDb = -100;             // the input's peak, held and falling
    bool ripple = true;               // each note sends a pulse along the footswitch lights
    double lastOnset = -10;           // the last note start, same clock as now
    float onsetStrength = 0;          // how hard, 0..1
    double wipeAt = -10;              // Song mode: a new song (green) or part (purple) wipes across
    bool wipePart = false;
    float sleep = 0;                  // 0 awake, 1 asleep: everything breathes, dim
    double goodbyeAt = -1;            // shutting down: the rainbow runs right to left and fades
};

// where each dot sits across the lid, x in mm from the left (housing v1.2); the spares -1
constexpr float kX[kPixels] = { 110, 130, 156, 156, 156, 156, 170, 185.5f, 150, 130, 132.5f, 110, 90, 79.5f, 70, 50, 26.5f, -1, -1, -1 };
constexpr float kLeft = 26.5f, kRight = 185.5f;

// round the rainbow, h 0..1
inline Rgb rainbow (float h)
{
    h = h - std::floor (h);
    const float r = std::clamp (std::abs (h * 6.0f - 3.0f) - 1.0f, 0.0f, 1.0f);
    const float g = std::clamp (2.0f - std::abs (h * 6.0f - 2.0f), 0.0f, 1.0f);
    const float b = std::clamp (2.0f - std::abs (h * 6.0f - 4.0f), 0.0f, 1.0f);
    return { (uint8_t) (r * 255), (uint8_t) (g * 255), (uint8_t) (b * 255) };
}

// The goodbye: the start-up wave played backwards, right to left, fading out (about 1.6 s)
constexpr double kGoodbyeFor = 1.6;
inline Frame goodbye (double t, float brightness)
{
    Frame f {};
    const float span = kRight - kLeft, width = 40.0f;
    const float head = kRight + width - (float) (t / 1.1) * (span + 2 * width);
    const float fade = (float) std::clamp (1.0 - (t - 0.9) / 0.7, 0.0, 1.0);
    for (int i = 0; i < kPixels; ++i)
    {
        if (kX[i] < 0) continue;
        const float d = std::abs (kX[i] - head) / width;
        const float band = d < 1 ? (1 - d) * (1 - d) : 0;
        const float level = (0.04f + 0.96f * band) * fade;
        f[(size_t) i] = eyes::scale (rainbow ((kX[i] - kLeft) / span * 0.82f + (float) t * 0.35f), level * brightness);
    }
    return f;
}

inline Frame frame (const Input& in)
{
    using eyes::scale;
    Frame f {};
    const auto pair = eyes::colours (in.eyes);   // already at the overall brightness
    f[at::leftEye] = pair[0];
    f[at::rightEye] = pair[1];

    const float k = in.eyes.brightness;
    auto put = [&] (int i, Rgb c, float level) { f[(size_t) i] = scale (c, level * k); };

    // status
    if (in.phone) put (at::phone, kStatus, 1.0f);
    if (in.watch || in.watchLive) put (at::watch, kStatus, in.watchLive ? 1.0f : kWatchReady);
    if (in.projector) put (at::projector, kStatus, 1.0f);
    put (at::audio, in.audio >= 2 ? kBad : in.audio == 1 ? kBusy : kOk, 1.0f);

    const bool tuner = in.eyes.tuner;
    const bool kuddle = in.eyes.rig == 1;
    const bool kal = in.eyes.rig == 2;   // Kaleidoscope: the plugin owns the switches
    const bool song = ! kuddle && ! kal && in.eyes.footMode == 1;
    const int bank = std::clamp (in.eyes.bank, 0, 2);

    const bool wink = std::fmod (std::max (0.0, in.eyes.now), kWinkEvery) < kWinkFor;
    const int held = in.eyes.held;
    // tap tempo's beat: a flash on each beat from your last tap
    float beatPulse = 0;
    if (in.tapping)
    {
        const double beatLen = 60.0 / std::clamp ((double) in.eyes.bpm, 40.0, 240.0);
        const double ph = std::max (0.0, in.eyes.now - in.lastTap) / beatLen;
        beatPulse = (float) std::exp (-(ph - std::floor (ph)) * 6.0);
    }

    // meter
    if (in.combo >= 0)
    {
        const int lit = (int) std::lround (std::clamp (in.combo, 0.0f, 1.0f) * 7.0f);
        for (int i = 0; i < 7; ++i) if (i < lit) put (at::meter[i], kFill, 1.0f);
    }
    else if (in.tapping && ! tuner)
    {
        for (int i = 0; i < 7; ++i) put (at::meter[i], kWhite, 0.1f + 0.9f * beatPulse);
    }
    else if (! tuner)
    {
        if (in.pedalShow)
        {
            const int lit = (int) std::lround (std::clamp (in.pedal, 0.0f, 1.0f) * 7.0f);
            const Rgb c = kuddle ? eyes::kKuddle : kal ? in.eyes.kal : kBank[bank];
            for (int i = 0; i < 7; ++i) if (i < lit) put (at::meter[i], c, 1.0f);
        }
        else if (song)
        {
            const double beatLen = 60.0 / std::clamp ((double) in.eyes.bpm, 40.0, 240.0);
            const double beats = std::max (0.0, in.eyes.now - in.partStartedAt) / beatLen;
            const int inPhrase = (int) std::fmod (std::floor (beats), 16.0);   // 0..15
            if (inPhrase >= 12)
            {
                // the fourth bar: every light flashes purple on the beat
                const float t = (float) (beats - std::floor (beats));
                const float pulse = 0.25f + 0.75f * std::exp (-t * 4.0f);
                for (int i = 0; i < 7; ++i) put (at::meter[i], eyes::kSongPurple, pulse);
            }
            else
            {
                const int lit = 1 + inPhrase * 7 / 12;   // 1 on the first beat, 7 by the end of bar three
                for (int i = 0; i < 7; ++i) if (i < lit) put (at::meter[i], eyes::kSongGreen, 0.8f);
            }
        }
        else if (in.inputMeter)
        {
            // your input: green up to five, amber at six, red at seven (the last 1.5 dB)
            static const float steps[7] = { -42, -30, -21, -14, -8, -4, -1.5f };
            for (int i = 0; i < 7; ++i)
                if (in.inputDb >= steps[i]) put (at::meter[i], i < 5 ? kOk : i == 5 ? kBusy : kBad, 0.55f);
        }
    }

    // footswitches
    if (tuner)
    {
        for (int sw : at::foot) put (sw, kWhite, kFaint);
    }
    else if (kuddle)
    {
        for (int i = 0; i < 4; ++i) put (at::foot[i], eyes::kKuddle, in.kuddle[i] ? 1.0f : kFaint);
        if (held == eyes::kHeldSqueeze) put (at::foot[3], kHold, 1.0f);
    }
    else if (kal)
    {
        // the plugin keeps its switches' states to itself, so each shows its job is there
        for (int sw : at::foot) put (sw, in.eyes.kal, kElsewhere);
    }
    else if (song)
    {
        put (at::foot[0], eyes::kSongGreen, kFaint);
        put (at::foot[1], eyes::kSongGreen, in.nextPart ? 0.5f : kFaint);
        put (at::foot[2], eyes::kSongGreen, kFaint);
        put (at::foot[3], kWhite, in.drone ? 1.0f : kFaint);
        if (in.slap && wink) put (at::foot[3], kHold, 1.0f);
    }
    else if (in.tapping)
    {
        // tap tempo: B flashes on the beat you've tapped, the rest wait
        put (at::foot[0], kBank[bank], kFaint * 0.5f);
        put (at::foot[1], kBank[bank], 0.15f + 0.85f * beatPulse);
        put (at::foot[2], kBank[bank], kFaint * 0.5f);
        put (at::foot[3], kWhite, kFaint * 0.5f);
    }
    else
    {
        for (int sw = 0; sw < 3; ++sw)
        {
            if (in.fx[bank][sw])
            {
                // Speckle frozen on Hold: a slow pulse, once a second, so it reads as not following you
                const bool pulse = bank == 2 && sw == 0 && in.speckleHold;
                const float level = pulse ? 0.35f + 0.65f * (0.5f + 0.5f * (float) std::cos (in.eyes.now * 2.0 * 3.14159265)) : 1.0f;
                const Rgb c = bank == 0 && sw == 0 && in.driveVoice == 0 ? kEdge : kBank[bank];
                put (at::foot[sw], c, level);
                continue;
            }
            int others[2], n = 0;
            for (int b = 0; b < 3; ++b) if (b != bank && in.fx[b][sw]) others[n++] = b;
            if (n == 0) put (at::foot[sw], kBank[bank], kFaint);
            else
            {
                // both other banks: they take turns, a second each
                const int which = n == 2 ? (int) std::fmod (std::floor (std::max (0.0, in.eyes.now)), 2.0) : 0;
                put (at::foot[sw], kBank[others[which]], kElsewhere);
            }
        }
        put (at::foot[3], kWhite, in.drone ? 1.0f : kFaint);
        // hold jobs on top: latched ones wink, ones running while held are solid
        if (bank == 0 && in.gloss && wink) put (at::foot[1], kHold, 1.0f);
        if (in.slap && wink) put (at::foot[3], kHold, 1.0f);
        if (held == eyes::kHeldSpeckle) put (at::foot[1], kHold, 1.0f);
        if (held == eyes::kHeldBrake || held == eyes::kHeldRunaway || held == eyes::kHeldWatch) put (at::foot[2], kHold, 1.0f);
    }
    // the note ripple: a soft white pulse runs A to D on each note, brighter the harder you dig in
    auto add = [&] (int i, Rgb c, float level)
    {
        const Rgb a = f[(size_t) i], b = scale (c, level * k);
        f[(size_t) i] = { (uint8_t) std::min (255, a.r + b.r), (uint8_t) std::min (255, a.g + b.g), (uint8_t) std::min (255, a.b + b.b) };
    };
    if (in.ripple && ! tuner && in.lastOnset > 0)
    {
        const double t = in.eyes.now - in.lastOnset;
        if (t >= 0 && t < 0.5)
            for (int sw = 0; sw < 4; ++sw)
            {
                const double d = (t - sw * 0.06) / 0.05;
                add (at::foot[sw], kWhite, 0.45f * std::clamp (in.onsetStrength, 0.2f, 1.0f) * (float) std::exp (-d * d));
            }
    }
    // Song mode's wipe: a step to a new song or part sweeps across the footswitches and meter
    if (in.wipeAt > 0)
    {
        const double t = in.eyes.now - in.wipeAt;
        if (t >= 0 && t < 0.6)
        {
            const float head = kLeft - 30 + (float) (t / 0.45) * (kRight - kLeft + 60);
            const Rgb c = in.wipePart ? eyes::kSongPurple : eyes::kSongGreen;
            for (int i = 6; i <= 16; ++i)
            {
                const float d = std::abs (kX[i] - head) / 30.0f;
                if (d < 1) add (i, c, (1 - d) * (1 - d));
            }
        }
    }
    // asleep: everything dims to a slow breath, Hev's eyes a little more. A red Audio light stays.
    if (in.sleep > 0)
    {
        const float breath = 0.12f + 0.10f * (0.5f + 0.5f * (float) std::cos (in.eyes.now * 2.0 * 3.14159265 / 5.0));
        for (int i = 0; i < kPixels; ++i)
        {
            if (i == at::audio && in.audio >= 2) continue;
            const float to = i <= at::rightEye ? breath * 0.6f : breath;
            const float g = 1.0f - in.sleep * (1.0f - to);
            f[(size_t) i] = scale (f[(size_t) i], g);
        }
    }
    if (in.goodbyeAt >= 0) return goodbye (std::max (0.0, in.eyes.now - in.goodbyeAt), k);
    // the three spares stay dark
    return f;
}
} // namespace ks::lights
