// FastDSi telemetry. Clean-room code.
#include <nds.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "telemetry.h"

volatile bool tm_fs_busy = false;
bool tm_sd_ok = false;
void (*tm_mirror)(const char *line) = NULL;

// Timers 0+1 cascade at BUS_CLOCK (33.513982 MHz): a free 32-bit counter.
// It wraps after 128 s. We extend it to 64 bits in tm_ticks().
static uint32_t last_lo;
static uint64_t ticks_hi;

static uint64_t tm_ticks(void)
{
    uint32_t lo = cpuGetTiming();
    int old = enterCriticalSection();
    if (lo < last_lo)
        ticks_hi += 0x100000000ull;
    last_lo = lo;
    uint64_t t = ticks_hi | lo;
    leaveCriticalSection(old);
    return t;
}

uint32_t tm_ms(void)
{
    return (uint32_t)(tm_ticks() / (BUS_CLOCK / 1000));
}

uint32_t tm_us(void)
{
    return (uint32_t)((tm_ticks() * 1000000ull) / BUS_CLOCK);
}

void tm_init(bool sd_ok)
{
    cpuStartTiming(0);
    tm_sd_ok = sd_ok;
    if (sd_ok) {
        mkdir(FDSI_DIR, 0777);
        mkdir(FDSI_LOG_DIR, 0777);
    }
}

void tm_log(const char *path, const char *tag, const char *fmt, ...)
{
    char line[512];
    int n = snprintf(line, sizeof(line), "T=%lu %s ", (unsigned long)tm_ms(), tag);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    va_end(ap);

    if (tm_sd_ok) {
        tm_fs_busy = true;
        FILE *f = fopen(path, "a");
        if (f) {
            fputs(line, f);
            fputc('\n', f);
            fclose(f);
        }
        tm_fs_busy = false;
    }
    if (tm_mirror) {
        const char *base = strrchr(path, '/');
        char tagged[560];
        snprintf(tagged, sizeof(tagged), "LOG %s %s", base ? base + 1 : path, line);
        tm_mirror(tagged);
    }
}

// FNV-1a hash of a memory range. It shows if a palette is all one color.
static uint32_t fnv1a(const volatile uint16_t *p, int count, bool *all_same)
{
    uint32_t h = 2166136261u;
    uint16_t first = p[0];
    *all_same = true;
    for (int i = 0; i < count; i++) {
        uint16_t v = p[i];
        if (v != first)
            *all_same = false;
        h = (h ^ (v & 0xFF)) * 16777619u;
        h = (h ^ (v >> 8)) * 16777619u;
    }
    return h;
}

void tm_capture_screen_state(const char *why)
{
    bool same_main, same_sub;
    uint32_t hm = fnv1a(BG_PALETTE, 256, &same_main);
    uint32_t hs = fnv1a(BG_PALETTE_SUB, 256, &same_sub);
    TRAPLOG("SCREEN", "why=%s DISPCNT=%08lx DISPCNT_SUB=%08lx BG0CNT=%04x BG1CNT=%04x "
            "BG2CNT=%04x BG3CNT=%04x MASTER_BRIGHT=%04x BLDCNT=%04x POWCNT=%04x",
            why, (unsigned long)REG_DISPCNT, (unsigned long)REG_DISPCNT_SUB,
            REG_BG0CNT, REG_BG1CNT, REG_BG2CNT, REG_BG3CNT,
            REG_MASTER_BRIGHT, REG_BLDCNT, REG_POWERCNT);
    TRAPLOG("PALETTE", "why=%s main_hash=%08lx main_uniform=%d main_c0=%04x "
            "sub_hash=%08lx sub_uniform=%d sub_c0=%04x",
            why, (unsigned long)hm, same_main, BG_PALETTE[0],
            (unsigned long)hs, same_sub, BG_PALETTE_SUB[0]);
}
