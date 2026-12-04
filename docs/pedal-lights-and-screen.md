# The pedal's lights and floor screen

The lid has 18 lights and a 2.0" screen. The lights are one strand of WS2812 dots (Adafruit NeoPixel LED Dots Strand, 20 at 2" pitch) driven by an Adafruit Pixel Trinkey on one of the Pi's USB ports. The screen is the Adafruit 2.0" 320 x 240 IPS breakout (ST7789) on an EYESPI cable into the Adafruit EYESPI Pi Beret on the Pi's header. No soldering for either.

The logic is pure C++ with no hardware: `core/src/HevEyes.h` (the eyes), `core/src/PedalLights.h` (every light) and `core/src/FloorScreen.cpp` (the screen's pictures). The drivers are `app/src/PixelLink.h` (lights) and `app/src/FloorPanel.h` (screen). `floor_preview` draws every screen to a PNG for checking against the designs on the Keystone Pedal screens canvas.

## The lights

| Light | Shows |
|---|---|
| Hev's eyes | Stomp mode: the bank, Grit orange, Groove purple, Glow blue. Song mode: green and purple, swapping on every beat. Tuner: left red when flat, right red when sharp, both green within 2 cents. Kuddle: warm amber. Kaleidoscope: the loaded pedal's colour, soft white while you pick one. The tuner wins over everything. |
| Phone | on while a phone is connected |
| Watch | dim while a watch is connected, bright while it's live (C held in Grit) |
| Projector | on while the projector's HDMI is connected |
| Audio | green fine, amber when the Pi is busy or hot or the bass input is silent, red with no audio or a dropout in the last minute |
| Meter (7) | the expression pedal's (or the watch's) amount in the bank's colour, for 3 seconds after it moves. In Song mode otherwise a four-bar phrase counter from the moment the part was picked: green filling over three bars, purple flashing on every beat of the fourth. Off in the tuner. |
| Footswitches A to C | Stomp mode: the bank's colour, bright when that effect is on, faint when it's off. Off here but on in another bank: a faint glow in that bank's colour (on in both other banks: they take turns, a second each). |
| Glow's A | pulses slowly while Speckle's Hold is on, so you can see it's playing a frozen slice |
| Footswitch D | warm white while the drone holds a note |
| In Song mode | A and C faint green, B green while there's a next part |
| In the tuner | all four faint white: any tap leaves it |
| In Kuddle | amber, bright for each switch's effect (Mute, Auto wah, Room, Tape) when on |
| In Kaleidoscope | all four glow in the loaded pedal's colour (the plugin keeps its switches' states to itself) |

Overall brightness starts at 40%.

Speckle's Hold freezes the last beat you played and keeps the grains on that slice. In Glow, hold B holds it for as long as B is down (0.6.11).

### Where they sit, and the wire's order

Housing v1.2 (3 Dec 2026). The dots are about 11.5 mm across (18 mm over the wire collars, 9 mm tall), so each sits in a keyed cup 18.6 mm across under the lid. Lid coordinates in mm, x from the left, d from the front edge (on plan; along the sloping lid surface multiply d by 1.024):

| Group | Positions |
|---|---|
| Hev's eyes | (110, 104) and (130, 104), 7 mm holes, wires front and back |
| Status | x 156: Phone d 119.5, Watch d 100, Projector d 80.5, Audio d 61, wires sideways |
| Meter | d 37, x 50 to 170 every 20 mm (meter 1 is the left), wires front and back |
| Footswitches | d 13, x 26.5, 79.5, 132.5 and 185.5, above the Chocolate Plus's A to D, wires sideways |

The strand runs: Trinkey, left eye, right eye, Phone, Watch, Projector, Audio, meter 7, D, meter 6, meter 5, C, meter 4, meter 3, B, meter 2, meter 1, A. The last three dots stay coiled underneath as spares. Every link is well inside the 51 mm of wire between dots, so there's no hidden spacer any more; fold the spare wire flat beside each dot.

### Setting up the Pixel Trinkey (once)

1. Plug the Trinkey into a computer. If a drive called CIRCUITPY appears, go to step 3.
2. Otherwise it needs CircuitPython: download the .uf2 for the Pixel Trinkey from circuitpython.org, double-tap the Trinkey's reset button so a drive called TRINKEYBOOT (or similar) appears, and drag the .uf2 onto it. CIRCUITPY appears a few seconds later.
3. Since 0.6.20 the Pi does this step itself: each time Keystone starts it copies `pi/trinkey/boot.py` and `pi/trinkey/code.py` onto CIRCUITPY if they've changed (restarting the Trinkey for a new boot.py), so firmware updates reach the lights too. Copying them on by hand still works.
4. Screw the strand's three input wires into the Trinkey's terminals: 5V, Data and GND (Clock stays empty). Plug the Trinkey straight into one of the Pi's USB ports.

From power-on until Keystone's first frame the strand plays a rainbow wave left to right across the lid (0.6.20), which fades into Keystone's lights when it starts; it doesn't come back until the Trinkey next powers up. The Trinkey's own little light blinks amber while it waits for Keystone, goes dim teal once Keystone is talking to it, and shows red if boot.py is missing. If Keystone stops, the strand goes dark after five seconds. Keystone's log says when it finds the Trinkey.

## The floor screen

Six screens, each with one big thing to read from standing height:

- **Splash**: Hev and KEYSTONE for a couple of seconds while Keystone starts
- **Song mode**: the part (big), the song above it, NEXT and what's coming below, the setlist place and tempo along the top. A song without parts shows its name big. The first entry of a song with parts says START.
- **Stomp mode**: the bank you're on on the left (name, the Drive capture and four big A to D blocks), the other two banks on the right, their blocks filling with the bank's colour when an effect is on there. In Glow, A says HOLD while Speckle's Hold is on.
- **Tuner**: the note, huge, and the cents beside it, amber, or green within 2 cents. MUTED in the corner when the tuner mutes the output.
- **Kaleidoscope** (0.6.21): the loaded pedal's name in its colour, then four tiles, A to D: each switch's tap job big and its hold job on the strip along the bottom. Underneath, PEDAL and the pedal's own Expression Target, and A+B's job. Divebomb's tiles follow its Section (Treadle or Stomp). Picking a pedal: PICK A PEDAL.
- **Kuddle**: the preset's name
- **Alert**: two red cards (amber for warnings) for five seconds over whatever's on screen: WATCH LOST, AUDIO LOST, AUDIO DROPOUT, PI HOT

Long names shrink to fit, then cut off with an ellipsis.

### The Drive capture's short name

Capture files often have long names. Set a short one for the screen and Keystone keeps it with that capture: the phone link message `{"t":"captureShort","file":"<the .nam file>","name":"SVT"}` (an empty name clears it). Without one, the screen uses the capture's own name.

### Wiring (0.6.16: the EYESPI Beret)

Press the Beret onto the Pi's 40-pin header with the Pi off. Clip the EYESPI cable into the Beret and the screen, contacts the right way round (the flip-top tab locks it). The Beret wires the screen as:

| Screen | Pi |
|---|---|
| MOSI, SCK | SPI0 |
| TCS | CE0 |
| DC | GPIO 25 |
| Reset | GPIO 27 |
| Backlight | GPIO 18 |

The Beret also uses GPIO 5, 6 and 13 for its own buttons and switch, and GPIO 17 and 24 for e-ink and touch pins. Keystone uses none of them.

### The power button on J2 (0.6.23)

One button turns Keystone on, shuts it down and resets the Wi-Fi. It's wired to the Pi 5's J2 pads, which sit between the RTC battery connector and the board edge and do the same as the Pi's own power button. The button must be push-to-make (normally open, a momentary switch): a push-to-break switch such as the FH60Q would hold the Pi's power button down and the Pi would force itself off. Solder a wire to each J2 pad (or a two-pin header), and the other ends to the button's two tabs, either way round. No resistor.

- Off: press once and the Pi starts.
- On: hold 2 s to shut down (the toast says KEEP HOLDING, then the goodbye sweep plays and everything goes dark). Three quick taps switch Keystone's Wi-Fi off, so the Pi goes back onto your hotspot. A single press does nothing.
- Holding 5 s or more makes the Pi force itself off, unsaved. That's the Pi's own hardware: use it only if Keystone has stopped answering.

Keystone reads the button as the Pi's pwr_button input (the input group), and keystone-maintain.sh tells logind to leave the power key alone and sets POWER_OFF_ON_HALT=1 in the bootloader's settings, so shutting down switches every output off (the floor screen went dark only after this). That setting takes effect after the Pi has restarted once.

### The service button through the Beret (before 0.6.23)

The Beret covers the whole header, so the service button plugs into its STEMMA QT socket with a STEMMA QT to male jumper cable: the switch's two wires onto the yellow (SCL, GPIO 3) and black (ground) ends, either way round. Leave the red (3.3 V) and blue (SDA) ends unused and taped over. Keystone reads GPIO 3 with the pull-up on. Keep I2C switched off, or the I2C driver claims GPIO 3 and the Health row says so.

`pi/install.sh` (and on Pis set up earlier, `keystone-maintain.sh` after Update firmware) adds `dtparam=spi=on` to `/boot/firmware/config.txt` and puts the keystone user in the `spi`, `gpio` and `dialout` groups. Keystone drives the ST7789 itself through spidev, at 40 MHz, sending only the rows that change. If the picture is upside down, create an empty file called `screen-upside-down` in Documents/Keystone and restart Keystone.

## Fonts

Archivo ExtraBold and Medium (SIL Open Font License, `core/fonts/OFL.txt`), drawn with stb_truetype (public domain, `core/third_party/stb`).
