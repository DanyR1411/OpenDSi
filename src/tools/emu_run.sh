#!/bin/bash
# Run a ROM in melonDS for N seconds, take a screenshot, quit melonDS cleanly
# (the clean quit makes melonDS write the SD image back to emu/sd/).
# Usage: emu_run.sh <rom.nds> <seconds> <screenshot.png>
source "$(dirname "$0")/../../env.sh"
ROM="$1"; SECS="${2:-8}"; SHOT="${3:-/dev/null}"
# Optional: AUTORUN="<cmd>" writes /OpenDSi/autorun.txt; CLEAN=1 clears logs.
EMU_SD="$(dirname "$0")/../../emu/sd"
python3 - "$EMU_SD" "${CLEAN:-0}" "${AUTORUN:-}" <<'PY'
import os, sys, glob
sd, clean, cmd = sys.argv[1], sys.argv[2], sys.argv[3]
if clean == "1":
    for f in glob.glob(os.path.join(sd, "OpenDSi/logs/*")):
        os.remove(f)
if cmd:
    os.makedirs(os.path.join(sd, "OpenDSi"), exist_ok=True)
    open(os.path.join(sd, "OpenDSi/autorun.txt"), "w").write(cmd + "\n")
PY
pkill -x melonDS 2>/dev/null; sleep 1
"$MELONDS" "$ROM" >/tmp/melonds_opendsi.log 2>&1 &
sleep "$SECS"
screencapture -x "$SHOT" 2>/dev/null
osascript -e 'quit app "melonDS"' 2>/dev/null
for i in $(seq 1 20); do pgrep -x melonDS >/dev/null || break; sleep 0.5; done
pkill -x melonDS 2>/dev/null
true
