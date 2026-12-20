#!/bin/bash
# T20 (2): host test of the line-table row loops. Takes the LNTEST{ } parts of gba_video.c; runs
# ln_rows_old and ln_rows_tmpl on random logs (all modes, window on/off, affine, backdrop writes
# after line 159) and compares all tables, the backdrop column and the end registers byte for byte.
set -eu
cd "$(dirname "$0")/../../.."
D=$(mktemp -d "${TMPDIR:-/tmp}/lntest.XXXXXX")
echo "Test files in $D"
awk '/^\/\/ LNTEST\{/{p=1;next} /^\/\/ LNTEST\}/{p=0} p' src/arm9/source/gba_video.c > "$D/ln.inc"
cat > "$D/t.c" <<'C'
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef int16_t s16; typedef int32_t s32;
#define DX 8
#define DY 16
#define LN_ROWS 193
#include "ln.inc"
static u32 rs = 12345;
static u32 rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
int main(int argc, char **argv)
{
    u32 iters = argc > 1 ? (u32)atoi(argv[1]) : 200000, bad = 0;
    static u32 e[8192], ta[2][LN_ROWS * 12], tb[2][LN_ROWS * 6]; static u16 tc[2][LN_ROWS + 1];
    for (u32 it = 0; it < iters; it++) {
        u16 cur0[0x2D], c[2][0x2D];
        for (u32 i = 0; i < 0x2D; i++) cur0[i] = (u16)rnd();
        u32 kind = rnd() % 4, n = 2 * (kind == 0 ? rnd() % 4 : kind == 1 ? rnd() % 40 : kind == 2 ? rnd() % 400 : rnd() % 2000);
        u32 vc = 0;
        for (u32 i = 0; i < n; i += 2) {
            if (rnd() % 3 == 0) vc += rnd() % 4;
            if (vc > 227) vc = 227;
            u32 r = rnd() % 16, off;
            if (r < 4) off = 0x20 + (rnd() % 16) * 2 + (rnd() % 2) * 0x10;   // affine (parameters, reference points)
            else if (r == 4) off = 0x58;                                      // backdrop
            else off = 0x10 + (rnd() % 0x24) * 2;                            // the core logs even offsets only
            if (vc >= 160) off = 0x58;                                        // after line 159: backdrop only (core rule)
            u32 v = rnd() % 8 == 0 ? (rnd() % 2 ? 0 : 0xFFFF) : rnd() & 0xFFFF;
            e[i] = vc << 24 | off << 16 | v; e[i + 1] = rnd() & 0xFFFF;
        }
        u32 mode = rnd() % 6; bool win = rnd() % 2;
        // the caller's part of ln_build_old: start values, written range
        u16 cur[0x2D]; memcpy(cur, cur0, sizeof cur);
        u32 lo[2] = { 0x40, 0x58 }, hi[2] = { 0x10, 0x40 }, w[2];
        for (int i = (int)n - 2; i >= 0; i -= 2) {
            u32 off = (e[i] >> 16) & 0xFF;
            cur[off >> 1] = (u16)e[i + 1];
            if (off == 0x58) continue;
            u32 k = off >= 0x40;
            if (off < lo[k]) lo[k] = off;
            if (off + 2 > hi[k]) hi[k] = off + 2;
        }
        for (int q = 0; q < 2; q++) { lo[q] &= ~3u; w[q] = hi[q] > lo[q] ? (hi[q] - lo[q] + 3) >> 2 : 0; }
        for (int v = 0; v < 2; v++) {
            memset(ta[v], 0xA5, sizeof ta[v]); memset(tb[v], 0xA5, sizeof tb[v]); memset(tc[v], 0xA5, sizeof tc[v]);
            memcpy(c[v], cur, sizeof cur);
            (v ? ln_rows_tmpl : ln_rows_old)(c[v], e, n, mode, win, lo, w, ta[v], tb[v], tc[v]);
        }
        if (memcmp(ta[0], ta[1], sizeof ta[0]) || memcmp(tb[0], tb[1], sizeof tb[0]) || memcmp(tc[0], tc[1], sizeof tc[0]) || memcmp(c[0], c[1], sizeof c[0])) {
            if (bad++ < 5) printf("DIFF it=%u n=%u mode=%u win=%d lo=%x/%x w=%u/%u\n", it, n, mode, win, lo[0], lo[1], w[0], w[1]);
        }
    }
    printf("lntest: %u cases, %u differ\n", iters, bad);
    return bad != 0;
}
C
clang -O2 -Wall -Wno-unused-function -o "$D/t" "$D/t.c"
"$D/t" "${1:-200000}"
