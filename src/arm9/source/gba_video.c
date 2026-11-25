// OpenDSi: GBA picture on the DS 2D engine (top screen). Clean-room code.
//
// The DS engine A is a superset of the GBA picture unit: same tile and map
// formats, palette layout, OAM format, and the same register offsets for BG
// control, scroll, affine, windows, mosaic and blending. So tile modes 0-2
// need no software rendering: once per frame the frontend copies the changed
// 1 KB VRAM blocks (dirty bits set by the core), the palette, the OAM, and
// translates the registers. Bitmap modes 3-5 use the software renderer into
// a DS bitmap BG.
//
// The 240x160 picture is centered on the 256x192 screen: BG scroll -8/-16,
// sprite positions +8/+16, window edges and affine reference points moved
// the same way. If the game uses no windows, window 0 masks the border.
// Limits: register state per frame (no per-scanline effects yet).
#include <nds.h>
#include <string.h>

#include "../../gbacore/gba.h"
#include "gba_video.h"
#include "telemetry.h"

void gba_render(const gba_t *g, u16 *fb, int stride, u16 or_mask);   // gba_ppu.c (software)

#define DX 8
#define DY 16

static bool bitmap_shown;               // last frame used the bitmap fallback
static void vcount_irq(void);

void gbav_start(gba_t *g)
{
    vramSetBankA(VRAM_A_MAIN_BG_0x06000000);
    vramSetBankB(VRAM_B_MAIN_SPRITE_0x06400000);
    vramSetBankD(VRAM_D_MAIN_BG_0x06020000);
    g->vram_dirty[0] = g->vram_dirty[1] = g->vram_dirty[2] = ~0u;
    u16 *oam = (u16 *)0x07000000;
    for (int i = 0; i < 128; i++) oam[i * 4] = 0x0200;      // all sprites hidden
    REG_DISPCNT = DISPLAY_SCREEN_OFF;
    bitmap_shown = false;
    REG_DISPSTAT = (u16)((REG_DISPSTAT & 0x003F) | ((160 + DY) << 8));
    irqSet(IRQ_VCOUNT, vcount_irq);
    irqEnable(IRQ_VCOUNT);
}

static void copy_vram(gba_t *g)
{
    for (int w = 0; w < 3; w++) {
        u32 m = g->vram_dirty[w];
        g->vram_dirty[w] = 0;
        while (m) {
            int b = __builtin_ctz(m);
            m &= m - 1;
            u32 blk = (u32)w * 32 + (u32)b;                   // 1 KB block 0..95
            const u32 *s = (const u32 *)(g->vram + blk * 1024);
            u32 *d = blk < 64 ? (u32 *)(0x06000000 + blk * 1024)          // BG
                              : (u32 *)(0x06400000 + (blk - 64) * 1024);  // OBJ
            for (int i = 0; i < 256; i += 4) {
                d[i] = s[i]; d[i + 1] = s[i + 1]; d[i + 2] = s[i + 2]; d[i + 3] = s[i + 3];
            }
        }
    }
}

static void copy_oam(const gba_t *g)
{
    const u16 *s = (const u16 *)g->oam;
    u16 *d = (u16 *)0x07000000;
    for (int i = 0; i < 128; i++, s += 4, d += 4) {
        u16 a0 = s[0], a1 = s[1];
        if ((a0 & 0x0C00) == 0x0C00) a0 = 0x0200;             // GBA "prohibited" mode: hide (DS: bitmap OBJ)
        a0 = (u16)((a0 & 0xFF00) | ((a0 + DY) & 0xFF));
        a1 = (u16)((a1 & 0xFE00) | ((a1 + DX) & 0x1FF));
        d[0] = a0; d[1] = a1; d[2] = s[2]; d[3] = s[3];      // d[3]: affine parameter
    }
}

static inline u16 io16(const gba_t *g, u32 o) { return *(const u16 *)&g->io[o]; }
static inline s32 io28(const gba_t *g, u32 o) { return (s32)(*(const u32 *)&g->io[o] << 4) >> 4; }

// GBA window edges: X2 > 240 or X1 > X2 means X2 = 240 (Y: 160). Then moved
// into the centered area; an empty window stays empty (0, 0).
static u16 win_edge(u16 v, u32 lim, u32 d)
{
    u32 a = v >> 8, b = v & 0xFF;
    if (b > lim || a > b) b = lim;
    if (a >= b) return 0;
    return (u16)((a + d) << 8 | (b + d));
}
static u16 win_h(u16 v) { return win_edge(v, 240, DX); }
static u16 win_v(u16 v) { return win_edge(v, 160, DY); }

// Black bars above and below the picture (lines 0-15 and 176-191): master
// brightness to black from line 176, normal again at line 16 (VCount IRQ).
static u32 vcount_n, vcount_bad;
static void vcount_irq(void)
{
    vcount_n++;
    u16 line = REG_VCOUNT;
    if (line != 16 && line != 176) vcount_bad++;
    if (line < 96) {
        REG_MASTER_BRIGHT = 0;
        REG_DISPSTAT = (u16)((REG_DISPSTAT & 0x003F) | ((160 + DY) << 8));
    } else {
        REG_MASTER_BRIGHT = (u16)((2 << 14) | 16);            // brightness down, full: black
        REG_DISPSTAT = (u16)((REG_DISPSTAT & 0x003F) | (DY << 8));
    }
}

void gbav_stop(void)
{
    irqDisable(IRQ_VCOUNT);
#ifdef ODSI_DEV
    TRAPLOG("GBA_BORDER", "vcount_irqs=%lu off_line=%lu", (unsigned long)vcount_n, (unsigned long)vcount_bad);
#endif
    vcount_n = vcount_bad = 0;
    irqClear(IRQ_VCOUNT);
    REG_MASTER_BRIGHT = 0;
}

// Bitmap modes 3-5: software renderer into a 16-bit bitmap BG (bank D).
static void present_bitmap(gba_t *g)
{
    u16 *fb = (u16 *)0x06020000;
    if (!bitmap_shown) {
        for (int i = 0; i < 256 * 192; i++) fb[i] = 0x8000;
        bitmap_shown = true;
    }
    gba_render(g, fb + DY * 256 + DX, 256, 0x8000);
    REG_BG3CNT = BG_BMP16_256x256 | BG_BMP_BASE(8);
    REG_BG3PA = 256; REG_BG3PB = 0; REG_BG3PC = 0; REG_BG3PD = 256;
    REG_BG3X = 0; REG_BG3Y = 0;
    REG_BLDCNT = 0;
    REG_DISPCNT = MODE_5_2D | DISPLAY_BG3_ACTIVE;
}

void gbav_present(gba_t *g)
{
    u16 dc = io16(g, 0);
    u32 mode = dc & 7;
    copy_vram(g);                                             // also in bitmap modes (sprites)
    if (mode >= 3) { present_bitmap(g); return; }
    bitmap_shown = false;
    {                                                         // palette: CPU copy (DMA cannot read DTCM)
        const u32 *ps = (const u32 *)g->pal;
        vu32 *pd = (vu32 *)0x05000000;
        for (int i = 0; i < 256; i++) pd[i] = ps[i];
    }
    copy_oam(g);
    for (int i = 0; i < 4; i++) {
        (&REG_BG0CNT)[i] = io16(g, 0x08 + 2 * i) & 0xFFCF;    // GBA bits 4-5 unused (DS: char base high)
        if (mode == 0 || (mode == 1 && i < 2)) {
            vu16 *ofs = (vu16 *)(0x04000010 + 4 * i);
            ofs[0] = (u16)((io16(g, 0x10 + 4 * i) - DX) & 0x1FF);
            ofs[1] = (u16)((io16(g, 0x12 + 4 * i) - DY) & 0x1FF);
        }
    }
    for (int bg = 2; bg <= 3; bg++) {                         // affine BGs
        u32 o = bg == 2 ? 0x20 : 0x30;
        s16 pa = (s16)io16(g, o), pb = (s16)io16(g, o + 2), pc = (s16)io16(g, o + 4), pd = (s16)io16(g, o + 6);
        vu16 *p = (vu16 *)(0x04000000 + o);
        p[0] = (u16)pa; p[1] = (u16)pb; p[2] = (u16)pc; p[3] = (u16)pd;
        *(vs32 *)(0x04000000 + o + 8) = io28(g, o + 8) - DX * pa - DY * pb;
        *(vs32 *)(0x04000000 + o + 12) = io28(g, o + 12) - DX * pc - DY * pd;
    }
    u32 ds = (1u << 16)                                       // display mode: BG/OBJ
           | (dc & 0x0080)                                    // forced blank
           | (dc & 0xFF00)                                    // BG/OBJ/window enables
           | ((dc & 0x0040) ? (1u << 4) : 0)                  // OBJ 1D mapping
           | ((dc & 0x0020) ? (1u << 23) : 0);                // OBJ during HBlank
    if (mode == 1) { ds |= 2; ds &= ~(1u << 11); }            // GBA BG2 affine, no BG3
    else if (mode == 2) { ds |= 2; ds &= ~(3u << 8); }        // GBA BG2+3 affine, no BG0/1
    if (dc & 0xE000) {                                        // the game's windows, moved
        REG_WIN0H = win_h(io16(g, 0x40)); REG_WIN1H = win_h(io16(g, 0x42));
        REG_WIN0V = win_v(io16(g, 0x44)); REG_WIN1V = win_v(io16(g, 0x46));
        REG_WININ = io16(g, 0x48); REG_WINOUT = io16(g, 0x4A);
    } else {                                                  // border mask: window 0 = GBA area
        REG_WIN0H = (u16)(DX << 8 | (240 + DX));
        REG_WIN0V = (u16)(DY << 8 | (160 + DY));
        REG_WININ = 0x003F;
        REG_WINOUT = 0;
        ds |= 1u << 13;
    }
    REG_MOSAIC = io16(g, 0x4C);
    REG_BLDCNT = io16(g, 0x50);
    REG_BLDALPHA = io16(g, 0x52);
    REG_BLDY = io16(g, 0x54);
    REG_DISPCNT = ds;
}

#ifdef ODSI_DEV
#include <stdio.h>
// Screenshot of the top screen as the LCD shows it: display capture of
// engine A into VRAM bank D (LCDC), then a 24-bit BMP on SD.
bool gbav_shot(const char *path)
{
    vramSetBankD(VRAM_D_LCD);
    REG_DISPCAPCNT = (1u << 31) | (3u << 20) | (3u << 16);   // enable, 256x192, bank D, source A = 2D
    for (int i = 0; i < 3 && (REG_DISPCAPCNT & (1u << 31)); i++) swiWaitForVBlank();
    while (REG_DISPCAPCNT & (1u << 31)) swiWaitForVBlank();
    const u16 *px = (const u16 *)0x06860000;
    FILE *f = fopen(path, "wb");
    bool ok = false;
    if (f) {
        static const u8 hdr[54] = { 'B', 'M', 0x36, 0x40, 0x02, 0, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0,
                                    0, 1, 0, 0, 192, 0, 0, 0, 1, 0, 24, 0, 0, 0, 0, 0, 0, 0x40, 0x02, 0 };
        fwrite(hdr, 1, sizeof(hdr), f);
        static u8 row[256 * 3];
        for (int y = 191; y >= 0; y--) {
            for (int x = 0; x < 256; x++) {
                u16 c = px[y * 256 + x];
                row[x * 3 + 0] = (u8)(((c >> 10) & 31) << 3);
                row[x * 3 + 1] = (u8)(((c >> 5) & 31) << 3);
                row[x * 3 + 2] = (u8)((c & 31) << 3);
            }
            fwrite(row, 1, sizeof(row), f);
        }
        ok = !ferror(f);
        fclose(f);
    }
    vramSetBankD(VRAM_D_MAIN_BG_0x06020000);
    return ok;
}
#endif
