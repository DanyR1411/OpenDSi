#!/bin/bash
# T42: synthetic tests of a9sim's A9SIM_MPUCHK (instruction fetches below 0x02000000 need an
# enabled MPU region with instruction access). Each case sets MPU regions, calls ITCM code at
# TARGET (it returns 42) and stops in _exit. Expected: the run ends with exit code 42, or with
# A9SIM_FATAL when the check is on and the fetch is not allowed. With the check off no case fails.
# Usage: src/tools/a9sim/tests/mpuchk/run.sh   (needs WONDERFUL_TOOLCHAIN; builds a9sim if needed)
set -u
unset A9SIM_MPUCHK
cd "$(dirname "$0")"
T=${WONDERFUL_TOOLCHAIN:-/opt/wonderful}/toolchain/gcc-arm-none-eabi/bin
SIM=../../a9sim
{ [ -x $SIM ] && [ $SIM -nt ../../a9sim.c ] && [ $SIM -nt ../../cpu.c ]; } || ../../build.sh || exit 1
W=$(mktemp -d "${TMPDIR:-/tmp}/mpuchk.XXXXXX") || exit 1
mkdir -p "$W/sd" || exit 1
echo "Logs in $W"
fail=0
# name  expected-with-check  REG4  IPERM  CTRLBIT  TARGET  [extra]
while read -r n exp reg4 iperm ctrl target extra; do
    [ -z "$n" ] || [ "${n:0:1}" = "#" ] && continue
    "$T/arm-none-eabi-gcc" -march=armv5te -marm -nostdlib -x assembler-with-cpp -T t.ld -o "$W/$n.elf" t.S \
        -DREG4=$reg4 -DIPERM=$iperm -DCTRLBIT=$ctrl -DTARGET=$target $extra || { echo "$n: build failed"; fail=1; continue; }
    $SIM "$W/$n.elf" "$W/sd" -n 2000 > "$W/$n.off" 2>&1; off=$?
    A9SIM_MPUCHK=1 $SIM "$W/$n.elf" "$W/sd" -n 2000 > "$W/$n.on" 2>&1; on=$?
    got=pass
    addr=${target#0x}
    if [ "$n" = runon32 ]; then addr=01008000; fi
    if [ "$on" = 2 ] && grep -iq "^A9SIM_FATAL MPU: instruction fetch at $addr not allowed " "$W/$n.on"; then
        got=fatal
    fi
    [ $got = pass ] && [ $on != 42 ] && got="exit$on"
    offok=1; { grep -q A9SIM_FATAL "$W/$n.off" || [ $off != 42 ]; } && offok=0
    r=PASS; { [ $got != $exp ] || [ $offok = 0 ]; } && { r=FAIL; fail=1; }
    printf '%-4s %-5s check on: %-6s (expected %-5s) check off: %s  %s\n' $r $n $got $exp "$([ $offok = 1 ] && echo pass || echo FAIL)" \
        "$(grep -m1 -o 'fetch at [0-9a-f]*' "$W/$n.on")"
done <<'CASES'
# the startup map (region 4 = ITCM 32 KB), base address
base     pass  0x0100001D 0x03333063 1 0x01000000
# alias 0x01800000 with the 32 KB region: not allowed
alias32  fatal 0x0100001D 0x03333063 1 0x01800000
# alias with region 4 = 16 MB
alias16  pass  0x0100002F 0x03333063 1 0x01800000
# region 4 without instruction access
noperm   fatal 0x0100002F 0x03303063 1 0x01FF8000
# MPU off
mpuoff   pass  0x0100001D 0x03333063 0 0x01800000
# simple permissions (c5,c0,1): region 4 = 3, then 0
simple3  pass  0x0100002F 0x0000F3F3 1 0x01FF8000 -DSIMPLE
simple0  fatal 0x0100002F 0x0000F0F3 1 0x01FF8000 -DSIMPLE
# code at 0x01007FF8 runs on into 0x01008000: outside 32 KB, inside 16 MB
runon32  fatal 0x0100001D 0x03333063 1 0x01007FF8
runon16  pass  0x0100002F 0x03333063 1 0x01007FF8
CASES
[ $fail = 0 ] && echo "mpuchk: all cases pass" || echo "mpuchk: FAILURES"
exit $fail
