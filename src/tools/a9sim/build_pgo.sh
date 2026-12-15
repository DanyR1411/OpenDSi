#!/bin/bash
# T15: profile-guided a9sim build (about -30 % wall time; byte-identical outputs: est, profile, CRC,
# TRAP.LOG on all 59 games, a_round3b_rel.elf). The default a9sim (build.sh) does not change.
# Usage: src/tools/a9sim/build_pgo.sh <arm9.elf>   -> src/tools/a9sim/a9sim_pgo
# Use:   A9SIM_BIN=src/tools/a9sim/a9sim_pgo src/tools/a9lib.sh ... (or a9ab.sh)
# Training: 4 games (ARM IWRAM + Thumb ROM mix), JOBS=2, about 1.5 min. Build again after a change of
# a9sim.c or cpu.c (an old profile only costs speed, never correctness).
set -eu
cd "$(dirname "$0")/../../.."
ELF=${1:?usage: build_pgo.sh <arm9.elf>}
D=$(mktemp -d "${TMPDIR:-/tmp}/a9pgo.XXXXXX")
echo "Training logs and profiles in $D"
F="-O3 -mcpu=apple-m1 -flto -Wall -Wno-unused-parameter"
SRC="src/tools/a9sim/a9sim.c src/tools/a9sim/cpu.c"
clang $F -fprofile-instr-generate -o "$D/gen" $SRC
grep -E "Doom 2|GT Racers|Crash Bandicoot Fusion|Batman Begins" device_logs/library/prof_list.txt > "$D/train.txt"
[ "$(wc -l < "$D/train.txt")" -eq 4 ] || { echo "build_pgo: training games missing" >&2; exit 1; }
LLVM_PROFILE_FILE="$D/p-%p.profraw" A9SIM_BIN="$D/gen" A9SIM_WINDOW=120 SIMARGS=-profc JOBS=2 TMPDIR="$D" \
    src/tools/a9lib.sh "$ELF" "$D/train.txt" > "$D/train.log" 2>&1 || { tail -3 "$D/train.log" >&2; exit 1; }
xcrun llvm-profdata merge -o "$D/a9.profdata" "$D"/p-*.profraw
clang $F -fprofile-instr-use="$D/a9.profdata" -o src/tools/a9sim/a9sim_pgo $SRC
echo "built src/tools/a9sim/a9sim_pgo"
