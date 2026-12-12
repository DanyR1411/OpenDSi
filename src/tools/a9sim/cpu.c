// a9sim: ARMv5TE (ARM946E-S) interpreter for the OpenDSi ARM9 binary.
// Clean-room code, written from the ARM Architecture Reference Manual
// (ARMv5TE): no code from other emulators.
//
// Scope: what the OpenDSi arm9.elf runs: ARM and Thumb, all ARMv5TE data
// processing, multiply (incl. DSP SMLAxy/SMULWy/QADD), loads/stores (incl.
// LDRD/STRD, LDM/STM with S), SWP, MRS/MSR, CLZ, BX/BLX, CP15 (a9sim.c).
// Timing is not modelled (the DSi measures speed).
#include "a9sim.h"

cpu_t C;

static inline u32 ror32(u32 v, u32 s) { s &= 31; return s ? (v >> s) | (v << (32 - s)) : v; }

// ---------------------------------------------------------------- modes
static int bank_of(u32 mode)
{
    switch (mode & 0x1F) {
    case 0x11: return 1;   // FIQ (only r13/r14 banked here: r8-r12 FIQ banks unused by libnds)
    case 0x12: return 2;   // IRQ
    case 0x13: return 3;   // SVC
    case 0x17: return 4;   // ABT
    case 0x1B: return 5;   // UND
    default:   return 0;   // USR / SYS
    }
}
u32 cpu_cpsr(void)
{
    return (C.n << 31) | (C.z << 30) | (C.c << 29) | (C.v << 28) | (C.q << 27) | (C.cpsr & 0xFF);
}
void cpu_set_cpsr(u32 v)
{
    int ob = bank_of(C.cpsr), nb = bank_of(v);
    if (ob != nb) {
        C.bank_r13[ob] = C.r[13]; C.bank_r14[ob] = C.r[14];
        C.r[13] = C.bank_r13[nb]; C.r[14] = C.bank_r14[nb];
    }
    C.n = v >> 31; C.z = (v >> 30) & 1; C.c = (v >> 29) & 1; C.v = (v >> 28) & 1; C.q = (v >> 27) & 1;
    C.cpsr = v & 0xFF;
}
static u32 *spsr_p(void) { int b = bank_of(C.cpsr); return b ? &C.spsr[b] : NULL; }
// user-bank register access (LDM/STM with S, no PC)
static u32 ureg_get(int r)
{
    if (r < 13 || bank_of(C.cpsr) == 0) return C.r[r];
    return r == 13 ? C.bank_r13[0] : C.bank_r14[0];
}
static void ureg_set(int r, u32 v)
{
    if (r < 13 || bank_of(C.cpsr) == 0) { C.r[r] = v; return; }
    if (r == 13) C.bank_r13[0] = v; else C.bank_r14[0] = v;
}

void cpu_exception(u32 vec, u32 mode, u32 ret)
{
    u32 old = cpu_cpsr();
    cpu_set_cpsr((old & ~0x3Fu) | mode | 0x80);    // ARM state, IRQ off
    C.spsr[bank_of(mode)] = old;
    C.r[14] = ret;
    C.r[15] = vec;
}

static inline bool cond_ok(u32 cc)
{
    switch (cc) {
    case 0x0: return C.z;           case 0x1: return !C.z;
    case 0x2: return C.c;           case 0x3: return !C.c;
    case 0x4: return C.n;           case 0x5: return !C.n;
    case 0x6: return C.v;           case 0x7: return !C.v;
    case 0x8: return C.c && !C.z;   case 0x9: return !C.c || C.z;
    case 0xA: return C.n == C.v;    case 0xB: return C.n != C.v;
    case 0xC: return !C.z && C.n == C.v;
    case 0xD: return C.z || C.n != C.v;
    case 0xE: return true;
    default:  return false;         // 0xF: handled by the caller (unconditional space)
    }
}

// ---------------------------------------------------------------- ALU helpers
static inline u32 add_f(u32 a, u32 b, u32 cin, bool s)
{
    u64 r = (u64)a + b + cin;
    u32 res = (u32)r;
    if (s) { C.n = res >> 31; C.z = res == 0; C.c = (u32)(r >> 32); C.v = ((~(a ^ b) & (a ^ res)) >> 31) & 1; }
    return res;
}
static inline u32 sub_f(u32 a, u32 b, u32 cin, bool s)     // a - b - !cin
{
    return add_f(a, ~b, cin, s);
}
static inline void nz(u32 r) { C.n = r >> 31; C.z = r == 0; }

// load/store wrappers with interworking helpers
static inline void set_pc_interwork(u32 v)
{
    if (v & 1) { C.cpsr |= 0x20; C.r[15] = v & ~1u; }
    else { C.cpsr &= ~0x20u; C.r[15] = v & ~3u; }
}

// ---------------------------------------------------------------- ARM
static u32 shifter(u32 op, u32 *cout)
{
    u32 c = C.c;
    if (op & (1u << 25)) {                      // immediate
        u32 rot = ((op >> 8) & 15) * 2, v = ror32(op & 0xFF, rot);
        *cout = rot ? v >> 31 : c;
        return v;
    }
    u32 rm = op & 15, type = (op >> 5) & 3, amt;
    u32 v;
    if (op & 0x10) {                            // register shift: PC reads +12
        v = rm == 15 ? C.r[15] + 8 : C.r[rm];
        amt = C.r[(op >> 8) & 15] & 0xFF;
        if ((op >> 8 & 15) == 15) amt = (C.r[15] + 8) & 0xFF;
        if (amt == 0) { *cout = c; return v; }
        switch (type) {
        case 0: if (amt < 32) { *cout = (v >> (32 - amt)) & 1; return v << amt; }
                *cout = amt == 32 ? v & 1 : 0; return 0;
        case 1: if (amt < 32) { *cout = (v >> (amt - 1)) & 1; return v >> amt; }
                *cout = amt == 32 ? v >> 31 : 0; return 0;
        case 2: if (amt < 32) { *cout = ((s32)v >> (amt - 1)) & 1; return (u32)((s32)v >> amt); }
                *cout = v >> 31; return (u32)((s32)v >> 31);
        default: amt &= 31; if (!amt) { *cout = v >> 31; return v; }
                *cout = (v >> (amt - 1)) & 1; return ror32(v, amt);
        }
    }
    v = rm == 15 ? C.r[15] + 4 : C.r[rm];       // (r15 already +4 in exec: +8 total)
    amt = (op >> 7) & 31;
    switch (type) {
    case 0: if (!amt) { *cout = c; return v; } *cout = (v >> (32 - amt)) & 1; return v << amt;
    case 1: if (!amt) { *cout = v >> 31; return 0; } *cout = (v >> (amt - 1)) & 1; return v >> amt;
    case 2: if (!amt) { *cout = v >> 31; return (u32)((s32)v >> 31); } *cout = ((s32)v >> (amt - 1)) & 1; return (u32)((s32)v >> amt);
    default: if (!amt) { *cout = v & 1; return (c << 31) | (v >> 1); }   // RRX
             *cout = (v >> (amt - 1)) & 1; return ror32(v, amt);
    }
}

// reg read inside an ARM instruction: PC = insn + 8 (C.r[15] holds insn + 4 during exec)
#define RA(n) ((n) == 15 ? C.r[15] + 4 : C.r[n])

static void arm_dp(u32 op)
{
    u32 opc = (op >> 21) & 15, rn = (op >> 16) & 15, rd = (op >> 12) & 15;
    bool s = (op >> 20) & 1;
    u32 cout, b = shifter(op, &cout);
    u32 a = rn == 15 ? ((op & 0x02000010) == 0x10 ? C.r[15] + 8 : C.r[15] + 4) : C.r[rn];
    u32 r = 0; bool wr = true, logic = false;
    switch (opc) {
    case 0x0: r = a & b; logic = true; break;
    case 0x1: r = a ^ b; logic = true; break;
    case 0x2: r = sub_f(a, b, 1, s && rd != 15); break;
    case 0x3: r = sub_f(b, a, 1, s && rd != 15); break;
    case 0x4: r = add_f(a, b, 0, s && rd != 15); break;
    case 0x5: r = add_f(a, b, C.c, s && rd != 15); break;
    case 0x6: r = sub_f(a, b, C.c, s && rd != 15); break;
    case 0x7: r = sub_f(b, a, C.c, s && rd != 15); break;
    case 0x8: r = a & b; logic = true; wr = false; break;
    case 0x9: r = a ^ b; logic = true; wr = false; break;
    case 0xA: sub_f(a, b, 1, true); wr = false; break;
    case 0xB: add_f(a, b, 0, true); wr = false; break;
    case 0xC: r = a | b; logic = true; break;
    case 0xD: r = b; logic = true; break;
    case 0xE: r = a & ~b; logic = true; break;
    case 0xF: r = ~b; logic = true; break;
    }
    if (s && logic && !(rd == 15 && wr)) { nz(r); C.c = cout; }
    if (!wr) return;
    if (rd == 15) {
        if (s) {                                // CPSR = SPSR (exception return)
            u32 *sp = spsr_p();
            if (sp) cpu_set_cpsr(*sp);
            C.r[15] = (C.cpsr & 0x20) ? r & ~1u : r & ~3u;
        } else C.r[15] = r & ~3u;               // ARMv5: no interworking for data processing
        return;
    }
    C.r[rd] = r;
}

static void arm_psr(u32 op)
{
    bool spsr = (op >> 22) & 1;
    if (!(op & (1u << 21))) {                   // MRS
        u32 *sp = spsr_p();
        C.r[(op >> 12) & 15] = spsr ? (sp ? *sp : 0) : cpu_cpsr();
        return;
    }
    u32 v = (op & (1u << 25)) ? ror32(op & 0xFF, ((op >> 8) & 15) * 2) : C.r[op & 15];
    u32 mask = 0;
    if (op & (1u << 16)) mask |= 0x000000FF;
    if (op & (1u << 17)) mask |= 0x0000FF00;
    if (op & (1u << 18)) mask |= 0x00FF0000;
    if (op & (1u << 19)) mask |= 0xFF000000;
    if (spsr) { u32 *sp = spsr_p(); if (sp) *sp = (*sp & ~mask) | (v & mask); return; }
    if ((C.cpsr & 0x1F) == 0x10) mask &= 0xFF000000;   // user mode: flags only
    cpu_set_cpsr((cpu_cpsr() & ~mask) | (v & mask));
}

static void arm_mul(u32 op)
{
    u32 rd = (op >> 16) & 15, rn = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
    bool s = (op >> 20) & 1;
    switch ((op >> 21) & 7) {
    case 0: { u32 r = C.r[rm] * C.r[rs]; C.r[rd] = r; if (s) nz(r); break; }
    case 1: { u32 r = C.r[rm] * C.r[rs] + C.r[rn]; C.r[rd] = r; if (s) nz(r); break; }
    case 4: case 5: case 6: case 7: {
        u64 r;
        bool sg = (op >> 22) & 1, acc = (op >> 21) & 1;
        if (sg) r = (u64)((s64)(s32)C.r[rm] * (s32)C.r[rs]);
        else r = (u64)C.r[rm] * C.r[rs];
        if (acc) r += ((u64)C.r[rd] << 32) | C.r[rn];
        C.r[rn] = (u32)r; C.r[rd] = (u32)(r >> 32);
        if (s) { C.n = (u32)(r >> 63); C.z = r == 0; }
        break; }
    default: sim_fatal("bad multiply %08x", op);
    }
}

static inline s32 sat32(s64 v) { if (v > 0x7FFFFFFF) { C.q = 1; return 0x7FFFFFFF; } if (v < -0x80000000LL) { C.q = 1; return (s32)0x80000000; } return (s32)v; }

static void arm_misc(u32 op)       // bits 27-23 = 00010, bit 20 = 0, bit 7/4 patterns
{
    u32 o2 = (op >> 4) & 15;
    if ((op & 0x0FB000F0) == 0x01000000 || (op & 0x0FB000F0) == 0x01200000) { arm_psr(op); return; }   // MRS / MSR reg
    if ((op & 0x0FFFFFF0) == 0x012FFF10) { set_pc_interwork(C.r[op & 15]); return; }                  // BX
    if ((op & 0x0FFFFFF0) == 0x012FFF30) { u32 t = C.r[op & 15]; C.r[14] = C.r[15]; set_pc_interwork(t); return; }   // BLX reg
    if ((op & 0x0FFF0FF0) == 0x016F0F10) { u32 v = C.r[op & 15]; C.r[(op >> 12) & 15] = v ? (u32)__builtin_clz(v) : 32; return; }   // CLZ
    if (o2 == 5) {                                                                     // QADD/QSUB/QDADD/QDSUB
        s32 a = (s32)C.r[op & 15], b = (s32)C.r[(op >> 16) & 15];
        u32 rd = (op >> 12) & 15;
        switch ((op >> 21) & 3) {
        case 0: C.r[rd] = (u32)sat32((s64)a + b); break;
        case 1: C.r[rd] = (u32)sat32((s64)a - b); break;
        case 2: C.r[rd] = (u32)sat32((s64)a + sat32((s64)b * 2)); break;
        case 3: C.r[rd] = (u32)sat32((s64)a - sat32((s64)b * 2)); break;
        }
        return;
    }
    if ((o2 & 9) == 8) {                                                               // SMLAxy family
        u32 rd = (op >> 16) & 15, rn = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
        bool x = (op >> 5) & 1, y = (op >> 6) & 1;
        s32 a = x ? (s32)C.r[rm] >> 16 : (s16)C.r[rm];
        s32 b = y ? (s32)C.r[rs] >> 16 : (s16)C.r[rs];
        switch ((op >> 21) & 3) {
        case 0: { s64 r = (s64)(a * b) + (s32)C.r[rn]; if (r != (s32)r) C.q = 1; C.r[rd] = (u32)r; break; }   // SMLAxy
        case 1: {                                                                      // SMLAWy / SMULWy
            s64 p = ((s64)(s32)C.r[rm] * b) >> 16;
            if (x) C.r[rd] = (u32)(s32)p;                                              // SMULWy (bit 5 set)
            else { s64 r = (s64)(s32)p + (s32)C.r[rn]; if (r != (s32)r) C.q = 1; C.r[rd] = (u32)r; }
            break; }
        case 2: { s64 r = (s64)(((u64)C.r[rd] << 32) | C.r[rn]) + (s64)(a * b); C.r[rn] = (u32)r; C.r[rd] = (u32)((u64)r >> 32); break; }   // SMLALxy
        case 3: C.r[rd] = (u32)(a * b); break;                                         // SMULxy
        }
        return;
    }
    if ((op & 0x0FF000F0) == 0x01200070) {                                             // BKPT
        sim_fatal("BKPT at %08x", C.r[15] - 4);
    }
    sim_fatal("undefined misc ARM %08x at %08x", op, C.r[15] - 4);
}

static void arm_xfer_half(u32 op)
{
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15;
    bool p = (op >> 24) & 1, u = (op >> 23) & 1, w = (op >> 21) & 1, l = (op >> 20) & 1;
    u32 off = (op & (1u << 22)) ? (((op >> 4) & 0xF0) | (op & 15)) : C.r[op & 15];
    u32 base = RA(rn), addr = p ? (u ? base + off : base - off) : base;
    u32 sh = (op >> 5) & 3;
    u32 wb = u ? base + off : base - off;
    if (l) {
        u32 v;
        switch (sh) {
        case 1: v = mem_r16(addr & ~1u); break;
        case 2: v = (u32)(s32)(s8)mem_r8(addr); break;
        default: v = (u32)(s32)(s16)mem_r16(addr & ~1u); break;
        }
        if (!p || w) C.r[rn] = p ? addr : wb;
        if (rd == 15) set_pc_interwork(v); else C.r[rd] = v;
    } else {
        if (sh == 1) mem_w16(addr & ~1u, (u16)RA(rd));
        else if (sh == 2) {                      // LDRD
            if (rd & 1) sim_fatal("LDRD odd rd %08x", op);
            u32 a0 = mem_r32(addr & ~3u), a1 = mem_r32((addr & ~3u) + 4);
            if (!p || w) C.r[rn] = p ? addr : wb;
            C.r[rd] = a0; C.r[rd + 1] = a1;
            return;
        } else {                                  // STRD
            if (rd & 1) sim_fatal("STRD odd rd %08x", op);
            mem_w32(addr & ~3u, C.r[rd]); mem_w32((addr & ~3u) + 4, RA(rd + 1));
        }
        if (!p || w) C.r[rn] = p ? addr : wb;
    }
}

static void arm_xfer(u32 op)
{
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15;
    bool p = (op >> 24) & 1, u = (op >> 23) & 1, b = (op >> 22) & 1, w = (op >> 21) & 1, l = (op >> 20) & 1;
    u32 off;
    if (op & (1u << 25)) {
        u32 rm = op & 15, type = (op >> 5) & 3, amt = (op >> 7) & 31, v = RA(rm);
        switch (type) {
        case 0: off = v << amt; break;
        case 1: off = amt ? v >> amt : 0; break;
        case 2: off = amt ? (u32)((s32)v >> amt) : (u32)((s32)v >> 31); break;
        default: off = amt ? ror32(v, amt) : (C.c << 31) | (v >> 1); break;
        }
    } else off = op & 0xFFF;
    u32 base = RA(rn), addr = p ? (u ? base + off : base - off) : base;
    u32 wb = u ? base + off : base - off;
    if (l) {
        u32 v = b ? mem_r8(addr) : ror32(mem_r32(addr & ~3u), (addr & 3) * 8);
        if (!p || w) C.r[rn] = p ? addr : wb;
        if (rd == 15) set_pc_interwork(v); else C.r[rd] = v;
    } else {
        u32 v = rd == 15 ? C.r[15] + 8 : C.r[rd];
        if (b) mem_w8(addr, (u8)v); else mem_w32(addr & ~3u, v);
        if (!p || w) C.r[rn] = p ? addr : wb;
    }
}

static void arm_block(u32 op)
{
    u32 rn = (op >> 16) & 15, list = op & 0xFFFF;
    bool p = (op >> 24) & 1, u = (op >> 23) & 1, s = (op >> 22) & 1, w = (op >> 21) & 1, l = (op >> 20) & 1;
    u32 n = (u32)__builtin_popcount(list), base = C.r[rn];
    if (!list) sim_fatal("LDM/STM empty list %08x", op);
    u32 start = u ? (p ? base + 4 : base) : (p ? base - 4 * n : base - 4 * n + 4);
    u32 nb = u ? base + 4 * n : base - 4 * n;
    u32 a = start & ~3u;
    bool user = s && !(l && (list & 0x8000));
    if (l) {
        if (w) C.r[rn] = nb;                     // (base in list: the loaded value wins, below)
        for (int r = 0; r < 16; r++) {
            if (!(list & (1u << r))) continue;
            u32 v = mem_r32(a); a += 4;
            if (r == 15) {
                if (s) { u32 *sp = spsr_p(); if (sp) cpu_set_cpsr(*sp); C.r[15] = (C.cpsr & 0x20) ? v & ~1u : v & ~3u; }
                else set_pc_interwork(v);
            } else if (user) ureg_set(r, v);
            else C.r[r] = v;
        }
    } else {
        for (int r = 0; r < 16; r++) {
            if (!(list & (1u << r))) continue;
            u32 v = r == 15 ? C.r[15] + 8 : user ? ureg_get(r) : C.r[r];
            mem_w32(a, v); a += 4;
        }
        if (w) C.r[rn] = nb;
    }
}

static void arm_exec(u32 op)
{
    u32 cc = op >> 28;
    if (cc == 0xF) {
        if ((op & 0x0E000000) == 0x0A000000) {   // BLX imm
            s32 off = ((s32)(op << 8) >> 6) | ((op >> 23) & 2);
            C.r[14] = C.r[15];
            C.r[15] = C.r[15] + 4 + (u32)off;
            C.cpsr |= 0x20;
            return;
        }
        if ((op & 0x0D70F000) == 0x0550F000) return;   // PLD
        sim_fatal("undefined ARM %08x at %08x", op, C.r[15] - 4);
    }
    if (!cond_ok(cc)) return;
    switch ((op >> 25) & 7) {
    case 0:
        if ((op & 0x90) == 0x90) {               // multiply / swap / halfword
            if ((op & 0x60) == 0) {
                if (op & (1u << 24)) {           // SWP / SWPB
                    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15, rm = op & 15, a = C.r[rn];
                    if (op & (1u << 22)) { u32 v = mem_r8(a); mem_w8(a, (u8)C.r[rm]); C.r[rd] = v; }
                    else { u32 v = ror32(mem_r32(a & ~3u), (a & 3) * 8); mem_w32(a & ~3u, C.r[rm]); C.r[rd] = v; }
                } else arm_mul(op);
            } else arm_xfer_half(op);
            return;
        }
        if ((op & 0x01900000) == 0x01000000) { arm_misc(op); return; }
        arm_dp(op);
        return;
    case 1:
        if ((op & 0x01B00000) == 0x01200000) { arm_psr(op); return; }   // MSR imm
        if ((op & 0x01900000) == 0x01000000) sim_fatal("undefined ARM %08x at %08x", op, C.r[15] - 4);
        arm_dp(op);
        return;
    case 2: arm_xfer(op); return;
    case 3:
        if (op & 0x10) sim_fatal("undefined ARM (media) %08x at %08x", op, C.r[15] - 4);
        arm_xfer(op); return;
    case 4: arm_block(op); return;
    case 5: {
        s32 off = (s32)(op << 8) >> 6;
        if (op & (1u << 24)) C.r[14] = C.r[15];
        C.r[15] = C.r[15] + 4 + (u32)off;
        return; }
    case 6: sim_fatal("coprocessor load/store %08x at %08x", op, C.r[15] - 4);
    case 7:
        if (op & (1u << 24)) { sim_swi(op & 0xFFFFFF, false); return; }
        if (op & 0x10) {                         // MRC / MCR
            u32 cp = (op >> 8) & 15, rd = (op >> 12) & 15;
            if (cp != 15) sim_fatal("coprocessor %u op %08x at %08x", cp, op, C.r[15] - 4);
            u32 crn = (op >> 16) & 15, crm = op & 15, op1 = (op >> 21) & 7, op2 = (op >> 5) & 7;
            if (op & (1u << 20)) {
                u32 v = cp15_read(crn, crm, op1, op2);
                if (rd == 15) { C.n = v >> 31; C.z = (v >> 30) & 1; C.c = (v >> 29) & 1; C.v = (v >> 28) & 1; }
                else C.r[rd] = v;
            } else cp15_write(crn, crm, op1, op2, RA(rd));
            return;
        }
        sim_fatal("CDP %08x at %08x", op, C.r[15] - 4);
    }
}

// ---------------------------------------------------------------- Thumb
static void thumb_exec(u16 op)
{
    // C.r[15] = insn + 2 here; PC reads as insn + 4
    #define TPC (C.r[15] + 2)
    switch (op >> 11) {
    case 0x00: case 0x01: case 0x02: {           // LSL/LSR/ASR imm
        u32 rd = op & 7, v = C.r[(op >> 3) & 7], amt = (op >> 6) & 31, r;
        switch (op >> 11) {
        case 0: if (amt) { C.c = (v >> (32 - amt)) & 1; r = v << amt; } else r = v; break;
        case 1: if (!amt) amt = 32; C.c = (v >> (amt - 1)) & 1; r = amt == 32 ? 0 : v >> amt; break;
        default: if (!amt) amt = 32; C.c = ((s32)v >> (amt - 1 > 31 ? 31 : amt - 1)) & 1; r = (u32)((s32)v >> (amt > 31 ? 31 : amt)); break;
        }
        C.r[rd] = r; nz(r); return; }
    case 0x03: {                                  // ADD/SUB reg/imm3
        u32 rd = op & 7, a = C.r[(op >> 3) & 7], b = (op & 0x400) ? (op >> 6) & 7 : C.r[(op >> 6) & 7];
        C.r[rd] = (op & 0x200) ? sub_f(a, b, 1, true) : add_f(a, b, 0, true);
        return; }
    case 0x04: { u32 r = op & 0xFF; C.r[(op >> 8) & 7] = r; nz(r); return; }
    case 0x05: sub_f(C.r[(op >> 8) & 7], op & 0xFF, 1, true); return;
    case 0x06: { u32 d = (op >> 8) & 7; C.r[d] = add_f(C.r[d], op & 0xFF, 0, true); return; }
    case 0x07: { u32 d = (op >> 8) & 7; C.r[d] = sub_f(C.r[d], op & 0xFF, 1, true); return; }
    case 0x08:
        if (!(op & 0x400)) {                      // ALU
            u32 rd = op & 7, rs = (op >> 3) & 7, a = C.r[rd], b = C.r[rs], r;
            switch ((op >> 6) & 15) {
            case 0x0: r = a & b; nz(r); C.r[rd] = r; return;
            case 0x1: r = a ^ b; nz(r); C.r[rd] = r; return;
            case 0x2: b &= 0xFF; if (b) { if (b < 32) { C.c = (a >> (32 - b)) & 1; r = a << b; } else { C.c = b == 32 ? a & 1 : 0; r = 0; } } else r = a; nz(r); C.r[rd] = r; return;
            case 0x3: b &= 0xFF; if (b) { if (b < 32) { C.c = (a >> (b - 1)) & 1; r = a >> b; } else { C.c = b == 32 ? a >> 31 : 0; r = 0; } } else r = a; nz(r); C.r[rd] = r; return;
            case 0x4: b &= 0xFF; if (b) { if (b < 32) { C.c = ((s32)a >> (b - 1)) & 1; r = (u32)((s32)a >> b); } else { C.c = a >> 31; r = (u32)((s32)a >> 31); } } else r = a; nz(r); C.r[rd] = r; return;
            case 0x5: C.r[rd] = add_f(a, b, C.c, true); return;
            case 0x6: C.r[rd] = sub_f(a, b, C.c, true); return;
            case 0x7: b &= 0xFF; if (b) { b &= 31; if (b) { C.c = (a >> (b - 1)) & 1; r = ror32(a, b); } else { C.c = a >> 31; r = a; } } else r = a; nz(r); C.r[rd] = r; return;
            case 0x8: nz(a & b); return;
            case 0x9: C.r[rd] = sub_f(0, b, 1, true); return;
            case 0xA: sub_f(a, b, 1, true); return;
            case 0xB: add_f(a, b, 0, true); return;
            case 0xC: r = a | b; nz(r); C.r[rd] = r; return;
            case 0xD: r = a * b; nz(r); C.r[rd] = r; return;
            case 0xE: r = a & ~b; nz(r); C.r[rd] = r; return;
            default:  r = ~b; nz(r); C.r[rd] = r; return;
            }
        } else {                                  // hi register ops / BX / BLX
            u32 rd = (op & 7) | ((op >> 4) & 8), rs = (op >> 3) & 15;
            u32 b = rs == 15 ? TPC : C.r[rs];
            switch ((op >> 8) & 3) {
            case 0: { u32 a = rd == 15 ? TPC : C.r[rd], r = a + b; if (rd == 15) C.r[15] = r & ~1u; else C.r[rd] = r; return; }
            case 1: sub_f(rd == 15 ? TPC : C.r[rd], b, 1, true); return;
            case 2: if (rd == 15) C.r[15] = b & ~1u; else C.r[rd] = b; return;
            default:
                if (op & 0x80) { u32 ret = C.r[15] | 1; set_pc_interwork(b); C.r[14] = ret; }
                else set_pc_interwork(b);
                return;
            }
        }
    case 0x09: { u32 a = (TPC & ~3u) + (op & 0xFF) * 4; C.r[(op >> 8) & 7] = mem_r32(a); return; }
    case 0x0A: case 0x0B: {                       // load/store register offset
        u32 rd = op & 7, a = C.r[(op >> 3) & 7] + C.r[(op >> 6) & 7];
        switch ((op >> 9) & 7) {
        case 0: mem_w32(a & ~3u, C.r[rd]); return;
        case 1: mem_w16(a & ~1u, (u16)C.r[rd]); return;
        case 2: mem_w8(a, (u8)C.r[rd]); return;
        case 3: C.r[rd] = (u32)(s32)(s8)mem_r8(a); return;
        case 4: C.r[rd] = ror32(mem_r32(a & ~3u), (a & 3) * 8); return;
        case 5: C.r[rd] = mem_r16(a & ~1u); return;
        case 6: C.r[rd] = mem_r8(a); return;
        default: C.r[rd] = (u32)(s32)(s16)mem_r16(a & ~1u); return;
        }
    }
    case 0x0C: { u32 a = C.r[(op >> 3) & 7] + ((op >> 6) & 31) * 4; mem_w32(a & ~3u, C.r[op & 7]); return; }
    case 0x0D: { u32 a = C.r[(op >> 3) & 7] + ((op >> 6) & 31) * 4; C.r[op & 7] = ror32(mem_r32(a & ~3u), (a & 3) * 8); return; }
    case 0x0E: { u32 a = C.r[(op >> 3) & 7] + ((op >> 6) & 31); mem_w8(a, (u8)C.r[op & 7]); return; }
    case 0x0F: { u32 a = C.r[(op >> 3) & 7] + ((op >> 6) & 31); C.r[op & 7] = mem_r8(a); return; }
    case 0x10: { u32 a = C.r[(op >> 3) & 7] + ((op >> 6) & 31) * 2; mem_w16(a & ~1u, (u16)C.r[op & 7]); return; }
    case 0x11: { u32 a = C.r[(op >> 3) & 7] + ((op >> 6) & 31) * 2; C.r[op & 7] = mem_r16(a & ~1u); return; }
    case 0x12: { u32 a = C.r[13] + (op & 0xFF) * 4; mem_w32(a & ~3u, C.r[(op >> 8) & 7]); return; }
    case 0x13: { u32 a = C.r[13] + (op & 0xFF) * 4; C.r[(op >> 8) & 7] = ror32(mem_r32(a & ~3u), (a & 3) * 8); return; }
    case 0x14: C.r[(op >> 8) & 7] = (TPC & ~3u) + (op & 0xFF) * 4; return;
    case 0x15: C.r[(op >> 8) & 7] = C.r[13] + (op & 0xFF) * 4; return;
    case 0x16: case 0x17:
        if ((op & 0xFF00) == 0xB000) { u32 o = (op & 0x7F) * 4; C.r[13] += (op & 0x80) ? -o : o; return; }
        if ((op & 0xF600) == 0xB400) {            // PUSH / POP
            u32 list = op & 0xFF;
            if (!(op & 0x800)) {
                u32 n = (u32)__builtin_popcount(list) + ((op >> 8) & 1);
                u32 a = C.r[13] - 4 * n;
                C.r[13] = a;
                for (int r = 0; r < 8; r++) if (list & (1u << r)) { mem_w32(a, C.r[r]); a += 4; }
                if (op & 0x100) mem_w32(a, C.r[14]);
            } else {
                u32 a = C.r[13];
                for (int r = 0; r < 8; r++) if (list & (1u << r)) { C.r[r] = mem_r32(a); a += 4; }
                if (op & 0x100) { u32 v = mem_r32(a); a += 4; C.r[13] = a; set_pc_interwork(v); }
                else C.r[13] = a;
            }
            return;
        }
        if ((op & 0xFF00) == 0xBE00) sim_fatal("Thumb BKPT at %08x", C.r[15] - 2);
        sim_fatal("undefined Thumb %04x at %08x", op, C.r[15] - 2);
    case 0x18: case 0x19: {                       // STMIA / LDMIA
        u32 rb = (op >> 8) & 7, list = op & 0xFF, a = C.r[rb];
        if (!list) sim_fatal("Thumb LDM/STM empty list at %08x", C.r[15] - 2);
        if (op & 0x800) {
            for (int r = 0; r < 8; r++) if (list & (1u << r)) { C.r[r] = mem_r32(a & ~3u); a += 4; }
            if (!(list & (1u << rb))) C.r[rb] = a;
        } else {
            for (int r = 0; r < 8; r++) if (list & (1u << r)) { mem_w32(a & ~3u, C.r[r]); a += 4; }
            C.r[rb] = a;
        }
        return; }
    case 0x1A: case 0x1B: {
        u32 cc = (op >> 8) & 15;
        if (cc == 0xF) { sim_swi(op & 0xFF, true); return; }
        if (cc == 0xE) sim_fatal("undefined Thumb %04x at %08x", op, C.r[15] - 2);
        if (cond_ok(cc)) C.r[15] = TPC + (u32)((s32)(s8)(op & 0xFF) * 2);
        return; }
    case 0x1C: C.r[15] = TPC + (u32)(((s32)(op << 21)) >> 20); return;
    case 0x1D: {                                  // BLX suffix
        u32 t = (C.r[14] + (op & 0x7FF) * 2) & ~3u;
        C.r[14] = C.r[15] | 1;
        C.r[15] = t; C.cpsr &= ~0x20u;
        return; }
    case 0x1E: C.r[14] = TPC + (u32)(((s32)(op << 21)) >> 9); return;   // BL prefix
    default: {                                    // 0x1F: BL suffix
        u32 t = C.r[14] + (op & 0x7FF) * 2;
        C.r[14] = C.r[15] | 1;
        C.r[15] = t & ~1u;
        return; }
    }
    #undef TPC
}

// ---------------------------------------------------------------- run
void cpu_step(void)
{
    u32 pc = C.r[15];
    if (C.cpsr & 0x20) {
        u16 op = mem_fetch16(pc);
        C.r[15] = pc + 2;
        thumb_exec(op);
    } else {
        u32 op = mem_fetch32(pc);
        C.r[15] = pc + 4;
        arm_exec(op);
    }
    C.icount++;
}
