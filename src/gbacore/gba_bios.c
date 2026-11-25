// OpenDSi GBA core: HLE BIOS. Clean-room code. No BIOS dump is used.
// Function behavior from the public GBATEK "BIOS Functions" chapter.
#include <math.h>
#include <string.h>
#include "gba.h"

#if defined(ARM9) && defined(__NDS__)
#pragma GCC optimize("O3", "no-tree-loop-distribute-patterns")  // hot: BIOS calls (CpuSet, LZ77, Div)
#endif

// IRQ entry at 0x18. Hand-assembled ARM (GBATEK describes the behavior):
//   stmfd sp!,{r0-r3,r12,lr}; mov r0,#0x04000000; add lr,pc,#0
//   ldr pc,[r0,#-4]            ; user handler pointer at 0x03FFFFFC
//   ldmfd sp!,{r0-r3,r12,lr}; subs pc,lr,#4
static const u32 irq_stub[] = {
    0xE92D500F, 0xE3A00301, 0xE28FE000, 0xE510F004, 0xE8BD500F, 0xE25EF004,
};

void gba_bios_init(gba_t *g)
{
    memset(g->bios, 0, GBA_BIOS_SIZE);
    memcpy(&g->bios[0x18], irq_stub, sizeof(irq_stub));
}

#define BIOS_IF(g) (*(u16 *)&(g)->iwram[0x7FF8])

// ------------------------------------------------------------- helpers ---
static void cpu_set(gba_t *g, u32 src, u32 dst, u32 ctl, bool fast)
{
    u32 count = ctl & 0x1FFFFF;
    bool fill = ctl & (1 << 24);
    bool word = fast || (ctl & (1 << 26));
    if (fast) count = (count + 7) & ~7u;
    if (word) {
        src &= ~3u; dst &= ~3u;
        u32 v = gba_read32(g, src);
        for (u32 i = 0; i < count; i++) {
            if (!fill) v = gba_read32(g, src + 4 * i);
            gba_write32(g, dst + 4 * i, v);
        }
    } else {
        src &= ~1u; dst &= ~1u;
        u16 v = gba_read16(g, src);
        for (u32 i = 0; i < count; i++) {
            if (!fill) v = gba_read16(g, src + 2 * i);
            gba_write16(g, dst + 2 * i, v);
        }
    }
    GBA_CYC(g, count * 2);
}

// Output writer: WRAM gets bytes, VRAM needs 16-bit units.
typedef struct { gba_t *g; u32 dst; bool vram; u16 hold; int have; } out_t;
static void out_byte(out_t *o, u8 b)
{
    if (!o->vram) { gba_write8(o->g, o->dst++, b); return; }
    if (!o->have) { o->hold = b; o->have = 1; return; }
    gba_write16(o->g, o->dst, (u16)(o->hold | (b << 8)));
    o->dst += 2;
    o->have = 0;
}

static void lz77(gba_t *g, u32 src, u32 dst, bool vram)
{
    u32 hdr = gba_read32(g, src);
    u32 size = hdr >> 8, done = 0;
    src += 4;
    out_t o = { g, dst, vram, 0, 0 };
    // Keep a copy of output for back-references (VRAM writes are 16-bit).
    // GBA LZ77: displacement <= 4096, so a 4 KB ring is enough (was 256 KB
    // of static memory); it lives in the shared GBA scratch buffer.
    u8 *win = g->scratch;
    while (done < size) {
        u8 flags = gba_read8(g, src++);
        for (int i = 0; i < 8 && done < size; i++, flags <<= 1) {
            if (flags & 0x80) {
                u8 b1 = gba_read8(g, src++), b2 = gba_read8(g, src++);
                u32 len = (b1 >> 4) + 3, disp = (((b1 & 15) << 8) | b2) + 1;
                for (u32 k = 0; k < len && done < size; k++, done++) {
                    u8 v = win[(done - disp) & 0xFFF];
                    win[done & 0xFFF] = v;
                    out_byte(&o, v);
                }
            } else {
                u8 v = gba_read8(g, src++);
                win[done & 0xFFF] = v;
                out_byte(&o, v);
                done++;
            }
        }
    }
    GBA_CYC(g, size * 3);
}

static void rle(gba_t *g, u32 src, u32 dst, bool vram)
{
    u32 hdr = gba_read32(g, src);
    u32 size = hdr >> 8, done = 0;
    src += 4;
    out_t o = { g, dst, vram, 0, 0 };
    while (done < size) {
        u8 f = gba_read8(g, src++);
        if (f & 0x80) {
            u32 len = (f & 0x7F) + 3;
            u8 v = gba_read8(g, src++);
            for (u32 k = 0; k < len && done < size; k++, done++) out_byte(&o, v);
        } else {
            u32 len = (f & 0x7F) + 1;
            for (u32 k = 0; k < len && done < size; k++, done++) out_byte(&o, gba_read8(g, src++));
        }
    }
}

static void huff(gba_t *g, u32 src, u32 dst)
{
    u32 hdr = gba_read32(g, src);
    int bits = hdr & 15;
    u32 size = hdr >> 8;
    u32 tree = src + 4;
    u32 tree_size = (gba_read8(g, tree) + 1) * 2;
    u32 data = tree + tree_size;
    u32 out = 0, outbits = 0, written = 0;
    u32 node = tree + 1;
    while (written < size) {
        u32 word = gba_read32(g, data);
        data += 4;
        for (int b = 31; b >= 0 && written < size; b--) {
            u8 nv = gba_read8(g, node);
            u32 child = (node & ~1u) + ((nv & 0x3F) + 1) * 2;
            bool right = (word >> b) & 1;
            bool leaf = right ? (nv & 0x40) : (nv & 0x80);
            node = child + right;
            if (leaf) {
                out |= (u32)gba_read8(g, node) << outbits;
                outbits += bits;
                node = tree + 1;
                if (outbits == 32) {
                    gba_write32(g, dst, out);
                    dst += 4; written += 4; out = 0; outbits = 0;
                }
            }
        }
    }
}

static void bit_unpack(gba_t *g, u32 src, u32 dst, u32 info)
{
    u32 len = gba_read16(g, info);
    int sw = gba_read8(g, info + 2), dw = gba_read8(g, info + 3);
    u32 off = gba_read32(g, info + 4);
    bool zero_too = off >> 31;
    off &= 0x7FFFFFFF;
    u32 out = 0; int outbits = 0;
    for (u32 i = 0; i < len; i++) {
        u8 b = gba_read8(g, src + i);
        for (int k = 0; k < 8; k += sw) {
            u32 v = (b >> k) & ((1u << sw) - 1);
            if (v || zero_too) v += off;
            out |= v << outbits;
            outbits += dw;
            if (outbits >= 32) {
                gba_write32(g, dst, out);
                dst += 4; out = 0; outbits = 0;
            }
        }
    }
}

static inline s16 fx_sin(u32 theta) { return (s16)lround(sin(theta * 2.0 * M_PI / 65536.0) * 16384.0); }
static inline s16 fx_cos(u32 theta) { return (s16)lround(cos(theta * 2.0 * M_PI / 65536.0) * 16384.0); }

// ---------------------------------------------------------------- main ---
bool gba_hle_swi(gba_t *g, u32 n)
{
    u32 *r = g->r;
    switch (n) {
    case 0x01: {                                            // RegisterRamReset
        u32 f = r[0];
        if (f & 0x01) memset(g->ewram, 0, GBA_EWRAM_SIZE);
        if (f & 0x02) memset(g->iwram, 0, GBA_IWRAM_SIZE - 0x200);
        if (f & 0x04) memset(g->pal, 0, sizeof(g->pal));
        if (f & 0x08) memset(g->vram, 0, GBA_VRAM_SIZE);
        if (f & 0x10) memset(g->oam, 0, sizeof(g->oam));
        return true;
    }
    case 0x02: case 0x03:                                   // Halt, Stop
        g->halted = true;
        return true;
    case 0x04: case 0x05: {                                 // IntrWait, VBlankIntrWait
        if (n == 0x05) { r[0] = 1; r[1] = 1; }
        u16 flags = r[1] & 0x3FFF;
        if (!g->intrwait_active) {
            g->intrwait_active = true;
            IO16(g, 0x208) = 1;                             // BIOS sets IME
            if (r[0]) BIOS_IF(g) &= ~flags;
            g->halted = true;
            return true;
        }
        if (BIOS_IF(g) & flags) {
            BIOS_IF(g) &= ~flags;
            g->intrwait_active = false;
            return true;
        }
        g->halted = true;
        return true;
    }
    case 0x06: case 0x07: {                                 // Div, DivArm
        s32 num = (s32)(n == 6 ? r[0] : r[1]), den = (s32)(n == 6 ? r[1] : r[0]);
        if (den == 0) { r[0] = num < 0 ? (u32)-1 : 1; r[1] = (u32)num; r[3] = 1; return true; }
        s32 q = num / den, m = num % den;
        r[0] = (u32)q; r[1] = (u32)m; r[3] = (u32)(q < 0 ? -q : q);
        GBA_CYC(g, 40);
        return true;
    }
    case 0x08:                                              // Sqrt
        r[0] = (u32)sqrt((double)r[0]);
        return true;
    case 0x09: {                                            // ArcTan (1.14 in, 0..0xFFFF out)
        double t = atan((s16)r[0] / 16384.0);
        r[0] = (u32)((s32)lround(t * 65536.0 / (2 * M_PI)) & 0xFFFF);
        return true;
    }
    case 0x0A: {                                            // ArcTan2
        double t = atan2((double)(s16)r[1], (double)(s16)r[0]);
        if (t < 0) t += 2 * M_PI;
        r[0] = (u32)lround(t * 65536.0 / (2 * M_PI)) & 0xFFFF;
        return true;
    }
    case 0x0B: cpu_set(g, r[0], r[1], r[2], false); return true;
    case 0x0C: cpu_set(g, r[0], r[1], r[2], true); return true;
    case 0x0D: r[0] = 0xBAAE187F; return true;              // GetBiosChecksum
    case 0x0E: {                                            // BgAffineSet
        u32 s = r[0], d = r[1];
        for (u32 i = 0; i < r[2]; i++, s += 20, d += 16) {
            s32 ox = (s32)gba_read32(g, s), oy = (s32)gba_read32(g, s + 4);
            s16 dx = (s16)gba_read16(g, s + 8), dy = (s16)gba_read16(g, s + 10);
            s16 sx = (s16)gba_read16(g, s + 12), sy = (s16)gba_read16(g, s + 14);
            u16 th = gba_read16(g, s + 16) & 0xFF00;
            s32 c = fx_cos(th), sn = fx_sin(th);
            s16 pa = (s16)((sx * c) >> 14), pb = (s16)(-(sx * sn) >> 14);
            s16 pc = (s16)((sy * sn) >> 14), pd = (s16)((sy * c) >> 14);
            gba_write16(g, d, pa); gba_write16(g, d + 2, pb);
            gba_write16(g, d + 4, pc); gba_write16(g, d + 6, pd);
            gba_write32(g, d + 8, (u32)(ox - (pa * dx + pb * dy)));
            gba_write32(g, d + 12, (u32)(oy - (pc * dx + pd * dy)));
        }
        return true;
    }
    case 0x0F: {                                            // ObjAffineSet
        u32 s = r[0], d = r[1], stride = r[3];
        for (u32 i = 0; i < r[2]; i++, s += 8) {
            s16 sx = (s16)gba_read16(g, s), sy = (s16)gba_read16(g, s + 2);
            u16 th = gba_read16(g, s + 4) & 0xFF00;
            s32 c = fx_cos(th), sn = fx_sin(th);
            gba_write16(g, d, (u16)((sx * c) >> 14)); d += stride;
            gba_write16(g, d, (u16)(-(sx * sn) >> 14)); d += stride;
            gba_write16(g, d, (u16)((sy * sn) >> 14)); d += stride;
            gba_write16(g, d, (u16)((sy * c) >> 14)); d += stride;
        }
        return true;
    }
    case 0x10: bit_unpack(g, r[0], r[1], r[2]); return true;
    case 0x11: lz77(g, r[0], r[1], false); return true;
    case 0x12: lz77(g, r[0], r[1], true); return true;
    case 0x13: huff(g, r[0], r[1]); return true;
    case 0x14: rle(g, r[0], r[1], false); return true;
    case 0x15: rle(g, r[0], r[1], true); return true;
    case 0x19: return true;                                 // SoundBias: no audio yet
    case 0x1F: {                                            // MidiKey2Freq
        u32 freq = gba_read32(g, r[0] + 4);
        double e = (180.0 - (double)r[1] - (double)r[2] / 256.0) / 12.0;
        r[0] = (u32)((double)freq / pow(2.0, e));
        return true;
    }
    default:
        return false;
    }
}
