#include "PedalRack.h"
#include "keystone/Pedals.h"

#include <cmath>

using namespace juce;

PedalRack::PedalRack()
{
    formats.addFormat (new VST3PluginFormat());
}

PedalRack::~PedalRack() { shutdown(); }

void PedalRack::setFolders (const Array<File>& pedalFolders, const File& stateFolder)
{
    folders = pedalFolders;
    stateDir = stateFolder;
    rescan();
}

void PedalRack::rescan()
{
    found.clear();
    for (const auto& dir : folders)
    {
        if (! dir.isDirectory()) continue;
        // a .vst3 is a folder (a bundle) on Linux and usually on Windows, or a single file
        for (const auto& f : dir.findChildFiles (File::findFilesAndDirectories, false, "*.vst3"))
        {
            const auto id = ks::pedalIdFor (f.getFileNameWithoutExtension().toStdString());
            if (! id.empty() && found.find (id) == found.end()) found[id] = f;   // the first folder wins
        }
    }
}

std::vector<std::string> PedalRack::installed() const
{
    std::vector<std::string> ids;
    for (const auto& p : ks::pedalTable())
        if (found.count (p.id)) ids.push_back (p.id);
    for (const auto& [id, f] : found)   // anything else in the folder, after the family
        if (ks::findPedal (id) == nullptr) ids.push_back (id);
    return ids;
}

File PedalRack::stateFile (const std::string& id) const
{
    return stateDir.getChildFile (String (id) + ".state");
}

std::unique_ptr<PedalRack::Slot> PedalRack::makeSlot (const std::string& id, std::string& error)
{
    auto it = found.find (id);
    if (it == found.end()) { rescan(); it = found.find (id); }
    if (it == found.end()) { error = "That pedal isn't installed"; return {}; }

    OwnedArray<PluginDescription> types;
    for (auto* format : formats.getFormats())
        format->findAllTypesForFile (types, it->second.getFullPathName());
    if (types.isEmpty()) { error = "That pedal wouldn't open"; return {}; }

    String err;
    auto plugin = formats.createPluginInstance (*types[0], rate.load(), block.load(), err);
    if (plugin == nullptr) { error = err.isNotEmpty() ? err.toStdString() : std::string ("That pedal wouldn't start"); return {}; }

    auto s = std::make_unique<Slot>();
    s->id = id;
    s->plugin = std::move (plugin);
    auto& p = *s->plugin;

    // stereo in and out if it can, else what it offers: the bass goes into every input
    AudioProcessor::BusesLayout want;
    want.inputBuses.add (AudioChannelSet::stereo());
    want.outputBuses.add (AudioChannelSet::stereo());
    if (! p.setBusesLayout (want))
    {
        AudioProcessor::BusesLayout monoIn;
        monoIn.inputBuses.add (AudioChannelSet::mono());
        monoIn.outputBuses.add (AudioChannelSet::stereo());
        if (! p.setBusesLayout (monoIn))
        {
            AudioProcessor::BusesLayout mono;
            mono.inputBuses.add (AudioChannelSet::mono());
            mono.outputBuses.add (AudioChannelSet::mono());
            p.setBusesLayout (mono);
        }
    }
    p.setPlayHead (&clock);   // the song's tempo, for the pedal's sync
    s->inChannels = p.getTotalNumInputChannels();
    s->outChannels = p.getTotalNumOutputChannels();
    if (s->outChannels < 1) { error = "That pedal has no output"; return {}; }

    // its settings from last time
    MemoryBlock state;
    if (stateFile (id).loadFileAsData (state) && state.getSize() > 0)
        p.setStateInformation (state.getData(), (int) state.getSize());

    // the plugin's own controls, in its order; a second control of the same name (the
    // Bypass the VST3 wrapper adds beside the pedal's own) is left out
    StringArray names;
    for (auto* param : p.getParameters())
        if (isShown (param, p) && ! names.contains (param->getName (64).trim()))
        {
            names.add (param->getName (64).trim());
            s->shown.push_back (param);
        }
    s->last.assign (s->shown.size(), -1.0f);
    for (const auto& want : wantNames)   // Konsole: the block's controls, by the names the pedal gives them
    {
        int at = -1;
        for (size_t k = 0; k < s->shown.size(); ++k) if (s->shown[k]->getName (64).trim() == String (want)) { at = (int) k; break; }
        s->mapped.push_back (at);
    }
    s->sent.assign (s->mapped.size(), -1.0f);
    if (! guitar)
    {
        applyBassStart (*s);
        loadCleanLows (*s);
    }
    prepareSlot (*s);
    return s;
}

// Which pedals start with the low end kept clean, and where. Modulation, pitch warble and
// ambient pedals wobble or smear a bass's fundamental. The synths, the octaves and the pitch
// drops are the low end, so they start with it off. So do the pedals with a bass split of
// their own (Speckle, Jetstream, SeaSick and Prism Patch on their Bass input, Backtrack's
// Low keep, Lathe's Keep Lows Dry, Whiteout's Low Split): two crossovers at once leave a 3 dB dip where they
// meet. Grotto's own Bass switch keeps the cave off the fundamental. Monolith's Bass Guard
// only keeps the reverb off the lows too, but its Mix still turned the dry lows down 2 dB.
float PedalRack::cleanLowsDefault (const std::string& id)
{
    static const std::map<std::string, float> t {
        { "oilslick", 120.0f },
        { "murmur", 90.0f }, { "afterglow", 90.0f }, { "monolith", 100.0f },
    };
    const auto it = t.find (id);
    return it == t.end() ? 0.0f : it->second;
}

void PedalRack::loadCleanLows (Slot& s)
{
    const float def = cleanLowsDefault (s.id);
    const auto all = JSON::parse (stateDir.getChildFile ("clean-lows.json"));
    const auto mine = all.getProperty (Identifier (String (s.id)), var());
    if (mine.isObject())
    {
        s.lows.on.store ((bool) mine.getProperty ("on", def > 0.0f));
        s.lows.hz.store (jlimit (60.0f, 200.0f, (float) (double) mine.getProperty ("hz", def > 0.0f ? def : 100.0f)));
    }
    else
    {
        s.lows.on.store (def > 0.0f);
        s.lows.hz.store (def > 0.0f ? def : 100.0f);
    }
}

void PedalRack::saveCleanLows (const Slot& s)
{
    if (stateDir == File()) return;
    const auto f = stateDir.getChildFile ("clean-lows.json");
    auto all = JSON::parse (f);
    if (! all.isObject()) all = var (new DynamicObject());
    DynamicObject::Ptr o (new DynamicObject());
    o->setProperty ("on", s.lows.on.load());
    o->setProperty ("hz", s.lows.hz.load());
    all.getDynamicObject()->setProperty (Identifier (String (s.id)), var (o.get()));
    stateDir.createDirectory();
    f.replaceWithText (JSON::toString (all));
}

// The pedals were made for Ableton and mostly start set for guitar. Kaleidoscope plays them
// on a bass into one amp, so the first time each loads here (0.6.15) a few controls are set
// for that: the Bass input where a pedal has one, and the dry low end kept under the wet
// where a pedal offers it, and levels near the dry bass. A knob is given as = and the
// number it shows. Once only, so anything changed after stays changed.
const std::vector<std::pair<const char*, const char*>>& PedalRack::bassStart (const std::string& id)
{
    static const std::map<std::string, std::vector<std::pair<const char*, const char*>>> t {
        { "afterglow",  { { "Input", "Bass" } } },
        { "changeling", { { "Input", "Bass" } } },
        { "backtrack",  { { "Low keep", "On" } } },
        { "speckle",    { { "Input", "Bass" } } },
        { "jetstream",  { { "Input", "Bass" } } },
        { "prismpatch", { { "Input", "Bass" } } },
        { "seasick",    { { "Input", "Bass" } } },
        { "lathe",      { { "Bass: Keep Lows Dry", "On" } } },
        { "grotto",     { { "Bass", "On" } } },
        { "divebomb",   { { "Model", "Bass" }, { "Input", "Bass" } } },
        { "bitrot",     { { "Input", "Bass" }, { "Sub Floor", "On" }, { "Level", "=4" } } },
        { "whiteout",   { { "Input", "Bass" }, { "Low Split", "=100" } } },
    };
    static const std::vector<std::pair<const char*, const char*>> none;
    const auto it = t.find (id);
    return it == t.end() ? none : it->second;
}

void PedalRack::applyBassStart (Slot& s)
{
    const auto& wanted = bassStart (s.id);
    if (wanted.empty() || stateDir == File()) return;
    const auto doneFile = stateDir.getChildFile ("bass-start.txt");
    auto done = StringArray::fromLines (doneFile.loadFileAsString());
    done.removeEmptyStrings();
    if (done.contains (String (s.id))) return;
    auto set = [] (AudioProcessorParameter* param, float v)
    {
        param->beginChangeGesture();
        param->setValueNotifyingHost (v);
        param->endChangeGesture();
    };
    for (const auto& [name, text] : wanted)
        for (auto* param : s.shown)
        {
            if (param->getName (64).trim() != name) continue;
            const String want (text);
            if (want.startsWith ("="))
            {
                // a knob, by the number it shows: search for it (the shown number rises or falls
                // steadily with the knob)
                const double target = want.substring (1).getDoubleValue();
                auto shown = [param] (float v) { return param->getText (v, 24).retainCharacters ("+-.0123456789").getDoubleValue(); };
                const bool rising = shown (1.0f) >= shown (0.0f);
                float lo = 0.0f, hi = 1.0f;
                for (int it = 0; it < 24; ++it)
                {
                    const float mid = 0.5f * (lo + hi);
                    if ((shown (mid) < target) == rising) lo = mid; else hi = mid;
                }
                set (param, 0.5f * (lo + hi));
                continue;
            }
            const int steps = param->getNumSteps();
            if (steps < 2 || steps > 64) continue;   // a choice or a switch, by its words
            for (int k = 0; k < steps; ++k)
            {
                const float v = (float) k / (float) (steps - 1);
                if (param->getText (v, 24).trim().equalsIgnoreCase (want)) { set (param, v); break; }
            }
        }
    done.add (String (s.id));
    stateDir.createDirectory();
    doneFile.replaceWithText (done.joinIntoString ("\n"));
}

bool PedalRack::isShown (AudioProcessorParameter* param, AudioPluginInstance&)
{
    if (param == nullptr || ! param->isAutomatable()) return false;
    const auto name = param->getName (64).trim();
    if (name.isEmpty() || name.startsWithIgnoreCase ("MIDI CC") || name == "Program" || name.startsWithIgnoreCase ("Ctrl ")) return false;
    return true;
}

void PedalRack::prepareSlot (Slot& s)
{
    s.plugin->setRateAndBufferSizeDetails (rate.load(), block.load());
    s.plugin->setNonRealtime (false);
    s.plugin->prepareToPlay (rate.load(), block.load());
    s.buf.setSize (std::max (s.inChannels, s.outChannels), block.load(), false, true, false);
    s.midi.ensureSize (2048);
    s.lows.latency = jlimit (0, 1 << 15, s.plugin->getLatencySamples());
    s.lows.delay.assign ((size_t) std::max (1, s.lows.latency), 0.0f);
    s.lows.pos = 0;
    s.lows.setHz = -1.0f;
}

void PedalRack::saveState (Slot& s)
{
    if (s.plugin == nullptr || stateDir == File()) return;
    MemoryBlock state;
    s.plugin->getStateInformation (state);
    if (state.getSize() == 0) return;
    stateDir.createDirectory();
    stateFile (s.id).replaceWithData (state.getData(), state.getSize());
}

bool PedalRack::load (const std::string& id, std::string& error)
{
    if (id == wantedId && ! swapping) return true;
    std::unique_ptr<Slot> next;
    if (! id.empty())
    {
        next = makeSlot (id, error);
        if (next == nullptr) return false;
    }
    if (swapping) finishSwap();   // a pick while the last one was still fading: settle it first
    pending = std::move (next);
    wantedId = id;
    swapping = true;
    swapStarted = Time::getMillisecondCounterHiRes() * 0.001;
    target.store (0.0f);   // the old one fades out; the timer swaps once it's quiet
    if (! isTimerRunning()) startTimerHz (30);
    if (active == nullptr) finishSwap();
    return true;
}

bool PedalRack::load (const std::string& id, std::string& error, const std::vector<std::string>& controls)
{
    wantNames = controls;
    return load (id, error);
}

std::vector<float> PedalRack::controlValues()
{
    std::vector<float> v;
    auto* s = latest();
    if (s == nullptr) return v;
    for (const int at : s->mapped) v.push_back (at >= 0 ? s->shown[(size_t) at]->getValue() : 0.5f);
    return v;
}

void PedalRack::finishSwap()
{
    {
        const std::lock_guard<std::mutex> l (swapLock);
        std::swap (active, pending);
        hasPedal.store (active != nullptr);
        gain = 0.0f;
        limitGain = 1.0f;
        while (midiFifo.getNumReady() > 0) { const auto r = midiFifo.read (midiFifo.getNumReady()); (void) r; }
    }
    swapping = false;
    target.store (active != nullptr ? 1.0f : 0.0f);
    if (pending != nullptr)
    {
        // the old pedal: keep its settings for next time, then let it go
        saveState (*pending);
        pending->plugin->releaseResources();
        pending.reset();
    }
}

void PedalRack::setMode (bool on)
{
    modeOn.store (on);
    if (on) rescan();
    if (! isTimerRunning()) startTimerHz (30);
}

void PedalRack::shutdown()
{
    stopTimer();
    std::unique_ptr<Slot> a, p;
    {
        const std::lock_guard<std::mutex> l (swapLock);
        a = std::move (active);
        p = std::move (pending);
        hasPedal.store (false);
    }
    for (auto* s : { a.get(), p.get() })
        if (s != nullptr) { saveState (*s); s->plugin->releaseResources(); }
    swapping = false;
    wantedId.clear();
}

std::string PedalRack::paramText (const std::string& name)
{
    auto* s = latest();
    if (s == nullptr) return {};
    for (auto* p : s->shown)
        if (p->getName (64).trim() == String (name)) return p->getText (p->getValue(), 24).toStdString();
    return {};
}

std::string PedalRack::paramsJson()
{
    auto* s = latest();
    var arr = Array<var>();
    if (s != nullptr)
    {
        for (size_t i = 0; i < s->shown.size(); ++i)
        {
            auto* p = s->shown[i];
            DynamicObject::Ptr o (new DynamicObject());
            const float v = p->getValue();
            o->setProperty ("i", (int) i);
            o->setProperty ("name", p->getName (40));
            o->setProperty ("v", v);
            o->setProperty ("def", p->getDefaultValue());
            o->setProperty ("text", p->getText (v, 24));
            const int steps = p->getNumSteps();
            const bool discrete = p->isDiscrete() && steps > 1 && steps <= 24;
            if (p->isBoolean() || (discrete && steps == 2 && (p->getText (0.0f, 8).equalsIgnoreCase ("off") || p->getText (1.0f, 8).equalsIgnoreCase ("on"))))
                o->setProperty ("kind", "toggle");
            else if (discrete)
            {
                o->setProperty ("kind", "choice");
                Array<var> ch;
                for (int k = 0; k < steps; ++k) ch.add (p->getText ((float) k / (float) (steps - 1), 24));
                o->setProperty ("choices", ch);
            }
            else o->setProperty ("kind", "slider");
            s->last[i] = v;
            arr.append (var (o.get()));
        }
        // Kaleidoscope's own, after the pedal's: keep the bass's low end clean under it (not
        // for Konsole's guitar)
        if (guitar) return JSON::toString (arr, true).toStdString();
        const int n = (int) s->shown.size();
        DynamicObject::Ptr a (new DynamicObject());
        a->setProperty ("i", n);
        a->setProperty ("name", "Keep lows clean");
        a->setProperty ("v", s->lows.on.load() ? 1.0f : 0.0f);
        a->setProperty ("def", cleanLowsDefault (s->id) > 0.0f ? 1.0f : 0.0f);
        a->setProperty ("text", s->lows.on.load() ? "On" : "Off");
        a->setProperty ("kind", "toggle");
        a->setProperty ("rack", true);
        arr.append (var (a.get()));
        DynamicObject::Ptr b (new DynamicObject());
        const float hz = s->lows.hz.load();
        b->setProperty ("i", n + 1);
        b->setProperty ("name", "Clean below");
        b->setProperty ("v", hzToValue (hz));
        b->setProperty ("def", hzToValue (cleanLowsDefault (s->id) > 0.0f ? cleanLowsDefault (s->id) : 100.0f));
        b->setProperty ("text", String (roundToInt (hz)) + " Hz");
        b->setProperty ("kind", "slider");
        b->setProperty ("rack", true);
        arr.append (var (b.get()));
    }
    return JSON::toString (arr, true).toStdString();
}

void PedalRack::setParam (int index, float v)
{
    auto* s = latest();
    if (s == nullptr || index < 0) return;
    const int n = (int) s->shown.size();
    if (! guitar && (index == n || index == n + 1))   // Keep lows clean, Clean below
    {
        if (index == n) s->lows.on.store (v >= 0.5f);
        else s->lows.hz.store (valueToHz (v));
        saveCleanLows (*s);
        if (onChanged)
        {
            const float shownV = index == n ? (s->lows.on.load() ? 1.0f : 0.0f) : hzToValue (s->lows.hz.load());
            const String text = index == n ? String (s->lows.on.load() ? "On" : "Off") : String (roundToInt (s->lows.hz.load())) + " Hz";
            onChanged (JSON::toString (Array<var> { Array<var> { index, shownV, text } }, true).toStdString());
        }
        return;
    }
    if (index >= n) return;
    auto* p = s->shown[(size_t) index];
    p->beginChangeGesture();
    p->setValueNotifyingHost (jlimit (0.0f, 1.0f, v));
    p->endChangeGesture();
}

void PedalRack::pushMidi (const MidiMessage& m)
{
    if (m.getRawDataSize() > 3 || m.getRawDataSize() < 1) return;
    const SpinLock::ScopedLockType l (midiWriteLock);
    const auto w = midiFifo.write (1);
    if (w.blockSize1 > 0)
    {
        auto& d = midiData[(size_t) w.startIndex1];
        d.size = m.getRawDataSize();
        std::memcpy (d.b, m.getRawData(), (size_t) d.size);
    }
}

void PedalRack::timerCallback()
{
    if (swapping)
    {
        const double now = Time::getMillisecondCounterHiRes() * 0.001;
        // the old pedal has faded, or the audio isn't running to fade it
        if (gainNow.load() < 1.0e-3f || now - swapStarted > 0.6) finishSwap();
    }
    if (wentWrong.exchange (false) && active != nullptr)
    {
        std::string err;
        load ("", err);
        if (onLost) onLost ("The pedal went wrong, so it's put away");
        return;
    }
    // controls the pedal moved by itself (its footswitches, presets): tell the phone
    if (auto* s = latest(); s != nullptr && onChanged)
    {
        Array<var> changes;
        for (size_t i = 0; i < s->shown.size(); ++i)
        {
            const float v = s->shown[i]->getValue();
            if (std::abs (v - s->last[i]) > 1.0e-4f)
            {
                s->last[i] = v;
                changes.add (Array<var> { (int) i, v, s->shown[i]->getText (v, 24) });
            }
        }
        if (! changes.isEmpty()) onChanged (JSON::toString (changes, true).toStdString());
    }
    if (! swapping && active == nullptr && ! modeOn.load()) stopTimer();
}

// ---- audio ----

void PedalRack::prepare (double sampleRate, int maxBlockSize)
{
    sr = sampleRate;
    maxBlock = std::max (16, maxBlockSize);
    rate.store (sr);
    block.store (maxBlock);
    // the device has stopped, so the pedal can be set up again for the new rate or size
    const std::lock_guard<std::mutex> l (swapLock);
    if (active != nullptr) prepareSlot (*active);
    if (pending != nullptr) prepareSlot (*pending);
}

void PedalRack::process (const float* in, float* out, int n, bool mute, double bpm)
{
    std::unique_lock<std::mutex> l (swapLock, std::try_to_lock);
    if (! l.owns_lock() || active == nullptr) { gainNow.store (0.0f); return; }
    auto& s = *active;
    auto& p = *s.plugin;

    // the footswitch's messages since the last block
    s.midi.clear();
    {
        const auto r = midiFifo.read (midiFifo.getNumReady());
        for (int k = 0; k < r.blockSize1; ++k) { const auto& d = midiData[(size_t) (r.startIndex1 + k)]; s.midi.addEvent (d.b, d.size, 0); }
        for (int k = 0; k < r.blockSize2; ++k) { const auto& d = midiData[(size_t) (r.startIndex2 + k)]; s.midi.addEvent (d.b, d.size, 0); }
    }

    const float tgt = target.load();
    const float stepOut = 1.0f / (0.25f * (float) sr), stepIn = 1.0f / (0.05f * (float) sr);
    const float release = 1.0f - std::exp (-1.0f / (0.15f * (float) sr));
    const int chans = s.buf.getNumChannels();
    for (int pos = 0; pos < n;)
    {
        const int len = std::min (n - pos, s.buf.getNumSamples());
        for (int c = 0; c < chans; ++c)
        {
            if (c < s.inChannels) FloatVectorOperations::copy (s.buf.getWritePointer (c), in + pos, len);
            else FloatVectorOperations::clear (s.buf.getWritePointer (c), len);
        }
        AudioBuffer<float> view (s.buf.getArrayOfWritePointers(), chans, len);
        clock.bpm = jlimit (30.0, 300.0, bpm);
        clock.sr = sr;
        p.processBlock (view, s.midi);
        clock.ppq += (double) len / sr * clock.bpm / 60.0;
        clock.samples += len;
        s.midi.clear();
        const float* L = s.buf.getReadPointer (0);
        const float* R = s.buf.getReadPointer (s.outChannels > 1 ? 1 : 0);
        auto& lw = s.lows;
        const float lowsHz = lw.hz.load(), lowsTarget = lw.on.load() ? 1.0f : 0.0f;
        if (lowsHz != lw.setHz)
        {
            for (int k = 0; k < 2; ++k) { lw.lp[k].set (false, lowsHz, sr); lw.hp[k].set (true, lowsHz, sr); }
            lw.setHz = lowsHz;
        }
        const float lowsStep = 1.0f / (0.05f * (float) sr);
        for (int i = 0; i < len; ++i)
        {
            gain += gain < tgt ? std::min (stepIn, tgt - gain) : -std::min (stepOut, gain - tgt);
            float x = 0.5f * (L[i] + R[i]);
            // keep lows clean: the clean bass below the crossover, the pedal above it. The
            // filters always run, so switching it fades over 50 ms with nothing to settle
            {
                float dry = in[pos + i];
                if (lw.latency > 0)
                {
                    const float now = dry;
                    dry = lw.delay[(size_t) lw.pos];
                    lw.delay[(size_t) lw.pos] = now;
                    if (++lw.pos >= lw.latency) lw.pos = 0;
                }
                const float lows = lw.lp[1].process (lw.lp[0].process (dry));
                const float highs = lw.hp[1].process (lw.hp[0].process (x));
                lw.mix += lw.mix < lowsTarget ? std::min (lowsStep, lowsTarget - lw.mix) : -std::min (lowsStep, lw.mix - lowsTarget);
                if (lw.mix > 0.0f) x += lw.mix * (lows + highs - x);
            }
            if (! std::isfinite (x)) { wentWrong.store (true); x = 0.0f; s.plugin->reset(); break; }
            x *= gain;
            // a pedal running away (feedback, runaway, freeze stacks) never gets past -1 dB
            const float a = std::abs (x * limitGain);
            if (a > 0.89f) limitGain = 0.89f / std::abs (x);
            else limitGain += (1.0f - limitGain) * release;
            out[pos + i] += mute ? 0.0f : x * limitGain;
        }
        pos += len;
    }
    gainNow.store (gain);
}

// Konsole (0.7.4): the pedal as a block in a lane
void PedalRack::processInsert (const char* pedal, float* io, int n, double bpm, const float* controls, int count)
{
    std::unique_lock<std::mutex> l (swapLock, std::try_to_lock);
    if (! l.owns_lock() || active == nullptr || active->id != pedal) { gainNow.store (0.0f); return; }
    auto& s = *active;
    auto& p = *s.plugin;
    // the block's controls, when they've changed (setValue is the host's automation path)
    for (int k = 0; k < count && k < (int) s.mapped.size(); ++k)
    {
        const int at = s.mapped[(size_t) k];
        if (at < 0) continue;
        const float v = jlimit (0.0f, 1.0f, controls[k]);
        if (std::abs (v - s.sent[(size_t) k]) > 1.0e-5f) { s.shown[(size_t) at]->setValue (v); s.sent[(size_t) k] = v; }
    }
    s.midi.clear();
    const float tgt = target.load();
    const float stepOut = 1.0f / (0.25f * (float) sr), stepIn = 1.0f / (0.05f * (float) sr);
    const float release = 1.0f - std::exp (-1.0f / (0.15f * (float) sr));
    const int chans = s.buf.getNumChannels();
    for (int pos = 0; pos < n;)
    {
        const int len = std::min (n - pos, s.buf.getNumSamples());
        for (int c = 0; c < chans; ++c)
        {
            if (c < s.inChannels) FloatVectorOperations::copy (s.buf.getWritePointer (c), io + pos, len);
            else FloatVectorOperations::clear (s.buf.getWritePointer (c), len);
        }
        AudioBuffer<float> view (s.buf.getArrayOfWritePointers(), chans, len);
        clock.bpm = jlimit (30.0, 300.0, bpm);
        clock.sr = sr;
        p.processBlock (view, s.midi);
        clock.ppq += (double) len / sr * clock.bpm / 60.0;
        clock.samples += len;
        s.midi.clear();
        const float* L = s.buf.getReadPointer (0);
        const float* R = s.buf.getReadPointer (s.outChannels > 1 ? 1 : 0);
        for (int i = 0; i < len; ++i)
        {
            gain += gain < tgt ? std::min (stepIn, tgt - gain) : -std::min (stepOut, gain - tgt);
            const float dry = io[pos + i];
            float wet = 0.5f * (L[i] + R[i]);
            if (! std::isfinite (wet)) { wentWrong.store (true); wet = 0.0f; p.reset(); }
            float x = dry + gain * (wet - dry);
            // a pedal running away (feedback, runaway, freeze stacks) never gets past -1 dB
            const float a = std::abs (x * limitGain);
            if (a > 0.89f) limitGain = 0.89f / std::abs (x);
            else limitGain += (1.0f - limitGain) * release;
            io[pos + i] = x * limitGain;
        }
        pos += len;
    }
    gainNow.store (gain);
}
