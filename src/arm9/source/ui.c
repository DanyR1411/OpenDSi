// OpenDSi UI: white, airy, cyan accents (logo colors), a light Frutiger Aero touch.
// Home: logo (animates in once at boot, with its jingle), corners (version, SD use, Wi-Fi,
// button hints); bottom: NDS / GBA / SD card tiles and a Settings pill.
// Browser: star tab (3 recent games, then favorites) and A-Z tabs (L / R), sorted list.
// Settings: rows with value bars. Highlights fade between items.
// Both screens: 16-bit bitmaps. Top: two pages (VRAM A / B). Bottom: drawn in RAM, copied in VBlank.
#include <nds.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include "ui.h"
#include "ui_gfx.h"
#include "net.h"
#include "crash.h"
#include "telemetry.h"
#include "clock.h"
#include "../../common/odsi_shared.h"

#define RGB(r, g, b) ((u16)((r) | ((g) << 5) | ((b) << 10) | 0x8000))
#define C_TEXT  RGB(7, 7, 8)       // logo charcoal #3C3C3C
#define C_SOFT  RGB(13, 15, 17)
#define C_GRAY  RGB(20, 22, 24)
#define C_CYAN  RGB(6, 22, 27)     // logo cyan #33B1D8
#define C_GLOW  RGB(16, 27, 31)
#define C_WHITE RGB(31, 31, 31)
#define FADE 4                     // highlight fade, frames

bool (*ui_poll_hook)(void);
static u16 bg_top[256 * 192], bg_bot[256 * 192], bot_buf[256 * 192];
static int page, bg3_top, bg3_bot;
static bool bot_dirty;

// ------------------------------------------------------------ drawing ----
// x / 31 without a divide (the ARM9 has none): exact for x = 0..961 (31 * 31).
static inline u32 d31(u32 x) { return (x * 1058) >> 15; }
static inline u16 blend(u16 d, u16 s, u32 a)   // a 0..31
{
    if (a >= 31) return s;
    if (!a) return d;
    u32 ia = 31 - a;
    u32 r = d31((s & 31) * a + (d & 31) * ia);
    u32 g = d31(((s >> 5) & 31) * a + ((d >> 5) & 31) * ia);
    u32 b = d31(((s >> 10) & 31) * a + ((d >> 10) & 31) * ia);
    return (u16)(r | g << 5 | b << 10 | 0x8000);
}

// Image with a vertical offset and an alpha per column (dy / ca: NULL = 0 / 31).
__attribute__((target("arm"))) static void draw_img_c(u16 *fb, const ui_img_t *im, int x0, int y0, u32 ga, const s8 *dy, const u8 *ca)
{
    if (!ga) return;
    for (int x = 0; x < im->w; x++) {
        int xx = x0 + x;
        u32 a0 = ca ? ga * ca[x] / 31 : ga;
        if ((unsigned)xx >= 256 || !a0) continue;
        int oy = y0 + (dy ? dy[x] : 0);
        for (int y = 0; y < im->h; y++) {
            int yy = oy + y; u32 a = im->a[y * im->w + x];
            if ((unsigned)yy < 192 && a) fb[yy * 256 + xx] = blend(fb[yy * 256 + xx], im->c[y * im->w + x], d31(a * a0));
        }
    }
}
static void draw_img(u16 *fb, const ui_img_t *im, int x0, int y0, u32 ga) { draw_img_c(fb, im, x0, y0, ga, NULL, NULL); }

__attribute__((target("arm"))) static void draw_tint(u16 *fb, const ui_img_t *im, int x0, int y0, u16 col, u32 ga)   // alpha mask, one color
{
    for (int y = 0; y < im->h; y++) {
        int yy = y0 + y;
        if ((unsigned)yy >= 192) continue;
        for (int x = 0; x < im->w; x++) {
            int xx = x0 + x; u32 a = im->a[y * im->w + x];
            if ((unsigned)xx < 256 && a) fb[yy * 256 + xx] = blend(fb[yy * 256 + xx], col, d31(a * ga));
        }
    }
}

static int text_w(const ui_font_t *f, const char *s)
{
    int w = 0;
    for (; *s; s++) if (*s >= 32 && *s < 127) w += f->g[*s - 32].adv;
    return w;
}
// The y that puts the capital letters (H) in the middle of a box (descenders ignored).
static int cap_y(const ui_font_t *f, int box_y, int box_h)
{
    const ui_glyph_t *h = &f->g['H' - 32];
    return box_y + (box_h - h->h + 1) / 2 - h->y;
}

__attribute__((target("arm"))) static int draw_text(u16 *fb, const ui_font_t *f, int x, int y, const char *s, u16 col, u32 ga)
{
    for (; *s; s++) {
        if (*s < 32 || *s >= 127) continue;
        const ui_glyph_t *g = &f->g[*s - 32];
        const u8 *d = f->d + g->off;
        for (int j = 0; j < g->h; j++) {
            int yy = y + g->y + j;
            if ((unsigned)yy >= 192) continue;
            for (int i = 0; i < g->w; i++) {
                int xx = x + g->x + i; u32 a = d[j * g->w + i];
                if ((unsigned)xx < 256 && a) fb[yy * 256 + xx] = blend(fb[yy * 256 + xx], col, d31(a * ga));
            }
        }
        x += g->adv;
    }
    return x;
}
// One character, its ink centered in a box (both axes).
static void draw_char_c(u16 *fb, const ui_font_t *f, int bx, int by, int bw, int bh, char c, u16 col, u32 ga)
{
    const ui_glyph_t *g = &f->g[c - 32];
    char s[2] = { c, 0 };
    draw_text(fb, f, bx + (bw - g->w + 1) / 2 - g->x, by + (bh - g->h + 1) / 2 - g->y, s, col, ga);
}
// Text cut to max_w pixels, "..." at the end.
static void fit(const ui_font_t *f, char *s, int max_w)
{
    if (text_w(f, s) <= max_w) return;
    int dots = text_w(f, "...");
    int n = (int)strlen(s);
    while (n > 0) {
        s[--n] = 0;
        if (text_w(f, s) + dots <= max_w) break;
    }
    strcat(s, "...");
}

// Rounded rectangle, 1-pixel antialiased edge. ring > 0: only a border that wide.
__attribute__((target("arm"))) static void rrect(u16 *fb, int x0, int y0, int w, int h, int r, int ring, u16 col, u32 ga)
{
    if (!ga) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    for (int y = 0; y < h; y++) {
        int yy = y0 + y;
        if ((unsigned)yy >= 192) continue;
        for (int x = 0; x < w; x++) {
            int xx = x0 + x;
            if ((unsigned)xx >= 256) continue;
            int cx = x < r ? r - x : x >= w - r ? x - (w - r - 1) : 0;
            int cy = y < r ? r - y : y >= h - r ? y - (h - r - 1) : 0;
            int d2 = cx * cx + cy * cy, out16 = 0;
            if (cx && cy) {
                int rr = r * r, ro = (r + 1) * (r + 1);
                if (d2 >= ro) continue;
                if (ring) { int ri = r - ring - 1; if (ri > 0 && d2 < ri * ri) continue; }   // inside the ring
                if (d2 > rr) out16 = (d2 - rr) * 16 / (ro - rr);
            }
            u32 a = ga * (16 - out16) / 16;
            if (ring) {
                int e = x < y ? x : y;
                if (w - 1 - x < e) e = w - 1 - x;
                if (h - 1 - y < e) e = h - 1 - y;
                if (cx && cy) { int dd = r - (int)__builtin_sqrtf((float)d2); if (dd < e) e = dd; }
                if (e >= ring) continue;
            }
            fb[yy * 256 + xx] = blend(fb[yy * 256 + xx], col, a);
        }
    }
}
static void glow_ring(u16 *fb, int x, int y, int w, int h, int r, u32 a)   // the cyan highlight
{
    if (!a) return;
    rrect(fb, x - 2, y - 2, w + 4, h + 4, r + 2, 4, C_GLOW, a / 3);
    rrect(fb, x, y, w, h, r, 2, C_CYAN, a);
}
static void key_cap(u16 *fb, int x, int y, char k, bool gray, u32 ga)   // a round (A) or a pill [L]
{
    bool lr = k == 'L' || k == 'R';
    int w = lr ? 14 : 13;
    rrect(fb, x, y, w, 13, lr ? 4 : 7, 0, gray ? C_GRAY : C_CYAN, ga);
    draw_char_c(fb, &ui_font_xs, x, y, w, 13, k, C_WHITE, ga);
}

// Airy background: white to pale aqua, soft light bubbles, a gentle wave band.
static void make_bg(u16 *b, int bottom)
{
    static const struct { s16 x, y, r; u8 a; } bub[] = {
        { 30, 40, 26, 3 }, { 228, 30, 34, 2 }, { 210, 150, 22, 3 }, { 52, 162, 30, 2 }, { 140, 96, 60, 1 },
    };
    for (int y = 0; y < 192; y++) {
        int t = bottom ? 192 + y : y;
        u16 c = RGB(31 - t * 3 / 384, 31 - t / 384, 31);
        for (int x = 0; x < 256; x++) b[y * 256 + x] = c;
    }
    for (unsigned k = 0; k < sizeof(bub) / sizeof(bub[0]); k++) {
        int bx = bottom ? 256 - bub[k].x : bub[k].x, by = bub[k].y, r = bub[k].r;
        for (int y = by - r; y < by + r; y++) for (int x = bx - r; x < bx + r; x++) {
            if ((unsigned)x >= 256 || (unsigned)y >= 192) continue;
            int d2 = (x - bx) * (x - bx) + (y - by) * (y - by);
            if (d2 >= r * r) continue;
            b[y * 256 + x] = blend(b[y * 256 + x], RGB(20, 28, 31), bub[k].a * (r * r - d2) / (r * r) + 1);
        }
    }
    for (int x = 0; x < 256; x++) {
        int s = (int)(10.0f * __builtin_sinf(x * 0.025f + (bottom ? 2.0f : 0.0f)));
        int y0 = (bottom ? 176 : 170) + s;
        for (int y = y0; y < y0 + 26 && y < 192; y++)
            if (y >= 0) b[y * 256 + x] = blend(b[y * 256 + x], RGB(18, 27, 31), (u32)(5 - (y - y0) / 6));
    }
}

static u16 *top_fb(int p) { return (u16 *)(p ? 0x06020000 : 0x06000000); }
static void top_flip(void) { bgSetMapBase(bg3_top, page ? 8 : 0); page ^= 1; }

// ------------------------------------------------------- frame / input ----
static bool polled;
static void frame_wait(void)
{
    cothread_yield_irq(IRQ_VBLANK);   // the Wi-Fi (and SD size) threads run meanwhile
    if (bot_dirty) {                   // bottom: the whole frame in VBlank (no half frame)
        dmaCopyWords(3, bot_buf, (void *)0x06200000, sizeof(bot_buf));
        bot_dirty = false;
    }
    crash_poll();
    net_poll();
    if (ui_poll_hook && ui_poll_hook()) polled = true;
}
static void bot_present(void) { DC_FlushRange(bot_buf, sizeof(bot_buf)); bot_dirty = true; }

// ------------------------------------------------------------ SD size ----
static char sd_txt[32] = "Calculating...";
static volatile bool sd_new;
static int sd_thread(void *arg)
{
    (void)arg;
    struct statvfs v;
    char t[32];
    if (statvfs("/", &v) == 0 && v.f_blocks) {
        u64 tot = (u64)v.f_blocks * v.f_frsize, fre = (u64)v.f_bfree * v.f_frsize;
        u32 ut = (u32)((tot - fre) / 104857600u), tt = (u32)(tot / 104857600u);   // 0.1 GiB
        snprintf(t, sizeof(t), "%lu.%lu / %lu.%lu GB", (unsigned long)(ut / 10), (unsigned long)(ut % 10),
                 (unsigned long)(tt / 10), (unsigned long)(tt % 10));
    } else snprintf(t, sizeof(t), "No SD card");
    strcpy(sd_txt, t);
    sd_new = true;
    return 0;
}

// ------------------------------------------------------------ battery ----
static u8 batt;                      // mailbox hw.batt: bit 6 read, bits 0-3 level, bit 7 charging
static u32 batt_tick;
static bool batt_poll(void)          // every 2 s: ask the ARM7, read the last answer; true: changed
{
    if (batt_tick++ % 120) return false;
    odsi_mbox_t *m = ODSI_MBOX;
    DC_InvalidateRange((void *)&m->hw, 32);
    u8 b = m->hw.batt, old = batt;
    if (b & 0x40) batt = b;
    fifoSendValue32(ODSI_FIFO, ODSI_CMD_HW_GET);
    return batt != old;
}
static void draw_batt(u16 *fb, int x, int y, u32 ga)   // 22 x 11 body, a cap, 4 bars
{
    int lv = batt & 15, bars = !(batt & 0x40) ? 4 : lv >= 15 ? 4 : lv >= 7 ? 3 : lv >= 3 ? 2 : 1;
    bool low = (batt & 0x40) && lv <= 1 && !(batt & 0x80);
    u16 c = low ? RGB(29, 9, 6) : (batt & 0x80) ? RGB(8, 24, 10) : C_CYAN;
    rrect(fb, x, y, 22, 11, 3, 1, C_SOFT, ga);
    rrect(fb, x + 22, y + 3, 2, 5, 1, 0, C_SOFT, ga);
    for (int i = 0; i < bars; i++) rrect(fb, x + 2 + i * 5, y + 2, 4, 7, 1, 0, c, ga);
    if (batt & 0x80) draw_text(fb, &ui_font_xs, x + 28, cap_y(&ui_font_xs, y, 11), "Charging", C_SOFT, ga);
}

// --------------------------------------------------------------- top ----
static void draw_status(u16 *fb, u32 ga, bool browse)   // the four corners
{
    draw_batt(fb, 8, 5, ga);
    int w = text_w(&ui_font_s, sd_txt);
    draw_tint(fb, &ui_sdg, 256 - 8 - w - 13, 4, C_CYAN, ga);
    draw_text(fb, &ui_font_s, 256 - 8 - w, cap_y(&ui_font_s, 4, 12), sd_txt, C_SOFT, ga);
    struct { char k; const char *t; } h2[3] = { { 'A', "Open" }, { browse ? 'X' : 'Y', browse ? "Favorite" : "Tools" }, { 'B', "Back" } };
    int n = browse ? 3 : 2, x = 250;
    for (int i = n - 1; i >= 0; i--) {                                                // right-aligned
        x -= text_w(&ui_font_s, h2[i].t);
        draw_text(fb, &ui_font_s, x, cap_y(&ui_font_s, 174, 13), h2[i].t, C_SOFT, ga);
        x -= 16;
        key_cap(fb, x, 174, h2[i].k, false, ga);
        x -= 7;
    }
    rrect(fb, 6, 173, 16, 16, 8, 0, net_linked() ? C_CYAN : C_GRAY, ga);           // Wi-Fi: a circle,
    draw_img(fb, &ui_wifi, 7, 174, ga);                                               // icon 14 in 16
    char s[40];
    snprintf(s, sizeof(s), "%.36s", net_status());
    fit(&ui_font_s, s, x - 27);                                                       // up to the hints
    draw_text(fb, &ui_font_s, 27, cap_y(&ui_font_s, 173, 16), s, C_SOFT, ga);
}

#define LOGO_X ((256 - 216) / 2)
#define LOGO_Y 50
#define INTRO_END 88
#define ST_IN 64                      // status and bottom screen fade in: ST_IN .. ST_IN + 16
static inline u32 ramp(int t, int t0, int n) { return t <= t0 ? 0 : t >= t0 + n ? 31 : (u32)(31 * (t - t0) / n); }

// Image at a sub-pixel place (x16, y16: 1/16 px), per-column offsets dy16 (1/16 px) and
// alpha ca (NULL: none). Bilinear coverage: motion glides instead of stepping whole pixels.
// Per column: the first and last row with ink (made once per image; the logo layers).
// Also a column-major copy (ta, tc), so a column is read in order (cache lines), made for the intro.
typedef struct { const ui_img_t *im; u8 lo[256], hi[256]; u8 *ta; u16 *tc; } span_t;
static span_t sp_tab[4];
static const span_t *spans_of(const ui_img_t *im)
{
    span_t *sp = sp_tab;
    for (int i = 0; i < 4; i++) {
        if (sp[i].im == im) return &sp[i];
        if (!sp[i].im) {
            sp[i].im = im;
            for (int x = 0; x < im->w; x++) {
                int lo = 255, hi = 0;
                for (int y = 0; y < im->h; y++) if (im->a[y * im->w + x]) { if (y < lo) lo = y; hi = y; }
                sp[i].lo[x] = (u8)lo; sp[i].hi[x] = (u8)hi;
            }
            sp[i].ta = malloc((size_t)im->w * im->h);
            sp[i].tc = malloc((size_t)im->w * im->h * 2);
            if (sp[i].ta && sp[i].tc)
                for (int x = 0; x < im->w; x++) for (int y = 0; y < im->h; y++) {
                    sp[i].ta[x * im->h + y] = im->a[y * im->w + x]; sp[i].tc[x * im->h + y] = im->c[y * im->w + x];
                }
            else { free(sp[i].ta); free(sp[i].tc); sp[i].ta = NULL; sp[i].tc = NULL; }
            return &sp[i];
        }
    }
    return NULL;
}
static void spans_free(void)
{
    for (int i = 0; i < 4; i++) { free(sp_tab[i].ta); free(sp_tab[i].tc); }
    memset(sp_tab, 0, sizeof(sp_tab));
}
__attribute__((target("arm"))) static void draw_img_f(u16 *fb, const ui_img_t *im, int x16, int y16, u32 ga, const s16 *dy16, const u8 *ca)
{
    if (!ga) return;
    static u8 w0s[260], w1s[260];
    static s16 y0s[260], y1s[260];
    const span_t *sp = spans_of(im);
    int fx = x16 & 15, X0 = x16 >> 4, W = im->w, H = im->h, ymin = 32767, ymax = -32768;
    for (int ox = 0; ox <= W; ox++) {                 // per output column X0 + ox: source columns ox-1 (fx), ox (16-fx)
        int c0 = ox - 1, c1 = ox;
        int w0 = c0 >= 0 ? fx : 0, w1 = c1 < W ? 16 - fx : 0;
        if (ca) { if (w0) w0 = w0 * ca[c0] / 31; if (w1) w1 = w1 * ca[c1] / 31; }
        if ((unsigned)(X0 + ox) >= 256) w0 = w1 = 0;
        if (sp) { if (w0 && sp->lo[c0] > sp->hi[c0]) w0 = 0; if (w1 && sp->lo[c1] > sp->hi[c1]) w1 = 0; }   // empty column
        w0s[ox] = (u8)w0; w1s[ox] = (u8)w1;
        int y0 = y16 + (dy16 && c0 >= 0 ? dy16[c0] : 0), y1 = y16 + (dy16 && c1 < W ? dy16[c1] : 0);
        y0s[ox] = (s16)y0; y1s[ox] = (s16)y1;
        if (w0 || w1) { int lo = y0 < y1 ? y0 : y1, hi = y0 > y1 ? y0 : y1; if (lo < ymin) ymin = lo; if (hi > ymax) ymax = hi; }
    }
    if (ymin > ymax) return;
    for (int ox = 0; ox <= W; ox++) {                 // per column: only the rows near its ink
        u32 w0 = w0s[ox], w1 = w1s[ox];
        if (!(w0 | w1)) continue;
        int X = X0 + ox;
        int ya = 32767, yb = -32768;
        if (w0) { int lo = sp ? sp->lo[ox - 1] : 0, hi = sp ? sp->hi[ox - 1] : H - 1; int a0 = (y0s[ox] + lo * 16) >> 4, b0 = ((y0s[ox] + hi * 16) >> 4) + 1; if (a0 < ya) ya = a0; if (b0 > yb) yb = b0; }
        if (w1) { int lo = sp ? sp->lo[ox] : 0, hi = sp ? sp->hi[ox] : H - 1; int a1 = (y1s[ox] + lo * 16) >> 4, b1 = ((y1s[ox] + hi * 16) >> 4) + 1; if (a1 < ya) ya = a1; if (b1 > yb) yb = b1; }
        if (ya < 0) ya = 0;
        if (yb > 191) yb = 191;
        int st = sp && sp->ta ? 1 : W;                // row step in the source
        const u8 *a0p = st == 1 ? sp->ta + (ox - 1) * H : im->a + (ox - 1), *a1p = st == 1 ? sp->ta + ox * H : im->a + ox;
        const u16 *c0p = st == 1 ? sp->tc + (ox - 1) * H : im->c + (ox - 1), *c1p = st == 1 ? sp->tc + ox * H : im->c + ox;
        for (int Y = ya; Y <= yb; Y++) {
            u32 acc = 0, best = 0; u16 col = 0;
            if (w0) {
                int sy = Y * 16 - y0s[ox], r = sy >> 4, fy = sy & 15;
                if ((unsigned)r < (unsigned)H) { u32 v = a0p[r * st] * (w0 * (16 - fy)); acc += v; if (v > best) { best = v; col = c0p[r * st]; } }
                if (fy && (unsigned)(r + 1) < (unsigned)H) { u32 v = a0p[(r + 1) * st] * (w0 * fy); acc += v; if (v > best) { best = v; col = c0p[(r + 1) * st]; } }
            }
            if (w1) {
                int sy = Y * 16 - y1s[ox], r = sy >> 4, fy = sy & 15;
                if ((unsigned)r < (unsigned)H) { u32 v = a1p[r * st] * (w1 * (16 - fy)); acc += v; if (v > best) { best = v; col = c1p[r * st]; } }
                if (fy && (unsigned)(r + 1) < (unsigned)H) { u32 v = a1p[(r + 1) * st] * (w1 * fy); acc += v; if (v > best) { best = v; col = c1p[(r + 1) * st]; } }
            }
            if (acc) { u16 *d = fb + Y * 256 + X; u32 al = d31((acc * ga) >> 8); if (al) *d = blend(*d, col, al > 31 ? 31 : al); }
        }
    }
}

// Tables (made once): a damped spring (1/16 px, per quarter frame) and a sine (Q12).
#define SPR_N 200
static s16 spring16[SPR_N];
static s16 sin12[256];
static void intro_tables(void)
{
    static bool made;
    if (made) return;
    made = true;
    for (int i = 0; i < SPR_N; i++) {                 // from +22 px below: rises, overshoots softly, settles
        float t = i / 4.0f;
        spring16[i] = (s16)(16.0f * 22.0f * __builtin_expf(-t / 5.5f) * __builtin_cosf(t * 0.36f));
    }
    for (int i = 0; i < 256; i++) sin12[i] = (s16)(4096.0f * __builtin_sinf(i * 6.2831853f / 256));
}
static inline int spr(int q) { return q <= 0 ? spring16[0] : q >= SPR_N ? 0 : spring16[q]; }

// One intro frame (f: 0..INTRO_END).
#ifdef UI_PROF
u32 ui_prof[6];
static u32 prof_t;
#define PROF(i) do { u32 _n = tm_ms(); if (i) ui_prof[i] += _n - prof_t; prof_t = _n; } while (0)
#else
#define PROF(i) do { } while (0)
#endif
static void top_intro(u16 *fb, int f)
{
    static s16 dy[256];
    static u8 ca[256];
    intro_tables();
    // bases (made before the intro): the background plus the layers that have come to rest, so
    // a layer at rest costs nothing per frame. base[0]: feathers; [1]: + "Open"; [2]: + "DSi".
    static u16 *base[3];
    static u8 rest;                                        // bit 0 feathers, 1 "Open", 2 "DSi"
    static int nd;                                         // frames drawn: the first two fill both pages
    if (f == 0) {
        nd = 0; rest = 0;
        for (int k = 0; k < 3; k++) {
            if (!base[k]) base[k] = malloc(sizeof(bg_top));
            if (!base[k]) break;
            memcpy(base[k], k ? base[k - 1] : bg_top, sizeof(bg_top));
            const ui_img_t *im = k == 0 ? &ui_logo_feather : k == 1 ? &ui_logo_open : &ui_logo_dsi;
            draw_img(base[k], im, LOGO_X + ui_logo_off[k][0], LOGO_Y + ui_logo_off[k][1], 31);
        }
    }
    rest = 0;
    if (base[2]) rest = (f >= 40 ? 1 : 0) | (f >= 40 && f >= 30 + 34 ? 2 : 0) | (f >= 40 && f >= 36 + 34 ? 4 : 0);
    const u16 *src = rest & 4 ? base[2] : rest & 2 ? base[1] : rest & 1 ? base[0] : bg_top;
    if (++nd > 2 && f <= ST_IN) memcpy(fb + 14 * 256, src + 14 * 256, (166 - 14) * 256 * 2);   // only rows that change
    else memcpy(fb, src, sizeof(bg_top));
    PROF(0);
    if (f < 26) {                                          // a soft streak of light glides through
        static const u8 prof[9] = { 1, 3, 6, 9, 11, 9, 6, 3, 1 };
        int hx = -30 + f * 13, yc = LOGO_Y + 58;
        u32 fade = f < 18 ? 31 : (u32)(26 - f) * 31 / 8;
        for (int x = hx - 110; x < hx; x++) {
            if ((unsigned)x >= 256) continue;
            u32 a = (u32)(x - (hx - 110)) * fade / 110;   // tail to head
            for (int j = 0; j < 9; j++) { int y = yc + j - 4; u32 al = a * prof[j] / 31; if (al) fb[y * 256 + x] = blend(fb[y * 256 + x], C_GLOW, al); }
        }
    }
    PROF(1);
    if (!(rest & 1)) {   // feathers: glide in from the left (ease-out), a soft wave runs along them, then calms
        const ui_img_t *im = &ui_logo_feather;
        int amp = f < 40 ? (40 - f) * 90 / 40 : 0;                 // 1/16 px (about 5.6 px at the start)
        for (int x = 0; x < im->w; x++) dy[x] = (s16)(amp * sin12[(x * 367 / 100 - f * 15) & 255] / 4096);
        int u = f < 30 ? 30 - f : 0;
        int off16 = -130 * 16 * u * u * u / (30 * 30 * 30);
        draw_img_f(fb, im, (LOGO_X + ui_logo_off[0][0]) * 16 + off16, (LOGO_Y + ui_logo_off[0][1]) * 16, ramp(f, 0, 14), dy, NULL);
    }
    PROF(2);
    // "Open", then "DSi": rise on a spring; each column a little after the one to its left (a soft wave)
    for (int L = 1; L <= 2; L++) {
        if (rest & (1 << L)) continue;
        const ui_img_t *im = L == 1 ? &ui_logo_open : &ui_logo_dsi;
        int t0 = L == 1 ? 30 : 36;
        for (int x = 0; x < im->w; x++) {
            int q = (f - t0) * 4 - x * 28 / im->w;          // quarter frames since this column started
            dy[x] = (s16)spr(q);
            ca[x] = q <= 0 ? 0 : q >= 32 ? 31 : (u8)(q * 31 / 32);
        }
        if (f > t0) draw_img_f(fb, im, (LOGO_X + ui_logo_off[L][0]) * 16, (LOGO_Y + ui_logo_off[L][1]) * 16, 31, dy, ca);
    }
    PROF(3);
    if (f >= 54) {   // the spark pops with a little hop; a light ring and bubbles float out
        int t = f - 54;
        int hop = t < 10 ? -(int)(96.0f * __builtin_sinf(3.14159f * t / 10)) : 0;   // 1/16 px
        draw_img_f(fb, &ui_logo_spark, (LOGO_X + ui_logo_off[3][0]) * 16, (LOGO_Y + ui_logo_off[3][1]) * 16 + hop, ramp(t, 0, 4), NULL, NULL);
        int cx = LOGO_X + 202, cy = LOGO_Y + 12;
        if (t < 18) { int r = 5 + t * 2; rrect(fb, cx - r, cy - r, 2 * r, 2 * r, r, 1, C_CYAN, (u32)(18 - t) * 16 / 18); }
        if (t < 32)
            for (int k = 0; k < 7; k++) {
                float an = -2.6f + k * 0.55f, d = t * (1.4f + (k & 1) * 0.6f);
                int bx = cx + (int)(d * __builtin_cosf(an)), by = cy + (int)(d * __builtin_sinf(an)) - t / 3;
                int r = 2 + (k % 3);
                rrect(fb, bx - r, by - r, 2 * r, 2 * r, r, 1, C_CYAN, (u32)(32 - t) * 24 / 32);
            }
    }
    PROF(4);
    draw_status(fb, ramp(f, ST_IN, 16), false);
    PROF(5);
    if (f >= INTRO_END) for (int k = 0; k < 3; k++) { free(base[k]); base[k] = NULL; }   // RAM back (games need it)
}

// Top for the browser: the item's tile, its name, the folder.
static void top_item(u16 *fb, const char *folder, const char *name, int kind, bool fav)
{
    memcpy(fb, bg_top, sizeof(bg_top));
    draw_status(fb, 31, true);
    char s[64];
    snprintf(s, sizeof(s), "%.60s", folder);
    fit(&ui_font_s, s, 230);
    draw_text(fb, &ui_font_s, 128 - text_w(&ui_font_s, s) / 2, cap_y(&ui_font_s, 22, 12), s, C_GRAY, 31);
    if (!name) return;
    const ui_img_t *im = kind == 1 ? &ui_icon_nds : kind == 2 ? &ui_icon_gba : &ui_icon_sd;
    draw_img(fb, im, 128 - 36, 40, 31);
    if (fav) draw_img(fb, &ui_star, 128 + 26, 42, 31);
    char a[128], b[128] = "";
    snprintf(a, sizeof(a), "%s", name);
    char *dot = strrchr(a, '.'); if (dot && kind) *dot = 0;
    if (text_w(&ui_font_m, a) > 236) {                     // two lines: split at a space
        int cut = (int)strlen(a) - 1;
        while (cut > 0) { if (a[cut] == ' ') { a[cut] = 0; int w = text_w(&ui_font_m, a); a[cut] = ' '; if (w <= 236) break; } cut--; }
        if (cut > 0) { snprintf(b, sizeof(b), "%s", a + cut + 1); a[cut] = 0; }
        fit(&ui_font_m, a, 236); fit(&ui_font_m, b, 236);
    }
    draw_text(fb, &ui_font_m, 128 - text_w(&ui_font_m, a) / 2, cap_y(&ui_font_m, 118, 16), a, C_TEXT, 31);
    if (b[0]) draw_text(fb, &ui_font_m, 128 - text_w(&ui_font_m, b) / 2, cap_y(&ui_font_m, 138, 16), b, C_TEXT, 31);
}

static void top_home(void) { top_intro(top_fb(page), INTRO_END); top_flip(); }

// ------------------------------------------------------- video setup ----
static void ui_video(void)
{
    static bool made;
    if (!made) { make_bg(bg_top, 0); make_bg(bg_bot, 1); made = true; }
    if (isDSiMode()) setCpuClock(true);   // 134 MHz: the UI draws in software (gba_run keeps it)
    videoSetMode(MODE_5_2D);
    videoSetModeSub(MODE_5_2D);
    vramSetBankA(VRAM_A_MAIN_BG_0x06000000);
    vramSetBankB(VRAM_B_MAIN_BG_0x06020000);
    vramSetBankC(VRAM_C_SUB_BG_0x06200000);
    bg3_top = bgInit(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    bg3_bot = bgInitSub(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    bgSetMapBase(bg3_top, 0); page = 1;
}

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

// Highlight fade: the old item fades out while the new one fades in.
typedef struct { int sel, old, t; } fade_t;
static void fade_to(fade_t *f, int n) { if (n != f->sel) { f->old = f->sel; f->sel = n; f->t = 0; } }
static u32 fade_a(const fade_t *f, int i)
{
    u32 in = f->t >= FADE ? 31 : (u32)(31 * f->t / FADE);
    return i == f->sel ? in : (i == f->old && f->t < FADE) ? 31 - in : 0;
}
static bool fade_step(fade_t *f) { if (f->t < FADE) { f->t++; return true; } return false; }

// ------------------------------------------------------------- home ----
static const char *const tile_name[3] = { "NDS", "GBA", "SD Card" };
static const ui_img_t *const tile_img[3] = { &ui_icon_nds, &ui_icon_gba, &ui_icon_sd };
#define TILE_Y 34
static int tile_x(int i) { return 10 + i * 82; }
#define SET_X 88
#define SET_Y 150
#define SET_W 80
#define SET_H 26

static char clk[32];
static void home_bot(u16 *fb, const fade_t *fd)
{
    memcpy(fb, bg_bot, sizeof(bg_bot));
    clock_text(clk, sizeof(clk));                                                    // quiet clock, top
    draw_text(fb, &ui_font_s, 128 - text_w(&ui_font_s, clk) / 2, cap_y(&ui_font_s, 7, 14), clk, RGB(15, 18, 21), 31);
    for (int i = 0; i < 3; i++) {
        int x = tile_x(i);
        glow_ring(fb, x + 1, TILE_Y + 1, 70, 70, 18, fade_a(fd, i));
        draw_img(fb, tile_img[i], x, TILE_Y, 31);
        u16 c = blend(C_TEXT, C_CYAN, fade_a(fd, i));
        draw_text(fb, &ui_font_m, x + 36 - text_w(&ui_font_m, tile_name[i]) / 2, cap_y(&ui_font_m, TILE_Y + 76, 14), tile_name[i], c, 31);
    }
    u32 sa = fade_a(fd, 3);
    rrect(fb, SET_X, SET_Y + 2, SET_W, SET_H, 13, 0, RGB(20, 26, 29), 8);
    rrect(fb, SET_X, SET_Y, SET_W, SET_H, 13, 0, C_WHITE, 31);
    rrect(fb, SET_X + 2, SET_Y + 1, SET_W - 4, SET_H / 2, 11, 0, RGB(28, 31, 31), 20);
    rrect(fb, SET_X, SET_Y, SET_W, SET_H, 13, 1, RGB(24, 28, 30), 31);
    glow_ring(fb, SET_X, SET_Y, SET_W, SET_H, 13, sa);
    u16 c = blend(C_TEXT, C_CYAN, sa);
    int gw = 16 + 5 + text_w(&ui_font_s, "Settings"), gx = SET_X + (SET_W - gw) / 2;   // centered group
    draw_tint(fb, &ui_gear, gx, SET_Y + (SET_H - 16) / 2, c, 31);
    draw_text(fb, &ui_font_s, gx + 21, cap_y(&ui_font_s, SET_Y, SET_H), "Settings", c, 31);
    char v[24];
    snprintf(v, sizeof(v), "OpenDSi v%s", ODSI_VERSION);                            // quiet, light gray
    draw_text(fb, &ui_font_xs, 128 - text_w(&ui_font_xs, v) / 2, cap_y(&ui_font_xs, SET_Y + SET_H + 3, 11), v, RGB(22, 25, 27), 31);
}

static int home_touch(void)
{
    touchPosition t; touchRead(&t);
    for (int i = 0; i < 3; i++) if (t.px >= tile_x(i) && t.px < tile_x(i) + 72 && t.py >= TILE_Y && t.py < TILE_Y + 92) return i;
    if (t.px >= SET_X && t.px < SET_X + SET_W && t.py >= SET_Y && t.py < SET_Y + SET_H) return 3;
    return -1;
}

int ui_home(bool intro)
{
    ui_video();
    static fade_t fd = { 0, 0, FADE };
    polled = false;
    if (intro) {
        setBrightness(2, 16);
        spans_of(&ui_logo_feather); spans_of(&ui_logo_open); spans_of(&ui_logo_dsi); spans_of(&ui_logo_spark);
        top_intro(top_fb(0), 0);
        home_bot((u16 *)0x06200000, &fd);
        jingle();
        u32 dmax = 0, dmax_f = 0, nslow = 0;                  // slowest frame draw (ms): above 16 = a dropped frame
        u32 t_start = tm_ms();
        for (int f = 1, fl = 0; fl < INTRO_END; fl = f, f = (int)((tm_ms() - t_start) * 60 / 1000) + 1) {   // from the clock: a slow frame skips, never slows
            if (f <= fl) f = fl + 1;
            if (f > INTRO_END) f = INTRO_END;
            u32 d0 = tm_ms();
            top_intro(top_fb(page), f);
            u32 dd = tm_ms() - d0;
            if (dd > dmax) { dmax = dd; dmax_f = f; }
            if (dd > 15) nslow++;
#ifdef UI_FREEZE                       // screenshot builds only: hold one intro frame
            if (f == UI_FREEZE) { top_flip(); for (;;) frame_wait(); }
#endif
            frame_wait();
            top_flip();
            if (f >= ST_IN) setBrightness(2, f >= ST_IN + 16 ? 0 : 16 - (f - ST_IN));
            scanKeys();
            if (keysDown() & (KEY_A | KEY_B | KEY_START | KEY_TOUCH)) break;   // skip
        }
        setBrightness(2, 0);
        spans_free();
        BOOTLOG("UI", "intro_draw_max_ms=%lu at_f=%lu frames_over_15ms=%lu of %d", (unsigned long)dmax, (unsigned long)dmax_f, (unsigned long)nslow, INTRO_END);
#ifdef UI_PROF
        {   // loop speed: 1M steps over a cached array (134 MHz, cached: about 8-15 ms)
            static volatile u8 arr[256]; u32 t0 = tm_ms(), z = 0;
            for (u32 i = 0; i < 1000000; i++) z += arr[i & 255];
            BOOTLOG("UI", "bench_1M_ms=%lu z=%lu scfg_clk=%x", (unsigned long)(tm_ms() - t0), (unsigned long)z, isDSiMode() ? (unsigned)REG_SCFG_CLK : 0u);
        }
        BOOTLOG("UI", "prof_avg_us streak=%lu feather=%lu letters=%lu spark=%lu status=%lu", (unsigned long)(ui_prof[1] * 1000 / INTRO_END), (unsigned long)(ui_prof[2] * 1000 / INTRO_END), (unsigned long)(ui_prof[3] * 1000 / INTRO_END), (unsigned long)(ui_prof[4] * 1000 / INTRO_END), (unsigned long)(ui_prof[5] * 1000 / INTRO_END));
#endif
    }
#ifdef UI_SHOT                        // screenshot builds only: open one screen directly
    if (intro) return UI_SHOT;
#endif
    static bool sd_started;
    if (!sd_started) { sd_started = true; cothread_create(sd_thread, NULL, 8192, COTHREAD_DETACHED); }
    clock_start();                     // internet clock: background, once per boot
    top_home();
    home_bot(bot_buf, &fd); bot_present();
    for (u32 tick = 0;; tick++) {
        frame_wait();
        if (polled) return UI_POLL;
        scanKeys();
        u32 k = keysDown();
        int s = fd.sel, n = s;
        if (k & KEY_LEFT) n = s == 3 ? 0 : (s + 2) % 3;
        if (k & KEY_RIGHT) n = s == 3 ? 2 : (s + 1) % 3;
        if (k & KEY_DOWN) n = 3;
        if (k & KEY_UP && s == 3) n = 1;
        if (k & KEY_TOUCH) { int h = home_touch(); if (h >= 0) { if (h == s) return h; n = h; } }
        if (k & KEY_A) return s;
        if (k & KEY_START) return UI_SETTINGS;
        if (k & KEY_Y) return UI_TOOLS;
        fade_to(&fd, n);
        bool redo = fade_step(&fd);
        if (tick % 30 == 0) { char c[32]; clock_text(c, sizeof(c)); if (strcmp(c, clk)) redo = true; }   // the minute changed
        if (redo) { home_bot(bot_buf, &fd); bot_present(); }
        bool bc = batt_poll();
        if (sd_new || bc || tick % 60 == 59) { sd_new = false; top_home(); }   // SD size, battery, Wi-Fi
    }
}

// ----------------------------------------------- favorites and recent ----
#define FAV_FILE ODSI_DIR "/favorites.txt"
#define REC_FILE ODSI_DIR "/recent.txt"
#define LMAX 64
static char favs[LMAX][256], recs[3][256];
static int nfav = -1, nrec;
static void lists_load(void)
{
    if (nfav >= 0) return;
    nfav = 0; nrec = 0;
    char l[256];
    FILE *f = fopen(FAV_FILE, "r");
    if (f) { while (nfav < LMAX && fgets(l, sizeof(l), f)) { l[strcspn(l, "\r\n")] = 0; if (l[0]) strcpy(favs[nfav++], l); } fclose(f); }
    f = fopen(REC_FILE, "r");
    if (f) { while (nrec < 3 && fgets(l, sizeof(l), f)) { l[strcspn(l, "\r\n")] = 0; if (l[0]) strcpy(recs[nrec++], l); } fclose(f); }
}
static void list_save(const char *fn, char (*v)[256], int n)
{
    FILE *f = fopen(fn, "w");
    if (!f) return;
    for (int i = 0; i < n; i++) fprintf(f, "%s\n", v[i]);
    fclose(f);
}
static int fav_find(const char *p) { for (int i = 0; i < nfav; i++) if (!strcmp(favs[i], p)) return i; return -1; }
static const char *base(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }
static int name_cmp(const void *a, const void *b) { return strcasecmp(base((const char *)a), base((const char *)b)); }
static void fav_toggle(const char *p)
{
    lists_load();
    int i = fav_find(p);
    if (i >= 0) { memmove(favs[i], favs[i + 1], (size_t)(nfav - i - 1) * 256); nfav--; }
    else if (nfav < LMAX) strcpy(favs[nfav++], p);
    qsort(favs, (size_t)nfav, 256, name_cmp);                // favorites: alphabetical
    list_save(FAV_FILE, favs, nfav);
}
void ui_note_played(const char *path)
{
    lists_load();
    static char n[3][256];
    int j = 0;
    snprintf(n[j++], 256, "%s", path);
    for (int i = 0; i < nrec && j < 3; i++) if (strcmp(recs[i], path)) strcpy(n[j++], recs[i]);
    memcpy(recs, n, sizeof(n)); nrec = j;
    list_save(REC_FILE, recs, nrec);
}

// ----------------------------------------------------------- browser ----
#define EMAX 1500
static char *ent[EMAX];
static u8 ent_isdir[EMAX];
static int nent;
static char pool[96 * 1024];
static char bdir[256];
static int kind_of(const char *n)
{
    const char *e = strrchr(n, '.');
    if (!e) return 0;
    if (!strcasecmp(e, ".nds") || !strcasecmp(e, ".dsi") || !strcasecmp(e, ".srl")) return 1;
    if (!strcasecmp(e, ".gba")) return 2;
    return 0;
}
static int ent_cmp(const void *a, const void *b) { return strcasecmp(*(char *const *)a, *(char *const *)b); }
static void tabs_make(void);
static void dir_read(void)
{
    nent = 0;
    size_t used = 0;
    DIR *d = opendir(bdir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && nent < EMAX) {
        if (e->d_name[0] == '.') continue;
        bool isd = e->d_type == DT_DIR;
        if (!isd && !kind_of(e->d_name)) continue;
        size_t l = strlen(e->d_name) + 2;
        if (used + l > sizeof(pool)) break;
        char *p = pool + used; used += l;
        p[0] = isd ? 1 : 0; strcpy(p + 1, e->d_name);       // the byte before the name: folder flag
        ent[nent++] = p + 1;
    }
    closedir(d);
    qsort(ent, (size_t)nent, sizeof(ent[0]), ent_cmp);      // always alphabetical (folders and games together)
    for (int i = 0; i < nent; i++) ent_isdir[i] = (u8)ent[i][-1];
    tabs_make();
}
static void ent_path(char *p, int i) { snprintf(p, 256, "%s/%s", strcmp(bdir, "/") ? bdir : "", ent[i]); }
// Tabs: 0 = star, then only the first letters that games have ('#': digits and signs).
static char tabc[28];
static int ntab = 1;
static char key_of(const char *n) { int c = toupper((unsigned char)n[0]); return c >= 'A' && c <= 'Z' ? (char)c : '#'; }
static void tabs_make(void)
{
    bool has[27] = { 0 };
    for (int i = 0; i < nent; i++) { char c = key_of(ent[i]); has[c == '#' ? 0 : c - 'A' + 1] = true; }
    ntab = 1;
    for (int k = 0; k < 27; k++) if (has[k]) tabc[ntab++] = k ? (char)('A' + k - 1) : '#';
}
static int tab_of(int i)                                     // the tab of entry i
{
    char c = key_of(ent[i]);
    for (int t = 1; t < ntab; t++) if (tabc[t] == c) return t;
    return 1;
}
static int tab_first(int t)                                  // the first entry of a tab
{
    for (int i = 0; i < nent; i++) if (tab_of(i) == t) return i;
    return 0;
}

// The star list: recent games (newest first), then favorites (alphabetical).
static int star_n(void) { return nrec + nfav; }
static const char *star_path(int i) { return i < nrec ? recs[i] : favs[i - nrec]; }

#define TAB_Y 3
#define TAB_H 15
#define ROW_Y 22
#define ROW_H 21
#define ROWS 8
static int tab_pitch(void) { int p = 216 / ntab; return p > 16 ? 16 : p; }
static int tab_x(int t) { int p = tab_pitch(); return 21 + (216 - ntab * p) / 2 + t * p + (p - 9) / 2; }   // L at 3, R at 240

static void bro_bot(u16 *fb, const fade_t *tf, const fade_t *rf, int top, int cnt, bool star)
{
    memcpy(fb, bg_bot, sizeof(bg_bot));
    rrect(fb, 1, TAB_Y - 1, 254, TAB_H + 2, 8, 0, C_WHITE, 22);                    // the tab strip
    key_cap(fb, 3, TAB_Y + 1, 'L', true, 31);
    key_cap(fb, 240, TAB_Y + 1, 'R', true, 31);
    for (int t = 0; t < ntab; t++) {                                               // highlights, then glyphs
        u32 a = fade_a(tf, t);
        if (a) rrect(fb, tab_x(t) - 2, TAB_Y + 1, 12, 13, 6, 0, t ? C_CYAN : RGB(31, 25, 8), a);
    }
    for (int t = 0; t < ntab; t++) {
        int x = tab_x(t);
        if (t == 0) draw_img(fb, &ui_star_s, x, TAB_Y + 3, 31);
        else draw_char_c(fb, &ui_font_tab, x - 1, TAB_Y + 1, 10, 13, tabc[t], blend(C_SOFT, C_WHITE, fade_a(tf, t)), 31);
    }
    for (int r = 0; r < ROWS && top + r < cnt; r++) {
        int i = top + r, y = ROW_Y + r * ROW_H + 1;
        const char *nm; bool isd = false, fav, rec = false;
        if (star) { nm = base(star_path(i)); rec = i < nrec; fav = fav_find(star_path(i)) >= 0; }
        else { nm = ent[i]; isd = ent_isdir[i]; char p[256]; ent_path(p, i); fav = fav_find(p) >= 0; }
        rrect(fb, 6, y, 240, ROW_H - 3, 8, 0, C_WHITE, 26);
        glow_ring(fb, 6, y, 240, ROW_H - 3, 8, fade_a(rf, i));
        int k = isd ? 0 : kind_of(nm);
        const char *tag = isd ? "DIR" : k == 1 ? "NDS" : "GBA";
        int tw = text_w(&ui_font_xs, tag) + 8;
        rrect(fb, 11, y + 3, tw, 12, 6, 0, isd ? C_GRAY : k == 1 ? C_CYAN : RGB(9, 18, 26), 31);
        draw_text(fb, &ui_font_xs, 15, cap_y(&ui_font_xs, y + 3, 12), tag, C_WHITE, 31);
        char s[160];
        snprintf(s, sizeof(s), "%s", nm);
        char *dot = strrchr(s, '.'); if (dot && k) *dot = 0;
        fit(&ui_font_s, s, (rec ? 166 : 196) - tw);
        draw_text(fb, &ui_font_s, 16 + tw, cap_y(&ui_font_s, y, ROW_H - 3), s, C_TEXT, 31);
        if (fav) draw_img(fb, &ui_star, 228, y + 3, 31);
        if (rec) draw_text(fb, &ui_font_xs, fav ? 192 : 210, cap_y(&ui_font_xs, y, ROW_H - 3), "recent", C_CYAN, 31);
    }
    if (!cnt) {
        char s[64]; snprintf(s, sizeof(s), "%s", star ? "No recent or favorite games yet" : "No games here");
        draw_text(fb, &ui_font_s, 128 - text_w(&ui_font_s, s) / 2, cap_y(&ui_font_s, 90, 16), s, C_SOFT, 31);
        if (star) draw_text(fb, &ui_font_xs, 128 - text_w(&ui_font_xs, "X on a game adds a favorite") / 2, cap_y(&ui_font_xs, 108, 12), "X on a game adds a favorite", C_GRAY, 31);
    }
    if (cnt > ROWS) {                                                       // scroll bar
        int h = 168 * ROWS / cnt, y = ROW_Y + (168 - h) * top / (cnt - ROWS);
        rrect(fb, 250, y, 3, h, 1, 0, C_CYAN, 20);
    }
}

int ui_browse(int what, char *out, int out_n)
{
    static int last_what = -1, tab = 1, cur, top;
    static char root[256];
    ui_video();
    lists_load();
    polled = false;
    if (what != last_what || !bdir[0]) {
        const char *d = what == UI_NDS ? "/roms/nds" : what == UI_GBA ? "/roms/gba" : "/";
        struct stat st;
        if (stat(d, &st) != 0) d = (what != UI_SD && stat("/roms", &st) == 0) ? "/roms" : "/";
        snprintf(root, sizeof(root), "%s", d); snprintf(bdir, sizeof(bdir), "%s", d);
        last_what = what; tab = 1; cur = 0; top = 0;
        dir_read();
    }
    if (tab >= ntab) tab = ntab > 1 ? 1 : 0;
    fade_t tf = { tab, tab, FADE }, rf = { cur, cur, FADE };
    bool redraw_top = true, redraw_bot = true;
    for (;;) {
        bool star = tab == 0;
        int cnt = star ? star_n() : nent;
        if (cur >= cnt) cur = cnt ? cnt - 1 : 0;
        if (cur < top) top = cur;
        if (cur >= top + ROWS) top = cur - ROWS + 1;
        bool st = fade_step(&tf), sr = fade_step(&rf);
        if (redraw_bot || st || sr) { bro_bot(bot_buf, &tf, &rf, top, cnt, star); bot_present(); redraw_bot = false; }
        if (batt_poll()) redraw_top = true;
        if (redraw_top || sd_new) {
            sd_new = false;
            char p[256] = "";
            const char *nm = NULL; int k = 0; bool fav = false;
            if (cnt) {
                if (star) snprintf(p, sizeof(p), "%s", star_path(cur));
                else ent_path(p, cur);
                nm = base(p); k = (!star && ent_isdir[cur]) ? 0 : kind_of(nm); fav = fav_find(p) >= 0;
            }
            top_item(top_fb(page), star ? "Recent and favorites" : bdir, nm, k, fav);
            top_flip();
            redraw_top = false;
        }
        frame_wait();
        if (polled) return UI_POLL;
        scanKeys();
        u32 k = keysDownRepeat(), d = keysDown();
        int ocur = cur, otab = tab;
        bool jump = false;
        if ((k & KEY_UP) && cnt) cur = (cur + cnt - 1) % cnt;
        if ((k & KEY_DOWN) && cnt) cur = (cur + 1) % cnt;
        if (k & KEY_LEFT) cur = cur > ROWS ? cur - ROWS : 0;
        if ((k & KEY_RIGHT) && cnt) cur = cur + ROWS < cnt ? cur + ROWS : cnt - 1;
        if (k & (KEY_L | KEY_R)) { tab = (k & KEY_L) ? (tab ? tab - 1 : ntab - 1) : (tab + 1) % ntab; jump = true; }
        if (d & KEY_TOUCH) {
            touchPosition t; touchRead(&t);
            if (t.py < ROW_Y) {
                for (int i = 0; i < ntab; i++) if (t.px >= tab_x(i) - (tab_pitch() - 9) / 2 - 1 && t.px < tab_x(i) + 9 + (tab_pitch() - 9) / 2) { tab = i; jump = tab != otab; }
            } else {
                int r = top + (t.py - ROW_Y) / ROW_H;
                if (r < cnt) { if (r == cur) d |= KEY_A; else cur = r; }
            }
        }
        if (jump) { cur = tab ? tab_first(tab) : 0; top = cur > 2 ? cur - 2 : 0; }
        else if (!star && cur != ocur && nent) {             // the tab follows the list
            tab = tab_of(cur);
        }
        star = tab == 0; cnt = star ? star_n() : nent;
        if ((d & KEY_A) && cnt) {
            char p[256];
            if (star) snprintf(p, sizeof(p), "%s", star_path(cur)); else ent_path(p, cur);
            if (!star && ent_isdir[cur]) {
                snprintf(bdir, sizeof(bdir), "%s", p); dir_read();
                cur = top = 0; tab = ntab > 1 ? 1 : 0; tf.sel = tf.old = tab; tf.t = FADE; rf.sel = rf.old = 0; rf.t = FADE;
                redraw_top = redraw_bot = true; continue;
            }
            snprintf(out, (size_t)out_n, "%s", p);
            return UI_RUN;
        }
        if ((d & KEY_X) && cnt && (star || !ent_isdir[cur])) {
            char p[256];
            if (star) snprintf(p, sizeof(p), "%s", star_path(cur)); else ent_path(p, cur);
            fav_toggle(p); redraw_top = redraw_bot = true;
        }
        if (d & KEY_B) {
            if (!strcmp(bdir, root)) return UI_BACK;
            char *s = strrchr(bdir, '/');
            if (s == bdir) bdir[1] = 0; else *s = 0;
            dir_read(); cur = top = 0; tab = ntab > 1 ? 1 : 0; tf.sel = tf.old = tab; tf.t = FADE; rf.sel = rf.old = 0; rf.t = FADE;
            redraw_top = redraw_bot = true;
            continue;
        }
        if (d & KEY_SELECT) return UI_BACK;
        if (d & KEY_START) return UI_SETTINGS;
        if (cur != ocur || tab != otab) redraw_top = true;
        if (cur != ocur) { rf.old = ocur; rf.sel = cur; rf.t = 0; }
        if (tab != otab) { tf.old = otab; tf.sel = tab; tf.t = 0; }
    }
}

// ---------------------------------------------------------- settings ----
static void set_bot(u16 *fb, const ui_setting_t *it, int n, const fade_t *fd)
{
    static const char *help = "LEFT / RIGHT: change    B: back";
    memcpy(fb, bg_bot, sizeof(bg_bot));
    draw_text(fb, &ui_font_m, 128 - text_w(&ui_font_m, "Settings") / 2, cap_y(&ui_font_m, 6, 16), "Settings", C_TEXT, 31);
    for (int i = 0; i < n; i++) {
        int y = 30 + i * 38;
        rrect(fb, 10, y, 236, 32, 12, 0, C_WHITE, 26);
        glow_ring(fb, 10, y, 236, 32, 12, fade_a(fd, i));
        draw_text(fb, &ui_font_s, 20, cap_y(&ui_font_s, y + 2, 16), it[i].label, C_TEXT, 31);
        char v[24]; snprintf(v, sizeof(v), "%d%s", *it[i].val, it[i].suffix);
        draw_text(fb, &ui_font_s, 236 - text_w(&ui_font_s, v), cap_y(&ui_font_s, y + 2, 16), v, C_CYAN, 31);
        int span = it[i].max - it[i].min, w = span ? 210 * (*it[i].val - it[i].min) / span : 0;
        rrect(fb, 20, y + 21, 216, 6, 3, 0, RGB(25, 28, 30), 31);
        rrect(fb, 20, y + 21, w + 6, 6, 3, 0, C_CYAN, 31);
    }
    draw_text(fb, &ui_font_s, 128 - text_w(&ui_font_s, help) / 2, cap_y(&ui_font_s, 170, 14), help, C_SOFT, 31);
}

int ui_settings(ui_setting_t *it, int n)
{
    ui_video();
    polled = false;
    top_home();
    fade_t fd = { 0, 0, FADE };
    bool dirty = true;
    for (;;) {
        bool st = fade_step(&fd);
        if (dirty || st) { set_bot(bot_buf, it, n, &fd); bot_present(); dirty = false; }
        frame_wait();
        if (polled) return UI_POLL;
        scanKeys();
        u32 k = keysDownRepeat(), d = keysDown();
        int s = fd.sel;
        if (k & KEY_UP) fade_to(&fd, (s + n - 1) % n);
        if (k & KEY_DOWN) fade_to(&fd, (s + 1) % n);
        if (d & KEY_TOUCH) { touchPosition t; touchRead(&t); int i = (t.py - 30) / 38; if (t.py >= 30 && i < n) fade_to(&fd, i); }
        if (k & (KEY_LEFT | KEY_RIGHT)) {
            ui_setting_t *e = &it[fd.sel];
            int v = *e->val + ((k & KEY_RIGHT) ? e->step : -e->step);
            if (v < e->min) v = e->min;
            if (v > e->max) v = e->max;
            if (v != *e->val) { *e->val = v; if (e->apply) e->apply(v); dirty = true; }
        }
        if (d & (KEY_B | KEY_SELECT)) return UI_BACK;
    }
}
