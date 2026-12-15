// OpenDSi home screen: white, airy, cyan accents (logo colors), a light Frutiger Aero touch.
// Top: logo (animates in once at boot, with its jingle), version, SD use, Wi-Fi, button hints.
// Bottom: NDS / GBA / SD card tiles and a Settings pill; cyan highlight ring.
// Both screens: 16-bit bitmaps. Top is double buffered (VRAM A / B) while it animates.
#include <nds.h>
#include <string.h>
#include <stdio.h>
#include <sys/statvfs.h>
#include "ui.h"
#include "ui_gfx.h"
#include "net.h"
#include "crash.h"
#include "../../common/odsi_shared.h"

#define RGB(r, g, b) ((u16)((r) | ((g) << 5) | ((b) << 10) | 0x8000))
#define C_TEXT  RGB(7, 7, 8)       // logo charcoal #3C3C3C
#define C_SOFT  RGB(13, 15, 17)
#define C_CYAN  RGB(6, 22, 27)     // logo cyan #33B1D8
#define C_WHITE RGB(31, 31, 31)

static u16 bg_top[256 * 192], bg_bot[256 * 192];
static int page;                    // top: the page being drawn (0: VRAM A, 1: VRAM B)
static int bg3_top, bg3_bot;

static inline u16 blend(u16 d, u16 s, u32 a)   // a 0..31
{
    if (a >= 31) return s;
    u32 ia = 31 - a;
    u32 r = ((s & 31) * a + (d & 31) * ia) / 31;
    u32 g = (((s >> 5) & 31) * a + ((d >> 5) & 31) * ia) / 31;
    u32 b = (((s >> 10) & 31) * a + ((d >> 10) & 31) * ia) / 31;
    return (u16)(r | g << 5 | b << 10 | 0x8000);
}

static void draw_img(u16 *fb, const ui_img_t *im, int x0, int y0, u32 ga)
{
    if (!ga) return;
    for (int y = 0; y < im->h; y++) {
        int yy = y0 + y;
        if (yy < 0 || yy >= 192) continue;
        const u16 *c = im->c + y * im->w;
        const u8 *a = im->a + y * im->w;
        u16 *d = fb + yy * 256;
        for (int x = 0; x < im->w; x++) {
            int xx = x0 + x;
            if ((unsigned)xx >= 256 || !a[x]) continue;
            d[xx] = blend(d[xx], c[x], a[x] * ga / 31);
        }
    }
}

static void draw_tint(u16 *fb, const ui_img_t *im, int x0, int y0, u16 col, u32 ga)   // alpha mask, one color
{
    for (int y = 0; y < im->h; y++) {
        int yy = y0 + y;
        if (yy < 0 || yy >= 192) continue;
        for (int x = 0; x < im->w; x++) {
            int xx = x0 + x; u32 a = im->a[y * im->w + x];
            if ((unsigned)xx < 256 && a) fb[yy * 256 + xx] = blend(fb[yy * 256 + xx], col, a * ga / 31);
        }
    }
}

static int text_w(const ui_font_t *f, const char *s)
{
    int w = 0;
    for (; *s; s++) if (*s >= 32 && *s < 127) w += f->g[*s - 32].adv;
    return w;
}

static int draw_text(u16 *fb, const ui_font_t *f, int x, int y, const char *s, u16 col, u32 ga)
{
    for (; *s; s++) {
        if (*s < 32 || *s >= 127) continue;
        const ui_glyph_t *g = &f->g[*s - 32];
        const u8 *d = f->d + g->off;
        for (int j = 0; j < g->h; j++) {
            int yy = y + g->y + j;
            if (yy < 0 || yy >= 192) continue;
            for (int i = 0; i < g->w; i++) {
                int xx = x + g->x + i; u32 a = d[j * g->w + i];
                if ((unsigned)xx < 256 && a) fb[yy * 256 + xx] = blend(fb[yy * 256 + xx], col, a * ga / 31);
            }
        }
        x += g->adv;
    }
    return x;
}

// Rounded rectangle, 1-pixel antialiased edge. ring > 0: only a border that wide.
static void rrect(u16 *fb, int x0, int y0, int w, int h, int r, int ring, u16 col, u32 ga)
{
    for (int y = 0; y < h; y++) {
        int yy = y0 + y;
        if (yy < 0 || yy >= 192) continue;
        for (int x = 0; x < w; x++) {
            int xx = x0 + x;
            if ((unsigned)xx >= 256) continue;
            int cx = x < r ? r - x : x >= w - r ? x - (w - r - 1) : 0;
            int cy = y < r ? r - y : y >= h - r ? y - (h - r - 1) : 0;
            int d2 = cx * cx + cy * cy;            // squared distance from the corner circle center
            int out16 = 0;                         // outside coverage: 0 inside .. 16 outside
            if (cx && cy) {
                int rr = r * r, ro = (r + 1) * (r + 1);
                if (d2 >= ro) continue;
                if (d2 > rr) out16 = (d2 - rr) * 16 / (ro - rr);
            }
            u32 a = ga * (16 - out16) / 16;
            if (ring) {
                int e = x < y ? x : y;             // distance to the nearest edge (straight parts)
                if (w - 1 - x < e) e = w - 1 - x;
                if (h - 1 - y < e) e = h - 1 - y;
                if (cx && cy) { int dd = r - (int)__builtin_sqrtf((float)d2); if (dd < e) e = dd; }
                if (e >= ring) continue;
            }
            fb[yy * 256 + xx] = blend(fb[yy * 256 + xx], col, a);
        }
    }
}

// Airy background: white to pale aqua, soft light bubbles, a gentle wave band.
static void make_bg(u16 *b, int bottom)
{
    static const struct { s16 x, y, r; u8 a; } bub[] = {
        { 30, 40, 26, 3 }, { 228, 30, 34, 2 }, { 210, 150, 22, 3 }, { 52, 162, 30, 2 }, { 140, 96, 60, 1 },
    };
    for (int y = 0; y < 192; y++) {
        int t = bottom ? 192 + y : y;              // the two screens continue one gradient
        u16 c = RGB(31 - t * 3 / 384, 31 - t / 384, 31);
        for (int x = 0; x < 256; x++) b[y * 256 + x] = c;
    }
    for (unsigned k = 0; k < sizeof(bub) / sizeof(bub[0]); k++) {
        int bx = bottom ? 256 - bub[k].x : bub[k].x, by = bub[k].y, r = bub[k].r;
        for (int y = by - r; y < by + r; y++) for (int x = bx - r; x < bx + r; x++) {
            if ((unsigned)x >= 256 || (unsigned)y >= 192) continue;
            int d2 = (x - bx) * (x - bx) + (y - by) * (y - by);
            if (d2 >= r * r) continue;
            u32 a = bub[k].a * (r * r - d2) / (r * r) + 1;            // soft center
            b[y * 256 + x] = blend(b[y * 256 + x], RGB(20, 28, 31), a);
        }
    }
    for (int x = 0; x < 256; x++) {                // wave band (an aero ribbon)
        int s = (int)(10.0f * __builtin_sinf(x * 0.025f + (bottom ? 2.0f : 0.0f)));
        int y0 = (bottom ? 176 : 170) + s;
        for (int y = y0; y < y0 + 26 && y < 192; y++)
            if (y >= 0) b[y * 256 + x] = blend(b[y * 256 + x], RGB(18, 27, 31), (u32)(5 - (y - y0) / 6));
    }
}

static u16 *top_fb(int p) { return (u16 *)(p ? 0x06020000 : 0x06000000); }

// --------------------------------------------------------------- top ----
static char sd_txt[32] = "SD";
static bool sd_known;
static void sd_measure(void)
{
    struct statvfs v;
    if (statvfs("/", &v) == 0 && v.f_blocks) {
        u64 tot = (u64)v.f_blocks * v.f_frsize, fre = (u64)v.f_bfree * v.f_frsize, used = tot - fre;
        u32 ut = (u32)(used / 104857600u), tt = (u32)(tot / 104857600u);   // 0.1 GiB
        snprintf(sd_txt, sizeof(sd_txt), "%lu.%lu / %lu.%lu GB", (unsigned long)(ut / 10), (unsigned long)(ut % 10),
                 (unsigned long)(tt / 10), (unsigned long)(tt % 10));
    } else snprintf(sd_txt, sizeof(sd_txt), "No SD card");
    sd_known = true;
}

static void draw_hint(u16 *fb, int x, int y, const char *key, const char *what, u32 ga)
{
    int kw = text_w(&ui_font_s, key) + 8; if (kw < 14) kw = 14;
    rrect(fb, x, y, kw, 14, 7, 0, C_CYAN, ga);
    draw_text(fb, &ui_font_s, x + (kw - text_w(&ui_font_s, key)) / 2, y + 0, key, C_WHITE, ga);
    draw_text(fb, &ui_font_s, x + kw + 3, y, what, C_SOFT, ga);
}

static void draw_status(u16 *fb, u32 ga)   // the four corners
{
    char v[24];
    snprintf(v, sizeof(v), "v%s", ODSI_VERSION);
    draw_text(fb, &ui_font_s, 8, 5, v, C_SOFT, ga);
    int w = text_w(&ui_font_s, sd_txt);
    draw_tint(fb, &ui_sdg, 256 - 8 - w - 13, 7, C_CYAN, ga);
    draw_text(fb, &ui_font_s, 256 - 8 - w, 5, sd_txt, C_SOFT, ga);
    rrect(fb, 6, 172, 18, 16, 8, 0, net_linked() ? C_CYAN : RGB(20, 22, 24), ga);
    draw_img(fb, &ui_wifi, 8, 173, ga);
    char s[40];
    snprintf(s, sizeof(s), "%.36s", net_status());
    int n = (int)strlen(s);
    while (n > 1 && text_w(&ui_font_s, s) > 112) { s[--n] = 0; if (n > 1) { s[n - 1] = '.'; } }   // fit before the hints
    draw_text(fb, &ui_font_s, 28, 171, s, C_SOFT, ga);
    draw_hint(fb, 148, 173, "A", "Open", ga);
    draw_hint(fb, 201, 173, "Y", "Tools", ga);
}

#define LOGO_X ((256 - 216) / 2)
#define LOGO_Y 50

static inline int ease_out(int t, int n, int from)   // cubic ease-out from 'from' to 0 over n frames
{
    if (t <= 0) return from;
    if (t >= n) return 0;
    int u = n - t;                                    // remaining
    return from * u * u * u / (n * n * n);
}
static inline u32 ramp(int t, int t0, int n) { return t <= t0 ? 0 : t >= t0 + n ? 31 : (u32)(31 * (t - t0) / n); }

// One intro frame (f: 0..INTRO_END) into the hidden page.
#define INTRO_END 84
static void top_frame(u16 *fb, int f)
{
    memcpy(fb, bg_top, sizeof(bg_top));
    const ui_img_t *L[4] = { &ui_logo_feather, &ui_logo_open, &ui_logo_dsi, &ui_logo_spark };
    // speed streak: a light ribbon sweeps across the baseline
    if (f < 22) {
        int hx = -40 + f * 16;
        for (int x = hx - 70; x < hx; x++) {
            if ((unsigned)x >= 256) continue;
            u32 a = (u32)(x - (hx - 70)) * 14 / 70;
            for (int y = LOGO_Y + 60; y < LOGO_Y + 63; y++) fb[y * 256 + x] = blend(fb[y * 256 + x], C_CYAN, a);
        }
    }
    // feathers ride in on the wind; "Open" and "DSi" meet; the spark pops last
    draw_img(fb, L[0], LOGO_X + ui_logo_off[0][0] - ease_out(f, 26, 110), LOGO_Y + ui_logo_off[0][1] + ease_out(f, 26, 6), ramp(f, 0, 14));
    draw_img(fb, L[1], LOGO_X + ui_logo_off[1][0] - ease_out(f - 8, 22, 34), LOGO_Y + ui_logo_off[1][1], ramp(f, 8, 12));
    int ox = f < 14 ? 40 : f < 30 ? ease_out(f - 14, 16, 40) - (f > 26 ? (30 - f) : 0) : 0;   // tiny settle
    draw_img(fb, L[2], LOGO_X + ui_logo_off[2][0] + ox, LOGO_Y + ui_logo_off[2][1], ramp(f, 14, 10));
    draw_img(fb, L[3], LOGO_X + ui_logo_off[3][0], LOGO_Y + ui_logo_off[3][1] + ease_out(f - 32, 10, -6), ramp(f, 32, 6));
    if (f >= 34 && f < 54) {                          // the spark's light ring
        int r = 4 + (f - 34) * 2, cx = LOGO_X + 202, cy = LOGO_Y + 12;
        u32 a = (u32)(54 - f) * 12 / 20;
        for (int k = 0; k < 64; k++) {
            float an = k * 0.0982f;
            int x = cx + (int)(r * __builtin_cosf(an)), y = cy + (int)(r * __builtin_sinf(an));
            if ((unsigned)x < 256 && (unsigned)y < 192) fb[y * 256 + x] = blend(fb[y * 256 + x], C_CYAN, a);
        }
    }
    draw_status(fb, ramp(f, 52, 28));
}

static void top_flip(void)
{
    bgSetMapBase(bg3_top, page ? 8 : 0);
    page ^= 1;
}

// ------------------------------------------------------------ bottom ----
static const char *const tile_name[3] = { "NDS", "GBA", "SD Card" };
static const ui_img_t *const tile_img[3] = { &ui_icon_nds, &ui_icon_gba, &ui_icon_sd };
#define TILE_Y 34
static int tile_x(int i) { return 10 + i * 82; }
#define SET_X 88
#define SET_Y 150
#define SET_W 80
#define SET_H 26

static void bot_draw(u16 *fb, int sel)
{
    memcpy(fb, bg_bot, sizeof(bg_bot));
    for (int i = 0; i < 3; i++) {
        int x = tile_x(i);
        if (i == sel) {                               // cyan ring with a soft glow
            rrect(fb, x - 1, TILE_Y - 1, 74, 74, 20, 5, RGB(16, 27, 31), 10);
            rrect(fb, x + 1, TILE_Y + 1, 70, 70, 18, 2, C_CYAN, 31);
        }
        draw_img(fb, tile_img[i], x, TILE_Y, 31);
        draw_text(fb, &ui_font_m, x + 36 - text_w(&ui_font_m, tile_name[i]) / 2, TILE_Y + 74, tile_name[i], i == sel ? C_CYAN : C_TEXT, 31);
    }
    rrect(fb, SET_X, SET_Y + 2, SET_W, SET_H, 13, 0, RGB(20, 26, 29), 8);          // shadow
    rrect(fb, SET_X, SET_Y, SET_W, SET_H, 13, 0, C_WHITE, 31);
    rrect(fb, SET_X, SET_Y, SET_W, SET_H / 2, 13, 0, RGB(28, 31, 31), 20);          // gloss
    rrect(fb, SET_X, SET_Y, SET_W, SET_H, 13, sel == 3 ? 2 : 1, sel == 3 ? C_CYAN : RGB(24, 28, 30), 31);
    draw_tint(fb, &ui_gear, SET_X + 9, SET_Y + 5, sel == 3 ? C_CYAN : C_TEXT, 31);
    draw_text(fb, &ui_font_s, SET_X + 29, SET_Y + 3, "Settings", sel == 3 ? C_CYAN : C_TEXT, 31);
}

static u16 bot_buf[256 * 192];
static void bot_show(int sel)                       // draw in RAM, copy in vblank (no half frame)
{
    bot_draw(bot_buf, sel);
    DC_FlushRange(bot_buf, sizeof(bot_buf));
    swiWaitForVBlank();
    dmaCopyWords(3, bot_buf, (void *)0x06200000, sizeof(bot_buf));
}

static int touch_hit(void)
{
    touchPosition t; touchRead(&t);
    for (int i = 0; i < 3; i++) if (t.px >= tile_x(i) && t.px < tile_x(i) + 72 && t.py >= TILE_Y && t.py < TILE_Y + 92) return i;
    if (t.px >= SET_X && t.px < SET_X + SET_W && t.py >= SET_Y && t.py < SET_Y + SET_H) return 3;
    return -1;
}

// ---------------------------------------------------------------- main ----
static void jingle(void)
{
    odsi_mbox_t *m = ODSI_MBOX;
    m->snd_src[0] = (u32)(uintptr_t)ui_jingle;
    m->snd_words = ui_jingle_len / 4;
    m->snd_timer = 0x10000u - 16756991u / ui_jingle_rate;
    m->snd_vol[0] = 110;
    m->snd_pan[0] = 64;
    DC_FlushRange(m, sizeof(*m));
    fifoSendValue32(ODSI_FIFO, ODSI_CMD_JINGLE);
}

static void frame_wait(void)
{
    cothread_yield_irq(IRQ_VBLANK);   // the Wi-Fi thread runs meanwhile
    crash_poll();
    net_poll();
}

int ui_home(bool intro)
{
    static bool made;
    if (!made) { make_bg(bg_top, 0); make_bg(bg_bot, 1); made = true; }
    videoSetMode(MODE_5_2D);
    videoSetModeSub(MODE_5_2D);
    vramSetBankA(VRAM_A_MAIN_BG_0x06000000);
    vramSetBankB(VRAM_B_MAIN_BG_0x06020000);
    vramSetBankC(VRAM_C_SUB_BG_0x06200000);
    bg3_top = bgInit(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    bg3_bot = bgInitSub(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    int sel = 0;
    page = 1;
    if (intro) {
        setBrightness(2, 16);                          // bottom: white until the UI fades in
        top_frame(top_fb(0), 0); bgSetMapBase(bg3_top, 0);
        bot_draw((u16 *)0x06200000, sel);
        jingle();
        for (int f = 1; f <= INTRO_END; f++) {
            top_frame(top_fb(page), f);
            frame_wait();
            top_flip();
            if (f >= 52) setBrightness(2, f >= 80 ? 0 : 16 - (f - 52) * 16 / 28);
            scanKeys();
            if (keysDown() & (KEY_A | KEY_B | KEY_START | KEY_TOUCH)) break;   // skip
        }
        setBrightness(2, 0);
    }
    if (!sd_known) sd_measure();
    top_frame(top_fb(0), INTRO_END); top_frame(top_fb(1), INTRO_END);
    bgSetMapBase(bg3_top, 0); page = 1;
    bot_show(sel);
    u32 tick = 0;
    for (;;) {
        frame_wait();
        scanKeys();
        u32 k = keysDown();
        int nsel = sel;
        if (k & KEY_LEFT) nsel = sel == 3 ? 0 : (sel + 2) % 3;
        if (k & KEY_RIGHT) nsel = sel == 3 ? 2 : (sel + 1) % 3;
        if (k & KEY_DOWN) nsel = 3;
        if (k & KEY_UP && sel == 3) nsel = 1;
        if (k & KEY_TOUCH) { int h = touch_hit(); if (h >= 0) { if (h == sel) return h; nsel = h; } }
        if (k & KEY_A) return sel;
        if (k & KEY_START) return UI_SETTINGS;
        if (k & KEY_Y) return UI_TOOLS;
        if (nsel != sel) { sel = nsel; bot_show(sel); }
        if (++tick % 30 == 0) {                        // Wi-Fi status: redraw the bottom-left strip in place
            static u16 strip[256 * 192];               // drawn off screen, then the strip is copied (no flicker)
            u16 *fb = top_fb(0);
            memcpy(strip, bg_top, sizeof(strip));
            draw_status(strip, 31);
            for (int y = 168; y < 192; y++) memcpy(fb + y * 256, strip + y * 256, 146 * 2);
        }
    }
}
