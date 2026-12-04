// Draws each floor screen to a PNG, to check against the designs on the Keystone Pedal
// screens canvas. Usage: floor_preview [folder]   (default: the current folder)

#include "FloorScreen.h"
#include "keystone/Pedals.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb/stb_image_write.h"

#include <cstdio>
#include <string>

using namespace ks::floor;

int main (int argc, char** argv)
{
    const std::string dir = argc > 1 ? std::string (argv[1]) + "/" : std::string();
    Renderer r;
    Picture pic;
    auto save = [&] (const char* name, const View& v)
    {
        r.draw (v, pic);
        const auto file = dir + name + ".png";
        if (! stbi_write_png (file.c_str(), kWidth, kHeight, 3, pic.rgb.data(), kWidth * 3)) { std::printf ("couldn't write %s\n", file.c_str()); return false; }
        std::printf ("%s\n", file.c_str());
        return true;
    };

    View v;
    v.screen = Screen::Splash;
    bool ok = save ("splash", v);
    v.splashNote = "ROOM EQ: SMALL CLUB";
    ok &= save ("splash-room", v);

    // Kuddle's Loop mode (0.6.29)
    v = {};
    v.screen = Screen::Kuddle; v.preset = "Khruangbin"; v.kudLoop = true;
    ok &= save ("kuddle-loop-empty", v);
    v.loopState = 1; v.loopSeconds = 3.4f;
    ok &= save ("kuddle-loop-recording", v);
    v.loopState = 2; v.loopSeconds = 4.2f; v.loopLayers = 1; v.loopPos = 0.62f;
    ok &= save ("kuddle-loop-playing", v);
    v.loopState = 3; v.loopLayers = 3; v.loopPos = 0.3f; v.loopD = true;
    ok &= save ("kuddle-loop-overdub-half", v);
    v.loopState = 4; v.loopD = false; v.loopPos = 0;
    ok &= save ("kuddle-loop-stopped", v);

    v = {};
    v.screen = Screen::Song;
    v.song = "Blumes"; v.part = "Chorus"; v.next = "Verse 2"; v.songNumber = 3; v.songCount = 9; v.bpm = 124;
    ok &= save ("song", v);
    v.song = "When the Circus Comes to Town"; v.part = "Middle 32"; v.next = "Action Films"; v.nextIsSong = true;
    ok &= save ("song-long", v);
    v.song = "Maps"; v.part.clear(); v.next = "Notes"; v.nextIsSong = true; v.songNumber = 7;
    ok &= save ("song-whole", v);

    v = {};
    v.screen = Screen::Stomp;
    v.bank = 0; v.capture = "EQD BLUMES";
    v.fx[0][0] = v.fx[0][2] = true; v.fx[1][1] = true;
    ok &= save ("stomp-grit", v);
    v.bank = 1; v.drone = true;
    ok &= save ("stomp-groove", v);
    v.bank = 2; v.drone = false; v.fx[2][0] = true; v.speckleHold = true;
    ok &= save ("stomp-glow-hold", v);
    v.bank = 0; v.speckleHold = false; v.fx[2][0] = false; v.capture = "AMPEG SVT CLASSIC WITH 8X10 CAB";
    ok &= save ("stomp-long-capture", v);

    // hold jobs (0.6.19)
    v = {};
    v.screen = Screen::Stomp;
    v.bank = 0; v.capture = "EQD BLUMES"; v.fx[0][0] = true; v.driveVoice = 0; v.gloss = true; v.slap = true; v.fx[1][1] = true;
    ok &= save ("hold-grit-gloss-slap", v);
    v.driveVoice = 1; v.fx[0][2] = true; v.flipWord = "CUT"; v.watchReady = true;
    ok &= save ("hold-grit-drive-cut", v);
    v = {};
    v.screen = Screen::Stomp;
    v.bank = 2; v.capture = "EQD BLUMES"; v.fx[2][0] = v.fx[2][2] = true; v.fx[0][0] = true; v.gloss = true; v.held = Held::Runaway; v.blink = true;
    ok &= save ("hold-glow-runaway", v);
    v.held = Held::SpeckleHold; v.speckleHold = true;
    ok &= save ("hold-glow-speckle", v);
    v = {};
    v.screen = Screen::Stomp;
    v.bank = 1; v.capture = "EQD BLUMES"; v.fx[1][0] = v.fx[1][1] = true; v.combo = 0.6f; v.comboTarget = "KUDDLE";
    ok &= save ("hold-groove-combo", v);
    v = {};
    v.screen = Screen::TapTempo; v.bpm = 124; v.taps = 3;
    ok &= save ("hold-tap-tempo", v);
    v = {};
    v.screen = Screen::Song;
    v.song = "Influencer"; v.part = "Chorus"; v.next = "Verse 2"; v.songNumber = 4; v.songCount = 12; v.bpm = 120; v.drone = true; v.slap = true; v.gloss = true;
    ok &= save ("hold-song-chips", v);
    v = {};
    v.screen = Screen::Kuddle; v.preset = "Voodoo"; v.held = Held::Squeeze; v.blink = true;
    ok &= save ("hold-kuddle-squeeze", v);

    v = {};
    v.screen = Screen::Tuner;
    v.note = "E"; v.cents = -12; v.muted = true;
    ok &= save ("tuner-flat", v);
    v.note = "A"; v.cents = 1;
    ok &= save ("tuner-in-tune", v);
    v.note.clear();
    ok &= save ("tuner-no-note", v);

    v = {};
    v.screen = Screen::Alert;
    v.alertTop = "Watch"; v.alertBottom = "Lost"; v.alertNote = "Bitrot glides back"; v.alertSeconds = 4;
    ok &= save ("alert", v);
    v.alertTop = "Pi"; v.alertBottom = "Hot"; v.alertNote = "Keystone is fine for now"; v.alertWarning = true;
    ok &= save ("alert-warning", v);

    v = {};
    v.screen = Screen::Kuddle;
    v.preset = "Khruangbin";
    ok &= save ("kuddle", v);

    v = {};
    v.screen = Screen::Kaleidoscope;
    auto pedal = [&] (const char* id, bool alt, const char* file)
    {
        const auto* p = ks::findPedal (id);
        v.kalName = p->name; v.kalFrom = p->from; v.kalColour = (uint32_t) std::stoul (p->colour + 1, nullptr, 16);
        const auto& sw = alt ? p->altSw : p->sw;
        for (int i = 0; i < 4; ++i) { v.kalTap[(size_t) i] = sw[(size_t) i].label; v.kalHold[(size_t) i] = sw[(size_t) i].holdShort; }
        v.kalExp = alt ? p->altExp : p->exp; v.kalCombo = p->comboShort;
        return save (file, v);
    };
    ok &= pedal ("bitrot", false, "kaleidoscope");
    ok &= pedal ("murmur", false, "kaleidoscope-murmur");
    ok &= pedal ("divebomb", false, "kaleidoscope-divebomb-treadle");
    ok &= pedal ("divebomb", true, "kaleidoscope-divebomb-stomp");
    ok &= pedal ("prismpatch", false, "kaleidoscope-prism-patch");
    v.kalExp = "TIME";   // Prism Patch's Expression Target, read from the plugin on the Pi
    ok &= save ("kaleidoscope-prism-patch", v);
    v.kalName = v.kalFrom = ""; v.kalColour = 0xC8C8C8;
    ok &= save ("kaleidoscope-picking", v);
    return ok ? 0 : 1;
}
