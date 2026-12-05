#pragma once
// Konsole (0.7.4): a Kaleidoscope pedal as a block. The pedals are VST3 plugins the app hosts
// (PedalRack), so the core only sees this: one host per pedal slot (two per preset). The app
// loads a pedal into a slot on the control thread; a Kaleidoscope block calls process on the
// audio thread with its controls, and the host fades the pedal in over the dry sound once it's
// ready and out again when it's put away.
namespace ks::kon
{
struct PedalHost
{
    virtual ~PedalHost() = default;
    // audio thread. io in, the pedal's whole sound out (its own dry and wet). controls: the
    // block's controls 0..1, in the order the block named them when its pedal loaded. pedal: the
    // id the block wants; anything else in the slot (a reorder still loading) leaves io as it
    // is, as does a slot with nothing ready.
    virtual void process (const char* pedal, float* io, int n, double bpm, const float* controls, int count) = 0;
};

constexpr int kMaxPedals = 2;   // Kaleidoscope pedals in one preset
} // namespace ks::kon
