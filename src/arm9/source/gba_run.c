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

void gba_render(const gba_t *g, u16 *fb, int stride, u16 or_mask);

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
    u16 *screen;
    bool user_stop;
} run_t;

static run_t *R;

bool jita_init(gba_t *g);
bool gba_jita_on = true;   // ARM IWRAM/EWRAM translator (TEST_LOG 1i), exact
#ifdef ODSI_DEV
bool jit_init(gba_t *g);
void jit_log_stats(void);
extern jit_stats_t jit_stats;
bool gba_jit_on = false;   // v1 is exact but not yet faster (see TEST_LOG 1d)
void jita_log(void);
typedef struct { u32 blocks, runs, declined, retrans, flushes, words; u64 insns; } jita_stats_t;
extern jita_stats_t jita_stats;
#else
static jit_stats_t jit_stats;   // zero: no translator in this build
#define gba_jit_on false
#endif

// State CRC: zlib CRC-32, the same as the host probe's STATE_HASH: the DSi
// run must give the host's value (exactness on the device itself).
#define crc32_buf(c, p, n) odsi_crc32((c), (p), (n))

static u32 state_crc(const gba_t *g)
{
    u32 h = 0;
    h = crc32_buf(h, g->r, sizeof(g->r));
    h = crc32_buf(h, &g->cpsr, 4);
    h = crc32_buf(h, &g->cycles, sizeof(g->cycles));
    h = crc32_buf(h, g->ewram, GBA_EWRAM_SIZE);
    h = crc32_buf(h, g->iwram, GBA_IWRAM_SIZE);
    h = crc32_buf(h, g->io, sizeof(g->io));
    h = crc32_buf(h, g->pal, sizeof(g->pal));
    h = crc32_buf(h, g->vram, GBA_VRAM_SIZE);
    h = crc32_buf(h, g->oam, sizeof(g->oam));
    h = crc32_buf(h, g->sram, GBA_SRAM_SIZE);
    return h;
}

// Raw bus ticks (33.5 MHz) from the telemetry timers 0+1.
static u32 prof_ticks(void) { return (u32)cpuGetTiming(); }

// Core state in DTCM (1-cycle data RAM, no main-RAM bus traffic for the
// registers, I/O, palette, OAM and page table). Large memories: main RAM.
static gba_t gba_core DTCM_BSS;
_Static_assert(sizeof(gba_t) <= 7 * 1024, "gba_t too large for DTCM");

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
        gba_render(g, r->screen + 16 * 256 + 8, 256, 0x8000);   // straight into VRAM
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

bool gba_run_probe(const char *path, u32 max_frames, int save_type, gba_run_result_t *out)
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

    memset(&gba_core, 0, sizeof(gba_core));
    r.g = gba_mem_alloc(&gba_core) ? &gba_core : NULL;
    r.slots = isDSiMode() ? 128 : 12;                  // 8 MB on DSi, 768 KB in DS mode
    // ROM cache: allocated first and once per session (no fragmentation).
    static u8 *cache_pool;
    if (!cache_pool) cache_pool = malloc((size_t)r.slots * PAGE);
    r.cache = cache_pool;
    r.slot_page = malloc(sizeof(int) * r.slots);
    if (!r.g || !r.cache || !r.slot_page) {
        snprintf(out->reason, sizeof(out->reason), "out_of_memory");
        if (r.g)
            gba_mem_free(r.g);
        free(r.slot_page);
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
    g->prof_ticks = prof_ticks;
    if (gba_jita_on && !jita_init(g))
        TRAPLOG("GBA_JITA", "init_failed=1");
#ifdef ODSI_DEV
    if (gba_jit_on && !jit_init(g))
        TRAPLOG("GBA_JIT", "init_failed=1");
#endif
    memset(g->sram, 0xFF, GBA_SRAM_SIZE);
    g->save_type = (u8)save_type;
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
            "arm9_mhz_before=%d arm9_mhz=%d core_bytes=%u core_at=%08lx",
            path, (unsigned long)size, (unsigned long)max_frames, r.slots, r.slots * 64,
            (unsigned long)(uintptr_t)sbrk(0), old_clock ? 134 : 67,
            (isDSiMode() && (REG_SCFG_CLK & SCFG_CLK_ARM9_TWL)) ? 134 : 67,
            (unsigned)sizeof(gba_t), (unsigned long)(uintptr_t)&gba_core);
    r.t0 = tm_ms();
    gba_run(g, max_frames, 0xFFFFFFFFFFFFull);
    u32 ms = tm_ms() - r.t0;
    if (isDSiMode())
        setCpuClock(old_clock);

#ifdef ODSI_DEV
    if (gba_jit_on) jit_log_stats();
    if (gba_jita_on)
        TRAPLOG("GBA_JITA", "blocks=%lu runs=%lu insns=%llu declined=%lu retrans=%lu flushes=%lu words=%lu",
                (unsigned long)jita_stats.blocks, (unsigned long)jita_stats.runs,
                (unsigned long long)jita_stats.insns, (unsigned long)jita_stats.declined,
                (unsigned long)jita_stats.retrans, (unsigned long)jita_stats.flushes,
                (unsigned long)jita_stats.words);
    if (gba_jita_on) jita_log();
#endif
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
            "miss_ms=%lu render_ms=%lu poll_ms=%lu frame_cb_ms=%lu forced_blank_frames=%lu "
            "halt_ms=%lu halts=%lu sync_ms=%lu events=%lu state_crc=%08lx cycles=%llu "
            "jit=%d jit_blocks=%lu jit_words=%lu jit_runs=%lu jit_insns=%llu jit_declined=%lu jit_flushes=%lu jit_selfloops=%lu",
            out->reason, (unsigned long)g->stop_pc, (unsigned long)g->stop_opcode,
            (unsigned long)((g->cpsr >> 5) & 1), g->stop_text, (unsigned long)g->frames,
            (unsigned long long)g->instructions, (unsigned long long)g->spin_skipped,
            (unsigned long)ms, (unsigned long)out->fps_x10,
            (unsigned long)(ms ? g->instructions / 100 / ms : 0),
            (unsigned long)r.misses, (unsigned long)r.miss_ms,
            (unsigned long)r.render_ms, (unsigned long)r.poll_ms, (unsigned long)r.frame_cb_ms,
            (unsigned long)r.forced_blank_frames,
            (unsigned long)(g->prof_halt / (BUS_CLOCK / 1000)), (unsigned long)g->prof_halts,
            (unsigned long)(g->prof_sync / (BUS_CLOCK / 1000)), (unsigned long)g->prof_events,
            (unsigned long)state_crc(g), (unsigned long long)g->cycles,
            gba_jit_on, (unsigned long)jit_stats.blocks, (unsigned long)jit_stats.words,
            (unsigned long)jit_stats.runs, (unsigned long long)jit_stats.insns,
            (unsigned long)jit_stats.declined, (unsigned long)jit_stats.flushes, (unsigned long)jit_stats.self_loops);

    fclose(r.f);
    if (r.g)
        gba_mem_free(r.g);
    free(r.slot_page);
    return g->stop == STOP_FRAMES && !r.user_stop;
}

#ifdef ODSI_DEV
// ---- CORE_BENCH: the core alone on a synthetic program in IWRAM ----
// Thumb loop (registers change each pass: no spin skip):
//   loop: adds r0,#1 ; adds r1,r1,r0 ; lsls r2,r1,#3 ; eors r3,r2 ;
//         ldr r4,[r5,#0] ; str r3,[r5,#4] ; b loop
static const u16 bench_thumb[] = { 0x3001, 0x1809, 0x00CA, 0x4053, 0x682C, 0x606B, 0xE7F8 };
// ARM loop like a sound mixer step:
//   loop: ldrsb r6,[r5,#1] ; mla r1,r6,r2,r1 ; add r0,r0,r1,lsr #8 ; bic r3,r0,#0xFF000000 ;
//         ldrh r4,[r5,#2] ; strh r3,[r5,#4] ; subs r7,r7,#1 ; b loop
static const u32 bench_arm[] = { 0xE1D560D1, 0xE0211296, 0xE0800421, 0xE3C034FF,
                                 0xE1D540B2, 0xE1C530B4, 0xE2577001, 0xEAFFFFF7 };

static void core_bench_one(const char *name, u32 n, bool profile, bool irq_off, bool arm)
{
    gba_t *g = &gba_core;
    memset(g, 0, sizeof(*g));
    if (!gba_mem_alloc(g)) { TRAPLOG("CORE_BENCH", "alloc_failed=1"); return; }
    gba_reset(g);
    if (arm) memcpy(g->iwram, bench_arm, sizeof(bench_arm));
    else memcpy(g->iwram, bench_thumb, sizeof(bench_thumb));
    g->r[5] = 0x03001000;
    g->r[2] = 3;
    g->r[15] = 0x03000000;
    if (!arm) g->cpsr |= F_T;
    if (profile) g->prof_ticks = prof_ticks;
    u32 ime = REG_IME;
    if (irq_off) REG_IME = 0;
    u32 t0 = cpuGetTiming();
    gba_run(g, 0xFFFFFFFF, n);
    u32 dt = cpuGetTiming() - t0;
    REG_IME = ime;
    crash_main_beat++;
    u32 us = (u32)((u64)dt * 1000000ull / BUS_CLOCK);
    TRAPLOG("CORE_BENCH", "test=%s instructions=%llu us=%lu ns_per_insn=%lu arm9_cycles_per_insn=%lu "
            "events=%lu sync_us=%lu frames=%lu",
            name, (unsigned long long)g->instructions, (unsigned long)us,
            (unsigned long)((u64)us * 1000 / (g->instructions ? g->instructions : 1)),
            (unsigned long)((u64)us * 134 / (g->instructions ? g->instructions : 1)),
            (unsigned long)g->prof_events,
            (unsigned long)(g->prof_sync * 1000000ull / BUS_CLOCK), (unsigned long)g->frames);
    gba_mem_free(g);
}

// Calibration: 4 ALU ops + loop = 6 instructions, about 8 cycles per pass
// on ARM946E-S (taken branch 3 cycles).
__attribute__((section(".itcm.text.cal"), target("arm"), noinline))
static u32 cal_loop(u32 n)
{
    u32 a = 1, b = 2;
    for (u32 i = 0; i < n; i++) {
        a += b; b ^= a; a = a << 1 | a >> 31;
        asm volatile("" : "+r"(a), "+r"(b));
    }
    return a ^ b;
}

void gba_core_bench(void)
{
    core_bench_one("arm_mixer", 1000000, false, false, true);
    core_bench_one("thumb_irq_on", 1000000, false, false, false);
    for (int off = 0; off < 2; off++) {
        u32 ime = REG_IME;
        if (off) REG_IME = 0;
        u32 t0 = cpuGetTiming();
        u32 r = cal_loop(10000000);
        u32 dt = cpuGetTiming() - t0;
        REG_IME = ime;
        crash_main_beat++;
        u32 us = (u32)((u64)dt * 1000000ull / BUS_CLOCK);
        TRAPLOG("CORE_BENCH", "test=cal_loop irq_off=%d passes=10000000 us=%lu cycles_per_pass_x10=%lu chk=%lu",
                off, (unsigned long)us, (unsigned long)((u64)us * 1340 / 10000000), (unsigned long)r);
    }
}
#endif // ODSI_DEV
