# Keystone's pedal lights on an Adafruit Pixel Trinkey (CircuitPython).
#
# Keystone on the Pi sends frames over the Trinkey's second USB serial port: b"KS", the
# number of lights, three bytes per light (green, red, blue, in the strand's order), then a
# checksum byte (the sum of the colour bytes, modulo 256). Each good frame goes straight
# out to the strand on the DATA terminal. No frame for five seconds (Keystone stopped or
# the Pi off): the strand goes dark.
#
# Start-up wave (0.6.20): from power-on until Keystone's first frame, a rainbow sweeps
# left to right across the lid, so the pedal shows it's booting. The first frame fades the
# wave into Keystone's lights over WAVE_FADE seconds. After that the wave never comes back
# until the Trinkey is powered up again, so a Pi shut down leaves the lights dark, and a
# Keystone that never starts leaves the wave running.
#
# The Trinkey's own little light: dim teal while frames are arriving, a slow amber blink
# while it waits for Keystone, red if boot.py isn't on the Trinkey (no second port).

import time

import board
import digitalio
import neopixel_write
import usb_cdc


def pin(*names):
    for name in names:
        p = getattr(board, name, None)
        if p is not None:
            return p
    raise RuntimeError("no pin called any of " + ", ".join(names))


strand = digitalio.DigitalInOut(pin("DATA", "MOSI"))   # the DATA screw terminal (PA04)
strand.direction = digitalio.Direction.OUTPUT

status = None
if getattr(board, "NEOPIXEL", None) is not None:
    status = digitalio.DigitalInOut(board.NEOPIXEL)
    status.direction = digitalio.Direction.OUTPUT


def own_light(g, r, b):
    if status is not None:
        neopixel_write.neopixel_write(status, bytearray((g, r, b)))


TIMEOUT = 5.0
MAX_LIGHTS = 60

# where each dot on the strand sits across the lid, x in mm from the left (housing v1.2,
# docs/pedal-lights-and-screen.md); None for the spares coiled underneath
WAVE_X = (110, 130, 156, 156, 156, 156, 170, 185.5, 150, 130, 132.5, 110, 90, 79.5, 70, 50,
          26.5, None, None, None)
WAVE_LEFT, WAVE_RIGHT = 26.5, 185.5
WAVE_PERIOD = 1.8     # seconds for one sweep
WAVE_WIDTH = 40.0     # mm either side of the bright band
WAVE_PEAK = 100       # out of 255 at the band (Keystone's own lights run at 40%)
WAVE_BASE = 10        # between sweeps the rainbow stays faintly lit
WAVE_FADE = 0.6       # seconds to fade into Keystone's first frames


def wheel(h):
    # a colour round the rainbow, h 0 to 255, as (r, g, b) at full strength
    h &= 255
    if h < 85:
        return 255 - h * 3, h * 3, 0
    if h < 170:
        h -= 85
        return 0, 255 - h * 3, h * 3
    h -= 170
    return h * 3, 0, 255 - h * 3


def wave(now):
    out = bytearray(len(WAVE_X) * 3)
    span = WAVE_RIGHT - WAVE_LEFT
    head = WAVE_LEFT - WAVE_WIDTH + (now % WAVE_PERIOD) / WAVE_PERIOD * (span + 2 * WAVE_WIDTH)
    roll = int(now * 90)
    for i, x in enumerate(WAVE_X):
        if x is None:
            continue
        d = abs(x - head) / WAVE_WIDTH
        band = (1 - d) * (1 - d) if d < 1 else 0
        level = WAVE_BASE + int((WAVE_PEAK - WAVE_BASE) * band)
        r, g, b = wheel(int((x - WAVE_LEFT) / span * 210) - roll)
        out[i * 3] = g * level // 255
        out[i * 3 + 1] = r * level // 255
        out[i * 3 + 2] = b * level // 255
    return out


def blend(a, b, k):
    # a towards b, k from 0 to 1 (b may be shorter or longer than a)
    n = max(len(a), len(b))
    out = bytearray(n)
    for i in range(n):
        x = a[i] if i < len(a) else 0
        y = b[i] if i < len(b) else 0
        out[i] = int(x + (y - x) * k)
    return out

port = usb_cdc.data
buf = bytearray()
last_frame = -TIMEOUT
showing = False
lights = 20
waving = True          # until Keystone's first frame
fade_from = None       # the wave as it was when that frame came
fade_start = 0.0
next_wave = 0.0
last_body = bytearray()

while True:
    now = time.monotonic()
    if port is None:
        own_light(0, 8, 0)   # red: boot.py is missing
        time.sleep(1)
        continue

    waiting = port.in_waiting
    if waiting:
        buf += port.read(waiting)
        while True:
            start = buf.find(b"KS")
            if start < 0:
                buf = buf[-1:]   # keep a lone "K" in case the "S" is on its way
                break
            if start:
                buf = buf[start:]
            if len(buf) < 3:
                break
            count = buf[2]
            if count == 0 or count > MAX_LIGHTS:
                buf = buf[2:]
                continue
            need = 3 + count * 3 + 1
            if len(buf) < need:
                break
            body = buf[3:need - 1]
            if sum(body) & 0xFF == buf[need - 1]:
                last_body = body
                if waving:
                    waving = False
                    fade_from = wave(now)
                    fade_start = now
                if fade_from is not None:
                    k = (now - fade_start) / WAVE_FADE
                    if k >= 1:
                        fade_from = None
                    else:
                        body = blend(fade_from, body, k)
                neopixel_write.neopixel_write(strand, body)
                lights = count
                last_frame = now
                if not showing:
                    own_light(4, 0, 3)   # dim teal: Keystone is talking
                showing = True
                buf = buf[need:]
            else:
                buf = buf[2:]   # not a frame after all: look again past the "KS"
        if len(buf) > 1024:
            buf = bytearray()
    elif showing and now - last_frame > TIMEOUT:
        neopixel_write.neopixel_write(strand, bytearray(lights * 3))
        showing = False
    elif fade_from is not None and now >= next_wave:
        # Keystone only sends a frame when something changes: keep the fade moving
        k = (now - fade_start) / WAVE_FADE
        if k >= 1:
            fade_from = None
            neopixel_write.neopixel_write(strand, last_body)
        else:
            neopixel_write.neopixel_write(strand, blend(fade_from, last_body, k))
        next_wave = now + 0.03
    elif not showing:
        if waving and now >= next_wave:
            neopixel_write.neopixel_write(strand, wave(now))
            next_wave = now + 0.03
        own_light(3 if int(now) % 2 == 0 else 0, 4 if int(now) % 2 == 0 else 0, 0)   # amber blink: waiting

    time.sleep(0.002)
