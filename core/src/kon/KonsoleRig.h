#pragma once
// Konsole (0.7.0): the rig's presets, scenes and footswitches, and the phone's Konsole pages.
//
// A preset is the grid (blocks, lanes, split and blend, the expression pedal's job), four
// scenes over it, a tempo, and four stomp switches. A scene is the base preset with some
// blocks switched differently and some controls set differently; changing scene glides
// every control there over the preset's glide time (in bars), switches blocks on at once
// and off when the glide lands. Editing a control changes what you hear: the scene's own
// value if this scene sets it, otherwise the preset's (and "this scene only" makes it the
// scene's). Presets live in konsole.json; the working state is kept as you play so nothing
// is lost to a restart, and Save makes it the preset.
//
// Control thread only, like the rest of the controller.
#include "Konsole.h"

#include "../../third_party/nlohmann/json.hpp"

#include <functional>
#include <string>
#include <vector>

namespace ks::kon
{
class KonsoleRig
{
public:
    static constexpr int kMaxBlocks = 14;
    static constexpr int kScenes = 4;
    static constexpr float kBudgetPct = 65.0f;   // Konsole keeps a third of the Pi's audio core spare

    KonsoleRig (Konsole& engine, std::string dataDir, std::string capturesDir);
    void load();                 // konsole.json (factory presets on the first run)
    void activate (bool on);     // Konsole up or down: captures load while it's up
    bool active() const { return up; }
    void capturesChanged();      // a .nam arrived: a preset waiting for it picks it up

    // ---- footswitches (Konsole's map) ----
    void tapSwitch (int sw);     // scenes mode: scene A to D; stomp mode: block A to D
    void toggleMode();           // tap C and D together: Scenes, Stomp, Loop
    int mode() const;            // 0 scenes, 1 stomp, 2 loop
    // the looper (0.7.3): "rec", "play", "catch", "d", "undo", "clear"
    void loopAction (const std::string& op);
    void saveLoop (bool force);  // the loop to the card if it changed (force: now, else at most every 5 s)
    void loadLoop();             // the preset's own loop, or none
    void stepPreset (int dir);   // hold A, hold B
    void hold (bool on);         // hold D: freeze, infinite, hold
    void armTap();               // tap A and B together: B taps the tempo
    bool tapArmed() const { return tapping; }
    void tap (double now);
    void disarmTap() { tapping = false; taps.clear(); }

    // ---- the phone ----
    // {"t":"kon","op":...}: returns the reply (often the new state); empty when nothing to say
    std::string message (const nlohmann::json& m);
    std::string stateJson() const;
    std::string catalogueJson() const;
    std::string meterJson() const;     // block costs, lane peaks, the blend now

    // ---- the floor screen and lights ----
    struct Floor
    {
        std::string preset;
        int mode = 0;                       // 0 scenes, 1 stomp
        int scene = 0;
        std::array<std::string, 4> names;   // scene names, or the stomp blocks' names
        std::array<bool, 4> on {};          // stomp: each switch's block is on
        double bpm = 120;
        bool holding = false, tapping = false;
        // Loop mode (0.7.3)
        int loopState = 0;                  // 0 empty, 1 recording, 2 playing, 3 overdub, 4 stopped
        float loopPos = 0, loopSecs = 0;
        int loopLayers = 0;
        bool loopD = false;
        std::string dJob;                   // HALF, REVERSE or TAPE STOP
        std::string catchWord;              // 1 BAR, 2 BARS, 4 BARS
    };
    Floor floor() const;

    std::function<void (const std::string&)> toast;   // the controller's toast
    std::function<void (const std::string&)> log;
    std::function<void (const std::string&)> mark;    // the recorder's marks
    // the host's live CPU reading (0..1 of the audio core), for the picker's limit
    std::function<float()> cpuNow;
    // loops on the card: the controller's WAV helpers
    std::function<bool (const std::string& file, const std::vector<float>& audio, int rate)> writeLoop;
    std::function<std::vector<float> (const std::string& file)> readLoop;
    // Kaleidoscope pedals (0.7.4), the app's PedalRacks for Konsole. loadPedal: put a pedal in a
    // slot ("" puts it away); current gets the named controls' values as the pedal has them
    std::function<bool (int slot, const std::string& pedal, const std::vector<std::string>& controls, std::vector<float>* current, std::string& error)> loadPedal;
    std::function<std::vector<std::string>()> pedalsInstalled;
    std::function<std::string (int slot)> pedalParams;          // the pedal's every control, JSON array
    std::function<void (int slot, int index, float value)> pedalParam;

private:
    struct Block;
    Konsole& eng;
    std::string dataDir, capturesDir;
    nlohmann::json doc;          // presets, current, learnt costs, settings
    int current = 0;
    int scene = 0;
    bool edited = false, up = false, holding = false, tapping = false;
    std::vector<double> taps;
    double lastWorkSave = 0;
    int loopSavedChanges = 0;
    double loopSavedAt = 0;
    LoopSettings loopSettings() const;
    void applyLoop();
    std::string loopFile (const nlohmann::json& p) const;
    static std::string newId();
    void loadPedals();
    void unloadPedals();
    int pedalSlot (const std::string& uid) const;   // -1: not a Kaleidoscope block
    int pedalCount() const;
    bool pedalInstalled (const std::string& id) const;

    nlohmann::json& preset();
    const nlohmann::json& preset() const;
    void applyPreset (bool loadCaptures);
    void applyScene (int i, bool glide);
    RigSpec specFor (int sceneIndex) const;
    float valueIn (const nlohmann::json& b, int i, int sceneIndex) const;
    bool onIn (const nlohmann::json& b, int sceneIndex) const;
    nlohmann::json* findBlock (const std::string& uid);
    std::string newUid();
    float costOf (const std::string& type) const;
    float plannedCost (const std::string& extraType = {}) const;
    int namCount() const;
    int namLimit() const;
    void loadCaptures();
    void save() const;
    void saveWorking();
    void learnCosts();
    static nlohmann::json factory();
    std::vector<std::string> captureFiles() const;
    std::string captureFor (const nlohmann::json& block) const;
    void cabFollows (const std::string& ampUid);
};
} // namespace ks::kon
