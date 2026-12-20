#!/bin/bash
# Same-binary A/B on the 59-game exactness gate (a9lib.sh), and a compare.
# Usage: src/tools/a9ab.sh <label> <arm9.elf> [symbol=value]
#   Side A ("new"): the binary as built. Side B ("old"): the same binary with A9SIM_POKE=symbol=value
#   (a release global that turns the new feature off). Without symbol=value: one gate run only.
#   Results: device_logs/ab/<label>/work.tsv and device_logs/ab/<label>_old/work.tsv; logs device_logs/a9lib_<label>*.txt.
#   Compare two result folders later: python3 src/tools/a9gap.py <base_dir> <new_dir>
#   CPU: a9lib.sh runs a fifth of the cores at nice 10 (the Mac stays usable). One run: about 10-14 min.
set -u
cd "$(dirname "$0")/../.."
L=$1; ELF=$2; P=${3:-}
mkdir -p device_logs/ab/tmp
run() { out=$1; shift
  env "$@" TMPDIR=$PWD/device_logs/ab/tmp A9SIM_WINDOW=120 SIMARGS=-profc src/tools/a9lib.sh "$ELF" > device_logs/a9lib_$out.txt 2>&1; st=$?
  w=$(grep -o 'logs=[^ ]*' device_logs/a9lib_$out.txt | cut -d= -f2)
  mkdir -p device_logs/ab/$out; [ -n "$w" ] && cp "$w/work.tsv" device_logs/ab/$out/ && ln -sfn "$w" device_logs/ab/$out/w
  tail -2 device_logs/a9lib_$out.txt; return $st; }
run "$L"; s1=$?
[ -n "$P" ] && { run "${L}_old" A9SIM_POKE="$P"; s2=$?; python3 src/tools/a9gap.py device_logs/ab/${L}_old device_logs/ab/$L; }
exit $(( s1 | ${s2:-0} ))
