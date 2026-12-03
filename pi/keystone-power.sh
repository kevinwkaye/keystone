#!/bin/bash
# Shut down or restart (0.6.2, restart and the phone 0.6.18). Keystone writes
# ~/Documents/Keystone/power.json for the service button, the Pi's own power button or Shut down
# and Restart on the phone; keystone-power.path notices and runs this as root. Only a fresh request counts, so an old file left over from before a boot can't
# switch the Pi off again.
set -u
REQ="${KS_HOME:-/home/keystone/Documents/Keystone}/power.json"
LOG="${KS_HOME:-/home/keystone/Documents/Keystone}/Updates/update.log"
[ -f "$REQ" ] || exit 0
WHAT="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("do",""))' "$REQ" 2>/dev/null)"
FROM="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("from","the service button"))' "$REQ" 2>/dev/null)"
AGE=$(( $(date +%s) - $(stat -c %Y "$REQ") ))
rm -f "$REQ"
[ "$AGE" -lt 60 ] || exit 0
case "$WHAT" in
    off)    echo "$(date '+%Y-%m-%d %H:%M:%S')  Shut down from ${FROM:-the service button}" >> "$LOG" 2>/dev/null; systemctl poweroff ;;
    reboot) echo "$(date '+%Y-%m-%d %H:%M:%S')  Restart from ${FROM:-the phone}" >> "$LOG" 2>/dev/null; systemctl reboot ;;
esac
