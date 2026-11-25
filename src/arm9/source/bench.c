// Development tool: built only with make DEV=1 (ODSI_DEV).
#ifdef ODSI_DEV
// OpenDSi memory benchmark (DSi): cost of loads/stores per memory type.
// Clean-room code. Results go to TRAP.LOG as BENCH lines.
#include <nds.h>
#include <stdlib.h>
#include "telemetry.h"

#define N (1u << 20)

static u32 dtcm_buf[64] DTCM_DATA __attribute__((aligned(32)));

// 8 stores + 8 loads per step, like the interpreter's state traffic.
__attribute__((section(".itcm.text.bench"), target("arm"), noinline))
static u32 state_mix(volatile u32 *b, u32 n)
{
    u32 acc = 0;
    for (u32 i = 0; i < n; i++) {
        b[0] = i; b[1] = acc; b[2] = i + 1; b[3] = acc ^ i;
        b[4] = i; b[5] = acc; b[6] = i + 2; b[7] = acc + 1;
        acc += b[8] + b[9] + b[10] + b[11] + b[12] + b[13] + b[14] + b[15];
    }
    return acc;
}

__attribute__((section(".itcm.text.bench"), target("arm"), noinline))
static u32 loads_only(volatile u32 *b, u32 n, u32 mask)
{
    u32 acc = 0;
    for (u32 i = 0; i < n; i++)
        acc += b[(i * 8) & mask];
    return acc;
}

static void run(const char *name, volatile u32 *b)
{
    u32 t = tm_ms();
    u32 r = state_mix(b, N / 8);
    u32 ms = tm_ms() - t;
    TRAPLOG("BENCH", "test=state_mix mem=%s steps=%lu ms=%lu ns_per_step=%lu chk=%lu", name,
            (unsigned long)(N / 8), (unsigned long)ms, (unsigned long)(ms * 1000000ull / (N / 8)),
            (unsigned long)r);
}

void bench_run(void)
{
    u32 *main_small = aligned_alloc(32, 256);
    u32 *main_big = aligned_alloc(32, 1 << 20);
    TRAPLOG("BENCH", "begin arm9_mhz=%d dtcm=%08lx main=%08lx",
            (REG_SCFG_CLK & SCFG_CLK_ARM9_TWL) ? 134 : 67,
            (unsigned long)(uintptr_t)dtcm_buf, (unsigned long)(uintptr_t)main_small);
    run("dtcm", dtcm_buf);
    run("main", main_small);
    u32 t = tm_ms();
    u32 r = loads_only(main_small, N, 63);
    u32 ms = tm_ms() - t;
    TRAPLOG("BENCH", "test=loads_hit mem=main n=%lu ms=%lu chk=%lu", (unsigned long)N, (unsigned long)ms, (unsigned long)r);
    t = tm_ms();
    r = loads_only(main_big, N, (1u << 18) - 1);    // stride 32 B over 1 MB: misses
    ms = tm_ms() - t;
    TRAPLOG("BENCH", "test=loads_miss mem=main n=%lu ms=%lu chk=%lu", (unsigned long)N, (unsigned long)ms, (unsigned long)r);
    t = tm_ms();
    r = loads_only(dtcm_buf, N, 63);
    ms = tm_ms() - t;
    TRAPLOG("BENCH", "test=loads_hit mem=dtcm n=%lu ms=%lu chk=%lu", (unsigned long)N, (unsigned long)ms, (unsigned long)r);
    free(main_small);
    free(main_big);
}

// ---- MPU / cache policy experiment (BENCH2) ----
#define ARMFN __attribute__((target("arm"), noinline))
ARMFN static u32 cp15_c1(void) { u32 v; asm volatile("mrc p15,0,%0,c1,c0,0" : "=r"(v)); return v; }
ARMFN static u32 cp15_c2(void) { u32 v; asm volatile("mrc p15,0,%0,c2,c0,0" : "=r"(v)); return v; }
ARMFN static void cp15_set_c2(u32 v) { asm volatile("mcr p15,0,%0,c2,c0,0" :: "r"(v)); }
ARMFN static u32 cp15_c3(void) { u32 v; asm volatile("mrc p15,0,%0,c3,c0,0" : "=r"(v)); return v; }
ARMFN static void cp15_set_c3(u32 v) { asm volatile("mcr p15,0,%0,c3,c0,0" :: "r"(v)); }
ARMFN static u32 cp15_c5d(void) { u32 v; asm volatile("mrc p15,0,%0,c5,c0,2" : "=r"(v)); return v; }
ARMFN static void cp15_set_c5d(u32 v) { asm volatile("mcr p15,0,%0,c5,c0,2" :: "r"(v)); }
// Region register access for a run-time region number.
ARMFN static void cp15_set_region(u32 n, u32 v)
{
    switch (n) {
    case 0: asm volatile("mcr p15,0,%0,c6,c0,0" :: "r"(v)); break;
    case 1: asm volatile("mcr p15,0,%0,c6,c1,0" :: "r"(v)); break;
    case 2: asm volatile("mcr p15,0,%0,c6,c2,0" :: "r"(v)); break;
    case 3: asm volatile("mcr p15,0,%0,c6,c3,0" :: "r"(v)); break;
    case 4: asm volatile("mcr p15,0,%0,c6,c4,0" :: "r"(v)); break;
    case 5: asm volatile("mcr p15,0,%0,c6,c5,0" :: "r"(v)); break;
    case 6: asm volatile("mcr p15,0,%0,c6,c6,0" :: "r"(v)); break;
    default: asm volatile("mcr p15,0,%0,c6,c7,0" :: "r"(v)); break;
    }
}

void bench2_run(void)
{
    TRAPLOG("BENCH2", "cp15_control=%08lx dcache_bits=%02lx wbuf_bits=%02lx dperm=%08lx",
            (unsigned long)cp15_c1(), (unsigned long)cp15_c2(), (unsigned long)cp15_c3(),
            (unsigned long)cp15_c5d());
    for (u32 i = 0; i < 8; i++)
        TRAPLOG("BENCH2", "region=%lu value=%08lx", (unsigned long)i, (unsigned long)CP15_GetRegion(i));

    u32 *buf = aligned_alloc(65536, 65536);
    if (!buf) { TRAPLOG("BENCH2", "alloc_failed=1"); return; }
    run("main_default", buf);

    // Use only a disabled region: a used one may cover DTCM, I/O or code.
    int rn = -1;
    for (int i = 7; i >= 0; i--)
        if (!(CP15_GetRegion(i) & 1)) { rn = i; break; }
    TRAPLOG("BENCH2", "free_region=%d", rn);
    if (rn < 0) { free(buf); return; }
    u32 bit = 1u << rn;
    u32 o2 = cp15_c2(), o3 = cp15_c3(), o5 = cp15_c5d();
    int old = enterCriticalSection();
    DC_FlushAll();
    cp15_set_c5d((o5 & ~(0xFu << (rn * 4))) | (3u << (rn * 4)));
    cp15_set_region(rn, ((u32)(uintptr_t)buf & 0xFFFFF000) | CP15_REGION_SIZE_64KB | 1);
    cp15_set_c2(o2 | bit);
    cp15_set_c3(o3 | bit);                  // cachable + bufferable = write-back
    leaveCriticalSection(old);
    run("main_writeback", buf);

    old = enterCriticalSection();
    DC_FlushAll();
    cp15_set_c3(o3 & ~bit);               // cachable, not bufferable = write-through
    leaveCriticalSection(old);
    run("main_writethrough", buf);

    old = enterCriticalSection();
    DC_FlushAll();
    cp15_set_region(rn, 0); cp15_set_c2(o2); cp15_set_c3(o3); cp15_set_c5d(o5);
    leaveCriticalSection(old);
    TRAPLOG("BENCH2", "restored region=%d value=%08lx", rn, (unsigned long)CP15_GetRegion(rn));
    free(buf);
}

#endif // ODSI_DEV
