#!/bin/bash
# Exactness check of the GBA core on the Mac (interpreter): FireRed and Seaglass,
# 300 and 1800 frames. Compares the deterministic fields (instructions, state CRC,
# cycles) with ref.txt; the time is printed only. Exit 1 on a difference or a probe
# failure (review T2). PAGED=1: the paged ROM loader (must give the same rows).
# ref.txt pins the interpreter as of d112c2d; update it only for an intended
# interpreter timing change, with the reason in TEST_LOG.md.
set -u
cd "$(dirname "$0")/../../.."
actual=$(mktemp "${TMPDIR:-/tmp}/gbaprobe_check.XXXXXX")
trap 'python3 -c "import os,sys; os.remove(sys.argv[1])" "$actual"' EXIT
for spec in "FR|TEST_ROMS/gba/Pokemon - FireRed Version (USA).gba" "SG|TEST_ROMS/gba (custom romhack)/Pokemon Seaglass.gba"; do
  for fr in 300 1800; do
    n=${spec%%|*}; f=${spec#*|}
    t0=$(python3 -c 'import time;print(time.time())')
    out=$(${PAGED:+env PAGED=1} src/tools/gbaprobe/gbaprobe "$f" $fr 2>&1) || { echo "$out" | tail -5 >&2; echo "CHECK FAIL: probe $n $fr" >&2; exit 1; }
    t1=$(python3 -c 'import time;print(time.time())')
    ins=$(echo "$out" | grep -o 'instructions=[0-9]*' | head -1)
    h=$(echo "$out" | grep -o 'STATE_HASH crc=[0-9a-f]* cycles=[0-9]*')
    printf "%s %5d %s %s\n" "$n" "$fr" "$ins" "$h" >> "$actual"
    printf "%s %5d %s %s  %.2fs\n" "$n" "$fr" "$ins" "$h" "$(python3 -c "print($t1-$t0)")"
  done
done
if diff -u src/tools/gbaprobe/ref.txt "$actual"; then echo "CHECK OK"; else echo "CHECK FAIL: differs from ref.txt" >&2; exit 1; fi
