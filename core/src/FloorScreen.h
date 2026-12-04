#pragma once
// The floor screen: the 2.0" 320 x 240 IPS screen in the pedal's lid. Draws one View into
// a 320 x 240 picture, which FloorPanel sends to the screen on the Pi (and the preview
// tool saves as a PNG). Flip Fella look: black, dark flip cards with a split across the
// middle, Archivo ExtraBold.
//
// The screen is read from standing height, so every screen has one big thing on it:
//   Splash  Hev and KEYSTONE while Keystone starts
//   Song    the part, big, the song above it, what's next below; setlist place and tempo
//   Stomp   the bank you're on (name, Drive capture, A to D) on the left, the other two
//           banks on the right so an effect left on there shows at a glance
//   Tuner   the note, huge, and the cents beside it, amber or green
//   Alert   two red (or amber) cards over everything for a few seconds, then gone
//   Kuddle  the preset's name
//   Kaleidoscope  the loaded pedal's name in its colour, and the pedal it recreates
//   TapTempo the tempo, huge, and a dot per tap (0.6.19)
//
// Hold jobs (0.6.19, the approved "Hold jobs on the floor" artboard): in Stomp each block
// has a strip naming its hold job, teal when it's on; a job running only while held puts a
// teal banner over the bank name; Song mode shows what's still on as chips; holding two
// switches fills a bar along the bottom with what happens when it's full.
//
// The designs are drawn at 640 x 480 on the Keystone Pedal screens canvas; positions here
// are in those units and halved when drawn.

#include <cstdint>
#include <memory>
#include <array>
#include <string>
#include <vector>

namespace ks::floor
{
constexpr int kWidth = 320, kHeight = 240;

enum class Screen { Splash, Song, Stomp, Tuner, Alert, Kuddle, Kaleidoscope, TapTempo, Konsole };

// a hold job running only while its switch is down (as Controller::Held)
enum class Held { None, Brake, Runaway, SpeckleHold, WatchLive, Squeeze };

struct View
{
    Screen screen = Screen::Splash;

    // Song mode
    std::string song, part, next;   // part: empty for a song without parts; next: the next part, or the next song's name
    bool nextIsSong = false;        // next is a whole song (no more parts)
    int songNumber = 0, songCount = 0;
    float bpm = 0;

    // Stomp mode
    int bank = 0;                   // 0 Grit, 1 Groove, 2 Glow
    std::string capture;            // the Drive capture's short name
    bool fx[3][3] {};               // [bank][A to C] on
    bool drone = false;             // D
    bool speckleHold = false;       // Speckle frozen (the light pulses; the screen shows it on B's strip)
    bool gloss = false;             // Grit's hold B
    bool slap = false;              // hold D, every bank and Song mode
    int driveVoice = 0;             // Grit's A: 0 Edge, 1 Drive
    std::string flipWord;           // Grit's C when on: CUT or GROWL
    bool watchReady = false;        // Grit's hold C works the watch, not the tuner
    Held held = Held::None;
    bool blink = false;             // the held job's strip and banner flash with this

    // Tap tempo
    int taps = 0;

    // the splash: tonight's room, when the Room EQ is on (0.6.29)
    std::string splashNote;

    // a two-switch hold on its way (any screen but the splash, alerts and the tuner)
    float combo = -1;               // 0..1; -1 none
    std::string comboTarget;

    // Tuner
    std::string note;               // "E", "F#"; empty while no note is heard
    float cents = 0;
    bool muted = false;

    // Alert
    std::string alertTop, alertBottom, alertNote;
    bool alertWarning = false;      // amber rather than red
    int alertSeconds = 0;           // until it goes

    // Kuddle
    std::string preset;
    // Kuddle's Loop mode (0.6.29): the loop, big, and what each switch does
    bool kudLoop = false;
    int loopState = 0;              // 0 none, 1 recording, 2 playing, 3 overdub, 4 stopped
    float loopPos = 0, loopSeconds = 0;
    int loopLayers = 0;
    bool loopD = false;
    std::string loopDWord = "HALF", loopCatch = "2 BARS";

    // Kaleidoscope: name empty while picking
    std::string kalName, kalFrom;
    uint32_t kalColour = 0xC8C8C8;
    // what each footswitch does on the loaded pedal (tap word, hold word), what the expression
    // pedal moves and A+B's job (0.6.21); empty ones are left off
    std::array<std::string, 4> kalTap, kalHold;
    std::string kalExp, kalCombo;

    // Konsole (0.7.0): the preset, Scenes or Stomp, and what A to D are
    std::string konPreset;
    int konMode = 0, konScene = 0;
    std::array<std::string, 4> konNames;
    std::array<bool, 4> konOn {};
    bool konHold = false;

    bool operator== (const View&) const = default;
};

// A 320 x 240 picture, 8-bit RGB, rows top to bottom.
struct Picture
{
    std::vector<uint8_t> rgb = std::vector<uint8_t> ((size_t) kWidth * kHeight * 3, 0);
    // RGB565, big-endian, as the ST7789 wants it
    void toRgb565 (std::vector<uint8_t>& out) const;
};

class Renderer
{
public:
    Renderer();
    ~Renderer();
    void draw (const View& v, Picture& out);

    // for tests: how wide a line of text comes out, in screen pixels
    float textWidth (const std::string& s, float designSize, bool medium = false);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace ks::floor
