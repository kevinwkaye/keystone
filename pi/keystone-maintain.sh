#!/bin/bash
# Keystone on the Pi: keeps the Pi's own helpers in step with the Keystone version running.
# Run as root by keystone-wifi.sh, which runs each time Keystone starts (it writes wifi.json).
# Pis set up before 0.6.0 run the updater they were set up with, which only refreshes the
# Wi-Fi helper, so this is how newer helpers and the projector's video player arrive.
set -u
ROOT="${KS_ROOT:-/opt/keystone}"
CUR="$ROOT/current"
LOG="${KS_HOME:-/home/keystone/Documents/Keystone}/Updates/update.log"
log() { echo "$(date '+%Y-%m-%d %H:%M:%S')  $*" >> "$LOG" 2>/dev/null; }
[ -d "$CUR/pi" ] || exit 0

# the updater: the newest one, for the next Update firmware
if [ -f "$CUR/pi/keystone-update.sh" ] && ! cmp -s "$CUR/pi/keystone-update.sh" "$ROOT/keystone-update.sh"; then
    install -m 755 "$CUR/pi/keystone-update.sh" "$ROOT/keystone-update.sh" && log "Updated the updater"
fi
# Keystone's service settings (0.6.0 adds the render group for the projector; it applies from the next start)
if [ -f "$CUR/pi/keystone.service" ] && ! cmp -s "$CUR/pi/keystone.service" /etc/systemd/system/keystone.service; then
    install -m 644 "$CUR/pi/keystone.service" /etc/systemd/system/keystone.service && systemctl daemon-reload && log "Updated Keystone's service settings"
fi
# the service button on the back (0.6.2): its shut down helper, and the gpio group so Keystone
# can read the service button. Keystone only picks up a new group when it starts, so it's restarted once
# here, a moment after it started anyway (this runs each time Keystone starts)
if [ -f "$CUR/pi/keystone-power.sh" ]; then
    if ! cmp -s "$CUR/pi/keystone-power.sh" "$ROOT/keystone-power.sh" \
       || ! cmp -s "$CUR/pi/keystone-power.path" /etc/systemd/system/keystone-power.path \
       || ! cmp -s "$CUR/pi/keystone-power.service" /etc/systemd/system/keystone-power.service; then
        install -m 755 "$CUR/pi/keystone-power.sh" "$ROOT/keystone-power.sh"
        install -m 644 "$CUR/pi/keystone-power.path" /etc/systemd/system/keystone-power.path
        install -m 644 "$CUR/pi/keystone-power.service" /etc/systemd/system/keystone-power.service
        systemctl daemon-reload; systemctl enable --now keystone-power.path >/dev/null 2>&1
        log "Set up the service button's shut down"
    fi
    if getent group gpio >/dev/null && ! id -nG keystone 2>/dev/null | grep -qw gpio; then
        usermod -aG gpio keystone && log "Keystone can read the service button now (gpio group), restarting it once" \
            && systemctl restart --no-block keystone
    fi
fi
# the floor screen and the pedal's lights (0.6.16): the screen is on SPI0 through the EYESPI
# Beret (spi group for /dev/spidev0.0, gpio for its DC, reset and backlight lines), the lights
# are a Pixel Trinkey on USB serial (dialout). SPI goes on now with dtparam, and in config.txt
# for every boot after. Keystone only looks for the screen when it starts, and only picks up
# new groups when it starts, so it's restarted once if anything changed.
FLOOR_CHANGED=0
for g in spi gpio dialout; do
    if getent group "$g" >/dev/null && ! id -nG keystone 2>/dev/null | grep -qw "$g"; then
        usermod -aG "$g" keystone && log "Keystone joined the $g group for the floor screen and lights" && FLOOR_CHANGED=1
    fi
done
CFG=/boot/firmware/config.txt
[ -f "$CFG" ] || CFG=/boot/config.txt
if [ -f "$CFG" ] && ! grep -q '^dtparam=spi=on' "$CFG"; then
    printf '\n# Keystone: the floor screen\ndtparam=spi=on\n' >> "$CFG" && log "Switched SPI on in config.txt for the floor screen"
fi
if ! [ -e /dev/spidev0.0 ] && command -v dtparam >/dev/null; then
    dtparam spi=on >/dev/null 2>&1
    sleep 1
    if [ -e /dev/spidev0.0 ]; then log "Switched SPI on for the floor screen"; FLOOR_CHANGED=1
    else log "SPI comes on at the next restart of the Pi"; fi
fi
if [ "$FLOOR_CHANGED" = 1 ]; then
    log "Restarting Keystone once so it finds the floor screen and lights"
    systemctl restart --no-block keystone
fi
# the pedal lights' own program (0.6.20): the Pixel Trinkey shows up as a small drive called
# CIRCUITPY. When the package's boot.py or code.py differs from the Trinkey's, it's copied on.
# A new code.py starts by itself; a new boot.py only runs when the Trinkey restarts, so it's
# restarted through its Python console (Keystone finds it again within a few seconds). A
# Trinkey without CircuitPython (no CIRCUITPY drive) still needs setting up once on a computer.
TK="$CUR/pi/trinkey"
TDEV="$(blkid -L CIRCUITPY 2>/dev/null | head -1)"
if [ -d "$TK" ] && [ -n "$TDEV" ] && ls /dev/serial/by-id/ 2>/dev/null | grep -q Trinkey; then
    TMNT=/run/keystone-trinkey
    mkdir -p "$TMNT"
    if mount -t vfat -o noatime "$TDEV" "$TMNT" 2>/dev/null; then
        TCOPIED=""
        for f in boot.py code.py; do
            if [ -f "$TK/$f" ] && ! cmp -s "$TK/$f" "$TMNT/$f"; then
                cp "$TK/$f" "$TMNT/$f" && sync && TCOPIED="$TCOPIED $f"
            fi
        done
        umount "$TMNT" 2>/dev/null
        if [ -n "$TCOPIED" ]; then
            log "Updated the pedal lights' program on the Trinkey:$TCOPIED"
            if echo "$TCOPIED" | grep -q boot.py; then
                CON="$(ls /dev/serial/by-id/*Trinkey*-if00 2>/dev/null | head -1)"
                if [ -n "$CON" ]; then
                    stty -F "$CON" raw -echo 2>/dev/null
                    { printf '\003'; sleep 0.5; printf '\r'; sleep 0.5
                      printf 'import microcontroller\r'; sleep 0.3
                      printf 'microcontroller.reset()\r'; sleep 0.3; } > "$CON" 2>/dev/null
                    log "Restarted the Trinkey so its new boot.py runs"
                fi
            fi
        fi
    else
        log "Couldn't open the Trinkey's drive to update the pedal lights"
    fi
fi
# the power button (0.6.23): a push-to-make button on the Pi 5's J2 pads, beside the Pi's own
# power button. Keystone reads it (the input group) and decides what a press means: hold 2 s to
# shut down, three taps for the Wi-Fi. logind is told to leave the power key alone, so a knock
# on the button doesn't shut the rig down. With the Pi off, a press turns it on (the Pi does that).
if getent group input >/dev/null && ! id -nG keystone 2>/dev/null | grep -qw input; then
    usermod -aG input keystone && log "Keystone can read the power button now (input group), restarting it once" \
        && systemctl restart --no-block keystone
fi
LOGIND=/etc/systemd/logind.conf.d/keystone-power-button.conf
WANT_LOGIND='# Keystone reads the power button itself (keystone/PowerKey.h)
[Login]
HandlePowerKey=ignore
HandlePowerKeyLongPress=ignore'
if [ "$(cat "$LOGIND" 2>/dev/null)" != "$WANT_LOGIND" ]; then
    mkdir -p "$(dirname "$LOGIND")"
    printf '%s\n' "$WANT_LOGIND" > "$LOGIND"
    systemctl reload systemd-logind >/dev/null 2>&1 || systemctl kill -s HUP systemd-logind >/dev/null 2>&1
    log "The power button now goes to Keystone"
fi
# Shut down means everything off (0.6.23): a Pi 5 keeps its 3.3 V supply up after shutting down,
# so the floor screen's backlight stayed on. POWER_OFF_ON_HALT=1 in the bootloader's settings
# switches every output off; the power button still turns it back on. Takes effect from the next
# restart of the Pi (the bootloader writes it then).
if grep -q "Raspberry Pi 5" /proc/device-tree/model 2>/dev/null && command -v rpi-eeprom-config >/dev/null; then
    CURRENT="$(rpi-eeprom-config 2>/dev/null)"
    PENDING=0
    for f in /boot/firmware/pieeprom.upd /boot/pieeprom.upd; do [ -f "$f" ] && PENDING=1; done
    if [ "$PENDING" = 0 ] && [ -n "$CURRENT" ] && ! echo "$CURRENT" | grep -q '^POWER_OFF_ON_HALT=1'; then
        TMPCFG="$(mktemp)"
        echo "$CURRENT" | grep -v '^POWER_OFF_ON_HALT=' > "$TMPCFG"
        echo "POWER_OFF_ON_HALT=1" >> "$TMPCFG"
        if rpi-eeprom-config --apply "$TMPCFG" >> "$LOG" 2>&1; then
            log "Shut down now switches the Pi right off (POWER_OFF_ON_HALT=1), from the next restart"
        else
            log "Couldn't set POWER_OFF_ON_HALT=1 in the bootloader's settings"
        fi
        rm -f "$TMPCFG"
    fi
fi
# the processor at full speed (0.6.21): the default governor lets the cores slow down when
# they're quiet and speeds them up as work arrives, and the moment it takes to speed up can
# make an audio block late. Set at each start, so it's back after every restart. The fan and
# Health's temperature row keep an eye on the heat.
for g in /sys/devices/system/cpu/cpufreq/policy*/scaling_governor; do
    [ -w "$g" ] || continue
    if [ "$(cat "$g")" != "performance" ] && grep -qw performance "$(dirname "$g")/scaling_available_governors" 2>/dev/null; then
        echo performance > "$g" && log "Processor set to full speed for the audio ($(basename "$(dirname "$g")"))"
    fi
done
# the watchdogs (0.6.15): the Pi's hardware watchdog, kept going by systemd, reboots the Pi
# if it locks up; a kernel panic reboots after 5 s. Both take effect straight away.
if [ -f "$CUR/pi/keystone-watchdog.conf" ] && ! cmp -s "$CUR/pi/keystone-watchdog.conf" /etc/systemd/system.conf.d/keystone-watchdog.conf; then
    install -d /etc/systemd/system.conf.d
    install -m 644 "$CUR/pi/keystone-watchdog.conf" /etc/systemd/system.conf.d/keystone-watchdog.conf \
        && systemctl daemon-reexec && log "Switched on the Pi's hardware watchdog"
fi
if [ -f "$CUR/pi/keystone-sysctl.conf" ] && ! cmp -s "$CUR/pi/keystone-sysctl.conf" /etc/sysctl.d/90-keystone.conf; then
    install -m 644 "$CUR/pi/keystone-sysctl.conf" /etc/sysctl.d/90-keystone.conf \
        && sysctl -q -p /etc/sysctl.d/90-keystone.conf && log "A kernel panic now reboots the Pi"
fi
# Send report: the systemd-journal group lets Keystone put the system journal and the kernel
# log in a report. No restart for this one: it applies from the next time Keystone starts.
if getent group systemd-journal >/dev/null && ! id -nG keystone 2>/dev/null | grep -qw systemd-journal; then
    usermod -aG systemd-journal keystone && log "Keystone can read the system journal for reports from its next start"
fi
# the projector's video player, carried in the package (no internet on Keystone's Wi-Fi).
# 0.6.3: it lives in pi/player, and stays there until it's in, so a failed try is tried
# again at the next start. Keystone shows what happened from player.txt.
PLAYER="$CUR/pi/player"
STATE="$(dirname "$LOG")/player.txt"
state() { mkdir -p "$(dirname "$STATE")"; echo "$*" > "$STATE"; chown keystone:keystone "$STATE" 2>/dev/null; }
if [ -d "$PLAYER" ] && ls "$PLAYER"/*.deb >/dev/null 2>&1; then
    if ! [ -x /usr/bin/mpv ]; then
        state "installing"
        export DEBIAN_FRONTEND=noninteractive
        # a half-finished install from before (a power cut, say) has to be finished off first
        dpkg --configure -a >> "$LOG" 2>&1
        # 0.6.4: dpkg straight from the carried files. apt (0.6.0 to 0.6.3) saw the same versions
        # in its own lists and insisted on downloading them, which can't work on Keystone's
        # Wi-Fi. The set is complete for any Keystone Pi (checked on the 0.5.5 image).
        # If something else holds the package lock, wait for it, up to three minutes.
        OUT=""
        for i in $(seq 1 18); do
            OUT="$(dpkg -i --skip-same-version "$PLAYER"/*.deb 2>&1)"
            echo "$OUT" >> "$LOG"
            echo "$OUT" | grep -qi "lock" || break
            sleep 10
        done
        OUT2=""
        if [ -x /usr/bin/mpv ]; then
            log "Installed the video player for the projector"
        else
            WHY="$(printf '%s\n%s\n' "$OUT" "$OUT2" | grep -E '^(E:|dpkg: error|dpkg: dependency problems| [a-z0-9.+-]+ depends on)' | head -3 | tr '\n' ' ' | cut -c1-300)"
            state "failed: ${WHY:-dpkg gave no reason, see Updates/update.log}"
            log "Couldn't install the video player: ${WHY:-no reason given}"
            exit 0
        fi
    fi
    state "ok"
    rm -rf "$(readlink -f "$PLAYER")"
fi
exit 0
