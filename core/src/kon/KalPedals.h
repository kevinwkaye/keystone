#pragma once
// Konsole (0.7.4): Kaleidoscope's pedals as blocks. Each block is the real plugin, hosted by the
// app; its main controls are the pedal's own knobs and switch jobs, by the names the plugin
// gives them, in 0..1 like the plugin. The rest of the pedal's controls live on its All
// controls page and in the pedal's own saved settings. Speckle and Bitrot aren't here: Konsole
// has them as native blocks already.
#include "Block.h"
#include "PedalHost.h"

#include <array>
#include <atomic>
#include <string>
#include <vector>

namespace ks::kon
{
struct KalPedal
{
    const char* id;          // the plugin's id in Kaleidoscope ("murmur")
    const char* name;
    const char* inspired;
    const char* blurb;
    float costPct;           // a first guess for the Pi (twice the ARM64 build machine's figure); learnt on the Pi
    std::array<std::pair<const char*, const char*>, 6> knobs;    // the plugin's control name, the tile's label
    std::array<std::pair<const char*, const char*>, 3> switches;
};

inline const std::vector<KalPedal>& kalPedals()
{
    static const std::vector<KalPedal> t {
        { "murmur", "Murmur", "Chase Bliss MOOD", "Always-listening micro-looper and wet channel", 3.0f,
          { { { "Time", "Time" }, { "Wet Modify", "Modify" }, { "Clock", "Clock" }, { "Mix", "Mix" }, { "Length", "Length" }, { "Loop Modify", "Loop modify" } } },
          { { { "Wet On", "Wet channel" }, { "Loop On", "Loop channel" }, { "Freeze", "Freeze" } } } },
        { "afterglow", "Afterglow", "Gamechanger Audio PLUS", "Sustain layers you catch and hold", 5.6f,
          { { { "Rise", "Rise" }, { "Decay", "Decay" }, { "Tone", "Tone" }, { "Resonance", "Resonance" }, { "Level", "Level" }, { "Input Gain", "Input" } } },
          { { { "Hold", "Hold" }, { "Kill Dry", "Kill dry" }, { "", "" } } } },
        { "oilslick", "OilSlick", "EarthQuaker Rainbow Machine", "Pitch shifting with a mind of its own", 1.2f,
          { { { "Pitch", "Pitch" }, { "Tracking", "Tracking" }, { "Primary", "Primary" }, { "Secondary", "Secondary" }, { "Tone", "Tone" }, { "Magic", "Magic" } } },
          { { { "Magic Switch", "Magic" }, { "Jump", "Jump" }, { "Freeze", "Freeze" } } } },
        { "changeling", "Changeling", "Meris Enzo", "A synth that follows what you play", 3.6f,
          { { { "Pitch", "Pitch" }, { "Modulation", "Modulation" }, { "Filter", "Filter" }, { "Filter Env", "Filter env" }, { "Mix", "Mix" }, { "Sustain", "Sustain" } } },
          { { { "Sustain Latch", "Sustain latch" }, { "", "" }, { "", "" } } } },
        { "backtrack", "Backtrack", "Montreal Assembly Count to 5", "Sampler of the last few seconds, played back strange", 2.2f,
          { { { "LEN S", "Length" }, { "FBK", "Feedback" }, { "RAND", "Random" }, { "Mix", "Mix" }, { "DIR 1", "Dir 1" }, { "DIR 2", "Dir 2" } } },
          { { { "Reverse", "Reverse" }, { "", "" }, { "", "" } } } },
        { "jetstream", "Jetstream", "Hologram Infinite Jets", "Resynthesised swells and endless sustain", 12.0f,
          { { { "Env Shape", "Shape" }, { "Env Time", "Time" }, { "LFO Depth", "Depth" }, { "LFO Rate", "Rate" }, { "Dimension", "Dimension" }, { "Dry", "Dry" } } },
          { { { "Hold Memory", "Hold memory" }, { "", "" }, { "", "" } } } },
        { "prismpatch", "Prism Patch", "Hologram Chroma Console", "Four colour modules in a row", 11.8f,
          { { { "Character Amount", "Character" }, { "Movement Amount", "Movement" }, { "Diffusion Amount", "Diffusion" }, { "Texture Amount", "Texture" }, { "Tilt", "Tilt" }, { "Mix", "Mix" } } },
          { { { "Character On", "Character" }, { "Movement On", "Movement" }, { "Diffusion On", "Diffusion" } } } },
        { "monolith", "Monolith", "Meris Mercury7", "Huge, modulated ambient reverb", 4.0f,
          { { { "Space Decay", "Decay" }, { "Predelay", "Pre-delay" }, { "Lo Frequency", "Lo freq" }, { "Hi Frequency", "Hi freq" }, { "Modulate", "Modulate" }, { "Mix", "Mix" } } },
          { { { "Auto Swell", "Auto swell" }, { "Infinite", "Infinite" }, { "", "" } } } },
        { "seasick", "SeaSick", "Fairfield Shallow Water", "Wobbly, filtered, seasick modulation", 1.2f,
          { { { "Rate", "Rate" }, { "Depth", "Depth" }, { "LPG", "LPG" }, { "Damp", "Damp" }, { "Mix", "Mix" }, { "Volume", "Volume" } } },
          { { { "Seasick", "Seasick" }, { "Freeze", "Freeze" }, { "", "" } } } },
        { "lathe", "Lathe", "Chase Bliss Warped Vinyl", "Tape-style wobble and warp", 1.6f,
          { { { "Tone", "Tone" }, { "Rate", "Rate" }, { "Depth", "Depth" }, { "Warp", "Warp" }, { "Mix", "Mix" }, { "Volume", "Volume" } } },
          { { { "", "" }, { "", "" }, { "", "" } } } },
        { "grotto", "Grotto", "EarthQuaker Afterneath", "A cave you can drag and freeze", 2.6f,
          { { { "Length", "Length" }, { "Diffuse", "Diffuse" }, { "Dampen", "Dampen" }, { "Reflect", "Reflect" }, { "Drag", "Drag" }, { "Mix", "Mix" } } },
          { { { "Runaway", "Runaway" }, { "Freeze", "Freeze" }, { "Dry Kill", "Dry kill" } } } },
        { "divebomb", "Divebomb", "Treadle and stomp pitch", "Pitch dives on the treadle", 2.0f,
          { { { "Setting", "Setting" }, { "Treadle", "Treadle" }, { "Level", "Level" }, { "Glitch", "Glitch" }, { "", "" }, { "", "" } } },
          { { { "Shift layer on", "Shift layer" }, { "", "" }, { "", "" } } } },
        { "whiteout", "Whiteout", "Reuss Plasmatron and Keeley Loomer", "Two distortions and a reverb that climb into a wall", 6.0f,
          { { { "Climb", "Climb" }, { "Grit Gain", "Grit" }, { "Fuzz", "Fuzz" }, { "Mix", "Mix" }, { "Blend", "Wash" }, { "Decay", "Decay" } } },
          { { { "Wall In", "Wall in" }, { "Wash On", "Wash" }, { "Freeze", "Freeze" } } } },
    };
    return t;
}

// the block's control names for the host, in the block's order (knobs, then switches)
inline std::vector<std::string> kalControlNames (const KalPedal& p)
{
    std::vector<std::string> v;
    for (const auto& k : p.knobs) if (*k.first) v.push_back (k.first);
    for (const auto& s : p.switches) if (*s.first) v.push_back (s.first);
    return v;
}

inline std::string kalType (const KalPedal& p) { return std::string ("kal.") + p.id; }

inline const KalPedal* findKalPedal (const std::string& type)
{
    if (type.rfind ("kal.", 0) != 0) return nullptr;
    for (const auto& p : kalPedals()) if (type.compare (4, std::string::npos, p.id) == 0) return &p;
    return nullptr;
}

const BlockDef& kalDef (size_t i);   // Catalogue.cpp

class KalBlock final : public Block
{
public:
    explicit KalBlock (size_t i) : Block (kalDef (i)), pedal (kalPedals()[i].id) {}
    const char* pedalId() const { return pedal; }
    void setHost (PedalHost* h) { host.store (h); }
    void prepare (float, int) override {}
    void reset() override {}
    void update (const float* v) override
    {
        const int n = std::min ((int) def.params.size(), kMaxParams);
        for (int k = 0; k < n; ++k) controls[(size_t) k] = v[k];
        count = n;
    }
    void process (float* io, int n, const Ctx& c) override
    {
        if (auto* h = host.load (std::memory_order_acquire)) h->process (pedal, io, n, c.bpm, controls.data(), count);
    }
private:
    const char* pedal;
    std::atomic<PedalHost*> host { nullptr };
    std::array<float, kMaxParams> controls {};
    int count = 0;
};
} // namespace ks::kon
