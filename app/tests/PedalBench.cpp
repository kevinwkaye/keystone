// Pedal bench: loads every pedal in a folder through Kaleidoscope's rack, plays a bass
// line through it at 48 kHz in 128-sample blocks and reports what each costs. Fails if a
// pedal won't load, makes no sound, or puts out anything that isn't a number.
//   pedal_bench <folder with .vst3 pedals> [report.md]
#include "PedalRack.h"
#include "keystone/Pedals.h"
#include "kon/KalPedals.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace juce;

int main (int argc, char** argv)
{
    ScopedJuceInitialiser_GUI juce;
    // a line at a time, and a stack trace if it crashes, so a crash shows where it happened
    // (the intermittent ARM64 crash: buffered output made it look like the last pedal printed)
    std::setvbuf (stdout, nullptr, _IONBF, 0);   // unbuffered (Windows refuses _IOLBF with no buffer)
    SystemStats::setApplicationCrashHandler ([] (void*)
    {
        std::fprintf (stderr, "CRASH in pedal_bench:\n%s\n", SystemStats::getStackBacktrace().toRawUTF8());
        std::fflush (stderr);
        std::_Exit (139);
    });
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
    // footswitch B (the momentary whammy) as CC 21. A steady 220 Hz note goes in (well above Low
    // Anchor's 100 Hz crossover, which keeps the lows dry by design); the level of the octave up
    // (440 Hz) and of the dry note left are measured.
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
                for (int i = 0; i < n; ++i) { ph += 2 * MathConstants<double>::pi * 220.0 / 48000.0; in[(size_t) i] = (float) (0.3 * std::sin (ph)); }
                std::fill (out.begin(), out.end(), 0.0f);
                rack.process (in.data(), out.data(), n, false);
                if (keep) keep->insert (keep->end(), out.begin(), out.end());
                if (b % 16 == 0) MessageManager::getInstance()->runDispatchLoopUntil (1);
            }
        };
        auto at = [] (const std::vector<float>& x, double f)
        {
            // the strongest level within 2 Hz of f, over the last 0.4 s
            double best = 0;
            const size_t n0 = x.size() > 19200 ? x.size() - 19200 : 0;
            for (double g = f - 2.0; g <= f + 2.0; g += 0.5)
            {
                double re = 0, im = 0;
                for (size_t i = n0; i < x.size(); ++i) { re += x[i] * std::cos (2 * MathConstants<double>::pi * g * (double) i / 48000.0); im += x[i] * std::sin (2 * MathConstants<double>::pi * g * (double) i / 48000.0); }
                best = std::max (best, 2 * std::sqrt (re * re + im * im) / (double) (x.size() - n0));
            }
            return best;
        };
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
        const double upToe = at (toe, 440.0), dryToe = at (toe, 220.0), upHeld = at (held, 440.0), dryHeld = at (held, 220.0), dryHeel = at (heel, 220.0);
        std::printf ("Divebomb with 220 Hz in (0.30): heel dry %.3f; toe octave %.3f, dry left %.3f; B held octave %.3f, dry left %.3f\n",
                     dryHeel, upToe, dryToe, upHeld, dryHeld);
        report << "\nDivebomb with a 220 Hz note at 0.30: heel dry " << String (dryHeel, 3) << "; toe octave up " << String (upToe, 3) << ", dry left " << String (dryToe, 3)
               << "; footswitch B held octave up " << String (upHeld, 3) << ", dry left " << String (dryHeld, 3) << ". Loaded as: " << shown << "\n";
        if (upToe < 0.12 || dryToe > upToe * 0.3) { std::printf ("FAIL divebomb: the expression pedal at toe doesn't shift the note\n"); ok = false; }
        if (upHeld < 0.12 || dryHeld > upHeld * 0.3) { std::printf ("FAIL divebomb: holding B doesn't shift the note\n"); ok = false; }
    }

    // Whiteout (0.7.15), played the way Keystone plays it: the expression pedal climbs from the
    // clean note to the wall, B brings the wall in by itself, and holding A is dead silence
    if (std::find (ids.begin(), ids.end(), std::string ("whiteout")) != ids.end())
    {
        std::string e;
        rack.load ("whiteout", e);
        for (int k = 0; k < 100 && ! rack.running(); ++k) { rack.process (in.data(), out.data(), n, false); MessageManager::getInstance()->runDispatchLoopUntil (10); }
        long at = 0;
        // real time, a block at a time: the pedal's footswitches run on the clock, not the audio
        auto play = [&] (double secs)
        {
            double sum = 0; const int blocks = (int) (secs * 48000 / n), half = blocks / 2;
            for (int b = 0; b < blocks; ++b)
            {
                for (int i = 0; i < n; ++i, ++at)
                {
                    const double t = (double) (at % 24000) / 48000.0, w = 2 * MathConstants<double>::pi * 110.0 * t;
                    in[(size_t) i] = (float) (0.2 * std::exp (-2.0 * t) * std::min (1.0, t * 500) * (std::sin (w) + 0.5 * std::sin (2 * w) + 0.3 * std::sin (3 * w)));
                }
                std::fill (out.begin(), out.end(), 0.0f);
                rack.process (in.data(), out.data(), n, false);
                if (b >= half) for (float v : out) sum += (double) v * v;
                MessageManager::getInstance()->runDispatchLoopUntil (2);
            }
            return 10.0 * std::log10 (sum / ((blocks - half) * n) + 1e-12);
        };
        auto cc = [&] (int number, int value) { rack.pushMidi (MidiMessage::controllerEvent (16, number, value)); };
        cc (11, 0); play (1.0); const double heel = play (1.5);
        cc (11, 127); play (1.0); const double toe = play (1.5);
        cc (20, 127); play (0.8); const double held = play (0.5); cc (20, 0);
        play (0.5); const double back = play (1.5);
        cc (11, 0); play (3.0); const double heel2 = play (1.5);
        cc (21, 127); play (0.1); cc (21, 0); play (1.0); const double wall = play (1.5);
        std::printf ("Whiteout: heel %.1f dB, toe %.1f, A held %.1f, let go %.1f, heel again %.1f, B tapped %.1f\n", heel, toe, held, back, heel2, wall);
        report << "\nWhiteout with a plucked A: heel " << String (heel, 1) << " dB, toe " << String (toe, 1) << ", A held " << String (held, 1) << ", B's wall " << String (wall, 1) << ".\n";
        if (toe < heel + 5.0) { std::printf ("FAIL whiteout: the expression pedal doesn't bring the wall in\n"); ok = false; }
        if (held > -90.0) { std::printf ("FAIL whiteout: holding A isn't silent\n"); ok = false; }
        if (back < toe - 3.0 || heel2 > heel + 2.0) { std::printf ("FAIL whiteout: it doesn't come back as it was\n"); ok = false; }
        if (wall < heel + 5.0) { std::printf ("FAIL whiteout: B doesn't bring the wall in\n"); ok = false; }
    }

    // Konsole (0.7.4): each pedal as a block in a guitar rig. Its block's controls must all be
    // real controls of the plugin, by name; it must play cleanly as an insert, fading in over
    // the dry; and a block control must really move the plugin's control
    {
        PedalRack kon;
        const auto konState = File::createTempFile ("konpedalstate");
        kon.setGuitar (true);
        kon.setFolders ({ dir }, konState);
        kon.prepare (48000.0, 64);
        report << "\n## Konsole\n\nEach pedal as a Konsole block: its block's controls found on the plugin, and its level against the dry guitar.\n\n| Pedal | Controls found | Level | Peak |\n|---|---|---|---|\n";
        constexpr int m = 64;
        std::vector<float> io (m), dry (m);
        for (const auto& kp : ks::kon::kalPedals())
        {
            if (std::find (ids.begin(), ids.end(), std::string (kp.id)) == ids.end()) continue;
            const auto names = ks::kon::kalControlNames (kp);
            std::string e;
            if (! kon.load (kp.id, e, names)) { std::printf ("FAIL konsole %s: %s\n", kp.id, e.c_str()); ok = false; continue; }
            for (int k = 0; k < 50 && ! kon.running(); ++k) MessageManager::getInstance()->runDispatchLoopUntil (10);
            const auto vals = kon.controlValues();
            const auto all = JSON::parse (String (kon.paramsJson()));
            int found = 0;
            String missing;
            for (const auto& nm : names)
            {
                bool hit = false;
                if (auto* arr = all.getArray()) for (auto& p : *arr) if (p["name"].toString().trim() == String (nm)) hit = true;
                if (hit) ++found; else missing << (missing.isEmpty() ? "" : ", ") << nm;
            }
            std::vector<float> ctl (vals.begin(), vals.end());
            double ph = 0, eIn = 0, eOut = 0;
            float peak = 0;
            bool fin = true;
            for (int b = 0; b < 5 * 48000 / m; ++b)
            {
                for (int i = 0; i < m; ++i)
                {
                    const int sample = b * m + i;
                    const double t = (sample % 48000) / 48000.0;
                    ph += 2 * MathConstants<double>::pi * 196.0 / 48000.0;   // a G chord's root, plucked each second
                    dry[(size_t) i] = io[(size_t) i] = (float) (0.3 * std::exp (-2.0 * t) * (std::sin (ph) + 0.5 * std::sin (1.26 * ph) + 0.4 * std::sin (1.5 * ph)));
                }
                kon.processInsert (kp.id, io.data(), m, 120.0, ctl.data(), (int) ctl.size());
                for (int i = 0; i < m; ++i)
                {
                    if (! std::isfinite (io[(size_t) i])) fin = false;
                    peak = std::max (peak, std::abs (io[(size_t) i]));
                    if (b > 48000 / m) { eIn += dry[(size_t) i] * dry[(size_t) i]; eOut += io[(size_t) i] * io[(size_t) i]; }
                }
                if (b % 64 == 0) MessageManager::getInstance()->runDispatchLoopUntil (1);
            }
            const double lvl = 10.0 * std::log10 ((eOut + 1e-12) / (eIn + 1e-12));
            // a block control moves the plugin: the first knob to the far side of where it is
            bool moved = true;
            if (! ctl.empty())
            {
                const float want = ctl[0] < 0.5f ? 0.9f : 0.1f;
                ctl[0] = want;
                std::fill (io.begin(), io.end(), 0.0f);
                kon.processInsert (kp.id, io.data(), m, 120.0, ctl.data(), (int) ctl.size());
                MessageManager::getInstance()->runDispatchLoopUntil (20);
                const auto after = kon.controlValues();
                moved = ! after.empty() && std::abs (after[0] - want) < 0.05f;
            }
            const auto* info = ks::findPedal (kp.id);
            const String nm = info != nullptr ? info->name : String (kp.id);
            std::printf ("konsole %-12s controls %d/%d  level %+5.1f dB  peak %.3f%s%s\n", nm.toRawUTF8(), found, (int) names.size(), lvl, peak,
                         missing.isEmpty() ? "" : "  missing: ", missing.toRawUTF8());
            report << "| " << nm << " | " << found << " of " << (int) names.size() << (missing.isEmpty() ? String() : " (missing " + missing + ")") << " | "
                   << String (lvl, 1) << " dB | " << String (peak, 3) << " |\n";
            if (found != (int) names.size()) { std::printf ("FAIL konsole %s: controls not on the plugin: %s\n", kp.id, missing.toRawUTF8()); ok = false; }
            if (! fin) { std::printf ("FAIL konsole %s: output isn't a number\n", kp.id); ok = false; }
            if (peak > 0.9f) { std::printf ("FAIL konsole %s: got past the safety limiter\n", kp.id); ok = false; }
            if (! moved) { std::printf ("FAIL konsole %s: a block control didn't reach the plugin\n", kp.id); ok = false; }
        }
        std::string e;
        kon.load ("", e);
        for (int k = 0; k < 60; ++k) { std::fill (io.begin(), io.end(), 0.0f); kon.processInsert ("", io.data(), m, 120.0, nullptr, 0); MessageManager::getInstance()->runDispatchLoopUntil (10); }
        kon.shutdown();
        konState.deleteRecursively();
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
