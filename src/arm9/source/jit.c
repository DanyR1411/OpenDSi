// OpenDSi GBA block translator (Thumb, v1). Clean-room code.
//
// Translates GBA Thumb code from ROM into ARM9 code. The result must be
// identical to the interpreter (checked by the state CRC on the DSi):
//  - GBA r0-r7 live in host r4-r11, GBA NZCV in the host CPSR. The ARM9
//    computes the same flags as the ARM7TDMI for every translated op.
//  - A block ends at a branch or before an instruction it does not
//    translate. Loads/stores run inline for IWRAM/EWRAM (aligned); any other
//    address leaves the block before that instruction and the interpreter
//    runs it (I/O, sync, DMA and IRQ timing stay in the interpreter).
//  - The caller runs a block only if its longest path ends before the next
//    event, so event and IRQ timing do not change.
//  - Only ROM code is translated: ROM never changes, no invalidation.
//
// Host registers in a block: r12 = g, r4-r11 = GBA r0-r7, r0-r3 and lr =
// scratch, r3 = saved flags inside a memory sequence.
#include <nds.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../gbacore/gba.h"
#include "telemetry.h"

_Static_assert(offsetof(gba_t, r) == 0, "r");
_Static_assert(offsetof(gba_t, cpsr) == 64, "cpsr");
_Static_assert(offsetof(gba_t, ewram) < 4096 && offsetof(gba_t, iwram) < 4096, "ptr");
_Static_assert(offsetof(gba_t, mem_writes) < 4096, "mw");
#define OFF_MW ((u32)offsetof(gba_t, mem_writes))
_Static_assert(offsetof(gba_t, jit_dyn_lim) < 4096, "dyn");
#define OFF_DN ((u32)offsetof(gba_t, jit_dyn_n))
#define OFF_DC ((u32)offsetof(gba_t, jit_dyn_cyc))
#define OFF_DL ((u32)offsetof(gba_t, jit_dyn_lim))
#define PROLOGUE_WORDS 5
_Static_assert(offsetof(gba_t, rom_pages) < 4096 - 2048 && offsetof(gba_t, rom_size) < 4096, "rom");
#define OFF_PAGES ((u32)offsetof(gba_t, rom_pages))
#define OFF_ROMSIZE ((u32)offsetof(gba_t, rom_size))

#define OFF_EWRAM ((u32)offsetof(gba_t, ewram))
#define OFF_IWRAM ((u32)offsetof(gba_t, iwram))

#define H(r) ((u32)(r) + 4)              // GBA r0-r7 -> host r4-r11
#define RG 12                            // host register holding g
#define MAX_BLOCK 32                     // GBA instructions per block
#define ARENA_WORDS (96 * 1024)          // 384 KB code
#define HASH_BITS 15

typedef struct {
    u32 pc;                              // GBA pc (tag); 0 = empty
    u32 *code;                           // NULL = do not translate (interpret)
    u16 max_n, max_cyc;
} jblock_t;

static inline u32 hslot(u32 pc) { return ((pc >> 1) ^ (pc >> 14)) & ((1u << HASH_BITS) - 1); }

static u32 *arena;
static u32 arena_used;
static jblock_t *table;
static u32 epilogue_at;                  // word index of the shared epilogue
jit_stats_t jit_stats;
static u32 stop_op[256];          // why blocks end (top opcode byte), dynamic count
static u8 *blk_stop;               // per hash slot: opcode byte that ended the block
static u8 *blk_miss;               // per hash slot: runs that left at once (n = 0)

// ------------------------------------------------------------ emitter ---
static u32 *cb;                          // current block start
static u32 cn;                           // words in current block
static struct { u32 at, val; } lit[64];
static int nlit;
static bool overflow;

static void E(u32 w)
{
    if (arena_used + cn >= ARENA_WORDS - 128) { overflow = true; return; }
    cb[cn++] = w;
}

// ldr rd, =val (literal pool after the block)
static void ldr_const(u32 rd, u32 val)
{
    if (nlit >= 64) { overflow = true; return; }
    lit[nlit].at = cn;
    lit[nlit].val = val;
    nlit++;
    E(0xE59F0000 | (rd << 12));          // ldr rd, [pc, #fixup]
}

static void dp_imm(u32 opc, u32 s, u32 rn, u32 rd, u32 imm8, u32 rot)
{
    E(0xE2000000 | (opc << 21) | (s << 20) | (rn << 16) | (rd << 12) | (rot << 8) | imm8);
}

static void dp_reg(u32 opc, u32 s, u32 rn, u32 rd, u32 rm, u32 type, u32 amt)
{
    E(0xE0000000 | (opc << 21) | (s << 20) | (rn << 16) | (rd << 12) | (amt << 7) | (type << 5) | rm);
}

static void dp_rsr(u32 opc, u32 s, u32 rn, u32 rd, u32 rs, u32 type, u32 rm)
{
    E(0xE0000010 | (opc << 21) | (s << 20) | (rn << 16) | (rd << 12) | (rs << 8) | (type << 5) | rm);
}

static void ldr_g(u32 rd, u32 off) { E(0xE5900000 | (RG << 16) | (rd << 12) | off); }
static void str_g(u32 rd, u32 off) { E(0xE5800000 | (RG << 16) | (rd << 12) | off); }

// Branch to word index 'to' (in the arena) from the current position.
static void b_to(u32 cond, u32 to_abs)
{
    s32 here = (s32)(arena_used + cn);
    s32 off = (s32)to_abs - (here + 2);
    E((cond << 28) | 0x0A000000 | ((u32)off & 0x00FFFFFF));
}

enum { OPC_AND, OPC_EOR, OPC_SUB, OPC_RSB, OPC_ADD, OPC_ADC, OPC_SBC, OPC_RSC,
       OPC_TST, OPC_TEQ, OPC_CMP, OPC_CMN, OPC_ORR, OPC_MOV, OPC_BIC, OPC_MVN };

// Exit: r0 = next pc (constant), r1 = n | cyc << 16, then the epilogue.
static void exit_const(u32 pc, u32 n, u32 cyc)
{
    ldr_const(0, pc);
    ldr_const(1, n | (cyc << 16));
    b_to(0xE, epilogue_at);
}

static inline u32 hslot(u32 pc);

// Exit to a known target. If the target block is translated and its longest
// path still ends before the next event, jump straight into it (after its
// prologue); counts go to g->jit_dyn_n / jit_dyn_cyc. Else return to C.
static void exit_chain(u32 tpc, u32 n, u32 cyc)
{
    if ((tpc >> 24) < 0x08 || (tpc >> 24) > 0x0D) { exit_const(tpc, n, cyc); return; }
    E(0xE10F3000);                                       // mrs r3, cpsr
    ldr_g(0, OFF_DC);
    dp_imm(OPC_ADD, 0, 0, 0, cyc & 0xFF, 0);             // r0 = dyn_cyc + cyc
    ldr_g(1, OFF_DN);
    dp_imm(OPC_ADD, 0, 1, 1, n & 0xFF, 0);               // r1 = dyn_n + n
    str_g(0, OFF_DC);
    str_g(1, OFF_DN);
    ldr_const(2, (u32)(uintptr_t)&table[hslot(tpc)]);
    E(0xE592E000);                                       // ldr lr, [r2]      (tag)
    ldr_const(1, tpc);
    E(0xE15E0001);                                       // cmp lr, r1
    u32 b1 = cn; E(0);                                   // bne out
    E(0xE592E004);                                       // ldr lr, [r2, #4]  (code)
    E(0xE35E0000);                                       // cmp lr, #0
    u32 b2 = cn; E(0);                                   // beq out
    E(0xE1D210BA);                                       // ldrh r1, [r2, #10] (max_cyc)
    E(0xE0801001);                                       // add r1, r0, r1
    ldr_g(2, OFF_DL);
    E(0xE1510002);                                       // cmp r1, r2
    u32 b3 = cn; E(0);                                   // bhs out
    E(0xE128F003);                                       // msr cpsr_f, r3
    E(0xE28EF000 | (PROLOGUE_WORDS * 4));                // add pc, lr, #prologue
    u32 out = cn;
    E(0xE128F003);                                       // msr cpsr_f, r3
    ldr_const(0, tpc);
    E(0xE3A01000);                                       // mov r1, #0 (counts are in dyn)
    b_to(0xE, epilogue_at);
    cb[b1] = 0x1A000000 | ((out - (b1 + 2)) & 0x00FFFFFF);
    cb[b2] = 0x0A000000 | ((out - (b2 + 2)) & 0x00FFFFFF);
    cb[b3] = 0x2A000000 | ((out - (b3 + 2)) & 0x00FFFFFF);
}

// Exit with r0 = next pc (dynamic). Same chaining as exit_chain, with the
// hash slot computed at run time.
static void exit_chain_dyn(u32 n, u32 cyc)
{
    E(0xE10F3000);                                       // mrs r3, cpsr
    E(0xE52D0004);                                       // push {r0}  (target)
    ldr_g(1, OFF_DC);
    dp_imm(OPC_ADD, 0, 1, 1, cyc & 0xFF, 0);
    str_g(1, OFF_DC);                                    // dyn_cyc += cyc
    ldr_g(2, OFF_DN);
    dp_imm(OPC_ADD, 0, 2, 2, n & 0xFF, 0);
    str_g(2, OFF_DN);                                    // dyn_n += n
    // slot = ((pc >> 1) ^ (pc >> 14)) & mask ; entry = table + slot * 12
    E(0xE1A020A0);                                       // mov r2, r0, lsr #1
    E(0xE0222720);                                       // eor r2, r2, r0, lsr #14
    E(0xE1A02882);                                       // mov r2, r2, lsl #17   (keep 15 bits)
    E(0xE1A028A2);                                       // mov r2, r2, lsr #17
    E(0xE0822082);                                       // add r2, r2, r2, lsl #1  (*3)
    ldr_const(14, (u32)(uintptr_t)table);
    E(0xE08E2102);                                       // add r2, lr, r2, lsl #2  (*4)
    E(0xE592E000);                                       // ldr lr, [r2]      (tag)
    E(0xE15E0000);                                       // cmp lr, r0
    u32 b1 = cn; E(0);                                   // bne out
    E(0xE592E004);                                       // ldr lr, [r2, #4]  (code)
    E(0xE35E0000);                                       // cmp lr, #0
    u32 b2 = cn; E(0);                                   // beq out
    E(0xE1D200BA);                                       // ldrh r0, [r2, #10] (max_cyc)
    E(0xE0810000);                                       // add r0, r1, r0
    ldr_g(2, OFF_DL);
    E(0xE1500002);                                       // cmp r0, r2
    u32 b3 = cn; E(0);                                   // bhs out
    E(0xE28DD004);                                       // add sp, sp, #4 (drop target)
    E(0xE128F003);                                       // msr cpsr_f, r3
    E(0xE28EF000 | (PROLOGUE_WORDS * 4));                // add pc, lr, #prologue
    u32 out = cn;
    E(0xE49D0004);                                       // pop {r0}
    E(0xE128F003);                                       // msr cpsr_f, r3
    E(0xE3A01000);                                       // mov r1, #0
    b_to(0xE, epilogue_at);
    cb[b1] = 0x1A000000 | ((out - (b1 + 2)) & 0x00FFFFFF);
    cb[b2] = 0x0A000000 | ((out - (b2 + 2)) & 0x00FFFFFF);
    cb[b3] = 0x2A000000 | ((out - (b3 + 2)) & 0x00FFFFFF);
}

// Stack span check for PUSH/POP: r0 = GBA address (aligned), IWRAM only and
// no wrap: on success r2 = host address. Else branch to miss (patched).
static void stack_check(u32 bytes, u32 *miss_at, int *nm)
{
    E(0xE1A01C20);                                       // mov r1, r0, lsr #24
    E(0xE3510003);                                       // cmp r1, #3
    miss_at[(*nm)++] = 0x1A000000 | cn; E(0);            // bne miss
    E(0xE3100003);                                       // tst r0, #3
    miss_at[(*nm)++] = 0x1A000000 | cn; E(0);            // bne miss
    E(0xE3C014FF);                                       // bic r1, r0, #0xFF000000
    E(0xE3C118FF);                                       // bic r1, r1, #0x00FF0000
    E(0xE3C11902);                                       // bic r1, r1, #0x00008000
    dp_imm(OPC_ADD, 0, 1, 2, bytes, 0);                  // r2 = off + bytes
    E(0xE3520902);                                       // cmp r2, #0x8000
    miss_at[(*nm)++] = 0x8A000000 | cn; E(0);            // bhi miss
    ldr_g(2, OFF_IWRAM);
    E(0xE0822001);                                       // add r2, r2, r1
}


// --------------------------------------------------------- ROM reader ---
static bool rom16(const gba_t *g, u32 a, u16 *out)
{
    u32 o = a & 0x01FFFFFF;
    if (o + 2 > g->rom_size) return false;
    const u8 *p = g->rom ? g->rom + o : (g->rom_pages[o >> 16] ? g->rom_pages[o >> 16] + (o & 0xFFFF) : NULL);
    if (!p) return false;
    *out = *(const u16 *)p;
    return true;
}

static bool rom32(const gba_t *g, u32 a, u32 *out)
{
    u16 lo, hi;
    if (!rom16(g, a, &lo) || !rom16(g, a + 2, &hi)) return false;
    *out = lo | (u32)hi << 16;
    return true;
}

// ------------------------------------------------- memory fast path -----
// Shared stubs at the start of the arena (written by arena_reset):
//   in: r0 = GBA address. out: Z = 1 and r2 = host base, r1 = offset (hit),
//   or Z = 0 (miss: unaligned, other region, ROM page not loaded).
//   Uses r1, r2, flags. Return: mov pc, lr.
// stub_ld[a] for loads (IWRAM, EWRAM, ROM), stub_st[a] for stores (IWRAM,
// EWRAM); a = alignment mask 0, 1, 3.
static u32 stub_ld[4], stub_st[4];

static void emit_stub(bool load, u32 amask)
{
    u32 b_iw, b_ew, miss_br[6];
    int nm = 0;
    if (amask) {
        E(0xE3100000 | amask);                           // tst r0, #amask
        E(0x11A0F00E);                                   // movne pc, lr  (Z = 0: miss)
    }
    E(0xE1A01C20);                                       // mov r1, r0, lsr #24
    E(0xE3510003);                                       // cmp r1, #3
    b_iw = cn; E(0);                                     // beq iw
    E(0xE3510002);                                       // cmp r1, #2
    b_ew = cn; E(0);                                     // beq ew
    if (load) {
        E(0xE2412008);                                   // sub r2, r1, #8
        E(0xE3520005);                                   // cmp r2, #5
        miss_br[nm++] = 0x8A000000 | cn; E(0);           // bhi miss
        E(0xE3C014FE);                                   // bic r1, r0, #0xFE000000
        ldr_g(2, OFF_ROMSIZE);
        E(0xE1510002);                                   // cmp r1, r2
        miss_br[nm++] = 0x2A000000 | cn; E(0);           // bhs miss
        E(0xE1A02821);                                   // mov r2, r1, lsr #16
        E(0xE08C2102);                                   // add r2, r12, r2, lsl #2
        E(0xE5922000 | OFF_PAGES);                       // ldr r2, [r2, #OFF_PAGES]
        E(0xE3520000);                                   // cmp r2, #0
        miss_br[nm++] = 0x0A000000 | cn; E(0);           // beq miss
        E(0xE1A01801);                                   // mov r1, r1, lsl #16
        E(0xE1A01821);                                   // mov r1, r1, lsr #16
        E(0xE1510001);                                   // cmp r1, r1 (Z = 1)
        E(0xE1A0F00E);                                   // mov pc, lr
    } else {
        miss_br[nm++] = 0xEA000000 | cn; E(0);           // b miss
    }
    u32 iw = cn;
    ldr_g(2, OFF_IWRAM);
    E(0xE3C014FF);                                       // bic r1, r0, #0xFF000000
    E(0xE3C118FF);                                       // bic r1, r1, #0x00FF0000
    E(0xE3C11902);                                       // bic r1, r1, #0x00008000
    E(0xE1510001);                                       // cmp r1, r1
    E(0xE1A0F00E);                                       // mov pc, lr
    u32 ew = cn;
    ldr_g(2, OFF_EWRAM);
    E(0xE3C014FF);                                       // bic r1, r0, #0xFF000000
    E(0xE3C1173F);                                       // bic r1, r1, #0x00FC0000
    E(0xE1510001);                                       // cmp r1, r1
    E(0xE1A0F00E);                                       // mov pc, lr
    u32 miss = cn;
    E(0xE35C0000);                                       // cmp r12, #0 (g != 0: Z = 0)
    E(0xE1A0F00E);                                       // mov pc, lr
    cb[b_iw] = 0x0A000000 | ((iw - (b_iw + 2)) & 0x00FFFFFF);
    cb[b_ew] = 0x0A000000 | ((ew - (b_ew + 2)) & 0x00FFFFFF);
    for (int i = 0; i < nm; i++) {
        u32 at = miss_br[i] & 0xFFFFFF, cond = miss_br[i] & 0xFF000000;
        cb[at] = cond | ((miss - (at + 2)) & 0x00FFFFFF);
    }
}

// Address in r0, flags saved in r3 (caller emitted mrs r3, cpsr). On a miss
// leave the block before this instruction (n, cyc = counts so far).
// kind: 0 = ldr, 1 = str, 2 = ldrh, 3 = strh, 4 = ldrb, 5 = strb,
//       6 = ldrsb, 7 = ldrsh
static void mem_op(int kind, u32 hd, u32 n, u32 cyc, u32 pc)
{
    static const u32 align[8] = { 3, 3, 1, 1, 0, 0, 0, 1 };
    bool store = kind == 1 || kind == 3 || kind == 5;
    u32 stub = store ? stub_st[align[kind]] : stub_ld[align[kind]];
    {                                                    // bl stub
        s32 off = (s32)stub - (s32)(arena_used + cn + 2);
        E(0xEB000000 | ((u32)off & 0x00FFFFFF));
    }
    u32 to_miss = cn; E(0);                              // bne miss
    switch (kind) {
    case 0: E(0xE7920001 | (hd << 12)); break;           // ldr  Hd, [r2, r1]
    case 1: E(0xE7820001 | (hd << 12)); break;           // str  Hd, [r2, r1]
    case 2: E(0xE19200B1 | (hd << 12)); break;           // ldrh Hd, [r2, r1]
    case 3: E(0xE18200B1 | (hd << 12)); break;           // strh Hd, [r2, r1]
    case 4: E(0xE7D20001 | (hd << 12)); break;           // ldrb Hd, [r2, r1]
    case 5: E(0xE7C20001 | (hd << 12)); break;           // strb Hd, [r2, r1]
    case 6: E(0xE19200D1 | (hd << 12)); break;           // ldrsb Hd, [r2, r1]
    case 7: E(0xE19200F1 | (hd << 12)); break;           // ldrsh Hd, [r2, r1]
    }
    if (store) {                                         // g->mem_writes++
        ldr_g(1, OFF_MW);
        E(0xE2811001);                                   // add r1, r1, #1
        str_g(1, OFF_MW);
    }
    E(0xE128F003);                                       // msr cpsr_f, r3
    u32 to_cont = cn; E(0);                              // b cont
    u32 miss = cn;
    E(0xE128F003);                                       // msr cpsr_f, r3
    exit_const(pc, n, cyc);
    u32 cont = cn;
    cb[to_miss] = 0x1A000000 | ((miss - (to_miss + 2)) & 0x00FFFFFF);
    cb[to_cont] = 0xEA000000 | ((cont - (to_cont + 2)) & 0x00FFFFFF);
}

// A short loop that changes a counter register every pass can never be a
// spin (identical registers), so it may run natively. Pure polling loops
// stay in the interpreter (spin skip). Exactness does not depend on this.
static bool loop_has_counter(const gba_t *g, u32 target, u32 branch_pc)
{
    for (u32 a = target; a < branch_pc; a += 2) {
        u16 op;
        if (!rom16(g, a, &op)) return false;
        u32 top = op >> 8;
        if (top >= 0x30 && top <= 0x3F && (op & 0xFF)) return true;          // ADD/SUB imm8 != 0
        if (top >= 0x1C && top <= 0x1F && ((op >> 6) & 7)) return true;     // ADD/SUB imm3 != 0
        if (top >= 0x60 && top <= 0x67) return true;                         // STR (loop writes)
        if (top >= 0x70 && top <= 0x77) return true;                         // STRB
        if (top >= 0x80 && top <= 0x87) return true;                         // STRH
        if (top >= 0xC0 && top <= 0xC7) return true;                         // STMIA
    }
    return false;
}

// --------------------------------------------------------- translate ----
// Returns false when the first instruction cannot be translated.
__attribute__((long_call, noinline)) static bool translate(gba_t *g, u32 start, jblock_t *b)
{
    cb = arena + arena_used;
    cn = 0;
    nlit = 0;
    overflow = false;
    // Prologue
    E(0xE92D4FF0);                                       // push {r4-r11, lr}
    E(0xE1A0C000);                                       // mov r12, r0
    E(0xE89C0FF0);                                       // ldmia r12, {r4-r11}
    ldr_g(0, 64);                                        // ldr r0, [r12, #64]
    E(0xE128F000);                                       // msr cpsr_f, r0

    u32 pc = start, n = 0, cyc = 0, max_n = 0, max_cyc = 0;
    if (blk_stop) blk_stop[b - table] = 0xFF;            // 0xFF: block ended at a branch/limit
    if (blk_miss) blk_miss[b - table] = 0;
    bool ended = false;
    while (!ended && !overflow) {
        u16 op;
        // cn limit: literals must stay within ldr's 4 KB reach
        if (n >= MAX_BLOCK || cn > 640 || !rom16(g, pc, &op)) {
            if (n) exit_chain(pc, n, cyc); else exit_const(pc, n, cyc);
            break;
        }
        u32 rd = op & 7, rs = (op >> 3) & 7, next = pc + 2;
        bool done = true;                                // instruction emitted, continue
        u32 extra = 0;
        switch (op >> 8) {
        case 0x00 ... 0x17:                              // LSL/LSR/ASR imm
            dp_reg(OPC_MOV, 1, 0, H(rd), H(rs), (op >> 11) & 3, (op >> 6) & 31);
            break;
        case 0x18 ... 0x19: dp_reg(OPC_ADD, 1, H(rs), H(rd), H((op >> 6) & 7), 0, 0); break;
        case 0x1A ... 0x1B: dp_reg(OPC_SUB, 1, H(rs), H(rd), H((op >> 6) & 7), 0, 0); break;
        case 0x1C ... 0x1D: dp_imm(OPC_ADD, 1, H(rs), H(rd), (op >> 6) & 7, 0); break;
        case 0x1E ... 0x1F: dp_imm(OPC_SUB, 1, H(rs), H(rd), (op >> 6) & 7, 0); break;
        case 0x20 ... 0x27: dp_imm(OPC_MOV, 1, 0, H((op >> 8) & 7), op & 0xFF, 0); break;
        case 0x28 ... 0x2F: dp_imm(OPC_CMP, 1, H((op >> 8) & 7), 0, op & 0xFF, 0); break;
        case 0x30 ... 0x37: dp_imm(OPC_ADD, 1, H((op >> 8) & 7), H((op >> 8) & 7), op & 0xFF, 0); break;
        case 0x38 ... 0x3F: dp_imm(OPC_SUB, 1, H((op >> 8) & 7), H((op >> 8) & 7), op & 0xFF, 0); break;
        case 0x40 ... 0x43: {                            // ALU
            u32 d = H(rd), m = H(rs);
            switch ((op >> 6) & 15) {
            case 0x0: dp_reg(OPC_AND, 1, d, d, m, 0, 0); break;
            case 0x1: dp_reg(OPC_EOR, 1, d, d, m, 0, 0); break;
            case 0x2: dp_rsr(OPC_MOV, 1, 0, d, m, 0, d); break;      // LSL reg
            case 0x3: dp_rsr(OPC_MOV, 1, 0, d, m, 1, d); break;      // LSR reg
            case 0x4: dp_rsr(OPC_MOV, 1, 0, d, m, 2, d); break;      // ASR reg
            case 0x5: dp_reg(OPC_ADC, 1, d, d, m, 0, 0); break;
            case 0x6: dp_reg(OPC_SBC, 1, d, d, m, 0, 0); break;
            case 0x7: dp_rsr(OPC_MOV, 1, 0, d, m, 3, d); break;      // ROR reg
            case 0x8: dp_reg(OPC_TST, 1, d, 0, m, 0, 0); break;
            case 0x9: dp_imm(OPC_RSB, 1, m, d, 0, 0); break;         // NEG
            case 0xA: dp_reg(OPC_CMP, 1, d, 0, m, 0, 0); break;
            case 0xB: dp_reg(OPC_CMN, 1, d, 0, m, 0, 0); break;
            case 0xC: dp_reg(OPC_ORR, 1, d, d, m, 0, 0); break;
            case 0xD: E(0xE0100090 | (d << 16) | (d << 8) | m); extra = 3; break;   // MULS d, m, d
            case 0xE: dp_reg(OPC_BIC, 1, d, d, m, 0, 0); break;
            case 0xF: dp_reg(OPC_MVN, 1, 0, d, m, 0, 0); break;
            }
            break;
        }
        case 0x44 ... 0x46: {                            // hi register ADD / CMP / MOV
            u32 hrd = (op & 7) | ((op >> 4) & 8), hrs = (op >> 3) & 15;
            if (hrd == 15 || hrs == 15) { done = false; break; }
            u32 src = hrs < 8 ? H(hrs) : 0;
            if (hrs >= 8) ldr_g(0, hrs * 4);
            u32 dst = hrd < 8 ? H(hrd) : 1;
            if (hrd >= 8 && (op >> 8) != 0x46) ldr_g(1, hrd * 4);
            switch (op >> 8) {
            case 0x44: dp_reg(OPC_ADD, 0, dst, dst, src, 0, 0); break;
            case 0x45: dp_reg(OPC_CMP, 1, dst, 0, src, 0, 0); break;
            case 0x46: dp_reg(OPC_MOV, 0, 0, dst, src, 0, 0); break;
            }
            if (hrd >= 8 && (op >> 8) != 0x45) str_g(dst, hrd * 4);
            break;
        }
        case 0x48 ... 0x4F: {                            // LDR pc-relative (ROM constant)
            u32 v;
            if (!rom32(g, ((pc + 4) & ~3u) + (op & 0xFF) * 4, &v)) { done = false; break; }
            ldr_const(H((op >> 8) & 7), v);
            extra = 2;
            break;
        }
        // loads / stores: r3 = flags, r0 = address
#define MEM(kind, hd, ADDR) do { E(0xE10F3000); ADDR; mem_op(kind, hd, n, cyc, pc); extra = 2; } while (0)
        case 0x50 ... 0x51: MEM(1, H(rd), dp_reg(OPC_ADD, 0, H(rs), 0, H((op >> 6) & 7), 0, 0)); break;
        case 0x52 ... 0x53: MEM(3, H(rd), dp_reg(OPC_ADD, 0, H(rs), 0, H((op >> 6) & 7), 0, 0)); break;
        case 0x54 ... 0x55: MEM(5, H(rd), dp_reg(OPC_ADD, 0, H(rs), 0, H((op >> 6) & 7), 0, 0)); break;
        case 0x56 ... 0x57: MEM(6, H(rd), dp_reg(OPC_ADD, 0, H(rs), 0, H((op >> 6) & 7), 0, 0)); break;
        case 0x58 ... 0x59: MEM(0, H(rd), dp_reg(OPC_ADD, 0, H(rs), 0, H((op >> 6) & 7), 0, 0)); break;
        case 0x5A ... 0x5B: MEM(2, H(rd), dp_reg(OPC_ADD, 0, H(rs), 0, H((op >> 6) & 7), 0, 0)); break;
        case 0x5C ... 0x5D: MEM(4, H(rd), dp_reg(OPC_ADD, 0, H(rs), 0, H((op >> 6) & 7), 0, 0)); break;
        case 0x5E ... 0x5F: MEM(7, H(rd), dp_reg(OPC_ADD, 0, H(rs), 0, H((op >> 6) & 7), 0, 0)); break;
        case 0x60 ... 0x67: MEM(1, H(rd), dp_imm(OPC_ADD, 0, H(rs), 0, ((op >> 6) & 31) * 4, 0)); break;
        case 0x68 ... 0x6F: MEM(0, H(rd), dp_imm(OPC_ADD, 0, H(rs), 0, ((op >> 6) & 31) * 4, 0)); break;
        case 0x70 ... 0x77: MEM(5, H(rd), dp_imm(OPC_ADD, 0, H(rs), 0, (op >> 6) & 31, 0)); break;
        case 0x78 ... 0x7F: MEM(4, H(rd), dp_imm(OPC_ADD, 0, H(rs), 0, (op >> 6) & 31, 0)); break;
        case 0x80 ... 0x87: MEM(3, H(rd), dp_imm(OPC_ADD, 0, H(rs), 0, ((op >> 6) & 31) * 2, 0)); break;
        case 0x88 ... 0x8F: MEM(2, H(rd), dp_imm(OPC_ADD, 0, H(rs), 0, ((op >> 6) & 31) * 2, 0)); break;
        case 0x90 ... 0x97: MEM(1, H((op >> 8) & 7), (ldr_g(0, 52), dp_imm(OPC_ADD, 0, 0, 0, op & 0xFF, 15))); break;
        case 0x98 ... 0x9F: MEM(0, H((op >> 8) & 7), (ldr_g(0, 52), dp_imm(OPC_ADD, 0, 0, 0, op & 0xFF, 15))); break;
#undef MEM
        case 0xA0 ... 0xA7:                              // ADR pc
            ldr_const(H((op >> 8) & 7), ((pc + 4) & ~3u) + (op & 0xFF) * 4);
            break;
        case 0xA8 ... 0xAF:                              // ADD rd, SP, #imm
            ldr_g(0, 52);
            dp_imm(OPC_ADD, 0, 0, H((op >> 8) & 7), op & 0xFF, 15);
            break;
        case 0xB0:                                       // ADD/SUB SP, #imm
            ldr_g(0, 52);
            dp_imm((op & 0x80) ? OPC_SUB : OPC_ADD, 0, 0, 0, op & 0x7F, 15);
            str_g(0, 52);
            break;
        case 0xB4 ... 0xB5: case 0xBC ... 0xBD: {        // PUSH / POP (IWRAM stack)
            bool pop = op & 0x0800, R = op & 0x0100;
            u32 list = op & 0xFF, cnt = __builtin_popcount(list), bytes = 4 * (cnt + R);
            if (!bytes) { done = false; break; }
            u32 miss_at[4]; int nm = 0;
            E(0xE10F3000);                               // mrs r3, cpsr
            ldr_g(0, 52);                                // r0 = SP
            if (!pop) dp_imm(OPC_SUB, 0, 0, 0, bytes, 0);    // r0 = SP - bytes
            stack_check(bytes, miss_at, &nm);
            u32 hl = 0;                                  // host register list
            for (int i = 0; i < 8; i++) if (list & (1 << i)) hl |= 1u << H(i);
            if (!pop) {
                if (hl) E(0xE8820000 | hl);              // stmia r2, {...}
                if (R) { ldr_g(1, 56); E(0xE5821000 | (cnt * 4)); }  // str LR, [r2, #4*cnt]
                str_g(0, 52);                            // SP = new SP
                ldr_g(1, OFF_MW);
                E(0xE2811001);                           // add r1, r1, #1
                str_g(1, OFF_MW);
                extra = cnt + R;
                E(0xE128F003);                           // msr cpsr_f, r3
            } else {
                if (hl) E(0xE8920000 | hl);              // ldmia r2, {...}
                if (R) { E(0xE5921000 | (cnt * 4)); E(0xE3C11001); }  // r1 = [r2, #4*cnt] & ~1
                dp_imm(OPC_ADD, 0, 0, 0, bytes, 0);
                str_g(0, 52);                            // SP += bytes
                extra = cnt + R + 1;
                E(0xE128F003);                           // msr cpsr_f, r3
                if (R) {                                 // POP {pc}: block end
                    E(0xE1A00001);                       // mov r0, r1
                    exit_chain_dyn(n + 1, cyc + 1 + extra);
                    ended = true;
                    cyc += extra;
                }
            }
            u32 to_cont = cn; E(0);                      // b cont
            u32 miss = cn;
            E(0xE128F003);                               // msr cpsr_f, r3
            exit_const(pc, n, cyc - (ended ? extra : 0));
            u32 cont = cn;
            cb[to_cont] = 0xEA000000 | ((cont - (to_cont + 2)) & 0x00FFFFFF);
            for (int i = 0; i < nm; i++) {
                u32 at = miss_at[i] & 0xFFFFFF;
                cb[at] = (miss_at[i] & 0xFF000000) | ((miss - (at + 2)) & 0x00FFFFFF);
            }
            break;
        }
        case 0xD0 ... 0xDD: {                            // conditional branch: block end
            u32 target = pc + 4 + ((s32)(int8_t)(op & 0xFF) << 1);
            if (target < pc && pc - target <= 32 && !loop_has_counter(g, target, pc)) {
                done = false;                            // polling loop: the interpreter
                jit_stats.self_loops++;                  // runs the branch (spin skip)
                break;
            }
            u32 bpos = cn; E(0);                         // b<cc> taken
            exit_chain(next, n + 1, cyc + 1);            // not taken
            u32 tk = cn;
            exit_chain(target, n + 1, cyc + 1);          // taken
            cb[bpos] = (((op >> 8) & 15) << 28) | 0x0A000000 | ((tk - (bpos + 2)) & 0x00FFFFFF);
            ended = true;
            break;
        }
        case 0xE0 ... 0xE7:                              // B
            {
                u32 t = pc + 4 + (((s32)(op << 21)) >> 20);
                if (t < pc && pc - t <= 32 && !loop_has_counter(g, t, pc)) { done = false; jit_stats.self_loops++; break; }
            }
            exit_chain(pc + 4 + (((s32)(op << 21)) >> 20), n + 1, cyc + 1);
            ended = true;
            break;
        case 0xF0 ... 0xF7:                              // BL high half: LR = pc + 4 + off << 12
            ldr_const(0, pc + 4 + (((s32)(op << 21)) >> 9));
            str_g(0, 56);
            break;
        case 0xF8 ... 0xFF:                              // BL low half: block end
            ldr_g(0, 56);                                // r0 = LR
            ldr_const(1, next | 1);
            str_g(1, 56);                                // LR = next | 1
            dp_imm(OPC_ADD, 0, 0, 0, (op & 0x7F) << 1, 0);           // low bits of the offset
            if (op & 0x780) dp_imm(OPC_ADD, 0, 0, 0, ((op & 0x780) << 1) >> 8, 12);
            dp_imm(OPC_BIC, 0, 0, 0, 1, 0);              // & ~1
            exit_chain_dyn(n + 1, cyc + 1);
            ended = true;
            break;
        default:
            done = false;
            break;
        }
        if (!done) {                                     // leave before this instruction
            if (blk_stop) blk_stop[b - table] = op >> 8;
            exit_const(pc, n, cyc);
            break;
        }
        if (!ended) {
            n++;
            cyc += 1 + extra;
            pc = next;
        } else {
            n++;
            cyc += 1;
        }
        if (n > max_n) max_n = n;
        if (cyc > max_cyc) max_cyc = cyc;
    }
    if (overflow) return false;
    if (n == 0) {                                        // first instruction not translated
        b->code = NULL;
        return true;
    }
    // literal pool
    for (int i = 0; i < nlit; i++) {
        u32 at = lit[i].at, pos = cn;
        E(lit[i].val);
        cb[at] |= (pos - (at + 2)) * 4;
    }
    if (overflow) return false;
    b->code = cb;
    b->max_n = (u16)max_n;
    b->max_cyc = (u16)max_cyc;
    arena_used += cn;
    jit_stats.blocks++;
    jit_stats.words = arena_used;
    return true;
}

__attribute__((long_call, noinline)) static void arena_reset(void)
{
    arena_used = 0;
    memset(table, 0, sizeof(jblock_t) << HASH_BITS);
    // Shared epilogue: r0 = pc, r1 = info. Merge NZCV into g->cpsr, store
    // GBA r0-r7, return (u64: r0 = pc, r1 = info).
    cb = arena; cn = 0;
    E(0xE10F2000);                                       // mrs r2, cpsr
    E(0xE59C3040);                                       // ldr r3, [r12, #64]
    E(0xE3C3320F);                                       // bic r3, r3, #0xF0000000
    E(0xE202220F);                                       // and r2, r2, #0xF0000000
    E(0xE1833002);                                       // orr r3, r3, r2
    E(0xE58C3040);                                       // str r3, [r12, #64]
    E(0xE88C0FF0);                                       // stmia r12, {r4-r11}
    E(0xE8BD8FF0);                                       // pop {r4-r11, pc}
    epilogue_at = 0;
    static const u32 am[3] = { 0, 1, 3 };
    for (int i = 0; i < 3; i++) {
        stub_ld[am[i]] = cn; emit_stub(true, am[i]);
        stub_st[am[i]] = cn; emit_stub(false, am[i]);
    }
    arena_used = cn;
    jit_stats.flushes++;
}

typedef u64 (*block_fn)(gba_t *g);

// Called by the interpreter loop (Thumb, ROM pc). Runs one block if its
// longest path stays below 'avail' cycles and 'left' instructions.
__attribute__((section(".itcm.text.jit"), target("arm"), noinline))
static u32 jit_enter(gba_t *g, u32 pc, u32 avail, u32 left, u32 *n_out, u32 *cyc_out)
{
    *n_out = 0;
    if ((pc >> 24) < 0x08 || (pc >> 24) > 0x0D)
        return pc;
    jblock_t *b = &table[hslot(pc)];
    if (b->pc != pc) {
        b->pc = pc;
        b->code = NULL;
        if (!translate(g, pc, b)) {                      // arena full: flush, retry once
            arena_reset();
            b = &table[hslot(pc)];
            b->pc = pc;
            if (!translate(g, pc, b)) { b->code = NULL; return pc; }
        }
        if (b->code) {
            DC_FlushRange(b->code, cn * 4);
            IC_InvalidateRange(b->code, cn * 4);
        }
    }
    if (!b->code || b->max_cyc >= avail || b->max_n > left) {
        jit_stats.declined++;
        return pc;
    }
    block_fn f = (block_fn)(uintptr_t)b->code;
    asm volatile("" : "+r"(f));                          // indirect call: blx reg (ARM)
    g->jit_dyn_n = 0;
    g->jit_dyn_cyc = 0;
    g->jit_dyn_lim = left >= avail ? avail : 0;          // n <= cycles: left bounds n; 0 = no chaining
    u64 r = f(g);
    u32 info = (u32)(r >> 32);
    if (blk_stop && blk_stop[b - table] != 0xFF && (u32)r == pc + 2 * (info & 0xFFFF))
        stop_op[blk_stop[b - table]]++;
    *n_out = (info & 0xFFFF) + g->jit_dyn_n;
    *cyc_out = (info >> 16) + g->jit_dyn_cyc;
    if (!*n_out && blk_miss && ++blk_miss[b - table] >= 4)
        b->code = NULL;                                  // first op always misses (I/O): interpret
    jit_stats.runs++;
    jit_stats.insns += *n_out;
    return (u32)r;
}

bool jit_init(gba_t *g)
{
    if (!arena) arena = aligned_alloc(32, ARENA_WORDS * 4);
    if (!table) table = calloc(1u << HASH_BITS, sizeof(jblock_t));
    if (!blk_stop) blk_stop = calloc(1u << HASH_BITS, 1);
    if (!blk_miss) blk_miss = calloc(1u << HASH_BITS, 1);
    memset(stop_op, 0, sizeof(stop_op));
    if (!arena || !table) return false;
    memset(&jit_stats, 0, sizeof(jit_stats));
    arena_reset();
    jit_stats.flushes = 0;
    DC_FlushRange(arena, arena_used * 4);
    IC_InvalidateRange(arena, arena_used * 4);
    g->jit_enter = jit_enter;
    return true;
}

// Log the 10 most frequent opcode bytes that ended blocks (run time count).
void jit_log_stats(void)
{
    char buf[200];
    int len = 0;
    for (int k = 0; k < 10; k++) {
        int best = -1;
        for (int i = 0; i < 256; i++)
            if (stop_op[i] && (best < 0 || stop_op[i] > stop_op[best])) best = i;
        if (best < 0) break;
        len += snprintf(buf + len, sizeof(buf) - len, " %02x:%lu", best, (unsigned long)stop_op[best]);
        stop_op[best] = 0;
    }
    TRAPLOG("GBA_JIT_STOPS", "top=%s", buf);
}
