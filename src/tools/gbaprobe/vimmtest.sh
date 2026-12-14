#!/bin/bash
set -eu
# v153e regression: the v142 patched-immediate mask is checked against the current source before
# a translation (vimm_valid). A masked word that changed into another form (register operand,
# S = 1, a branch) must lose its bit: else emit_dp_vimm decodes it as an immediate and the source
# copy ignores its bits 0-11. Host build of the xlate.c functions, no DSi. Exit 1 on any difference.
cd "$(dirname "$0")/../../.."
d=$(mktemp -d)
trap 'python3 -c "import shutil,sys; shutil.rmtree(sys.argv[1])" "$d"' EXIT
x=src/arm9/source/xlate.c
{
cat <<'C'
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
typedef uint32_t u32;
C
grep -E '^static inline __attribute__\(\(always_inline\)\) bool vbit\(' "$x"
grep -E '^static inline bool vimm_ok\(' "$x"
sed -n '/^static void vimm_valid(/,/^}/p' "$x"
cat <<'C'
static int bad;
static void check(const char *id, u32 got, u32 exp) { printf("%-28s %08x expected %08x\n", id, got, exp); bad |= got != exp; }
int main(void)
{
    u32 s[64] = { 0 }, m[2];
    for (int i = 0; i < 64; i++) s[i] = 0xE1A00000;               // mov r0, r0
    s[1] = 0xE2800001;                                            // add r0, r0, #1      keep
    s[2] = 0xE0800001;                                            // add r0, r0, r1      (register form) clear
    s[3] = 0xE2900001;                                            // adds r0, r0, #1     (S = 1) clear
    s[4] = 0xEA000010;                                            // b                   clear
    s[5] = 0xE3570034;                                            // cmp r7, #0x34       (no destination) clear
    s[6] = 0xE28FF004;                                            // add pc, pc, #4      clear
    s[7] = 0x12011C3F;                                            // andne r1, r1, #0x3F00  keep
    s[33] = 0xE3A02005;                                           // mov r2, #5          keep
    s[40] = 0xE3A03007;                                           // mov r3, #7          keep (n = 64)
    m[0] = 0xFE; m[1] = 0x2 | 0x100;                              // words 1-7, 33, 40
    vimm_valid(m, s, 64);
    check("n=64 m[0]", m[0], 0x82); check("n=64 m[1]", m[1], 0x102);
    m[0] = 0xFE; m[1] = 0x2 | 0x100;
    vimm_valid(m, s, 34);                                         // words past the source end
    check("n=34 m[0]", m[0], 0x82); check("n=34 m[1]", m[1], 0x2);
    m[0] = m[1] = 0;
    vimm_valid(m, s, 64);
    check("empty", m[0] | m[1], 0);
    puts(bad ? "VIMMTEST FAIL" : "VIMMTEST OK");
    return bad;
}
C
} > "$d/t.c"
cc -O1 -Wall -Werror -o "$d/t" "$d/t.c"
"$d/t"
