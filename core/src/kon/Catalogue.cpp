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
#include "KalPedals.h"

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
} // namespace

// Kaleidoscope's pedals (0.7.4): one block type per pedal, built from its table entry
const BlockDef& kalDef (size_t i)
{
    static const std::vector<BlockDef> defs = []
    {
        static const char* kIds[] = { "k0", "k1", "k2", "k3", "k4", "k5" };
        static const char* sIds[] = { "s0", "s1", "s2" };
        static std::vector<std::string> types;   // the strings the defs point at
        types.reserve (kalPedals().size());
        std::vector<BlockDef> v;
        for (const auto& p : kalPedals())
        {
            types.push_back (kalType (p));
            BlockDef d { types.back().c_str(), p.name, Category::Kaleidoscope, Flow::Insert, p.blurb, p.inspired, {}, p.costPct, p.costPct >= 8.0f, false, 0.0f, 3 };
            for (size_t k = 0; k < p.knobs.size(); ++k)
                if (*p.knobs[k].first) d.params.push_back (ParamDef { kIds[k], p.knobs[k].second, 0, 1, 0.5f, "%" });
            for (size_t k = 0; k < p.switches.size(); ++k)
                if (*p.switches[k].first) d.params.push_back (ParamDef { sIds[k], p.switches[k].second, 0, 1, 0, "", PKind::Toggle });
            v.push_back (std::move (d));
        }
        return v;
    }();
    return defs[i];
}

namespace
{
template <size_t I> const BlockDef& kalDefAt() { return kalDef (I); }
template <size_t I> std::unique_ptr<Block> kalMk() { return std::make_unique<KalBlock> (I); }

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
        // Kaleidoscope's pedals (0.7.4), in Kaleidoscope's order
        { kalDefAt<0>, kalMk<0> }, { kalDefAt<1>, kalMk<1> }, { kalDefAt<2>, kalMk<2> }, { kalDefAt<3>, kalMk<3> },
        { kalDefAt<4>, kalMk<4> }, { kalDefAt<5>, kalMk<5> }, { kalDefAt<6>, kalMk<6> }, { kalDefAt<7>, kalMk<7> },
        { kalDefAt<8>, kalMk<8> }, { kalDefAt<9>, kalMk<9> }, { kalDefAt<10>, kalMk<10> }, { kalDefAt<11>, kalMk<11> },
        { kalDefAt<12>, kalMk<12> },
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
        // how loud it is the way you play it (0.7.14). The loudness in the file is for the capture's
        // own test signal, far hotter than a guitar through the input calibration, so captures came
        // out 10 dB and more under Konsole's own amps. Play it a chord at a guitar's level and again
        // 12 dB softer: the first says how loud it is, the two together how hard it's driven. A
        // driven amp sits a little above a clean one, as Konsole's own do.
        {
            const int len = (int) (0.8f * sr);
            auto play = [&] (float level)
            {
                model->Reset (sr, maxBlock);
                const double g = level * std::pow (10.0, inCal.load() / 20.0);
                std::vector<NAM_SAMPLE> in ((size_t) maxBlock), out ((size_t) maxBlock);
                NAM_SAMPLE* ins[] = { in.data() };
                NAM_SAMPLE* outs[] = { out.data() };
                static const double notes[] = { 110.0, 164.81, 220.0, 277.18, 329.63 };
                double sum = 0, hp = 0, last = 0;
                const double hpK = std::exp (-2.0 * 3.14159265358979 * 60.0 / sr);
                int counted = 0;
                for (int at = 0; at < len; at += maxBlock)
                {
                    for (int i = 0; i < maxBlock; ++i)
                    {
                        const double t = (double) (at + i) / sr;
                        double x = 0;
                        for (double f0 : notes)
                            for (int h = 1; h <= 5; ++h) x += std::sin (2.0 * 3.14159265358979 * f0 * h * t) / (h * h) * std::exp (-t * (1.2 + 0.8 * h));
                        in[(size_t) i] = (NAM_SAMPLE) (x * 0.25 * g);
                    }
                    model->process (ins, outs, maxBlock);
                    for (int i = 0; i < maxBlock; ++i)
                    {
                        const double y = (double) out[(size_t) i];
                        hp = hpK * (hp + y - last); last = y;   // a capture's own DC and rumble don't count
                        if (at + i > (int) (0.1f * sr)) { sum += hp * hp; ++counted; }
                    }
                }
                return 10.0 * std::log10 (sum / std::max (1, counted) + 1e-12);
            };
            const double loud = play (0.3f), soft = play (0.3f * 0.2512f);
            const double driven = std::clamp (1.0 - (loud - soft) / 12.0, 0.0, 1.0);
            if (std::isfinite (loud) && loud > -90.0) outCal.store ((float) std::clamp (-21.0 + 7.0 * driven - loud, -30.0, 40.0));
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
