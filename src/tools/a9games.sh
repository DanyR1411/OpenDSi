#!/bin/bash
# Exactness gate on the Mac: runs the real arm9.elf in a9sim (src/tools/a9sim)
# on the melonDS gate games (emu_games.sh list; state_crc vs refs.txt), in
# parallel, plus the cache-hazard check (stale code / dirty D-cache lines).
# Usage: src/tools/a9games.sh [arm9.elf]   (default src/build/arm9.elf)
#   GAMES="g:frames[:crc] ..." (as emu_games.sh), EXTRA = autorun lines before each GBAPROBE,
#   JOBS = parallel runs (default: CPU count). Last line: "GAMES EXACT" or "GAMES DIFF".
cd "$(dirname "$0")/../.."
. src/tools/refs.sh
ELF=${1:-src/build/arm9.elf}
# v150a (PLAN P0.4): emitted gba_t offset immediates must fit their 12/8-bit fields (F41)
python3 src/tools/offchk.py || { echo "GAMES DIFF (offchk)"; exit 1; }
SIM=src/tools/a9sim/a9sim
[ -x $SIM ] && [ $SIM -nt src/tools/a9sim/a9sim.c ] && [ $SIM -nt src/tools/a9sim/cpu.c ] || src/tools/a9sim/build.sh || exit 1
W=${TMPDIR:-/tmp}/a9games.$$
mkdir -p $W
ROMS=$PWD/emu/sd/roms/gba
cp src/tools/timingrom/waits.gba src/tools/timingrom/compat.gba src/tools/timingrom/iotest.gba $W/
SPECS=(${GAMES:-waits:300 compat:60 iotest:120 unbound:900 monomyth:900 firered:300 lazarus:600})
run_one() {   # spec
    IFS=: read g n want <<< "$1"
    d=$W/sd_$g; mkdir -p $d/OpenDSi/logs $d/roms/gba
    if [ -f $W/$g.gba ]; then ln -sf $W/$g.gba $d/roms/gba/$g.gba; else ln -sf $ROMS/$g.gba $d/roms/gba/$g.gba; fi
    { [ -n "$EXTRA" ] && printf '%s\n' "$EXTRA" | tr ';' '\n'; echo "GBAPROBE $n /roms/gba/$g.gba"; } > $d/OpenDSi/autorun.txt
    $SIM $ELF $d > $d/sim.txt 2>&1
}
export -f run_one; export W ROMS SIM ELF EXTRA
t0=$(date +%s)
printf '%s\n' "${SPECS[@]}" | xargs -P ${JOBS:-$(sysctl -n hw.ncpu)} -I{} bash -c 'run_one {}'
bad=0
for spec in "${SPECS[@]}"; do
    IFS=: read g n want <<< "$spec"
    [ -n "$want" ] || want=$(ref "emu_${g}_${n}")
    d=$W/sd_$g
    crc=$(grep -ho 'state_crc=[0-9a-f]*' $d/OpenDSi/logs/TRAP.LOG 2>/dev/null | tail -1 | cut -d= -f2)
    [ -n "$crc" ] && [ "$crc" = "$want" ] && r=EXACT || { r="DIFF (got ${crc:-none}, want $want)"; bad=1; }
    end=$(grep -h '^A9SIM_END' $d/sim.txt | sed 's/.*hazards //')
    hz=$(grep -c '^A9SIM_HAZARD' $d/sim.txt)
    fat=$(grep -h '^A9SIM_FATAL' $d/sim.txt | head -1)
    extra=$(grep -hoE 'XL_OVERSHOOT|XL_VERIFY |EXCEPTION cpu=ARM9 kind=[A-Z_]+' $d/OpenDSi/logs/* 2>/dev/null | sort | uniq -c | tr -s ' ' | tr '\n' ' ')
    [ -n "$extra$fat" ] && { r="$r WARN: $extra$fat"; bad=1; }
    [ "$hz" != 0 ] && { r="$r HAZARDS: $hz sites ($end)"; bad=1; grep -h '^A9SIM_HAZARD' $d/sim.txt | head -5 | sed 's/^/    /'; }
    echo "$g:$n $r"
done
echo "time $(( $(date +%s) - t0 )) s, logs in $W"
[ $bad = 0 ] && echo "GAMES EXACT" || echo "GAMES DIFF"
