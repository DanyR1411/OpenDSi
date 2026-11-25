// OpenDSi GBA core: frame renderer for diagnostics. Clean-room code.
// Renders one full frame from the current VRAM/PAL/OAM/I-O state (no
// per-scanline effects). Modes 0-5, text + affine BGs, normal + affine OBJ,
// priorities, BLDY brightness fades. No windows, no alpha blend yet.
#include <string.h>
#include "gba.h"

#define W 240
#define H 160

static inline u16 pal16(const gba_t *g, u32 i) { return g->pal[i * 2] | g->pal[i * 2 + 1] << 8; }

static void put(u16 *line, u8 *prio, int x, u16 c, int p)
{
    if (x < 0 || x >= W) return;
    if (p <= prio[x]) { line[x] = c; prio[x] = (u8)p; }
}

// Text BG pixel. Returns false if transparent.
static bool text_px(const gba_t *g, int bg, int x, int y, u16 *out)
{
    u16 cnt = IO16(g, 0x08 + 2 * bg);
    int hofs = IO16(g, 0x10 + 4 * bg) & 0x1FF, vofs = IO16(g, 0x12 + 4 * bg) & 0x1FF;
    u32 cbase = ((cnt >> 2) & 3) * 0x4000, sbase = ((cnt >> 8) & 31) * 0x800;
    bool c256 = cnt & 0x80;
    int size = cnt >> 14;
    int wpx = (size & 1) ? 512 : 256, hpx = (size & 2) ? 512 : 256;
    int px = (x + hofs) & (wpx - 1), py = (y + vofs) & (hpx - 1);
    int sb = 0;
    if (px >= 256) { sb += 1; px -= 256; }
    if (py >= 256) { sb += (wpx == 512) ? 2 : 1; py -= 256; }
    u32 se_addr = sbase + sb * 0x800 + ((py >> 3) * 32 + (px >> 3)) * 2;
    if (se_addr + 1 >= sizeof(g->vram)) return false;
    u16 se = g->vram[se_addr] | g->vram[se_addr + 1] << 8;
    int tile = se & 0x3FF, tx = px & 7, ty = py & 7;
    if (se & 0x400) tx = 7 - tx;
    if (se & 0x800) ty = 7 - ty;
    u32 ci;
    if (c256) {
        u32 a = cbase + tile * 64 + ty * 8 + tx;
        if (a >= 0x10000) return false;
        ci = g->vram[a];
        if (!ci) return false;
        *out = pal16(g, ci);
    } else {
        u32 a = cbase + tile * 32 + ty * 4 + tx / 2;
        if (a >= 0x10000) return false;
        ci = (g->vram[a] >> ((tx & 1) * 4)) & 15;
        if (!ci) return false;
        *out = pal16(g, (se >> 12) * 16 + ci);
    }
    return true;
}

static bool affine_px(const gba_t *g, int bg, int x, int y, u16 *out)
{
    u16 cnt = IO16(g, 0x08 + 2 * bg);
    int o = bg == 2 ? 0x20 : 0x30;
    s16 pa = (s16)IO16(g, o), pb = (s16)IO16(g, o + 2), pc = (s16)IO16(g, o + 4), pd = (s16)IO16(g, o + 6);
    s32 rx = (s32)((*(u32 *)&g->io[o + 8]) << 4) >> 4, ry = (s32)((*(u32 *)&g->io[o + 12]) << 4) >> 4;
    int size = 128 << (cnt >> 14);
    s32 tx = (rx + pa * x + pb * y) >> 8, ty = (ry + pc * x + pd * y) >> 8;
    if (cnt & 0x2000) { tx &= size - 1; ty &= size - 1; }
    else if (tx < 0 || ty < 0 || tx >= size || ty >= size) return false;
    u32 cbase = ((cnt >> 2) & 3) * 0x4000, sbase = ((cnt >> 8) & 31) * 0x800;
    u8 tile = g->vram[sbase + (ty >> 3) * (size >> 3) + (tx >> 3)];
    u8 ci = g->vram[(cbase + tile * 64 + (ty & 7) * 8 + (tx & 7)) & 0xFFFF];
    if (!ci) return false;
    *out = pal16(g, ci);
    return true;
}

static const int obj_w[3][4] = { {8,16,32,64}, {16,32,32,64}, {8,8,16,32} };
static const int obj_h[3][4] = { {8,16,32,64}, {8,8,16,32}, {16,32,32,64} };

static void draw_objs(const gba_t *g, int y, u16 *line, u8 *prio)
{
    u16 dc = IO16(g, 0);
    bool map1d = dc & 0x40;
    u32 obase = (dc & 7) >= 3 ? 0x14000 : 0x10000;
    for (int i = 127; i >= 0; i--) {
        u16 a0 = g->oam[i * 8] | g->oam[i * 8 + 1] << 8;
        u16 a1 = g->oam[i * 8 + 2] | g->oam[i * 8 + 3] << 8;
        u16 a2 = g->oam[i * 8 + 4] | g->oam[i * 8 + 5] << 8;
        bool aff = a0 & 0x100, dbl = aff && (a0 & 0x200);
        if (!aff && (a0 & 0x200)) continue;                 // hidden
        int shape = a0 >> 14, sz = a1 >> 14;
        if (shape == 3) continue;
        int w = obj_w[shape][sz], h = obj_h[shape][sz];
        int bw = dbl ? 2 * w : w, bh = dbl ? 2 * h : h;
        int oy = a0 & 0xFF; if (oy >= 160) oy -= 256;
        int ox = a1 & 0x1FF; if (ox >= 240) ox -= 512;
        if (y < oy || y >= oy + bh) continue;
        bool c256 = a0 & 0x2000;
        int tile = a2 & 0x3FF, pr = (a2 >> 10) & 3, pb = a2 >> 12;
        s16 pa = 256, pbm = 0, pc = 0, pd = 256;
        if (aff) {
            int grp = (a1 >> 9) & 31;
            pa = (s16)(g->oam[grp * 32 + 6] | g->oam[grp * 32 + 7] << 8);
            pbm = (s16)(g->oam[grp * 32 + 14] | g->oam[grp * 32 + 15] << 8);
            pc = (s16)(g->oam[grp * 32 + 22] | g->oam[grp * 32 + 23] << 8);
            pd = (s16)(g->oam[grp * 32 + 30] | g->oam[grp * 32 + 31] << 8);
        }
        for (int bx = 0; bx < bw; bx++) {
            int sx, sy;
            if (aff) {
                int cx = bx - bw / 2, cy = (y - oy) - bh / 2;
                sx = ((pa * cx + pbm * cy) >> 8) + w / 2;
                sy = ((pc * cx + pd * cy) >> 8) + h / 2;
                if (sx < 0 || sy < 0 || sx >= w || sy >= h) continue;
            } else {
                sx = bx; sy = y - oy;
                if (a1 & 0x1000) sx = w - 1 - sx;
                if (a1 & 0x2000) sy = h - 1 - sy;
            }
            int t = c256 ? tile + ((sy >> 3) * (map1d ? w / 4 : 32)) + (sx >> 3) * 2
                         : tile + ((sy >> 3) * (map1d ? w / 8 : 32)) + (sx >> 3);
            u32 addr = obase + (t & 0x3FF) * 32;
            u32 ci;
            if (c256) ci = g->vram[(addr + (sy & 7) * 8 + (sx & 7)) % sizeof(g->vram)];
            else ci = (g->vram[(addr + (sy & 7) * 4 + (sx & 7) / 2) % sizeof(g->vram)] >> ((sx & 1) * 4)) & 15;
            if (!ci) continue;
            u16 c = c256 ? pal16(g, 256 + ci) : pal16(g, 256 + pb * 16 + ci);
            put(line, prio, ox + bx, c, pr * 2);            // OBJ wins ties with BG
        }
    }
}

void gba_render(const gba_t *g, u16 *fb)
{
    u16 dc = IO16(g, 0);
    int mode = dc & 7;
    if (dc & 0x80) {                                        // forced blank: white
        for (int i = 0; i < W * H; i++) fb[i] = 0x7FFF;
        return;
    }
    for (int y = 0; y < H; y++) {
        u16 *line = fb + y * W;
        u8 prio[W];
        u16 back = pal16(g, 0);
        for (int x = 0; x < W; x++) { line[x] = back; prio[x] = 0xFF; }
        for (int bg = 3; bg >= 0; bg--) {
            if (!(dc & (0x100 << bg))) continue;
            int p = (IO16(g, 0x08 + 2 * bg) & 3) * 2 + 1;
            for (int x = 0; x < W; x++) {
                u16 c;
                bool ok = false;
                if (mode == 0 || (mode == 1 && bg < 2)) ok = text_px(g, bg, x, y, &c);
                else if ((mode == 1 && bg == 2) || (mode == 2 && bg >= 2)) ok = affine_px(g, bg, x, y, &c);
                else if (mode == 3 && bg == 2) { u32 a = (y * W + x) * 2; c = g->vram[a] | g->vram[a + 1] << 8; ok = true; }
                else if (mode == 4 && bg == 2) { u32 a = ((dc & 0x10) ? 0xA000 : 0) + y * W + x; u8 i = g->vram[a]; c = pal16(g, i); ok = i != 0; }
                else if (mode == 5 && bg == 2 && x < 160 && y < 128) { u32 a = ((dc & 0x10) ? 0xA000 : 0) + (y * 160 + x) * 2; c = g->vram[a] | g->vram[a + 1] << 8; ok = true; }
                if (ok) put(line, prio, x, c, p);
            }
        }
        if (dc & 0x1000) draw_objs(g, y, line, prio);
        // Brightness fade (BLDCNT effect 2 = lighten, 3 = darken). Approximation:
        // applied to all pixels, not only to the 1st-target layers.
        u16 bc = IO16(g, 0x50);
        int eff = (bc >> 6) & 3, ey = IO16(g, 0x54) & 31;
        if (ey > 16) ey = 16;
        if ((eff == 2 || eff == 3) && ey) {
            for (int x = 0; x < W; x++) {
                u16 c = line[x];
                int r = c & 31, gg = (c >> 5) & 31, b = (c >> 10) & 31;
                if (eff == 2) { r += (31 - r) * ey / 16; gg += (31 - gg) * ey / 16; b += (31 - b) * ey / 16; }
                else { r -= r * ey / 16; gg -= gg * ey / 16; b -= b * ey / 16; }
                line[x] = (u16)(r | gg << 5 | b << 10);
            }
        }
    }
}
