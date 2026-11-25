// OpenDSi GBA block translator for ARM code in IWRAM/EWRAM. Clean-room code.
//
// Why: in modern decomp romhacks about 75 % of all GBA instructions are the
// ARM sound mixer in IWRAM (TEST_LOG 1i). ARM7TDMI ARM code maps almost 1:1
// to ARM9 code, so a block is mostly the same instructions with the
// registers renamed. The result must be identical to the interpreter:
//  - The 10 most used GBA registers of a block live in host r0-r9; the
//    others stay in g->r[] and go through the scratch registers r11 / lr.
//    r10 = counts (instructions in bits 0-15, extra cycles in bits 16-31),
//    r12 = g. GBA NZCV live in the host CPSR (same flags on the ARM9 for
//    every translated instruction: data processing, MUL/MLA (C unchanged on
//    both, see exec_arm), long multiplies).
//  - Extra cycles follow exec_arm: LDR +2, STR +1, halfword +2, MUL +3,
//    long multiply +4, shift by register +1.
//  - Loads/stores go through a stub that maps IWRAM, EWRAM and loaded ROM
//    pages without changing the flags. Any other address, or a misaligned
//    one, leaves the block before the instruction (the interpreter runs it).
//  - Loops run natively. Every backward branch checks the cycle budget
//    without changing the flags (computed jump). Between two checks a run
//    executes each instruction at most once, so it ends before the next
//    event (same rule as the Thumb translator).
//  - Code in RAM can change: at each entry the source words are compared
//    with the copy taken at translation; on a difference the block is
//    translated again.
#include <nds.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../gbacore/gba.h"
#include "telemetry.h"

#define OFF_NZCV ((u32)offsetof(gba_t, nzcv))
#define OFF_DN ((u32)offsetof(gba_t, jit_dyn_n))
#define OFF_DL ((u32)offsetof(gba_t, jit_dyn_lim))
#define OFF_PAGES ((u32)offsetof(gba_t, rom_pages))
#define OFF_ROMSIZE ((u32)offsetof(gba_t, rom_size))
#define OFF_EWRAM ((u32)offsetof(gba_t, ewram))
#define OFF_IWRAM ((u32)offsetof(gba_t, iwram))
_Static_assert(offsetof(gba_t, r) == 0, "r");
_Static_assert(offsetof(gba_t, rom_pages) < 4096 - 2048, "pages");
_Static_assert(offsetof(gba_t, jit_dyn_lim) < 4096 && offsetof(gba_t, nzcv) < 4096, "off");

#define SA 11                          // scratch A (address)
#define SB 14                          // scratch B (lr)
#define RC 10                          // counts
#define RG 12                          // g
#define NOMAP 0xFF
#define AMAX 48                        // GBA instructions per block
#define A_ARENA_WORDS (16 * 1024)      // 64 KB (3 test games: about 5 KB used)
#define A_HASH_BITS 10
#define HOT 16                         // entries before translation
#define CAP 30000                      // cycles per run (16-bit counts)

typedef struct {
    u32 pc;
    u32 *code;                         // NULL: not translated (yet)
    u32 *src;                          // copy of the source words
    u16 nsrc, maxc;                    // source words, max cycles between checks
    u16 hits;
    u8 bad, store;
    u32 runs, insns;                   // statistics
} ablock_t;

typedef struct { u32 blocks, runs, declined, retrans, flushes, words; u64 insns; } jita_stats_t;
jita_stats_t jita_stats;

static u32 *arena;
static u32 aused;
static ablock_t *atab;
static u32 stub_ld[4], stub_st[4];
static u32 exit_pc[16], exit_n[16];

// ------------------------------------------------------------ emitter ---
static u32 *cb;
static u32 cn;
static bool ovf;
static struct { u32 at, val; } lit[128];
static int nlit;

static void E(u32 w)
{
    if (aused + cn >= A_ARENA_WORDS - 64 || cn >= 1100) { ovf = true; return; }
    cb[cn++] = w;
}

static void ldr_const(u32 cond, u32 rd, u32 val)
{
    if (nlit >= 128) { ovf = true; return; }
    lit[nlit].at = cn; lit[nlit].val = val; nlit++;
    E((cond << 28) | 0x059F0000 | (rd << 12));
}

static void ldr_g(u32 rd, u32 off) { E(0xE59C0000 | (rd << 12) | off); }
static void str_g(u32 cond, u32 rd, u32 off) { E((cond << 28) | 0x058C0000 | (rd << 12) | off); }

static u32 b_word(u32 cond, u32 from, u32 to) { return (cond << 28) | 0x0A000000 | (((s32)to - (s32)(from + 2)) & 0x00FFFFFF); }

// ------------------------------------------------------------- stubs ----
// in: r11 = GBA address, lr = return. Hit: r11 = host address, return to
// lr + 4. Miss: return to lr (a branch to the miss exit). Flags kept.
static void emit_stub(bool load, u32 amask)
{
    u32 fx[8]; int nf = 0;              // miss branches (cond in top bits)
    E(0xE52D0004);                      // str r0, [sp, #-4]!
    E(0xE10F0000);                      // mrs r0, cpsr
    E(0xE52D0004);                      // str r0, [sp, #-4]!
    if (amask) { E(0xE31B0000 | amask); fx[nf++] = 0x10000000 | cn; E(0); }   // tst r11, #m ; bne miss
    E(0xE1A00C2B);                      // mov r0, r11, lsr #24
    E(0xE3500003);                      // cmp r0, #3
    u32 biw = cn; E(0);                 // beq iw
    E(0xE3500002);                      // cmp r0, #2
    u32 bew = cn; E(0);                 // beq ew
    u32 bhit = 0;
    if (load) {
        E(0xE2400008);                  // sub r0, r0, #8
        E(0xE3500005);                  // cmp r0, #5
        fx[nf++] = 0x80000000 | cn; E(0);                // bhi miss
        E(0xE3CBB4FE);                  // bic r11, r11, #0xFE000000
        ldr_g(0, OFF_ROMSIZE);          // ldr r0, [r12, #rom_size]
        E(0xE15B0000);                  // cmp r11, r0
        fx[nf++] = 0x20000000 | cn; E(0);                // bhs miss
        E(0xE1A0082B);                  // mov r0, r11, lsr #16
        E(0xE08C0100);                  // add r0, r12, r0, lsl #2
        E(0xE5900000 | OFF_PAGES);      // ldr r0, [r0, #rom_pages]
        E(0xE3500000);                  // cmp r0, #0
        fx[nf++] = 0x00000000 | cn; E(0);                // beq miss
        E(0xE1A0B80B);                  // mov r11, r11, lsl #16
        E(0xE080B82B);                  // add r11, r0, r11, lsr #16
        bhit = cn; E(0);                // b hit
    } else {
        fx[nf++] = 0xE0000000 | cn; E(0);                // b miss
    }
    u32 iw = cn;
    ldr_g(0, OFF_IWRAM);
    E(0xE1A0B88B);                      // mov r11, r11, lsl #17
    E(0xE080B8AB);                      // add r11, r0, r11, lsr #17
    u32 biwhit = cn; E(0);              // b hit
    u32 ew = cn;
    ldr_g(0, OFF_EWRAM);
    E(0xE1A0B70B);                      // mov r11, r11, lsl #14
    E(0xE080B72B);                      // add r11, r0, r11, lsr #14
    u32 hit = cn;
    E(0xE49D0004);                      // ldr r0, [sp], #4
    E(0xE128F000);                      // msr cpsr_f, r0
    E(0xE49D0004);                      // ldr r0, [sp], #4
    E(0xE28EF004);                      // add pc, lr, #4
    u32 miss = cn;
    E(0xE49D0004);
    E(0xE128F000);
    E(0xE49D0004);
    E(0xE1A0F00E);                      // mov pc, lr
    cb[biw] = b_word(0x0, biw, iw);
    cb[bew] = b_word(0x0, bew, ew);
    if (load) cb[bhit] = b_word(0xE, bhit, hit);
    cb[biwhit] = b_word(0xE, biwhit, hit);
    for (int i = 0; i < nf; i++) {
        u32 at = fx[i] & 0xFFFFFF;
        cb[at] = b_word(fx[i] >> 28, at, miss);
    }
}

// ---------------------------------------------------------- decoding ----
enum { K_NO, K_DP, K_MUL, K_MULL, K_LDST, K_HALF, K_B, K_BL };

static u8 hmap[16];                     // GBA reg -> host reg or NOMAP

static bool mapped(u32 r) { return r != 15 && hmap[r] != NOMAP; }

// Number of distinct source registers that need a scratch register.
static int scratch_need(const u32 *src, int n)
{
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (mapped(src[i])) continue;
        bool dup = false;
        for (int j = 0; j < i; j++) if (src[j] == src[i]) dup = true;
        if (!dup) k++;
    }
    return k;
}

static bool is_dp(u32 op)
{
    return (op & 0x0C000000) == 0 && (op & 0x02000090) != 0x90 && (op & 0x01900000) != 0x01000000;
}

// Kind of instruction, or K_NO. With map = true also checks that the
// register mapping leaves enough scratch registers.
static int classify(u32 op, bool map)
{
    u32 cond = op >> 28;
    if (cond == 0xF) return K_NO;
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
    if (is_dp(op)) {
        u32 opc = (op >> 21) & 15;
        bool test = opc >= 8 && opc <= 11, I = op & (1 << 25), regsh = !I && (op & 0x10);
        if (rd == 15) return K_NO;                   // writes pc (or TSTP and similar)
        if (regsh && rs == 15) return K_NO;          // r15 as shift amount: pc + 8 (rare)
        if (test && !(op & (1 << 20))) return K_NO;
        if (map) {
            u32 s[3]; int n = 0;
            if (opc != 13 && opc != 15) s[n++] = rn;
            if (!I) s[n++] = rm;
            if (regsh) s[n++] = rs;
            if (scratch_need(s, n) > 2) return K_NO;
        }
        return K_DP;
    }
    if ((op & 0x0FC000F0) == 0x00000090) {          // MUL / MLA
        if (rn == 15 || rd == 15 || rs == 15 || (op & (1 << 21) && rn == 15) || rm == 15) return K_NO;
        u32 d = (op >> 16) & 15, acc = (op >> 12) & 15;
        if (map) {
            u32 s[3]; int n = 0;
            s[n++] = rm; s[n++] = rs;
            if (op & (1 << 21)) s[n++] = acc;
            if (scratch_need(s, n) > 2) return K_NO;
            if (mapped(d) && rm == d && rs == d) return K_NO;
        }
        return K_MUL;
    }
    if ((op & 0x0F8000F0) == 0x00800090) {          // UMULL / UMLAL / SMULL / SMLAL
        u32 hi = (op >> 16) & 15, lo = (op >> 12) & 15;
        if (hi == 15 || lo == 15 || rs == 15 || rm == 15 || hi == lo || rm == hi || rm == lo) return K_NO;
        if (map && (!mapped(hi) || !mapped(lo))) return K_NO;
        return K_MULL;
    }
    if ((op & 0x0E000090) == 0x00000090 && (op & 0x60)) {   // halfword / signed
        u32 sh = (op >> 5) & 3;
        bool P = op & (1 << 24), I = op & (1 << 22), W = op & (1 << 21), L = op & (1 << 20);
        bool wb = W || !P;
        if (!L && sh != 1) return K_NO;             // LDRD/STRD (ARMv5 only)
        if (rd == 15) return K_NO;
        if (rn == 15 && wb) return K_NO;
        if (!I && rm == 15) return K_NO;
        if (L && wb && (rn == rd || (!I && rm == rd))) return K_NO;
        return K_HALF;
    }
    if ((op & 0x0C000000) == 0x04000000) {          // LDR / STR
        if ((op & 0x02000010) == 0x02000010) return K_NO;   // undefined
        bool P = op & (1 << 24), I = op & (1 << 25), W = op & (1 << 21), L = op & (1 << 20);
        bool wb = W || !P;
        if (!P && W) return K_NO;                   // LDRT/STRT
        if (rd == 15) return K_NO;
        if (rn == 15 && wb) return K_NO;
        if (I && rm == 15) return K_NO;
        if (L && wb && (rn == rd || (I && rm == rd))) return K_NO;
        return K_LDST;
    }
    if ((op & 0x0E000000) == 0x0A000000)
        return (op & (1 << 24)) ? K_BL : K_B;
    return K_NO;
}

static void count_uses(u32 op, int k, u8 *use)
{
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
    switch (k) {
    case K_DP: {
        u32 opc = (op >> 21) & 15;
        if (opc != 13 && opc != 15) use[rn]++;
        if (opc < 8 || opc > 11) use[rd]++;
        if (!(op & (1 << 25))) { use[rm]++; if (op & 0x10) use[rs]++; }
        break;
    }
    case K_MUL: use[rn]++; use[rd]++; use[rs]++; use[rm]++; break;
    case K_MULL: use[rn] += 4; use[rd] += 4; use[rs]++; use[rm]++; break;    // hi/lo must be mapped
    case K_LDST: use[rn]++; use[rd]++; if (op & (1 << 25)) use[rm]++; break;
    case K_HALF: use[rn]++; use[rd]++; if (!(op & (1 << 22))) use[rm]++; break;
    case K_BL: use[14]++; break;
    default: break;
    }
}

// --------------------------------------------------------- emission -----
static u32 pn, px;                      // pending counts (since the last flush)
static struct { u32 at, pc, n, x; } miss[AMAX];
static int nmiss;
static struct { u32 at, cond, idx; } fwd[AMAX];
static int nfwd;
static s32 label_at[AMAX];
static u32 epi_at;

static void flush(void)
{
    if (pn) E(0xE28AA000 | pn);         // add r10, r10, #n
    if (px) E(0xE28AA800 | px);         // add r10, r10, #x << 16
    pn = px = 0;
}

static void add_extra(u32 cond, u32 x) { if (x) E((cond << 28) | 0x028AA800 | x); }

static void exit_to(u32 cond, u32 pc)   // counts must be flushed
{
    ldr_const(cond, SA, pc);
    E(b_word(cond, cn, epi_at));
}

// Source register into a host register (scratch use: bit 0 = SA, bit 1 = SB).
static u32 src_reg(u32 r, u32 pcval, u32 *used, u32 *cache_r, u32 *cache_h)
{
    if (mapped(r)) return hmap[r];
    for (int i = 0; i < 2; i++) if (cache_r[i] == r) return cache_h[i];
    u32 s = !(*used & 1) ? SA : SB;
    *used |= s == SA ? 1 : 2;
    if (r == 15) ldr_const(0xE, s, pcval);
    else ldr_g(s, r * 4);
    int slot = cache_r[0] == 0xFF ? 0 : 1;
    cache_r[slot] = r; cache_h[slot] = s;
    return s;
}

static u32 inv(u32 cond) { return cond ^ 1; }

static void emit_dp(u32 op, u32 pc)
{
    u32 cond = op >> 28, opc = (op >> 21) & 15;
    bool I = op & (1 << 25), regsh = !I && (op & 0x10);
    bool test = opc >= 8 && opc <= 11, nrn = opc == 13 || opc == 15;
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
    bool simple = (nrn || mapped(rn)) && (I || mapped(rm)) && (!regsh || mapped(rs)) && (test || mapped(rd));
    u32 skip = 0;
    bool wrap = cond != 0xE && !simple;
    u32 ic = wrap ? 0xE : cond;         // condition of the emitted instructions
    if (wrap) { skip = cn; E(0); }
    u32 pcv = regsh ? pc + 12 : pc + 8;
    u32 used = 0, cr[2] = { 0xFF, 0xFF }, ch[2] = { 0, 0 };
    u32 hn = nrn ? 0 : src_reg(rn, pcv, &used, cr, ch);
    u32 hm = I ? 0 : src_reg(rm, pcv, &used, cr, ch);
    u32 hs = regsh ? src_reg(rs, pcv, &used, cr, ch) : 0;
    u32 hd = 0;
    if (!test) hd = mapped(rd) ? hmap[rd] : (!(used & 1) ? SA : (!(used & 2) ? SB : SA));
    if (regsh) add_extra(ic, 1);        // before the op: flags not yet changed
    u32 w = (ic << 28) | (op & 0x0FF00000) | (hn << 16) | (hd << 12);
    if (I) w |= op & 0xFFF;
    else if (regsh) w |= (hs << 8) | (op & 0xF0) | hm;
    else w |= (op & 0xFF0) | hm;
    E(w);
    if (!test && !mapped(rd)) str_g(ic, hd, rd * 4);
    if (wrap) cb[skip] = b_word(inv(cond), skip, cn);
}

static void emit_mul(u32 op, u32 pc)
{
    u32 cond = op >> 28;
    u32 d = (op >> 16) & 15, acc = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
    bool A = op & (1 << 21);
    bool simple = mapped(d) && mapped(rs) && mapped(rm) && (!A || mapped(acc));
    u32 skip = 0;
    bool wrap = cond != 0xE && !simple;
    u32 ic = wrap ? 0xE : cond;
    if (wrap) { skip = cn; E(0); }
    u32 used = 0, cr[2] = { 0xFF, 0xFF }, ch[2] = { 0, 0 };
    u32 hm = src_reg(rm, pc + 8, &used, cr, ch);
    u32 hs = src_reg(rs, pc + 8, &used, cr, ch);
    u32 hn = A ? src_reg(acc, pc + 8, &used, cr, ch) : 0;
    u32 hd;
    if (mapped(d)) hd = hmap[d];
    else hd = hm == SA ? SB : SA;       // any scratch other than Rm
    if (hd == hm) { u32 t = hm; hm = hs; hs = t; }    // ARM9: Rd != Rm
    add_extra(ic, 3);
    E((ic << 28) | (op & 0x0FF00000) | (hd << 16) | (hn << 12) | (hs << 8) | 0x90 | hm);
    if (!mapped(d)) str_g(ic, hd, d * 4);
    if (wrap) cb[skip] = b_word(inv(cond), skip, cn);
}

static void emit_mull(u32 op, u32 pc)
{
    u32 cond = op >> 28;
    u32 hi = (op >> 16) & 15, lo = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
    bool simple = mapped(rs) && mapped(rm);
    u32 skip = 0;
    bool wrap = cond != 0xE && !simple;
    u32 ic = wrap ? 0xE : cond;
    if (wrap) { skip = cn; E(0); }
    u32 used = 0, cr[2] = { 0xFF, 0xFF }, ch[2] = { 0, 0 };
    u32 hm = src_reg(rm, pc + 8, &used, cr, ch);
    u32 hs = src_reg(rs, pc + 8, &used, cr, ch);
    add_extra(ic, 4);
    E((ic << 28) | (op & 0x0FF00000) | (hmap[hi] << 16) | (hmap[lo] << 12) | (hs << 8) | 0x90 | hm);
    if (wrap) cb[skip] = b_word(inv(cond), skip, cn);
}

// rd = rn +/- immediate (any 12-bit value) or register (with shift field).
static void addsub_imm(u32 rd, u32 rn, u32 off, bool up)
{
    u32 base = up ? 0xE2800000 : 0xE2400000;
    u32 lo = off & 0xFF, hi = off & 0xF00;
    if (!lo && !hi) { if (rd != rn) E(0xE1A00000 | (rd << 12) | rn); return; }
    if (lo) { E(base | (rn << 16) | (rd << 12) | lo); rn = rd; }
    if (hi) E(base | (rn << 16) | (rd << 12) | 0xC00 | (hi >> 8));
}

static void addsub_reg(u32 rd, u32 rn, u32 hm, u32 shiftbits, bool up)
{
    E((up ? 0xE0800000 : 0xE0400000) | (rn << 16) | (rd << 12) | (shiftbits & 0xFE0) | hm);
}

// kind: 0 ldr, 1 str, 2 ldrb, 3 strb, 4 ldrh, 5 strh, 6 ldrsb, 7 ldrsh
static void emit_mem(u32 op, u32 pc, int kind, bool half)
{
    static const u32 host_op[8] = { 0xE59B0000, 0xE58B0000, 0xE5DB0000, 0xE5CB0000,
                                    0xE1DB00B0, 0xE1CB00B0, 0xE1DB00D0, 0xE1DB00F0 };
    static const u32 amask[8] = { 3, 3, 0, 0, 1, 1, 0, 1 };
    u32 cond = op >> 28;
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15, rm = op & 15;
    bool P = op & (1 << 24), U = op & (1 << 23), W = op & (1 << 21), L = op & (1 << 20);
    bool wb = W || !P;
    bool regoff = half ? !(op & (1 << 22)) : (op & (1 << 25));
    u32 imm = half ? (((op >> 4) & 0xF0) | (op & 0xF)) : (op & 0xFFF);
    u32 shbits = half ? 0 : (op & 0xFF0);
    u32 skip = 0;
    if (cond != 0xE) { skip = cn; E(0); }
    // address -> r11
    u32 hb;
    if (rn == 15) { ldr_const(0xE, SA, pc + 8); hb = SA; }
    else if (mapped(rn)) hb = hmap[rn];
    else { ldr_g(SA, rn * 4); hb = SA; }
    u32 hm = 0;
    if (regoff) { if (mapped(rm)) hm = hmap[rm]; else { ldr_g(SB, rm * 4); hm = SB; } }
    if (P) { if (regoff) addsub_reg(SA, hb, hm, shbits, U); else addsub_imm(SA, hb, imm, U); }
    else if (hb != SA) E(0xE1A0B000 | hb);                       // mov r11, Rb
    bool store = kind == 1 || kind == 3 || kind == 5;
    u32 stub = store ? stub_st[amask[kind]] : stub_ld[amask[kind]];
    E(0xEB000000 | (((s32)stub - (s32)(aused + cn + 2)) & 0x00FFFFFF));   // bl stub
    miss[nmiss].at = cn; miss[nmiss].pc = pc; miss[nmiss].n = pn; miss[nmiss].x = px; nmiss++;
    E(0);                                                         // b miss (patched)
    if (!store) {
        if (mapped(rd)) E(host_op[kind] | (hmap[rd] << 12));
        else { E(host_op[kind] | (SB << 12)); str_g(0xE, SB, rd * 4); }
    } else {
        if (mapped(rd)) E(host_op[kind] | (hmap[rd] << 12));
        else { ldr_g(SB, rd * 4); E(host_op[kind] | (SB << 12)); }
    }
    if (wb) {
        u32 hb2 = mapped(rn) ? hmap[rn] : (ldr_g(SA, rn * 4), SA);
        if (regoff) { if (mapped(rm)) hm = hmap[rm]; else { ldr_g(SB, rm * 4); hm = SB; } }
        if (regoff) addsub_reg(hb2, hb2, hm, shbits, U); else addsub_imm(hb2, hb2, imm, U);
        if (!mapped(rn)) str_g(0xE, SA, rn * 4);
    }
    add_extra(0xE, half ? 2 : (L ? 2 : 1));
    if (cond != 0xE) cb[skip] = b_word(inv(cond), skip, cn);
}

static int mem_kind(u32 op, bool half)
{
    bool L = op & (1 << 20);
    if (!half) return (op & (1 << 22)) ? (L ? 2 : 3) : (L ? 0 : 1);
    switch ((op >> 5) & 3) {
    case 1: return L ? 4 : 5;
    case 2: return 6;
    default: return 7;
    }
}

// --------------------------------------------------------- translate ----
static u32 insn[AMAX];
static u8 kind[AMAX], target[AMAX];

static const u32 *src_ptr(const gba_t *g, u32 pc, u32 *maxw)
{
    if ((pc >> 24) == 3) { u32 o = pc & 0x7FFC; *maxw = (0x8000 - o) / 4; return (const u32 *)(g->iwram + o); }
    if ((pc >> 24) == 2) { u32 o = pc & 0x3FFFC; *maxw = (0x40000 - o) / 4; return (const u32 *)(g->ewram + o); }
    *maxw = 0;
    return NULL;
}

// Scan: number of instructions in the block (0 = first not translatable).
static int scan(const u32 *src, u32 maxw, u32 start, bool map)
{
    int n = 0;
    u32 maxfwd = start;
    u32 lim = maxw < AMAX ? maxw : AMAX;
    for (u32 i = 0; i < lim; i++) {
        u32 op = src[i], pc = start + 4 * i;
        int k = classify(op, map);
        if (k == K_NO) break;
        insn[i] = op; kind[i] = (u8)k; n = i + 1;
        if (k == K_B) {
            u32 t = pc + 8 + (u32)(((s32)(op << 8)) >> 6);
            if (t > pc && t > maxfwd) maxfwd = t;
        }
        bool term = (k == K_B || k == K_BL) && (op >> 28) == 0xE;
        if (term && maxfwd <= pc) break;
    }
    return n;
}

__attribute__((long_call, noinline)) static bool atranslate(gba_t *g, u32 start, ablock_t *b)
{
    u32 maxw;
    const u32 *src = src_ptr(g, start, &maxw);
    b->code = NULL;
    if (!src || (start & 3)) { b->bad = 1; return true; }
    int n = scan(src, maxw, start, false);
    if (!n) { b->bad = 1; return true; }
    // register mapping: 10 most used GBA registers -> host r0-r9
    u8 use[16] = { 0 };
    for (int i = 0; i < n; i++) count_uses(insn[i], kind[i], use);
    memset(hmap, NOMAP, sizeof(hmap));
    for (u32 h = 0; h < 10; h++) {
        int best = -1;
        for (int r = 0; r < 15; r++)
            if (use[r] && hmap[r] == NOMAP && (best < 0 || use[r] > use[best])) best = r;
        if (best < 0) break;
        hmap[best] = (u8)h;
    }
    n = scan(src, (u32)n, start, true);
    if (!n) { b->bad = 1; return true; }
    u32 end = start + 4 * (u32)n;
    memset(target, 0, sizeof(target));
    for (int i = 0; i < n; i++)
        if (kind[i] == K_B) {
            u32 pc = start + 4 * i, t = pc + 8 + (u32)(((s32)(insn[i] << 8)) >> 6);
            if (t >= start && t < end) target[(t - start) / 4] = 1;
        }

    cb = arena + aused; cn = 0; nlit = 0; ovf = false; nmiss = 0; nfwd = 0; pn = px = 0;
    // prologue
    E(0xE92D4FF0);                      // push {r4-r11, lr}
    E(0xE1A0C000);                      // mov r12, r0
    ldr_g(SB, OFF_NZCV);
    E(0xE128F00E);                      // msr cpsr_f, lr
    for (int r = 0; r < 15; r++) if (hmap[r] != NOMAP) ldr_g(hmap[r], r * 4);
    E(0xE3A0A000);                      // mov r10, #0
    u32 bbody = cn; E(0);
    // epilogue: r11 = next pc
    epi_at = cn;
    for (int r = 0; r < 15; r++) if (hmap[r] != NOMAP) str_g(0xE, hmap[r], r * 4);
    str_g(0xE, RC, OFF_DN);
    E(0xE10F0000);                      // mrs r0, cpsr
    str_g(0xE, 0, OFF_NZCV);
    E(0xE1A0000B);                      // mov r0, r11
    E(0xE8BD8FF0);                      // pop {r4-r11, pc}
    cb[bbody] = b_word(0xE, bbody, cn);

    u32 maxc = 0;
    bool store = false, fall = true;
    for (int i = 0; i < n && !ovf; i++) {
        u32 op = insn[i], pc = start + 4 * i, cond = op >> 28;
        if (target[i]) flush();
        label_at[i] = (s32)cn;
        fall = true;
        switch (kind[i]) {
        case K_DP: {
            bool regsh = !(op & (1 << 25)) && (op & 0x10);
            emit_dp(op, pc);
            pn++; maxc += 1 + regsh;
            break;
        }
        case K_MUL: emit_mul(op, pc); pn++; maxc += 4; break;
        case K_MULL: emit_mull(op, pc); pn++; maxc += 5; break;
        case K_LDST: case K_HALF: {
            bool half = kind[i] == K_HALF;
            int k = mem_kind(op, half);
            if (k == 1 || k == 3 || k == 5) store = true;
            emit_mem(op, pc, k, half);
            pn++; maxc += 1 + (half ? 2 : ((op & (1 << 20)) ? 2 : 1));
            break;
        }
        case K_BL:
        case K_B: {
            u32 t = pc + 8 + (u32)(((s32)(op << 8)) >> 6);
            bool link = kind[i] == K_BL;
            pn++; maxc += 1;
            flush();
            u32 skip = 0;
            if (link) {
                if (cond != 0xE) { skip = cn; E(0); }
                if (mapped(14)) ldr_const(0xE, hmap[14], pc + 4);
                else { ldr_const(0xE, SA, pc + 4); str_g(0xE, SA, 14 * 4); }
                exit_to(0xE, t);
                if (cond != 0xE) cb[skip] = b_word(inv(cond), skip, cn);
                else fall = false;
                break;
            }
            bool inside = t >= start && t < end;
            if (inside && t > pc) {     // forward: native branch (patched)
                fwd[nfwd].at = cn; fwd[nfwd].cond = cond; fwd[nfwd].idx = (t - start) / 4; nfwd++;
                E(0);
            } else if (inside) {        // backward: budget check, flags kept
                if (cond != 0xE) { skip = cn; E(0); }
                E(0xE08AB80A);          // add r11, r10, r10, lsl #16
                ldr_g(SB, OFF_DL);      // ldr lr, [r12, #jit_dyn_lim]
                E(0xE04EB00B);          // sub r11, lr, r11
                E(0xE1A0BFAB);          // mov r11, r11, lsr #31
                E(0xE08FF10B);          // add pc, pc, r11, lsl #2
                E(0xE1A00000);          // nop (skipped)
                E(b_word(0xE, cn, (u32)label_at[(t - start) / 4]));
                exit_to(0xE, t);        // budget used: leave at the loop head
                if (cond != 0xE) cb[skip] = b_word(inv(cond), skip, cn);
            } else {
                if (cond != 0xE) { skip = cn; E(0); }
                exit_to(0xE, t);
                if (cond != 0xE) cb[skip] = b_word(inv(cond), skip, cn);
            }
            if (cond == 0xE) fall = false;
            break;
        }
        }
    }
    if (fall) { flush(); exit_to(0xE, end); }
    // miss exits: counts before the instruction, then leave at its pc
    for (int i = 0; i < nmiss && !ovf; i++) {
        cb[miss[i].at] = b_word(0xE, miss[i].at, cn);
        if (miss[i].n) E(0xE28AA000 | miss[i].n);
        if (miss[i].x) E(0xE28AA800 | miss[i].x);
        exit_to(0xE, miss[i].pc);
    }
    for (int i = 0; i < nfwd; i++)
        cb[fwd[i].at] = b_word(fwd[i].cond, fwd[i].at, (u32)label_at[fwd[i].idx]);
    for (int i = 0; i < nlit && !ovf; i++) {
        u32 at = lit[i].at, pos = cn;
        E(lit[i].val);
        if ((pos - (at + 2)) * 4 > 4095) ovf = true;              // ldr literal reach
        cb[at] |= (pos - (at + 2)) * 4;
    }
    u32 code_words = cn;
    for (int i = 0; i < n; i++) E(src[i]);                       // source copy
    if (ovf || maxc >= CAP) return false;
    b->code = cb;
    b->src = cb + code_words;
    b->nsrc = (u16)n;
    b->maxc = (u16)maxc;
    b->store = store;
    aused += cn;
    jita_stats.blocks++;
    jita_stats.words = aused;
    DC_FlushRange(cb, cn * 4);
    IC_InvalidateRange(cb, code_words * 4);
    return true;
}

__attribute__((long_call, noinline)) static void arena_reset(void)
{
    aused = 0;
    memset(atab, 0, sizeof(ablock_t) << A_HASH_BITS);
    cb = arena; cn = 0; nlit = 0; ovf = false;
    static const u32 am[3] = { 0, 1, 3 };
    for (int i = 0; i < 3; i++) {
        stub_ld[am[i]] = cn; emit_stub(true, am[i]);
        stub_st[am[i]] = cn; emit_stub(false, am[i]);
    }
    aused = cn;
    DC_FlushRange(arena, aused * 4);
    IC_InvalidateRange(arena, aused * 4);
    jita_stats.flushes++;
}

typedef u32 (*ablock_fn)(gba_t *g);

// Block for pc, translated when hot; NULL if none can run.
__attribute__((section(".itcm.text.jita"), target("arm"), noinline))
static ablock_t *get_block(gba_t *g, u32 pc)
{
    ablock_t *b = &atab[(pc >> 2) & ((1u << A_HASH_BITS) - 1)];
    if (b->pc != pc) { b->pc = pc; b->code = NULL; b->hits = 0; b->bad = 0; b->runs = 0; b->insns = 0; }
    if (!b->code) {
        if (b->bad || ++b->hits < HOT) return NULL;
    } else {
        u32 maxw;
        const u32 *src = src_ptr(g, pc, &maxw);
        if (!memcmp(src, b->src, b->nsrc * 4u)) return b;
        jita_stats.retrans++;                                    // code changed: translate again
    }
    if (!atranslate(g, pc, b)) {
        arena_reset();
        b = &atab[(pc >> 2) & ((1u << A_HASH_BITS) - 1)];
        b->pc = pc; b->hits = HOT;
        if (!atranslate(g, pc, b)) { b->bad = 1; b->code = NULL; }
    }
    return b->code ? b : NULL;
}

// Called by the ARM interpreter loop after a taken branch into IWRAM/EWRAM.
// Runs blocks back to back while each one fits the remaining budget.
// Returns the next pc; *n = instructions run natively, *x = extra cycles.
__attribute__((section(".itcm.text.jita"), target("arm"), noinline))
static u32 jita_enter(gba_t *g, u32 pc, u32 avail, u32 left, u32 *n_out, u32 *x_out)
{
    u32 tn = 0, tx = 0;
    for (int chain = 0; chain < 64; chain++) {
        if (((pc >> 24) - 2) > 1) break;
        ablock_t *b = get_block(g, pc);
        if (!b) break;
        u32 used = tn + tx;
        if (avail < used + 2 || left < tn + 2) { jita_stats.declined++; break; }
        u32 lim = avail - used - 1;
        if (left - tn - 1 < lim) lim = left - tn - 1;
        if (lim > CAP) lim = CAP;
        if (b->maxc > lim) { jita_stats.declined++; break; }
        g->jit_dyn_lim = (lim - b->maxc) << 16;
        ablock_fn f = (ablock_fn)(uintptr_t)b->code;
        asm volatile("" : "+r"(f));                              // indirect call (ARM)
        u32 npc = f(g);
        u32 v = g->jit_dyn_n, n = v & 0xFFFF;
        if (!n) break;                                           // first instruction missed
        tn += n; tx += v >> 16;
        if (b->store) g->mem_writes++;
#ifdef ODSI_DEV
        jita_stats.runs++;
        b->runs++; b->insns += n;
#endif
        pc = npc;
    }
#ifdef ODSI_DEV
    if (tn) {
        int k, lo = 0;                                           // exit pc histogram
        for (k = 0; k < 16 && exit_pc[k] != pc; k++) if (exit_n[k] < exit_n[lo]) lo = k;
        if (k == 16) { k = lo; exit_pc[k] = pc; exit_n[k] = 0; }
        exit_n[k]++;
    }
    jita_stats.insns += tn;
#endif
    *n_out = tn;
    *x_out = tx;
    return pc;
}

#ifdef ODSI_DEV
// Log the busiest blocks and the most frequent exit pcs.
void jita_log(void)
{
    if (!atab) return;
    for (int k = 0; k < 6; k++) {
        ablock_t *best = NULL;
        for (u32 i = 0; i < (1u << A_HASH_BITS); i++)
            if (atab[i].code && atab[i].insns && (!best || atab[i].insns > best->insns)) best = &atab[i];
        if (!best) break;
        TRAPLOG("GBA_JITA_BLK", "pc=%08lx nsrc=%u maxc=%u runs=%lu insns=%lu",
                (unsigned long)best->pc, best->nsrc, best->maxc, (unsigned long)best->runs, (unsigned long)best->insns);
        best->insns = 0;
    }
    for (int k = 0; k < 8; k++) {
        int b = -1;
        for (int i = 0; i < 16; i++) if (exit_n[i] && (b < 0 || exit_n[i] > exit_n[b])) b = i;
        if (b < 0) break;
        TRAPLOG("GBA_JITA_EXIT", "pc=%08lx n=%lu", (unsigned long)exit_pc[b], (unsigned long)exit_n[b]);
        exit_n[b] = 0;
    }
}

#endif

bool jita_init(gba_t *g)
{
    memset(exit_pc, 0, sizeof(exit_pc)); memset(exit_n, 0, sizeof(exit_n));
    if (!arena) arena = aligned_alloc(32, A_ARENA_WORDS * 4);
    if (!atab) atab = calloc(1u << A_HASH_BITS, sizeof(ablock_t));
    if (!arena || !atab) return false;
    memset(&jita_stats, 0, sizeof(jita_stats));
    arena_reset();
    jita_stats.flushes = 0;
    g->jit_arm = jita_enter;
    return true;
}

