#pragma once
// Kaleidoscope: the pedals Keystone can load, one at a time, for messing about.
// Each is one of your own pedal plugins, built for this machine and kept in the
// Pedals folder beside Keystone. This table gives each one its name on screen, what it
// was modelled on, its colour, and what its footswitches do (from each plugin's own
// foot control plan). A pedal that isn't in the table still loads, with plain labels.
//
// Portable: the phone gets it in the schema, the floor screen reads it directly.

#include <array>
#include <cctype>
#include <string>

namespace ks
{
struct PedalSwitch
{
    const char* label = "";   // short, for the floor screen tile
    const char* tap = "";     // what a tap does
    const char* hold = "";    // what a hold does ("" for nothing)
    const char* holdShort = "";   // the hold in a word or two, for the tile's strip (0.6.21)
};

struct PedalInfo
{
    const char* id;       // lower case, no spaces: matches the .vst3 file name the same way
    const char* name;     // as shown
    const char* from;     // the pedal it recreates
    const char* colour;   // its colour on the phone, the floor screen and Pebble's eyes
    std::array<PedalSwitch, 4> sw;
    const char* combos;   // the two-switch jobs worth knowing, in a line
    // the floor screen's Kaleidoscope page (0.6.21)
    const char* exp = "";         // what the expression pedal moves, in a word or two
    const char* comboShort = "";  // A+B's job in a word or two
    // a pedal whose switches change with one of its own controls (Divebomb's Section): when
    // altParam reads altValue, altSw and altExp apply
    const char* altParam = "";
    const char* altValue = "";
    std::array<PedalSwitch, 4> altSw {};
    const char* altExp = "";
};

inline const std::array<PedalInfo, 15>& pedalTable()
{
    static const std::array<PedalInfo, 15> t { {
        { "murmur", "Murmur", "Chase Bliss MOOD", "#9B8CFF",
          { { { "WET", "Wet channel on or off", "Freeze", "FREEZE" }, { "LOOP", "Loop: record, play, stop", "Overdub", "OVERDUB" },
              { "TAP", "Tap the delay time", "Save to the slot", "SAVE" }, { "SLOT", "Next preset slot", "Previous slot", "PREVIOUS" } } },
          "E: switch both channels. Hold B and C for Murk.", "", "BOTH CHANNELS" },
        { "afterglow", "Afterglow", "Gamechanger Audio PLUS", "#F2C14E",
          { { { "CATCH", "Brass pedal: catch a layer", "", "" }, { "ON", "Footswitch on or off", "Wet, Latch or Hide", "MODE" },
              { "KILL DRY", "Kill Dry on or off", "Clear every layer", "CLEAR ALL" }, { "PRESET", "Next preset", "Previous preset", "PREVIOUS" } } },
          "E: bypass it.", "", "BYPASS" },
        { "oilslick", "OilSlick", "EarthQuaker Rainbow Machine", "#5FD3C6",
          { { { "ON", "On or off", "On while held", "WHILE HELD" }, { "MAGIC", "Magic on or off", "Runaway", "RUNAWAY" },
              { "JUMP", "Jump a third up", "Dive a fourth down", "DIVE 4TH" }, { "FREEZE", "Freeze on or off", "Freeze while held", "WHILE HELD" } } },
          "E: tame the feedback.", "", "TAME IT" },
        { "changeling", "Changeling", "Meris Enzo", "#FF7AA8",
          { { { "ON", "On or off", "Saw or square", "SAW/SQUARE" }, { "TAP", "Tap tempo", "Runaway delay", "RUNAWAY" },
              { "MODE", "Next synth mode", "Ring chaos", "RING CHAOS" }, { "SUSTAIN", "Sustain latch", "Sustain while held", "WHILE HELD" } } },
          "", "", "" },
        { "backtrack", "Backtrack", "Montreal Assembly Count to 5", "#E8935A",
          { { { "ON", "On or off", "Transcend", "TRANSCEND" }, { "SOFT", "Soft switch", "Freeze, sample or record", "FREEZE/REC" },
              { "REVERSE", "Reverse", "Reverse while held", "WHILE HELD" }, { "PRESET", "Next preset", "Previous preset", "PREVIOUS" } } },
          "E: change mode.", "", "NEXT MODE" },
        { "speckle", "Speckle", "Hologram Microcosm", "#85B7EB",
          { { { "ON", "On or off", "Reverse while held", "REVERSE" }, { "HOLD", "Hold on or off", "Hold while held", "WHILE HELD" },
              { "REC", "Loop record or overdub", "Undo", "UNDO" }, { "PLAY", "Loop stop or play", "Erase", "ERASE" } } },
          "E: next effect.", "", "NEXT EFFECT" },
        { "jetstream", "Jetstream", "Hologram Infinite Jets", "#6FA8FF",
          { { { "JET A", "Catch", "Sustain while held", "SUSTAIN" }, { "JET B", "Catch", "Sustain while held", "SUSTAIN" },
              { "MEMORY", "Hold Memory on or off", "Bypass", "BYPASS" }, { "PRESET", "Next preset", "Previous preset", "PREVIOUS" } } },
          "E: bypass it.", "", "BYPASS" },
        { "prismpatch", "Prism Patch", "Hologram Chroma Console", "#C792EA",
          { { { "SLOT 1", "Module 1 on or off", "Bypass everything", "BYPASS ALL" }, { "SLOT 2", "Module 2 on or off", "Capture", "CAPTURE" },
              { "SLOT 3", "Module 3 on or off", "Gestures", "GESTURES" }, { "SLOT 4", "Module 4 on or off", "Tap tempo", "TAP TEMPO" } } },
          "E: next preset.", "", "NEXT PRESET" },
        { "bitrot", "Bitrot", "EarthQuaker Data Corrupter", "#9BE564",
          { { { "ON", "On or off", "On while held", "WHILE HELD" }, { "SUB", "Next subharmonic", "Previous subharmonic", "PREVIOUS" },
              { "FREEZE", "Freeze on or off", "Freeze while held", "WHILE HELD" }, { "OCT UP", "Octave up on or off", "Octave up while held", "WHILE HELD" } } },
          "E: next preset.", "", "NEXT PRESET" },
        { "monolith", "Monolith", "Meris Mercury7", "#B8C4D6",
          { { { "ON", "On or off, with trails", "Clear the tail", "CLEAR TAIL" }, { "SWELL", "Auto swell on or off", "Swell while held", "WHILE HELD" },
              { "INFINITE", "Infinite on or off", "Infinite while held", "WHILE HELD" }, { "SHIMMER", "Shimmer on or off", "Shimmer while held", "WHILE HELD" } } },
          "E: next preset.", "", "NEXT PRESET" },
        { "seasick", "SeaSick", "Fairfield Shallow Water", "#4FC1A6",
          { { { "ON", "On or off", "On while held", "WHILE HELD" }, { "SEASICK", "Seasick on or off", "Swell into it", "SWELL IN" },
              { "FREEZE", "Freeze on or off", "Freeze while held", "WHILE HELD" }, { "RE-ROLL", "A fresh lurch", "Pluck", "PLUCK" } } },
          "E: calm it down.", "", "CALM IT" },
        { "lathe", "Lathe", "Chase Bliss Warped Vinyl", "#D9A066",
          { { { "ON", "On or off", "On while held", "WHILE HELD" }, { "TAP", "Tap tempo", "Brake", "BRAKE" },
              { "RAMP", "Run the ramp once", "Ramp while held", "WHILE HELD" }, { "PRESET", "Preset A or B", "Save to the slot", "SAVE" } } },
          "E: reset the ramp.", "", "RESET RAMP" },
        { "grotto", "Grotto", "EarthQuaker Afterneath", "#7E9CD8",
          { { { "ON", "On or off, the cave rings out", "On while held", "WHILE HELD" }, { "RUNAWAY", "Runaway on or off", "Runaway while held", "WHILE HELD" },
              { "FREEZE", "Freeze on or off", "Freeze while held", "WHILE HELD" }, { "DRY KILL", "Dry Kill on or off", "Dry Kill while held", "WHILE HELD" } } },
          "E: tame it.", "", "TAME IT" },
        { "divebomb", "Divebomb", "Treadle and stomp pitch", "#FF6B5B",
          { { { "ON", "On or off", "Classic or chords", "CLASSIC/CHORDS" }, { "WHAMMY", "Whammy while held", "", "" },
              { "NEXT", "Next setting", "Previous setting", "PREVIOUS" }, { "SHIFT", "Shift layer", "Shift while held", "WHILE HELD" } } },
          "E: swap Treadle and Stomp. Hold B and C for the next model.",
          "TREADLE", "SWAP SIDE", "Section", "Stomp",
          { { { "ON", "On or off", "Trill", "TRILL" }, { "PITCH 1", "Pitch 1, or the glide", "", "" },
              { "PITCH 2", "Pitch 2", "", "" }, { "DROP", "The drop", "", "" } } },
          "TRILL RATE" },
        { "whiteout", "Whiteout", "Reuss Plasmatron and Keeley Loomer", "#7FE3FF",
          { { { "ON", "On or off", "Dead silence while held", "SILENCE" }, { "WALL", "The wall in, or out again", "The wall while held", "WHILE HELD" },
              { "WASH", "Wash on or off", "Next wash", "NEXT WASH" }, { "FREEZE", "Freeze the wash, or let it go", "", "" } } },
          "E: next preset.", "CLIMB", "NEXT PRESET" },
    } };
    return t;
}

// "Prism Patch.vst3" -> "prismpatch"
inline std::string pedalIdFor (const std::string& fileStem)
{
    std::string id;
    for (char c : fileStem)
        if (std::isalnum ((unsigned char) c)) id += (char) std::tolower ((unsigned char) c);
    return id;
}

inline const PedalInfo* findPedal (const std::string& id)
{
    for (const auto& p : pedalTable()) if (id == p.id) return &p;
    return nullptr;
}
} // namespace ks
