// Konsole: every block type, in picker order, and the NAM block's loading.
#include "Amps.h"
#include "Cabs.h"
#include "Delays.h"
#include "Drives.h"
#include "Dynamics.h"
#include "Filters.h"
#include "Mods.h"
#include "Pitch.h"
#include "Reverbs.h"
#include "Weird.h"
#include "KeystoneBlocks.h"

#include "../../third_party/nlohmann/json.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>

#ifdef KEYSTONE_WITH_NAM
#include "NAM/get_dsp.h"
#include "NAM/activations.h"
#endif

namespace ks::kon
{
std::atomic<float>& interfaceDbu()
{
    static std::atomic<float> v { 6.0f };   // the UM2's instrument input at full scale, about +6 dBu (refined by the calibration take)
    return v;
}

namespace
{
struct Entry { const BlockDef& (*def)(); std::function<std::unique_ptr<Block>()> make; };
template <typename T> std::unique_ptr<Block> mk() { return std::make_unique<T>(); }

const std::vector<Entry>& entries()
{
    static const std::vector<Entry> e {
        // Dynamics
        { opticalDef, mk<OpticalComp> }, { studioDef, mk<StudioComp> }, { gateDef, mk<Gate> }, { swellDef, mk<Swell> },
        { boostDef, mk<Boost> }, { humDef, mk<HumFilter> },
        // Drive
        { screamerDef, mk<Screamer> }, { kloneDef, mk<Klone> }, { ratDef, mk<Rat> }, { muffDef, mk<Muff> },
        { faceDef, mk<Face> }, { octfuzzDef, mk<OctFuzz> },
        // Amp and cab
        { namDef, mk<NamAmp> }, { simpleAmpDef, mk<SimpleAmp> }, { cabDef, mk<Cab> },
        // Mod
        { chorusDef, mk<Chorus> }, { vibeDef, mk<Vibe> }, { phaserDef, mk<Phaser> }, { tremDef, mk<Tremolo> },
        { vibratoDef, mk<Vibrato> }, { flangerDef, mk<Flanger> }, { rotaryDef, mk<Rotary> },
        // Filter
        { envfiltDef, mk<EnvFilter> }, { wahDef, mk<Wah> }, { autowahDef, mk<AutoWah> }, { eqDef, mk<Eq> },
        // Pitch
        { subDef, mk<SubOctave> }, { octupDef, mk<OctaveUp> }, { whammyDef, mk<Whammy> }, { detuneDef, mk<Detune> },
        // Delay
        { tapeDef, mk<TapeEcho> }, { analogDef, mk<AnalogDelay> }, { digitalDef, mk<DigitalDelay> },
        { reverseDef, mk<ReverseDelay> }, { lofiDef, mk<LofiDelay> }, { ksDelayDef, mk<KsDelay> },
        // Reverb
        { springDef, mk<Spring> }, { plateDef, mk<Plate> }, { roomDef, mk<Room> }, { hallDef, mk<Hall> },
        { cloudDef, mk<Cloud> }, { shimmerDef, mk<Shimmer> }, { ksReverbDef, mk<KsReverb> },
        // Weird
        { speckleDef, mk<SpeckleBlock> }, { bitrotDef, mk<BitrotBlock> }, { glossDef, mk<GlossBlock> }, { freezeDef, mk<Freeze> },
    };
    return e;
}
} // namespace

const std::vector<const BlockDef*>& catalogue()
{
    static const std::vector<const BlockDef*> c = []
    {
        std::vector<const BlockDef*> v;
        for (const auto& e : entries()) v.push_back (&e.def());
        return v;
    }();
    return c;
}

const BlockDef* findDef (const std::string& type)
{
    for (const auto* d : catalogue()) if (type == d->type) return d;
    return nullptr;
}

std::unique_ptr<Block> makeBlock (const std::string& type)
{
    for (const auto& e : entries()) if (type == e.def().type) return e.make();
    return nullptr;
}

// ---------------------------------------------------------------------------------------
// NAM: load on the control thread, measure what it costs, hand it over
// ---------------------------------------------------------------------------------------
bool NamAmp::load (const std::string& path, std::string& error)
{
#ifdef KEYSTONE_WITH_NAM
    try
    {
        nam::activations::Activation::enable_fast_tanh();
        const std::filesystem::path fp (std::u8string (path.begin(), path.end()));
        auto model = nam::get_dsp (fp);
        if (model == nullptr) { error = "That file isn't a capture Konsole can read"; return false; }
        if (model->NumInputChannels() != 1 || model->NumOutputChannels() != 1) { error = "Only mono captures work here"; return false; }
        model->Reset (sr, maxBlock);
        // calibration: hit the capture at the level it was captured at, then match loudness
        inCal.store (model->HasInputLevel() ? (float) (interfaceDbu().load() - model->GetInputLevel()) : 0.0f);
        outCal.store (model->HasLoudness() ? (float) (-18.0 - model->GetLoudness()) : 0.0f);
        // what it costs on this machine: a quarter of a second of noise through it
        {
            std::vector<NAM_SAMPLE> in ((size_t) maxBlock), out ((size_t) maxBlock);
            Rng r;
            NAM_SAMPLE* ins[] = { in.data() };
            NAM_SAMPLE* outs[] = { out.data() };
            const int blocks = std::max (1, (int) (0.25 * sr / maxBlock));
            const auto t0 = std::chrono::steady_clock::now();
            for (int b = 0; b < blocks; ++b)
            {
                for (auto& x : in) x = (NAM_SAMPLE) (r.bi() * 0.1f);
                model->process (ins, outs, maxBlock);
            }
            const double sec = std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count();
            measured.store ((float) (100.0 * sec / (blocks * (double) maxBlock / sr)));
            model->Reset (sr, maxBlock);
        }
        // does it include a cab? the capture's own gear type, or its name
        bool withCab = false;
        {
            std::ifstream f (fp);
            const auto j = nlohmann::json::parse (f, nullptr, false);
            if (j.is_object() && j.contains ("metadata") && j["metadata"].is_object())
            {
                const auto& m = j["metadata"];
                if (m.contains ("gear_type") && m["gear_type"].is_string()) withCab = m["gear_type"].get<std::string>().find ("cab") != std::string::npos;
            }
            std::string lower = fp.filename().string();
            for (auto& ch : lower) ch = (char) std::tolower ((unsigned char) ch);
            if (lower.find ("full rig") != std::string::npos || lower.find ("fullrig") != std::string::npos || lower.find ("cab") != std::string::npos) withCab = true;
        }
        auto* raw = model.release();
        for (int i = 0; i < 300; ++i)
        {
            if (slot.offer (raw))
            {
                cab.store (withCab);
                std::lock_guard<std::mutex> l (nameLock);
                path_ = path;
                name = fp.stem().string();
                return true;
            }
            slot.collect();
            std::this_thread::sleep_for (std::chrono::milliseconds (10));
        }
        delete raw;
        error = "Konsole is busy, try again";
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

void NamAmp::unload()
{
    for (int i = 0; i < 300 && ! slot.offer (ks::CaptureSlot::clearMarker()); ++i)
    {
        slot.collect();
        std::this_thread::sleep_for (std::chrono::milliseconds (10));
    }
    cab.store (false);
    std::lock_guard<std::mutex> l (nameLock);
    name.clear();
    path_.clear();
}
} // namespace ks::kon
