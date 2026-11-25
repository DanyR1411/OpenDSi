// OpenDSi GBA core: ARM7TDMI interpreter (ARMv4T, ARM + Thumb). Clean-room.
// Instruction encodings from the public GBATEK "ARM CPU Reference".
#include <stdio.h>
#include <string.h>
#include "gba.h"

static u16 cond_lut[16];

// 16-bit population count in registers (libgcc __popcountsi2 is a slow
// call into main RAM on the DS).
static inline u32 pop16(u32 v)
{
    v = v - ((v >> 1) & 0x5555);
    v = (v & 0x3333) + ((v >> 2) & 0x3333);
    v = (v + (v >> 4)) & 0x0F0F;
    return (v + (v >> 8)) & 0x1F;
}
static void cond_lut_init(void);

#if defined(ARM9) && defined(__NDS__)
#pragma GCC optimize("O3", "no-tree-loop-distribute-patterns")  // no memcpy/memset calls
#endif

// ------------------------------------------------------------- modes ----
static int bank_of(u32 mode)
{
    switch (mode & 0x1F) {
    case M_FIQ: return 1;
    case M_IRQ: return 2;
    case M_SVC: return 3;
    case M_ABT: return 4;
    case M_UND: return 5;
    default: return 0;   // USR, SYS
    }
}

GBA_HOT void gba_set_mode(gba_t *g, u32 mode)
{
    g->brk = 1;
    u32 old = g->cpsr & 0x1F;
    int ob = bank_of(old), nb = bank_of(mode);
    if (ob != nb) {
        g->bank_r13[ob] = g->r[13];
        g->bank_r14[ob] = g->r[14];
        g->bank_spsr[ob] = g->spsr;
        if (ob == 1 || nb == 1) {                       // FIQ r8-r12
            for (int i = 0; i < 5; i++) {
                if (ob == 1) { g->fiq_r8_12[i] = g->r[8 + i]; g->r[8 + i] = g->usr_r8_12[i]; }
                if (nb == 1) { g->usr_r8_12[i] = g->r[8 + i]; g->r[8 + i] = g->fiq_r8_12[i]; }
            }
        }
        g->r[13] = g->bank_r13[nb];
        g->r[14] = g->bank_r14[nb];
        g->spsr = g->bank_spsr[nb];
    }
    g->cpsr = (g->cpsr & ~0x1Fu) | (mode & 0x1F);
}

static void set_cpsr(gba_t *g, u32 v)
{
    gba_set_mode(g, v & 0x1F);
    g->cpsr = v;
}

void gba_reset(gba_t *g)
{
    if (!cond_lut[0xE]) cond_lut_init();
    memset(g->r, 0, sizeof(g->r));
    memset(g->bank_r13, 0, sizeof(g->bank_r13));
    g->cpsr = M_SYS;
    // State after the BIOS boot sequence (GBATEK: "BIOS ... initial SP").
    g->bank_r13[bank_of(M_SVC)] = 0x03007FE0;
    g->bank_r13[bank_of(M_IRQ)] = 0x03007FA0;
    g->r[13] = 0x03007F00;
    g->r[15] = 0x08000000;
    IO16(g, 0x130) = 0x03FF;
    IO16(g, 0x000) = 0x0080;   // DISPCNT after BIOS boot: forced blank on (GBATEK)
    g->halted = false;
    gba_bios_init(g);
}

// ------------------------------------------------------------- flags ----
// cond_lut[c] bit f = condition c passes with flags NZCV = f (bits 3..0).
static void cond_lut_init(void)
{
    for (int c = 0; c < 16; c++)
        for (int f = 0; f < 16; f++) {
            bool n = f & 8, z = f & 4, cf = f & 2, v = f & 1, ok;
            switch (c) {
            case 0x0: ok = z; break;            case 0x1: ok = !z; break;
            case 0x2: ok = cf; break;           case 0x3: ok = !cf; break;
            case 0x4: ok = n; break;            case 0x5: ok = !n; break;
            case 0x6: ok = v; break;            case 0x7: ok = !v; break;
            case 0x8: ok = cf && !z; break;     case 0x9: ok = !cf || z; break;
            case 0xA: ok = n == v; break;       case 0xB: ok = n != v; break;
            case 0xC: ok = !z && n == v; break; case 0xD: ok = z || n != v; break;
            case 0xE: ok = true; break;         default: ok = false; break;
            }
            if (ok) cond_lut[c] |= (u16)(1u << f);
        }
}

static inline u32 cond_ok(u32 cpsr, u32 c) { return (cond_lut[c] >> (cpsr >> 28)) & 1; }

__attribute__((unused)) static inline u32 cond_ok_slow(u32 cpsr, u32 c)
{
    bool n = cpsr & F_N, z = cpsr & F_Z, cf = cpsr & F_C, v = cpsr & F_V;
    switch (c) {
    case 0x0: return z;           case 0x1: return !z;
    case 0x2: return cf;          case 0x3: return !cf;
    case 0x4: return n;           case 0x5: return !n;
    case 0x6: return v;           case 0x7: return !v;
    case 0x8: return cf && !z;    case 0x9: return !cf || z;
    case 0xA: return n == v;      case 0xB: return n != v;
    case 0xC: return !z && n == v; case 0xD: return z || n != v;
    case 0xE: return 1;           default: return 0;
    }
}

static inline void set_nz(gba_t *g, u32 r)
{
    g->cpsr = (g->cpsr & ~(F_N | F_Z)) | (r & F_N) | (r ? 0 : F_Z);
}

static inline __attribute__((always_inline)) u32 op_add(gba_t *g, u32 a, u32 b, u32 cin, bool s)
{
#if defined(ARM9) && defined(__NDS__)
    // The ARM9 computes NZCV like the ARM7TDMI: let the hardware do it.
    if (s) {
        u32 r, f;
        asm("msr cpsr_f, %[c]\n\t"
            "adcs %[r], %[a], %[b]\n\t"
            "mrs %[f], cpsr"
            : [r] "=&r"(r), [f] "=&r"(f)
            : [a] "r"(a), [b] "r"(b), [c] "r"(cin << 29)
            : "cc");
        g->cpsr = (g->cpsr & 0x0FFFFFFFu) | (f & 0xF0000000u);
        return r;
    }
    return a + b + cin;
#else
    u64 r64 = (u64)a + b + cin;
    u32 r = (u32)r64;
    if (s) {
        set_nz(g, r);
        g->cpsr = (g->cpsr & ~(F_C | F_V)) | ((r64 >> 32) ? F_C : 0) |
                  ((~(a ^ b) & (a ^ r) & 0x80000000u) ? F_V : 0);
    }
    return r;
#endif
}

static inline __attribute__((always_inline)) u32 op_sub(gba_t *g, u32 a, u32 b, u32 cin, bool s)
{
    // a - b - !cin  ==  a + ~b + cin
    return op_add(g, a, ~b, cin, s);
}


// ------------------------------------------------ fast memory paths -----
// Inline paths for ROM pages, EWRAM and IWRAM. All other regions use the
// full bus functions (I/O sync, flash, VRAM mirror, open bus).
static inline const u8 *rom_fast(gba_t *g, u32 a, u32 n)
{
    u32 o = a & 0x01FFFFFF;
    if (o + n > g->rom_size) return NULL;
    if (g->rom) return g->rom + o;
    const u8 *p = g->rom_pages[o >> 16];
    return p ? p + (o & 0xFFFF) : NULL;
}

static inline u32 rd32(gba_t *g, u32 a)
{
    a &= ~3u;
    switch (a >> 24) {
    case 0x02: return *(const u32a *)&g->ewram[a & 0x3FFFC];
    case 0x03: return *(const u32a *)&g->iwram[a & 0x7FFC];
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: {
        const u8 *p = rom_fast(g, a, 4);
        if (p) return *(const u32a *)p;
        break;
    }
    }
    return gba_read32(g, a);
}

static inline u32 rd16(gba_t *g, u32 a)
{
    a &= ~1u;
    switch (a >> 24) {
    case 0x02: return *(const u16a *)&g->ewram[a & 0x3FFFE];
    case 0x03: return *(const u16a *)&g->iwram[a & 0x7FFE];
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: {
        const u8 *p = rom_fast(g, a, 2);
        if (p) return *(const u16a *)p;
        break;
    }
    }
    return gba_read16(g, a);
}

static inline u32 rd8(gba_t *g, u32 a)
{
    switch (a >> 24) {
    case 0x02: return g->ewram[a & 0x3FFFF];
    case 0x03: return g->iwram[a & 0x7FFF];
    }
    return gba_read8(g, a);
}

static inline void wr32(gba_t *g, u32 a, u32 v)
{
    g->mem_writes++;
    a &= ~3u;
    switch (a >> 24) {
    case 0x02: *(u32a *)&g->ewram[a & 0x3FFFC] = v; return;
    case 0x03: *(u32a *)&g->iwram[a & 0x7FFC] = v; return;
    }
    gba_write32(g, a, v);
}

static inline void wr16(gba_t *g, u32 a, u32 v)
{
    g->mem_writes++;
    a &= ~1u;
    switch (a >> 24) {
    case 0x02: *(u16a *)&g->ewram[a & 0x3FFFE] = (u16)v; return;
    case 0x03: *(u16a *)&g->iwram[a & 0x7FFE] = (u16)v; return;
    }
    gba_write16(g, a, (u16)v);
}

static inline void wr8(gba_t *g, u32 a, u32 v)
{
    g->mem_writes++;
    switch (a >> 24) {
    case 0x02: g->ewram[a & 0x3FFFF] = (u8)v; return;
    case 0x03: g->iwram[a & 0x7FFF] = (u8)v; return;
    }
    gba_write8(g, a, (u8)v);
}

// --------------------------------------------------------- barrel shift --
static inline __attribute__((always_inline)) u32 shift(u32 v, int type, u32 amt, bool imm, u32 *carry)
{
    switch (type) {
    case 0:   // LSL
        if (amt == 0) return v;
        if (amt < 32) { *carry = (v >> (32 - amt)) & 1; return v << amt; }
        *carry = amt == 32 ? v & 1 : 0;
        return 0;
    case 1:   // LSR
        if (imm && amt == 0) amt = 32;
        if (amt == 0) return v;
        if (amt < 32) { *carry = (v >> (amt - 1)) & 1; return v >> amt; }
        *carry = amt == 32 ? v >> 31 : 0;
        return 0;
    case 2:   // ASR
        if (imm && amt == 0) amt = 32;
        if (amt == 0) return v;
        if (amt < 32) { *carry = ((s32)v >> (amt - 1)) & 1; return (u32)((s32)v >> amt); }
        *carry = v >> 31;
        return (v >> 31) ? 0xFFFFFFFFu : 0;
    default:  // ROR / RRX
        if (imm && amt == 0) {                      // RRX
            u32 r = (*carry << 31) | (v >> 1);
            *carry = v & 1;
            return r;
        }
        if (amt == 0) return v;
        amt &= 31;
        if (amt == 0) { *carry = v >> 31; return v; }
        *carry = (v >> (amt - 1)) & 1;
        return (v >> amt) | (v << (32 - amt));
    }
}

static inline u32 rot_read32(gba_t *g, u32 a)
{
    u32 v = rd32(g, a);
    u32 r = (a & 3) * 8;
    return r ? (v >> r) | (v << (32 - r)) : v;
}

// ------------------------------------------------------------ helpers ----
static void stop(gba_t *g, stop_t why, u32 pc, u32 op, const char *text)
{
    g->brk = 1;
    g->stop = why;
    g->stop_pc = pc;
    g->stop_opcode = op;
    snprintf(g->stop_text, sizeof(g->stop_text), "%s", text);
}

static bool pc_valid(u32 pc)
{
    u32 r = pc >> 24;
    return (r == 0 && pc < 0x4000) || r == 2 || r == 3 || (r >= 8 && r <= 0xD);
}

static void enter_irq(gba_t *g, u32 next_pc)
{
    g->epoch++;
    u32 old = g->cpsr;
    gba_set_mode(g, M_IRQ);
    g->spsr = old;
    g->r[14] = next_pc + 4;
    g->cpsr = (g->cpsr & ~F_T) | F_I;
    g->r[15] = 0x18;
}

// HLE BIOS call. Returns the next PC.
static u32 do_swi(gba_t *g, u32 num, u32 pc, u32 next, u32 op)
{
    g->epoch++;
    g->brk = 1;
    if (g->on_swi)
        g->on_swi(g->ctx, num, pc);
    g->r[15] = next;
    int rc = gba_hle_swi(g, num) ? 1 : 0;
    if (!rc) {
        char t[64];
        snprintf(t, sizeof(t), "BIOS call 0x%02X not in HLE BIOS", (unsigned)num);
        stop(g, STOP_UNKNOWN_SWI, pc, op, t);
        return pc;
    }
    // IntrWait/VBlankIntrWait run again after the next IRQ until the flag
    // arrives. Only these two: an IRQ handler may call other SWIs while the
    // main thread waits (found with Seaglass: CpuSet looped forever).
    if ((num == 0x04 || num == 0x05) && g->intrwait_active)
        return pc;
    return g->r[15];
}

// ------------------------------------------------------------------ ARM ---
GBA_HOT static u32 exec_arm(gba_t *g, u32 pc, u32 op)
{
    u32 next = pc + 4;
    g->r[15] = pc + 8;
    u32 cc = op >> 28;
    if (cc != 0xE && !((cond_lut[cc] >> (g->cpsr >> 28)) & 1))
        return next;
    // Fast dispatch: data processing skips the rare-form checks below;
    // other groups skip the data-processing block.
    {
        u32 t = (op >> 25) & 7;
        if (t >= 2) goto not_dp;
        if ((op & 0x01900000) != 0x01000000 && (t == 1 || (op & 0x90) != 0x90)) goto dp;
    }

    // BX
    if ((op & 0x0FFFFFF0) == 0x012FFF10) {
        u32 t = g->r[op & 15];
        if (t & 1) { g->cpsr |= F_T; return t & ~1u; }
        g->cpsr &= ~F_T;
        return t & ~3u;
    }
    // MUL / MLA
    if ((op & 0x0FC000F0) == 0x00000090) {
        int rd = (op >> 16) & 15, rn = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
        u32 r = g->r[rm] * g->r[rs];
        if (op & (1 << 21)) r += g->r[rn];
        g->r[rd] = r;
        if (op & (1 << 20)) set_nz(g, r);
        g->cycles += 3;
        return next;
    }
    // UMULL / UMLAL / SMULL / SMLAL
    if ((op & 0x0F8000F0) == 0x00800090) {
        int hi = (op >> 16) & 15, lo = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
        u64 r;
        if (op & (1 << 22)) r = (u64)((int64_t)(s32)g->r[rm] * (s32)g->r[rs]);
        else r = (u64)g->r[rm] * g->r[rs];
        if (op & (1 << 21)) r += ((u64)g->r[hi] << 32) | g->r[lo];
        g->r[lo] = (u32)r;
        g->r[hi] = (u32)(r >> 32);
        if (op & (1 << 20))
            g->cpsr = (g->cpsr & ~(F_N | F_Z)) | ((r >> 63) ? F_N : 0) | (r ? 0 : F_Z);
        g->cycles += 4;
        return next;
    }
    // SWP / SWPB
    if ((op & 0x0FB00FF0) == 0x01000090) {
        int rn = (op >> 16) & 15, rd = (op >> 12) & 15, rm = op & 15;
        u32 a = g->r[rn], src = g->r[rm];
        if (op & (1 << 22)) { u32 t = rd8(g, a); wr8(g, a, (u8)src); g->r[rd] = t; }
        else { u32 t = rot_read32(g, a); wr32(g, a, src); g->r[rd] = t; }
        return next;
    }
    // Halfword / signed transfers
    if ((op & 0x0E000090) == 0x00000090 && (op & 0x60)) {
        int rn = (op >> 16) & 15, rd = (op >> 12) & 15;
        bool P = op & (1 << 24), U = op & (1 << 23), I = op & (1 << 22),
             W = op & (1 << 21), L = op & (1 << 20);
        u32 off = I ? (((op >> 4) & 0xF0) | (op & 0xF)) : g->r[op & 15];
        u32 base = g->r[rn];
        u32 a = P ? (U ? base + off : base - off) : base;
        int sh = (op >> 5) & 3;
        if (L) {
            u32 v;
            if (sh == 1) {                                      // LDRH
                v = rd16(g, a);
                if (a & 1) v = (v >> 8) | (v << 24);
            } else if (sh == 2) {                               // LDRSB
                v = (u32)(s32)(int8_t)rd8(g, a);
            } else {                                            // LDRSH
                v = (a & 1) ? (u32)(s32)(int8_t)rd8(g, a)
                            : (u32)(s32)(int16_t)rd16(g, a);
            }
            if (!P) a = U ? base + off : base - off;
            if ((W || !P) && rn != rd) g->r[rn] = a;
            g->r[rd] = v;
            if (rd == 15) return v & ~3u;
        } else {
            u32 v = rd == 15 ? pc + 12 : g->r[rd];
            if (sh == 1) wr16(g, a, (u16)v);
            if (!P) a = U ? base + off : base - off;
            if (W || !P) g->r[rn] = a;
        }
        g->cycles += 2;
        return next;
    }
    // MRS
    if ((op & 0x0FBF0FFF) == 0x010F0000) {
        g->r[(op >> 12) & 15] = (op & (1 << 22)) ? g->spsr : g->cpsr;
        return next;
    }
    // MSR (register or immediate)
    if ((op & 0x0FB0FFF0) == 0x0120F000 || (op & 0x0FB0F000) == 0x0320F000) {
        u32 v;
        if (op & (1 << 25)) {
            u32 imm = op & 0xFF, rot = ((op >> 8) & 15) * 2;
            v = rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
        } else {
            v = g->r[op & 15];
        }
        u32 mask = 0;
        if (op & (1 << 16)) mask |= 0x000000FF;
        if (op & (1 << 17)) mask |= 0x0000FF00;
        if (op & (1 << 18)) mask |= 0x00FF0000;
        if (op & (1 << 19)) mask |= 0xFF000000;
        if (op & (1 << 22)) {
            g->spsr = (g->spsr & ~mask) | (v & mask);
        } else {
            if ((g->cpsr & 0x1F) == M_USR) mask &= 0xFF000000;
            set_cpsr(g, (g->cpsr & ~mask) | (v & mask));
        }
        return next;
    }
    // Data processing
    if ((op & 0x0C000000) == 0) {
    dp:;
        int opc = (op >> 21) & 15, rn = (op >> 16) & 15, rd = (op >> 12) & 15;
        bool S = op & (1 << 20);
        u32 carry = (g->cpsr >> 29) & 1;
        u32 op2;
        u32 a = g->r[rn];
        if (op & (1 << 25)) {
            u32 imm = op & 0xFF, rot = ((op >> 8) & 15) * 2;
            op2 = rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
            if (rot) carry = op2 >> 31;
        } else {
            int rm = op & 15, type = (op >> 5) & 3;
            u32 v = g->r[rm];
            if (op & (1 << 4)) {                                 // shift by register
                if (rm == 15) v += 4;
                if (rn == 15) a += 4;
                op2 = shift(v, type, g->r[(op >> 8) & 15] & 0xFF, false, &carry);
                g->cycles += 1;
            } else {
                op2 = shift(v, type, (op >> 7) & 31, true, &carry);
            }
        }
        u32 r = 0;
        bool logic = false, write = true;
        u32 cin = (g->cpsr >> 29) & 1;
        switch (opc) {
        case 0x0: r = a & op2; logic = true; break;
        case 0x1: r = a ^ op2; logic = true; break;
        case 0x2: r = op_sub(g, a, op2, 1, S && rd != 15); break;
        case 0x3: r = op_sub(g, op2, a, 1, S && rd != 15); break;
        case 0x4: r = op_add(g, a, op2, 0, S && rd != 15); break;
        case 0x5: r = op_add(g, a, op2, cin, S && rd != 15); break;
        case 0x6: r = op_sub(g, a, op2, cin, S && rd != 15); break;
        case 0x7: r = op_sub(g, op2, a, cin, S && rd != 15); break;
        case 0x8: r = a & op2; logic = true; write = false; break;
        case 0x9: r = a ^ op2; logic = true; write = false; break;
        case 0xA: r = op_sub(g, a, op2, 1, true); write = false; break;
        case 0xB: r = op_add(g, a, op2, 0, true); write = false; break;
        case 0xC: r = a | op2; logic = true; break;
        case 0xD: r = op2; logic = true; break;
        case 0xE: r = a & ~op2; logic = true; break;
        case 0xF: r = ~op2; logic = true; break;
        }
        if (logic && S && (rd != 15 || !write)) {
            set_nz(g, r);
            g->cpsr = (g->cpsr & ~F_C) | (carry ? F_C : 0);
        }
        if (write) {
            g->r[rd] = r;
            if (rd == 15) {
                if (S) set_cpsr(g, g->spsr);                     // exception return
                return (g->cpsr & F_T) ? r & ~1u : r & ~3u;
            }
        }
        return next;
    }
not_dp:
    // LDR / STR
    if ((op & 0x0C000000) == 0x04000000) {
        if ((op & 0x02000010) == 0x02000010) {
            stop(g, STOP_UNDEFINED, pc, op, "undefined ARM instruction");
            return pc;
        }
        int rn = (op >> 16) & 15, rd = (op >> 12) & 15;
        bool P = op & (1 << 24), U = op & (1 << 23), B = op & (1 << 22),
             W = op & (1 << 21), L = op & (1 << 20);
        u32 off;
        if (op & (1 << 25)) {
            u32 c = (g->cpsr >> 29) & 1;
            off = shift(g->r[op & 15], (op >> 5) & 3, (op >> 7) & 31, true, &c);
        } else {
            off = op & 0xFFF;
        }
        u32 base = g->r[rn];
        u32 a = P ? (U ? base + off : base - off) : base;
        u32 wb = P ? a : (U ? base + off : base - off);
        if (L) {
            u32 v = B ? rd8(g, a) : rot_read32(g, a);
            if (W || !P) g->r[rn] = wb;
            g->r[rd] = v;
            g->cycles += 2;
            if (rd == 15) return v & ~3u;
        } else {
            u32 v = rd == 15 ? pc + 12 : g->r[rd];
            if (B) wr8(g, a, (u8)v); else wr32(g, a, v);
            if (W || !P) g->r[rn] = wb;
            g->cycles += 1;
        }
        return next;
    }
    // LDM / STM
    if ((op & 0x0E000000) == 0x08000000) {
        int rn = (op >> 16) & 15;
        bool P = op & (1 << 24), U = op & (1 << 23), S = op & (1 << 22),
             W = op & (1 << 21), L = op & (1 << 20);
        u16 list = op & 0xFFFF;
        int n = pop16(list);
        u32 base = g->r[rn];
        u32 start = U ? (P ? base + 4 : base) : (P ? base - 4 * n : base - 4 * n + 4);
        u32 newbase = U ? base + 4 * n : base - 4 * n;
        bool user_bank = S && !(L && (list & 0x8000));
        u32 saved_mode = g->cpsr & 0x1F;
        if (user_bank) gba_set_mode(g, M_SYS);
        u32 a = start;
        u32 ret = next;
        bool base_in_list = list & (1 << rn);
        if (W && !(L && base_in_list)) g->r[rn] = newbase;
        for (int i = 0; i < 16; i++) {
            if (!(list & (1 << i))) continue;
            if (L) {
                u32 v = rd32(g, a);
                if (i == 15) {
                    if (S) set_cpsr(g, g->spsr);
                    ret = (g->cpsr & F_T) ? v & ~1u : v & ~3u;
                } else {
                    g->r[i] = v;
                }
            } else {
                u32 v = (i == 15) ? pc + 12 : (i == rn ? (W && (list & ((1 << rn) - 1)) ? newbase : base) : g->r[i]);
                wr32(g, a, v);
            }
            a += 4;
        }
        if (user_bank) gba_set_mode(g, saved_mode);
        g->cycles += n;
        return ret;
    }
    // B / BL
    if ((op & 0x0E000000) == 0x0A000000) {
        s32 off = (s32)(op << 8) >> 6;
        if (op & (1 << 24)) g->r[14] = next;
        return pc + 8 + off;
    }
    // SWI
    if ((op & 0x0F000000) == 0x0F000000)
        return do_swi(g, (op >> 16) & 0xFF, pc, next, op);

    stop(g, STOP_UNDEFINED, pc, op, "undefined ARM instruction");
    return pc;
}

// ---------------------------------------------------------------- Thumb ---
static u32 exec_thumb(gba_t *g, u32 pc, u16 op)
{
    u32 next = pc + 2;
    g->r[15] = pc + 4;
    u32 *r = g->r;

    switch (op >> 13) {
    case 0: {
        if (((op >> 11) & 3) != 3) {                         // format 1: shifts
            int rd = op & 7, rs = (op >> 3) & 7, amt = (op >> 6) & 31, type = (op >> 11) & 3;
            u32 c = (g->cpsr >> 29) & 1;
            r[rd] = shift(r[rs], type, amt, true, &c);
            set_nz(g, r[rd]);
            g->cpsr = (g->cpsr & ~F_C) | (c ? F_C : 0);
        } else {                                              // format 2: add/sub
            int rd = op & 7, rs = (op >> 3) & 7;
            u32 v = (op & (1 << 10)) ? (op >> 6) & 7 : r[(op >> 6) & 7];
            r[rd] = (op & (1 << 9)) ? op_sub(g, r[rs], v, 1, true) : op_add(g, r[rs], v, 0, true);
        }
        return next;
    }
    case 1: {                                                 // format 3
        int rd = (op >> 8) & 7;
        u32 imm = op & 0xFF;
        switch ((op >> 11) & 3) {
        case 0: r[rd] = imm; set_nz(g, imm); break;
        case 1: op_sub(g, r[rd], imm, 1, true); break;
        case 2: r[rd] = op_add(g, r[rd], imm, 0, true); break;
        case 3: r[rd] = op_sub(g, r[rd], imm, 1, true); break;
        }
        return next;
    }
    case 2: {
        if ((op >> 10) == 0x10) {                             // format 4: ALU
            int rd = op & 7, rs = (op >> 3) & 7;
            u32 a = r[rd], b = r[rs], c = (g->cpsr >> 29) & 1, res;
            switch ((op >> 6) & 15) {
            case 0x0: r[rd] = a & b; set_nz(g, r[rd]); break;
            case 0x1: r[rd] = a ^ b; set_nz(g, r[rd]); break;
            case 0x2: r[rd] = shift(a, 0, b & 0xFF, false, &c); set_nz(g, r[rd]); goto setc;
            case 0x3: r[rd] = shift(a, 1, b & 0xFF, false, &c); set_nz(g, r[rd]); goto setc;
            case 0x4: r[rd] = shift(a, 2, b & 0xFF, false, &c); set_nz(g, r[rd]); goto setc;
            case 0x5: r[rd] = op_add(g, a, b, c, true); break;
            case 0x6: r[rd] = op_sub(g, a, b, c, true); break;
            case 0x7: r[rd] = shift(a, 3, b & 0xFF, false, &c); set_nz(g, r[rd]); goto setc;
            case 0x8: set_nz(g, a & b); break;
            case 0x9: r[rd] = op_sub(g, 0, b, 1, true); break;
            case 0xA: op_sub(g, a, b, 1, true); break;
            case 0xB: op_add(g, a, b, 0, true); break;
            case 0xC: r[rd] = a | b; set_nz(g, r[rd]); break;
            case 0xD: r[rd] = a * b; set_nz(g, r[rd]); g->cycles += 3; break;
            case 0xE: r[rd] = a & ~b; set_nz(g, r[rd]); break;
            case 0xF: r[rd] = ~b; set_nz(g, r[rd]); break;
            }
            (void)res;
            return next;
        setc:
            g->cpsr = (g->cpsr & ~F_C) | (c ? F_C : 0);
            return next;
        }
        if ((op >> 10) == 0x11) {                             // format 5: hi regs / BX
            int rd = (op & 7) | ((op >> 4) & 8), rs = (op >> 3) & 15;
            u32 v = r[rs];
            switch ((op >> 8) & 3) {
            case 0: r[rd] += v; if (rd == 15) return r[15] & ~1u; break;
            case 1: op_sub(g, r[rd], v, 1, true); break;
            case 2: r[rd] = v; if (rd == 15) return v & ~1u; break;
            case 3:
                if (v & 1) return v & ~1u;
                g->cpsr &= ~F_T;
                return v & ~3u;
            }
            return next;
        }
        if ((op >> 11) == 0x09) {                             // format 6: PC-relative load
            u32 a = ((pc + 4) & ~3u) + (op & 0xFF) * 4;
            r[(op >> 8) & 7] = rd32(g, a);
            g->cycles += 2;
            return next;
        }
        // formats 7 / 8: register offset
        int rd = op & 7, rb = (op >> 3) & 7, ro = (op >> 6) & 7;
        u32 a = r[rb] + r[ro];
        if (!(op & (1 << 9))) {
            switch ((op >> 10) & 3) {
            case 0: wr32(g, a, r[rd]); break;
            case 1: wr8(g, a, (u8)r[rd]); break;
            case 2: r[rd] = rot_read32(g, a); break;
            case 3: r[rd] = rd8(g, a); break;
            }
        } else {
            switch ((op >> 10) & 3) {
            case 0: wr16(g, a, (u16)r[rd]); break;
            case 1: r[rd] = (u32)(s32)(int8_t)rd8(g, a); break;
            case 2: { u32 v = rd16(g, a); r[rd] = (a & 1) ? (v >> 8) | (v << 24) : v; break; }
            case 3: r[rd] = (a & 1) ? (u32)(s32)(int8_t)rd8(g, a)
                                    : (u32)(s32)(int16_t)rd16(g, a); break;
            }
        }
        g->cycles += 2;
        return next;
    }
    case 3: {                                                 // format 9: imm offset
        int rd = op & 7, rb = (op >> 3) & 7;
        u32 off = (op >> 6) & 31;
        bool B = op & (1 << 12), L = op & (1 << 11);
        u32 a = r[rb] + (B ? off : off * 4);
        if (L) r[rd] = B ? rd8(g, a) : rot_read32(g, a);
        else if (B) wr8(g, a, (u8)r[rd]);
        else wr32(g, a, r[rd]);
        g->cycles += 2;
        return next;
    }
    case 4: {
        if (!(op & (1 << 12))) {                              // format 10: halfword
            int rd = op & 7, rb = (op >> 3) & 7;
            u32 a = r[rb] + ((op >> 6) & 31) * 2;
            if (op & (1 << 11)) { u32 v = rd16(g, a); r[rd] = (a & 1) ? (v >> 8) | (v << 24) : v; }
            else wr16(g, a, (u16)r[rd]);
        } else {                                              // format 11: SP-relative
            int rd = (op >> 8) & 7;
            u32 a = r[13] + (op & 0xFF) * 4;
            if (op & (1 << 11)) r[rd] = rot_read32(g, a);
            else wr32(g, a, r[rd]);
        }
        g->cycles += 2;
        return next;
    }
    case 5: {
        if (!(op & (1 << 12))) {                              // format 12: load address
            int rd = (op >> 8) & 7;
            u32 base = (op & (1 << 11)) ? r[13] : ((pc + 4) & ~3u);
            r[rd] = base + (op & 0xFF) * 4;
            return next;
        }
        if ((op >> 8) == 0xB0) {                              // format 13: add SP
            u32 imm = (op & 0x7F) * 4;
            r[13] = (op & 0x80) ? r[13] - imm : r[13] + imm;
            return next;
        }
        if ((op & 0x0600) == 0x0400) {                        // format 14: push/pop
            bool L = op & (1 << 11), R = op & (1 << 8);
            u8 list = op & 0xFF;
            if (!L) {
                int n = pop16(list) + R;
                u32 a = r[13] - 4 * n;
                r[13] = a;
                for (int i = 0; i < 8; i++)
                    if (list & (1 << i)) { wr32(g, a, r[i]); a += 4; }
                if (R) wr32(g, a, r[14]);
                g->cycles += n;
                return next;
            }
            u32 a = r[13];
            u32 ret = next;
            for (int i = 0; i < 8; i++)
                if (list & (1 << i)) { r[i] = rd32(g, a); a += 4; }
            if (R) { ret = rd32(g, a) & ~1u; a += 4; }
            r[13] = a;
            g->cycles += pop16(list) + R + 1;
            return ret;
        }
        break;
    }
    case 6: {
        if (!(op & (1 << 12))) {                              // format 15: LDMIA/STMIA
            int rb = (op >> 8) & 7;
            u8 list = op & 0xFF;
            u32 a = r[rb];
            bool L = op & (1 << 11);
            for (int i = 0; i < 8; i++) {
                if (!(list & (1 << i))) continue;
                if (L) r[i] = rd32(g, a); else wr32(g, a, r[i]);
                a += 4;
            }
            if (!(L && (list & (1 << rb)))) r[rb] = a;
            g->cycles += pop16(list);
            return next;
        }
        u32 cond = (op >> 8) & 15;
        if (cond == 0xF)                                      // format 17: SWI
            return do_swi(g, op & 0xFF, pc, next, op);
        if (cond == 0xE) break;
        if (cond_ok(g->cpsr, cond))                           // format 16
            return pc + 4 + ((s32)(int8_t)(op & 0xFF) << 1);
        return next;
    }
    case 7: {
        if ((op >> 11) == 0x1C)                               // format 18: B
            return pc + 4 + (((s32)(op << 21)) >> 20);
        if ((op >> 11) == 0x1E) {                             // format 19: BL high
            r[14] = pc + 4 + (((s32)(op << 21)) >> 9);
            return next;
        }
        if ((op >> 11) == 0x1F) {                             // format 19: BL low
            u32 target = r[14] + ((op & 0x7FF) << 1);
            r[14] = next | 1;
            return target & ~1u;
        }
        break;
    }
    }
    stop(g, STOP_UNDEFINED, pc, op, "undefined Thumb instruction");
    return pc;
}

// ------------------------------------------------------------------ run ---
GBA_HOT void gba_run(gba_t *g, u32 max_frames, u64 max_instructions)
{
    u32 pc = g->r[15];
    u32 valid_block = ~pc;          // forces a check on the first instruction
    gba_sync(g);
    while (g->stop == STOP_NONE) {
        bool woke = false;
        if (g->frames >= max_frames || g->instructions >= max_instructions) {
            stop(g, STOP_FRAMES, pc, 0, "frame or instruction limit reached");
            break;
        }
        if (g->halted) {
            if (IO16(g, 0x200) == 0) {
                stop(g, STOP_HALT_FOREVER, pc, 0, "halt with IE=0: no IRQ can wake the CPU");
                break;
            }
            // Halt runs in 16-cycle steps. No IRQ flag can change before the
            // next event, so skip the steps up to the event in one call.
            u32 t0 = g->prof_ticks ? g->prof_ticks() : 0;
            gba_sync(g);
            u32 k = (g->next_event + 15) / 16;
            gba_tick(g, 16 * k);
            g->cycles += 16 * k;
            g->next_event = gba_event_dist(g);
            if (g->prof_ticks) { g->prof_halt += g->prof_ticks() - t0; g->prof_halts++; }
            if (gba_irq_pending(g)) { g->halted = false; woke = true; }
            else continue;
        }
        if (!(g->cpsr & F_I) && (IO16(g, 0x208) & 1) &&
            (IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF)) {
            enter_irq(g, pc);
            pc = 0x18;
        }
        // Inner loop. IRQ, halt and limit state change only at an event,
        // an I/O access, a CPSR/mode change, a BIOS call or a stop; each of
        // these sets g->brk. So the checks above run once per break, not
        // once per instruction (identical result, see check.sh).
        g->brk = 0;
        // After a halt step (its tick may reach the frame limit) the old
        // loop checked the limits again after one instruction: keep that.
        u64 left = woke ? 1 : max_instructions - g->instructions;
        do {
            // Check the PC region only when the PC leaves its 16 KB block.
            if ((pc ^ valid_block) >> 14) {
                if (!pc_valid(pc)) {
                    stop(g, STOP_BAD_PC, pc, 0, "PC outside BIOS, EWRAM, IWRAM, ROM");
                    goto out;
                }
                valid_block = pc;
            }
            // Extra cycles (waits, DMA) go to g->cycles during exec; the base
            // cycle is counted in ins_pending. cycles + ins_pending does not
            // change when gba_sync folds inside exec.
            u32 c0 = (u32)g->cycles + g->ins_pending;
            u32 npc;
            if (g->cpsr & F_T) {
                u16 op = rd16(g, pc);
                if (g->on_insn) g->on_insn(g->ctx, pc, op, g->cpsr);
                npc = exec_thumb(g, pc, op);
            } else {
                u32 op = rd32(g, pc);
                if (g->on_insn) g->on_insn(g->ctx, pc, op, g->cpsr);
                npc = exec_arm(g, pc, op);
            }
            g->tick_pending += 1 + ((u32)g->cycles + g->ins_pending - c0);
            g->ins_pending++;
            if (g->tick_pending >= g->next_event) {
                if (g->prof_ticks) {
                    u32 t0 = g->prof_ticks();
                    gba_sync(g);
                    g->prof_sync += g->prof_ticks() - t0;
                    g->prof_events++;
                } else {
                    gba_sync(g);
                }
            }
            // Spin-loop skip. A short backward branch came back to the same
            // target with the same registers and flags, no write and no event
            // in between: each next iteration is identical until the next
            // event. Add whole iterations (cycles + instructions) up to just
            // before the event; the last part runs normally. Identical state.
            if (npc < pc && pc - npc <= 32 && !g->on_insn) {
                gba_fold(g);
                bool same = npc == g->spin_pc && g->epoch == g->spin_epoch &&
                            g->mem_writes == g->spin_writes && g->cpsr == g->spin_cpsr;
                for (int i = 0; i < 15 && same; i++)
                    same = g->r[i] == g->spin_r[i];
                if (same) {
                    u32 C = (u32)(g->cycles - g->spin_cycles), n = (u32)(g->instructions - g->spin_ins);
                    if (C && n && g->tick_pending < g->next_event) {
                        u32 k = (g->next_event - g->tick_pending - 1) / C;
                        u64 room = max_instructions - g->instructions;
                        if ((u64)k * n >= room) k = room > n ? (u32)((room - 1) / n) : 0;
                        if (k) {
                            g->cycles += (u64)k * C;
                            g->instructions += (u64)k * n;
                            g->tick_pending += k * C;
                            g->spin_skipped += (u64)k * n;
                            g->brk = 1;             // 'left' is stale now
                        }
                    }
                }
                g->spin_pc = npc;
                g->spin_epoch = g->epoch;
                g->spin_writes = g->mem_writes;
                g->spin_cpsr = g->cpsr;
                for (int i = 0; i < 15; i++)
                    g->spin_r[i] = g->r[i];
                g->spin_cycles = g->cycles;
                g->spin_ins = g->instructions;
            }
            pc = npc;
#ifdef GBA_BRK_DEBUG
            if (!g->brk && !g->halted && !(g->cpsr & F_I) && (IO16(g, 0x208) & 1) &&
                (IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF)) {
                static int shown;
                if (shown++ < 5) printf("BRK_MISS pc=%08x ins=%llu cpsr=%08x IE=%04x IF=%04x\n", pc,
                                        (unsigned long long)g->instructions, g->cpsr, IO16(g, 0x200), IO16(g, 0x202));
            }
            if (!g->brk && g->halted) {
                static int shown2;
                if (shown2++ < 5) printf("HALT_MISS pc=%08x ins=%llu\n", pc, (unsigned long long)g->instructions);
            }
#endif
        } while (!g->brk && --left);
        gba_fold(g);
    }
out:
    gba_fold(g);
    gba_sync(g);
    g->r[15] = pc;
}
