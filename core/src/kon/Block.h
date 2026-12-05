#pragma once
// Konsole blocks: what every effect in the grid is, and what it promises.
//
// A block describes itself once (BlockDef: its controls, ranges, tapers, which tiles are
// the main ones, what it's modelled on and what it costs), and the rest follows: the phone
// builds its page from the description, presets save it, scenes glide it, movement moves
// it, and the bench tests it. The framework around each block (Slot, in Konsole.cpp) gives
// it smoothing, click-free switching, tails, glides and CPU accounting for free, so a block
// is only its own sound.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ks::kon
{
enum class PKind : uint8_t { Flip = 0, Choice = 1, Toggle = 2 };

struct ParamDef
{
    const char* id;        // "drive", "tone"
    const char* label;     // "Drive"
    float min, max, def;
    const char* unit;      // "%", "dB", "Hz", "ms", "s", "x", ""
    PKind kind = PKind::Flip;
    const char* choices = "";   // "A|B|C"
    bool log = false;      // exponential taper (times, frequencies)
    bool main = true;      // a main tile on the block page (the rest sit under More)
    bool sync = false;     // a time that can follow the tempo (the block reads Ctx)
};

enum class Category : uint8_t { Dynamics, Drive, Amp, Cab, Mod, Filter, Pitch, Delay, Reverb, Weird, Kaleidoscope };
inline const char* categoryName (Category c)
{
    static const char* n[] = { "Dynamics", "Drive", "Amp", "Cab", "Mod", "Filter", "Pitch", "Delay", "Reverb", "Weird", "Kaleidoscope" };
    return n[(int) c];
}

enum class Flow : uint8_t
{
    Insert,   // the block's output replaces its input; off crossfades back to the dry sound
    Tail      // the block adds a wet sound to the dry one; off stops its input, so it rings out
};

struct BlockDef
{
    const char* type;        // "muff", stable, saved in presets
    const char* name;        // "Muff"
    Category category;
    Flow flow;
    const char* blurb;       // one line for the picker
    const char* inspired;    // what it's modelled on
    std::vector<ParamDef> params;
    float costPct = 1.0f;    // first guess at its CPU (share of one Pi 5 core); learnt on the Pi
    bool heavy = false;      // shown as heavy in the picker
    bool nam = false;        // takes one of the NAM spots
    float tailSec = 0.0f;    // how long it may ring after its input stops
    int phase = 1;           // which build phase brought it in (1, 2 or 3)
};

constexpr int kMaxParams = 16;

// What every block can read about the world, per audio block
struct Ctx
{
    float sr = 48000;
    double bpm = 120;
    double beat = 0;          // song position in beats at the block's start (for synced LFOs and delays)
    float expr = -1;          // the expression pedal 0..1, -1 never moved
    bool exprMoving = false;  // it has moved in the last half a second
    float playLevel = 0;      // how hard you're playing (about 1 on a normal note)
    bool hold = false;        // footswitch D held: freeze, infinite, hold
    uint32_t seed = 0;        // this block's character seed (no two Muffs quite alike)
    const float* key = nullptr;   // the guitar as it came in, lined up with this block (gates listen here)
};

class Block
{
public:
    explicit Block (const BlockDef& d) : def (d) {}
    virtual ~Block() = default;
    const BlockDef& def;

    // not on the audio thread
    virtual void prepare (float sr, int maxBlock) = 0;
    // audio thread
    virtual void reset() = 0;
    // the control values changed (once per audio block at most): recompute coefficients
    virtual void update (const float* v) = 0;
    // Insert: io in, io out. Tail: io holds the input, the block writes its wet sound there.
    virtual void process (float* io, int n, const Ctx& c) = 0;
    virtual int latency() const { return 0; }
    // housekeeping thread: free anything the audio thread has let go of
    virtual void idle() {}
    // anything to show under the block's name (the capture loaded, for one)
    virtual std::string status() const { return {}; }
};

// the catalogue (Catalogue.cpp): every block type, in picker order
const std::vector<const BlockDef*>& catalogue();
const BlockDef* findDef (const std::string& type);
std::unique_ptr<Block> makeBlock (const std::string& type);
} // namespace ks::kon
