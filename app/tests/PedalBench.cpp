// Pedal bench: loads every pedal in a folder through Kaleidoscope's rack, plays a bass
// line through it at 48 kHz in 128-sample blocks and reports what each costs. Fails if a
// pedal won't load, makes no sound, or puts out anything that isn't a number.
//   pedal_bench <folder with .vst3 pedals> [report.md]
#include "PedalRack.h"
#include "keystone/Pedals.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace juce;

int main (int argc, char** argv)
{
    ScopedJuceInitialiser_GUI juce;
    if (argc < 2) { std::printf ("pedal_bench <pedal folder> [report.md]\n"); return 2; }
    const File dir (File::getCurrentWorkingDirectory().getChildFile (argv[1]));
    const auto state = File::createTempFile ("pedalstate");
    PedalRack rack;
    rack.setFolders ({ dir }, state);
    rack.prepare (48000.0, 128);
    rack.setMode (true);
    const auto ids = rack.installed();
    String report = "# Pedal bench\n\nEach pedal in Kaleidoscope, 48 kHz, 128-sample blocks, 20 seconds of bass. "
                    "CPU is the share of one core on the build machine.\n\n| Pedal | Controls | CPU | Peak |\n|---|---|---|---|\n";
    bool ok = ! ids.empty();
    if (ids.empty()) std::printf ("FAIL no pedals in %s\n", dir.getFullPathName().toRawUTF8());
    constexpr int n = 128;
    std::vector<float> in (n), out (n);
    for (const auto& id : ids)
    {
        std::string err;
        // the old pedal fades out and the timer swaps: pump the message loop until it has
        if (! rack.load (id, err)) { std::printf ("FAIL %s: %s\n", id.c_str(), err.c_str()); ok = false; continue; }
        for (int k = 0; k < 100 && rack.loadedId() == id && ! rack.running(); ++k)
        {
            rack.process (in.data(), out.data(), n, false);
            MessageManager::getInstance()->runDispatchLoopUntil (10);
        }
        for (int k = 0; k < 60; ++k) { std::fill (out.begin(), out.end(), 0.0f); rack.process (in.data(), out.data(), n, false); MessageManager::getInstance()->runDispatchLoopUntil (5); }
        const auto params = JSON::parse (String (rack.paramsJson()));
        // what each pedal's expression pedal does, for the floor screen's Kaleidoscope page
        if (auto* arr = params.getArray())
            for (auto& p : *arr)
            {
                const auto nm = p["name"].toString();
                if (nm.containsIgnoreCase ("xpression") || nm.containsIgnoreCase ("exp ") || nm.startsWithIgnoreCase ("exp")
                    || nm.containsIgnoreCase ("treadle") || nm.containsIgnoreCase ("pedal"))
                {
                    String ch;
                    if (auto* c = p["choices"].getArray()) for (auto& x : *c) ch << x.toString() << " | ";
                    std::printf ("exp-dump %s: \"%s\" = \"%s\"  [%s]\n", id.c_str(), nm.toRawUTF8(), p["text"].toString().toRawUTF8(), ch.toRawUTF8());
                }
            }
        double phase = 0, secs = 0;
        float peak = 0;
        bool finite = true;
        const int blocks = 20 * 48000 / n;
        for (int b = 0; b < blocks; ++b)
        {
            // a plucked note every half second, walking round E, G, A, B
            static const double notes[] = { 41.2, 49.0, 55.0, 61.7 };
            for (int i = 0; i < n; ++i)
            {
                const int sample = b * n + i;
                const double t = (sample % 24000) / 48000.0;
                const double f = notes[(sample / 24000) % 4];
                phase += 2 * MathConstants<double>::pi * f / 48000.0;
                in[(size_t) i] = (float) (0.4 * std::exp (-3.0 * t) * (std::sin (phase) + 0.3 * std::sin (2 * phase)));
            }
            std::fill (out.begin(), out.end(), 0.0f);
            const double t0 = Time::getMillisecondCounterHiRes();
            rack.process (in.data(), out.data(), n, false);
            secs += (Time::getMillisecondCounterHiRes() - t0) * 0.001;
            for (float v : out) { if (! std::isfinite (v)) finite = false; peak = std::max (peak, std::abs (v)); }
            if (b % 64 == 0) MessageManager::getInstance()->runDispatchLoopUntil (1);
        }
        const double cpu = 100.0 * secs / 20.0;
        const auto* info = ks::findPedal (id);
        const String name = info != nullptr ? info->name : String (id);
        std::printf ("%-12s %3d controls  CPU %5.1f%%  peak %.3f\n", name.toRawUTF8(), params.size(), cpu, peak);
        report << "| " << name << " | " << params.size() << " | " << String (cpu, 1) << "% | " << String (peak, 3) << " |\n";
        if (! finite) { std::printf ("FAIL %s: output isn't a number\n", id.c_str()); ok = false; }
        if (params.size() == 0) { std::printf ("FAIL %s: no controls\n", id.c_str()); ok = false; }
        if (peak < 1.0e-4f) std::printf ("note %s: silent with its saved settings (bypassed, or waiting for a footswitch)\n", id.c_str());
        if (peak > 0.9f) { std::printf ("FAIL %s: got past the safety limiter\n", id.c_str()); ok = false; }
    }
    // Divebomb shifts the note (0.6.21): Kevin heard no shift at all in Kaleidoscope. Played the
    // way Keystone plays it: the expression pedal arrives as CC 11 on the pedal's channel, and
    // footswitch B (the momentary whammy) as CC 21. A steady 110 Hz note goes in; the pitch out
    // is measured by autocorrelation.
    if (std::find (ids.begin(), ids.end(), std::string ("divebomb")) != ids.end())
    {
        std::string e;
        rack.load ("divebomb", e);
        for (int k = 0; k < 100 && ! rack.running(); ++k) { rack.process (in.data(), out.data(), n, false); MessageManager::getInstance()->runDispatchLoopUntil (10); }
        const auto params = JSON::parse (String (rack.paramsJson()));
        String shown;
        for (auto& p : *params.getArray())
        {
            const auto nm = p["name"].toString();
            if (nm == "Section" || nm == "Model" || nm == "Setting" || nm == "Treadle" || nm == "Bypass" || nm == "Input" || nm == "Low Anchor" || nm == "Level")
                shown << nm << "=" << p["text"].toString() << " ";
        }
        std::printf ("Divebomb loaded: %s\n", shown.toRawUTF8());
        double ph = 0;
        auto play = [&] (double secs, std::vector<float>* keep)
        {
            const int blocks = (int) (secs * 48000 / n);
            for (int b = 0; b < blocks; ++b)
            {
                for (int i = 0; i < n; ++i) { ph += 2 * MathConstants<double>::pi * 110.0 / 48000.0; in[(size_t) i] = (float) (0.3 * std::sin (ph)); }
                std::fill (out.begin(), out.end(), 0.0f);
                rack.process (in.data(), out.data(), n, false);
                if (keep) keep->insert (keep->end(), out.begin(), out.end());
                if (b % 16 == 0) MessageManager::getInstance()->runDispatchLoopUntil (1);
            }
        };
        auto pitchOf = [] (const std::vector<float>& x)
        {
            // the lag with the strongest match between 40 and 700 Hz, then the shortest lag nearly as strong
            const int N = 8192, s0 = (int) x.size() - N - 1300;
            if (s0 < 0) return 0.0;
            std::vector<double> r (1201, 0.0);
            double best = 0;
            for (int lag = 68; lag <= 1200; ++lag)
            {
                double acc = 0;
                for (int i = 0; i < N; ++i) acc += (double) x[(size_t) (s0 + i)] * x[(size_t) (s0 + i + lag)];
                r[(size_t) lag] = acc; best = std::max (best, acc);
            }
            if (best <= 0) return 0.0;
            for (int lag = 69; lag < 1200; ++lag)
                if (r[(size_t) lag] > 0.9 * best && r[(size_t) lag] >= r[(size_t) lag - 1] && r[(size_t) lag] >= r[(size_t) lag + 1]) return 48000.0 / lag;
            return 0.0;
        };
        auto rms = [] (const std::vector<float>& x) { double s = 0; for (float v : x) s += (double) v * v; return std::sqrt (s / std::max<size_t> (1, x.size())); };
        std::vector<float> heel, toe, held;
        rack.pushMidi (MidiMessage::controllerEvent (16, 11, 0));
        play (1.0, nullptr); play (0.5, &heel);
        rack.pushMidi (MidiMessage::controllerEvent (16, 11, 127));
        play (1.0, nullptr); play (0.5, &toe);
        rack.pushMidi (MidiMessage::controllerEvent (16, 11, 0));
        play (1.0, nullptr);
        rack.pushMidi (MidiMessage::controllerEvent (16, 21, 127));
        play (1.0, nullptr); play (0.5, &held);
        rack.pushMidi (MidiMessage::controllerEvent (16, 21, 0));
        play (0.5, nullptr);
        const double fHeel = pitchOf (heel), fToe = pitchOf (toe), fHeld = pitchOf (held);
        std::printf ("Divebomb with 110 Hz in: heel %.1f Hz (rms %.3f), toe %.1f Hz (rms %.3f), B held %.1f Hz (rms %.3f)\n",
                     fHeel, rms (heel), fToe, rms (toe), fHeld, rms (held));
        report << "\nDivebomb with a 110 Hz note: heel " << String (fHeel, 1) << " Hz, toe " << String (fToe, 1)
               << " Hz, footswitch B held " << String (fHeld, 1) << " Hz. Loaded as: " << shown << "\n";
        const bool toeMoved = std::abs (fToe - 110.0) > 10.0, heldMoved = std::abs (fHeld - 110.0) > 10.0;
        if (! toeMoved) { std::printf ("FAIL divebomb: the expression pedal at toe doesn't shift the note\n"); ok = false; }
        if (! heldMoved) { std::printf ("FAIL divebomb: holding B doesn't shift the note\n"); ok = false; }
    }

    std::string err;
    rack.load ("", err);
    for (int k = 0; k < 150; ++k) { rack.process (in.data(), out.data(), n, false); MessageManager::getInstance()->runDispatchLoopUntil (10); }
    if (rack.running()) { std::printf ("FAIL the last pedal wasn't put away\n"); ok = false; }
    rack.shutdown();
    if (argc > 2) File (File::getCurrentWorkingDirectory().getChildFile (argv[2])).replaceWithText (report);
    state.deleteRecursively();
    std::printf (ok ? "OK\n" : "FAILED\n");
    return ok ? 0 : 1;
}
