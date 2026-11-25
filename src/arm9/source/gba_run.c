// OpenDSi GBA runner on the DSi. Clean-room code.
// Runs the clean-room GBA core (interpreter) for N frames. Shows frames on
// the top screen, logs progress to TRAP.LOG, and keeps the watchdog and the
// Wi-Fi link alive. This is a diagnostic run, not full-speed play.
#include <nds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../gbacore/gba.h"
#include "crash.h"
#include "gba_run.h"
#include "net.h"
#include "telemetry.h"

void gba_render(const gba_t *g, u16 *fb);

#define PAGE 65536u

typedef struct {
    gba_t *g;
    FILE *f;
    u8 *cache;
    int slots;
    int *slot_page;
    int hand;
    u32 misses;
    u32 miss_ms;
    u32 t0;
    u32 last_dispcnt;
    u32 dispcnt_logged;
    u32 forced_blank_frames;
    u32 render_every;
    u32 render_ms, poll_ms, frame_cb_ms;
    u16 *fb;
    u16 *screen;
    bool user_stop;
} run_t;

static run_t *R;

static u8 *page_miss(void *ctx, u32 page)
{
    run_t *r = ctx;
    int s = r->hand;
    r->hand = (r->hand + 1) % r->slots;
    if (r->slot_page[s] >= 0)
        r->g->rom_pages[r->slot_page[s]] = NULL;
    u8 *dst = r->cache + (u32)s * PAGE;
    u32 t = tm_ms();
    tm_fs_busy = true;
    fseek(r->f, (long)page * PAGE, SEEK_SET);
    size_t n = fread(dst, 1, PAGE, r->f);
    tm_fs_busy = false;
    if (n < PAGE)
        memset(dst + n, 0xFF, PAGE - n);
    r->miss_ms += tm_ms() - t;
    r->slot_page[s] = (int)page;
    r->g->rom_pages[page] = dst;
    r->misses++;
    return dst;
}

static void on_io(void *ctx, u32 addr, u32 value, int size, u32 pc)
{
    run_t *r = ctx;
    if ((addr & 0x3FF) == 0 && (value & 0xFFFF) != r->last_dispcnt) {
        r->last_dispcnt = value & 0xFFFF;
        if (r->dispcnt_logged++ < 48)
            TRAPLOG("GBA_DISPCNT", "frame=%lu value=%04lx mode=%lu forced_blank=%lu bg=%lx obj=%lu pc=%08lx",
                    (unsigned long)r->g->frames, (unsigned long)(value & 0xFFFF),
                    (unsigned long)(value & 7), (unsigned long)((value >> 7) & 1),
                    (unsigned long)((value >> 8) & 15), (unsigned long)((value >> 12) & 1),
                    (unsigned long)pc);
    }
    (void)size;
}

static void on_swi(void *ctx, u32 num, u32 pc) { (void)ctx; (void)num; (void)pc; }

static void on_frame(void *ctx, u32 frame)
{
    run_t *r = ctx;
    gba_t *g = r->g;
    crash_main_beat++;
    if (IO16(g, 0) & 0x80)
        r->forced_blank_frames++;
    u32 t_cb = tm_ms();
    if (frame % r->render_every == 0) {
        u32 t_r = tm_ms();
        gba_render(g, r->fb);
        for (int y = 0; y < 160; y++) {
            u16 *d = r->screen + (16 + y) * 256 + 8;
            const u16 *s = r->fb + y * 240;
            for (int x = 0; x < 240; x++)
                d[x] = s[x] | 0x8000;
        }
        r->render_ms += tm_ms() - t_r;
    }
    if (frame % 60 == 0) {
        u32 ms = tm_ms() - r->t0;
        TRAPLOG("GBA_FRAME", "frame=%lu real_ms=%lu fps_x10=%lu dispcnt=%04x bldcnt=%04x bldy=%02x "
                "pc=%08lx instructions=%llu spin_skipped=%llu page_misses=%lu miss_ms=%lu "
                "render_ms=%lu poll_ms=%lu frame_cb_ms=%lu",
                (unsigned long)frame, (unsigned long)ms,
                (unsigned long)(ms ? frame * 10000ull / ms : 0), IO16(g, 0), IO16(g, 0x50),
                IO16(g, 0x54) & 31, (unsigned long)g->r[15],
                (unsigned long long)g->instructions, (unsigned long long)g->spin_skipped,
                (unsigned long)r->misses, (unsigned long)r->miss_ms,
                (unsigned long)r->render_ms, (unsigned long)r->poll_ms, (unsigned long)r->frame_cb_ms);
    }
    scanKeys();
    if (keysDown() & KEY_B) {
        r->user_stop = true;
        g->stop = STOP_FRAMES;
        snprintf(g->stop_text, sizeof(g->stop_text), "stopped by user (B)");
    }
    net_poll();
    cothread_yield();
    r->frame_cb_ms += tm_ms() - t_cb;
}

// Every 32 scanlines: let the Wi-Fi/IP threads run. Once per GBA frame is
// too rare at interpreter speed: the TCP link died (measured in melonDS).
static void on_poll(void *ctx)
{
    run_t *r = ctx;
    u32 t = tm_ms();
    cothread_yield();
    r->poll_ms += tm_ms() - t;
}

static const char *stop_name(stop_t s)
{
    switch (s) {
    case STOP_FRAMES: return "frame_limit";
    case STOP_UNDEFINED: return "undefined_instruction";
    case STOP_UNKNOWN_SWI: return "unknown_bios_call";
    case STOP_BAD_PC: return "bad_pc";
    case STOP_HALT_FOREVER: return "halt_forever";
    default: return "none";
    }
}

bool gba_run_probe(const char *path, u32 max_frames, gba_run_result_t *out)
{
    memset(out, 0, sizeof(*out));
    run_t r;
    memset(&r, 0, sizeof(r));
    R = &r;
    crash_stage = "gba_run";

    r.f = fopen(path, "rb");
    if (!r.f) { snprintf(out->reason, sizeof(out->reason), "file_open_failed"); return false; }
    fseek(r.f, 0, SEEK_END);
    u32 size = (u32)ftell(r.f);

    r.g = calloc(1, sizeof(gba_t));
    r.slots = isDSiMode() ? 128 : 12;                  // 8 MB on DSi, 768 KB in DS mode
    r.cache = malloc((size_t)r.slots * PAGE);
    r.slot_page = malloc(sizeof(int) * r.slots);
    r.fb = malloc(240 * 160 * 2);
    if (!r.g || !r.cache || !r.slot_page || !r.fb) {
        snprintf(out->reason, sizeof(out->reason), "out_of_memory");
        free(r.g); free(r.cache); free(r.slot_page); free(r.fb);
        fclose(r.f);
        return false;
    }
    for (int i = 0; i < r.slots; i++) r.slot_page[i] = -1;
    gba_t *g = r.g;
    g->rom = NULL;
    g->rom_size = size;
    g->rom_miss = page_miss;
    g->ctx = &r;
    g->on_io_write = on_io;
    g->on_swi = on_swi;
    g->on_frame = on_frame;
    g->on_poll = on_poll;
    memset(g->sram, 0xFF, sizeof(g->sram));
    r.last_dispcnt = 0xFFFFFFFF;
    r.render_every = 4;

    // Top screen: 16-bit bitmap. The console comes back after the run.
    videoSetMode(MODE_5_2D);
    vramSetBankA(VRAM_A_MAIN_BG);
    int bg = bgInit(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    r.screen = bgGetGfxPtr(bg);
    for (int i = 0; i < 256 * 192; i++) r.screen[i] = 0x8000 | RGB15(2, 2, 3);

    gba_reset(g);
    // DSi mode: ARM9 at 134 MHz for the run (restored after).
    bool old_clock = isDSiMode() ? setCpuClock(true) : false;
    TRAPLOG("GBA_RUN_BEGIN", "path=%s size=%lu frames=%lu cache_slots=%d cache_kb=%d heap_top=%08lx "
            "arm9_mhz_before=%d arm9_mhz=%d",
            path, (unsigned long)size, (unsigned long)max_frames, r.slots, r.slots * 64,
            (unsigned long)(uintptr_t)sbrk(0), old_clock ? 134 : 67,
            (isDSiMode() && (REG_SCFG_CLK & SCFG_CLK_ARM9_TWL)) ? 134 : 67);
    r.t0 = tm_ms();
    gba_run(g, max_frames, 0xFFFFFFFFFFFFull);
    u32 ms = tm_ms() - r.t0;
    if (isDSiMode())
        setCpuClock(old_clock);

    out->frames = g->frames;
    out->instructions = g->instructions;
    out->real_ms = ms;
    out->fps_x10 = ms ? (u32)(g->frames * 10000ull / ms) : 0;
    out->stop = g->stop;
    out->stop_pc = g->stop_pc;
    out->page_misses = r.misses;
    snprintf(out->reason, sizeof(out->reason), "%s", r.user_stop ? "user_stop" : stop_name(g->stop));
    TRAPLOG("GBA_RUN_END", "stop=%s pc=%08lx opcode=%08lx thumb=%lu text=\"%s\" frames=%lu "
            "instructions=%llu spin_skipped=%llu real_ms=%lu fps_x10=%lu mips_x10=%lu page_misses=%lu "
            "miss_ms=%lu render_ms=%lu poll_ms=%lu frame_cb_ms=%lu forced_blank_frames=%lu",
            out->reason, (unsigned long)g->stop_pc, (unsigned long)g->stop_opcode,
            (unsigned long)((g->cpsr >> 5) & 1), g->stop_text, (unsigned long)g->frames,
            (unsigned long long)g->instructions, (unsigned long long)g->spin_skipped,
            (unsigned long)ms, (unsigned long)out->fps_x10,
            (unsigned long)(ms ? g->instructions / 100 / ms : 0),
            (unsigned long)r.misses, (unsigned long)r.miss_ms,
            (unsigned long)r.render_ms, (unsigned long)r.poll_ms, (unsigned long)r.frame_cb_ms,
            (unsigned long)r.forced_blank_frames);

    fclose(r.f);
    free(r.g); free(r.cache); free(r.slot_page); free(r.fb);
    return g->stop == STOP_FRAMES && !r.user_stop;
}
