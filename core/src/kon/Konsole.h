#pragma once
// Konsole (0.7.0): Kevin's guitar rig. A grid of two lanes, built from blocks.
//
//   in -> shared blocks -> split -> Lane A blocks --\
//                              \-> Lane B blocks ---> blend -> shared blocks -> out
//
// The split hands Lane B everything, just the lows or just the highs (a phase-matched
// crossover), and the blend brings the lanes back together. A lane with blocks that add
// latency (pitch) is matched by a delay in the other, so the lanes never comb.
//
// Threads, as in the rest of Keystone: process() on the audio thread only, no locks and no
// allocation there. apply(), setValue() and the rest from the control thread. idle() from
// the housekeeping thread. A change of layout builds a new graph off the audio thread and
// hands it over; blocks that stay keep their state (a delay's repeats carry on).
#include "Block.h"
#include "KonDsp.h"
#include "../Looper.h"
#include "PedalHost.h"

#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace ks::kon
{
enum Section : int { Pre = 0, LaneA = 1, LaneB = 2, Post = 3 };

// movement on one control (the boutique features, for Konsole): a ramp, a wave or your playing
struct Move
{
    int kind = 0;          // 0 none, 1 ramp, 2 wave, 3 your playing
    float a = 0, b = 0;    // from and to (ramp), low and high (wave), soft and dug in (playing)
    float bars = 4;        // ramp length or wave period, in bars (4 beats)
    int shape = 0;         // ramp: 0 straight, 1 swell, 2 late rush. wave: Wave index
    int mode = 0;          // ramp: 0 once, 1 loop, 2 there and back. playing: 0 every note, 1 smooth, 2 slow
};

struct BlockSpec
{
    std::string uid;       // stable id within a preset ("b7")
    std::string type;      // "muff"
    int section = Pre;
    bool on = true;
    std::array<float, kMaxParams> v {};
    std::array<Move, kMaxParams> moves {};
};

struct RigSpec
{
    std::vector<BlockSpec> blocks;   // in signal order within each section
    int splitMode = 0;               // 0 everything, 1 lows to Lane B, 2 highs to Lane B
    float splitHz = 250;
    bool flipB = false;
    float blend = 0.5f;              // Lane A's share, 0..1
    bool exprBlend = false;          // the expression pedal works the blend
    std::string exprUid;             // or one block's control
    int exprParam = -1;
    float exprLo = 0, exprHi = 1;
    float inputDb = 0, outputDb = 0;
};

// the looper's settings (0.7.3): Kuddle's looper, inside Konsole
struct LoopSettings
{
    int records = 0;          // 0 what you hear (after everything), 1 before the Post blocks
    float catchBars = 2;
    int speed = 1;            // 0 half, 1 normal, 2 double, 3 free
    float freeSpeed = 1;
    int dDoes = 0;            // 0 half speed, 1 reverse, 2 tape stop
    float wear = 0.3f, dropper = 0, scramble = 0, levelDb = 0;
    bool additive = false, pedalMelts = true;
};
struct LoopInfo { int state = 0; float seconds = 0, position = 0; int layers = 0; bool dOn = false; int changes = 0; };

struct BlockCost { std::string uid, type; float pct = 0; bool on = false; bool asleep = true; };

class Konsole
{
public:
    Konsole();
    ~Konsole();

    void prepare (double sampleRate, int maxBlock);
    double sampleRate() const { return sr; }

    // ---- control thread ----
    // the whole rig: layout and values (no glide). Blocks with the same uid and type keep
    // their state; the rest are made new.
    void apply (const RigSpec& spec);
    // one control, gliding there over glideSec (scenes)
    void setValue (const std::string& uid, int param, float value, float glideSec = 0);
    // on or off; off can wait (a scene glide switches things off when it lands)
    void setOn (const std::string& uid, bool on, float afterSec = 0);
    void setMove (const std::string& uid, int param, const Move& m);
    void restartMoves();   // a new scene or preset: ramps start again from their From
    void setSplit (int mode, float hz, bool flipB);
    void setBlend (float laneA, float glideSec = 0);
    void setExpression (bool blend, const std::string& uid, int param, float lo, float hi);
    void setLevels (float inputDb, float outputDb);
    void setTempo (double bpm);
    void resetBeat();
    double tempo() const { return bpmNow.load(); }
    void setExpr (float pos01);    // from the pedal (after calibration)
    void setHold (bool on) { holdOn.store (on); }
    void setMute (bool on) { muteOn.store (on); }
    // a block's object, for things only it knows (loading a NAM capture). Control thread.
    // the looper (0.7.3). Commands are ks::Looper::Command bits
    void loop (int cmd);
    void setLoop (const LoopSettings& s);
    LoopInfo loopInfo() const;
    bool loopCopy (std::vector<float>& out) const;
    void loopLoad (const std::vector<float>& audio);

    // Kaleidoscope pedals (0.7.4): the app's hosts, one per slot. The first pedal block in the
    // preset (in its order) plays through slot 0, the second through slot 1
    void setPedalHost (int slot, PedalHost* h);

    Block* block (const std::string& uid);
    std::vector<BlockCost> costs() const;
    float totalCost() const;          // the sum of what's on, share of one core (percent)
    float blendNow() const { return blendShown.load(); }
    // lane meters for the phone, linear peak
    float laneAPeak() const { return peakA.load(); }
    float laneBPeak() const { return peakB.load(); }

    // ---- housekeeping thread ----
    void idle();

    // ---- audio thread ----
    void reset();
    void process (const float* in, float* out, int n);

    struct Slot;
    struct Graph;
private:
    double sr = 48000;
    int maxBlock = 512;
    std::mutex ctl;                       // control-thread calls among themselves
    std::map<std::string, std::unique_ptr<Slot>> slots;
    std::vector<std::pair<uint64_t, std::unique_ptr<Slot>>> doomed;   // removed, freed once the audio thread has let go
    uint64_t gen = 0;
    std::atomic<Graph*> pending { nullptr }, retired { nullptr };
    Graph* current = nullptr;
    std::atomic<uint64_t> appliedGen { 0 };
    void offer (Graph* g);
    void collect();

    std::atomic<int> splitMode { 0 };
    std::atomic<float> splitHz { 250 };
    std::atomic<bool> flipB { false };
    std::atomic<float> blendTarget { 0.5f }, blendGlide { 0 };
    std::atomic<bool> exprBlend { false };
    std::atomic<float> inDb { 0 }, outDb { 0 };
    std::atomic<double> bpmNow { 120 };
    std::atomic<bool> beatReset { false };
    std::atomic<float> exprPos { -1 };
    std::atomic<double> exprMovedAt { -10 };
    std::atomic<bool> holdOn { false }, muteOn { false };
    std::atomic<float> blendShown { 0.5f }, peakA { 0 }, peakB { 0 };
    std::atomic<uint32_t> moveEpoch { 0 };
    std::array<std::atomic<PedalHost*>, kMaxPedals> pedalHosts {};
    std::atomic<int> loopRec { 0 }, loopSpeed { 1 }, loopD { 0 };
    std::atomic<float> loopCatch { 2 }, loopFree { 1 }, loopWear { 0.3f }, loopDrop { 0 }, loopScr { 0 }, loopLvl { 0 };
    std::atomic<bool> loopAdd { false }, loopMelt { true };

    // audio-side state
    struct Audio;
    std::unique_ptr<Audio> au;
};
} // namespace ks::kon
