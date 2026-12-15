// a9sim: memory map, cache model, CP15, I/O, BIOS calls, HLE, ELF loader, main.
// Clean-room code (GBATEK for the DS/DSi registers, the ARM946E-S TRM for
// CP15 and the caches). See a9sim.h.
#include "a9sim.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>

// ================================================================ symbols
typedef struct { u32 addr, size; char *name; } sym_t;
static sym_t *syms; static int nsyms;
// Same address: section labels (__nw_N, __hm_N, ...: names with "__") sort first, so the
// lookup (last symbol at or below) returns the function name, the same in every build.
static int sym_rank(const char *n) { return n[0] == '_' && n[1] == '_' ? 0 : n[0] == '$' ? -1 : 1; }
static int sym_cmp(const void *a, const void *b)
{
    const sym_t *p = a, *q = b;
    if (p->addr != q->addr) return p->addr < q->addr ? -1 : 1;
    int d = sym_rank(p->name) - sym_rank(q->name);
    return d ? d : strcmp(p->name, q->name);
}
static const char *sym_name(u32 a, u32 *off)
{
    int lo = 0, hi = nsyms - 1, best = -1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (syms[m].addr <= a) { best = m; lo = m + 1; } else hi = m - 1; }
    if (best < 0) { *off = a; return "?"; }
    *off = a - syms[best].addr;
    return syms[best].name;
}
static int sym_idx(u32 a)
{
    int lo = 0, hi = nsyms - 1, best = -1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (syms[m].addr <= a) { best = m; lo = m + 1; } else hi = m - 1; }
    return best;
}
static u32 sym_addr(const char *name)
{
    for (int i = 0; i < nsyms; i++) if (!strcmp(syms[i].name, name)) return syms[i].addr;
    return 0;
}
static char *symfmt(u32 a)
{
    static char buf[4][128]; static int k;
    char *b = buf[k++ & 3]; u32 off;
    const char *n = sym_name(a, &off);
    snprintf(b, 128, "%08x %s+0x%x", a, n, off);
    return b;
}

// ================================================================ fatal
static u32 trail[64], trail_from[64], trail_lr[64]; static int ntrail;       // recent branch targets
static u32 last_pc;
void sim_fatal(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "A9SIM_FATAL "); vfprintf(stderr, fmt, ap); fprintf(stderr, "\n");
    va_end(ap);
    fprintf(stderr, "  pc %s  lr %s  cpsr %08x  icount %llu\n", symfmt(last_pc), symfmt(C.r[14]), cpu_cpsr(), (unsigned long long)C.icount);
    for (int i = 0; i < 16; i++) fprintf(stderr, "  r%-2d %08x%s", i, C.r[i], (i & 3) == 3 ? "\n" : "");
    fprintf(stderr, "  recent branch targets:\n");
    for (int i = 0; i < 60 && i < ntrail; i++) { fprintf(stderr, "    %s", symfmt(trail[(ntrail - 1 - i) & 63])); fprintf(stderr, "  from %s", symfmt(trail_from[(ntrail - 1 - i) & 63])); fprintf(stderr, "  lr %08x\n", trail_lr[(ntrail - 1 - i) & 63]); }
    {   // code around pc and from the last branch target (wild-pointer hunts)
        extern u8 *sim_code_at(u32 a);
        u32 starts[4] = { ntrail ? (trail_from[(ntrail - 1) & 63] & ~3u) - 48 : 0, (last_pc & ~3u) - 64, ntrail > 1 ? (trail[(ntrail - 2) & 63] & ~3u) : 0, ntrail > 2 ? (trail[(ntrail - 3) & 63] & ~3u) : 0 };
        for (int k = 0; k < 4; k++) {
            if (!starts[k]) continue;
            fprintf(stderr, "  code at %08x:", starts[k]);
            for (u32 a = starts[k]; a < starts[k] + 96; a += 4) { u8 *h = sim_code_at(a); u32 w = h ? (u32)h[0] | h[1] << 8 | h[2] << 16 | (u32)h[3] << 24 : 0xDEADDEAD; fprintf(stderr, "%s%08x", (a - starts[k]) % 32 ? " " : "\n    ", w); }
            fprintf(stderr, "\n");
        }
    }
    if (getenv("A9SIM_DUMPAT")) {     // A9SIM_DUMPAT=addr,addr: 32 words from each (hex)
        extern u8 *sim_code_at(u32 a);
        char buf[256]; snprintf(buf, sizeof buf, "%s", getenv("A9SIM_DUMPAT"));
        for (char *t = strtok(buf, ","); t; t = strtok(NULL, ",")) {
            u32 a0 = (u32)strtoul(t, NULL, 16) & ~3u;
            fprintf(stderr, "  dump %08x:", a0);
            for (u32 a = a0; a < a0 + 128; a += 4) { u8 *h = sim_code_at(a); u32 w = h ? (u32)h[0] | h[1] << 8 | h[2] << 16 | (u32)h[3] << 24 : 0xDEADDEAD; fprintf(stderr, "%s%08x", (a - a0) % 32 ? " " : "\n    ", w); }
            fprintf(stderr, "\n");
        }
    }
    exit(2);
}

// ================================================================ memory
static u8 itcm[0x8000];
static u8 *ram;            // 0x02000000, 16 MB
static u8 *wram;           // 0x03000000, 16 MB (shared WRAM + NWRAM windows: plain RAM here)
static u8 io[0x10000];     // 0x04000000-0x0400FFFF
static u8 pal[0x800], oam[0x800];
static u8 *vram;           // 0x06000000, 16 MB (bank mapping not modelled)
static u8 bios[0x8000];    // 0xFFFF0000

static u32 io_read(u32 a, int size);
static void io_write(u32 a, u32 v, int size);

static inline u8 *host(u32 a, bool wr)
{
    switch (a >> 24) {
    case 0x00: case 0x01: return &itcm[a & 0x7FFF];
    case 0x02: case 0x0C: case 0x0D: return &ram[a & 0xFFFFFF];   // DSi: main RAM mirror at 0x0C000000
    case 0x03: return &wram[a & 0xFFFFFF];
    case 0x05: return &pal[a & 0x7FF];
    case 0x06: return &vram[a & 0xFFFFFF];
    case 0x07: return &oam[a & 0x7FF];
    case 0x08: case 0x09: case 0x0A: return NULL;     // GBA slot: open bus
    case 0xFF: if (!wr && (a & 0xFFFF8000) == 0xFFFF0000) return &bios[a & 0x7FFF]; return NULL;
    default: return NULL;
    }
}
u8 *sim_code_at(u32 a) { u32 r = a >> 24; return (r <= 3 || r == 0x0C) ? host(a, false) : NULL; }

// ---------------------------------------------------------------- MPU (CP15 c2/c3/c6, c1 enables)
static u32 cp_ctrl = 0x00002078, cp_dcache, cp_icache, cp_wbuf, cp_reg[8], cp_dtcm, cp_itcm;
static u8 attr2[0x2000];   // per 4 KB page of regions 2 and 3: bit0 D-cachable, bit1 I-cachable, bit2 write-back
// T42: A9SIM_MPUCHK=1: an instruction fetch below 0x02000000 (ITCM and its mirrors) must be in an
// enabled MPU region with instruction access (privileged: c5 nibble 1, 2, 3, 5 or 6), else A9SIM_FATAL.
// a9sim does not model MPU aborts otherwise (a missing region would pass here and fault on the DSi).
// Off by default: the loop compares pc with pc_chk_lim as before (0x01000000), no other cost.
static u32 cp_iperm;                   // c5,c0,3 (extended); c5,c0,1 writes are expanded into it
static u32 pc_chk_lim = 0x01000000;    // 0x02000000 with A9SIM_MPUCHK
static u8 xok[0x2000];                 // per 4 KB page of 0x00000000-0x01FFFFFF: 1 = fetch allowed
// The enabled MPU region that decides address a (the highest number wins), -1: none.
static int mpu_region_of(u32 a)
{
    for (int r = 7; r >= 0; r--) {
        u32 reg = cp_reg[r];
        if (!(reg & 1)) continue;
        u32 sh = ((reg >> 1) & 31) + 1;                  // size 2^sh bytes; sh 32: all of the address space
        if (sh >= 32 || a - (reg & ~0xFFFu & ~((1u << sh) - 1)) < (1u << sh)) return r;
    }
    return -1;
}
static void mpu_xupdate(void)
{
    if (pc_chk_lim == 0x01000000) return;
    for (u32 p = 0; p < 0x2000; p++) {
        u32 ok = 1;                                      // MPU off: no protection check
        if (cp_ctrl & 1) {
            int r = mpu_region_of(p << 12);
            u32 n = r < 0 ? 0 : (cp_iperm >> (4 * r)) & 15;
            ok = (n >= 1 && n <= 3) || n == 5 || n == 6;
        }
        xok[p] = (u8)ok;
    }
}
static void mpu_fatal(u32 pc)
{
    int r = mpu_region_of(pc);
    sim_fatal("MPU: instruction fetch at %08x not allowed (A9SIM_MPUCHK): region %d, I-perm nibble %x, region 4 = %08x, c1 %08x",
              pc, r, r >= 0 ? (cp_iperm >> (4 * r)) & 15 : 0, cp_reg[4], cp_ctrl);
}
static void mpu_update(void)
{
    for (u32 p = 0; p < 0x2000; p++) {
        u32 a = 0x02000000 + p * 0x1000, at = 0;
        for (int r = 7; r >= 0; r--) {
            u32 reg = cp_reg[r];
            if (!(reg & 1)) continue;
            u32 sz = 2u << ((reg >> 1) & 31), base = reg & ~0xFFFu & ~(sz - 1);
            if (sz == 0 || a - base < sz) {
                at = ((cp_dcache >> r) & 1) | (((cp_icache >> r) & 1) << 1) | ((((cp_wbuf >> r) & 1) & (cp_dcache >> r) & 1) << 2);
                break;
            }
        }
        attr2[p] = (u8)at;
    }
}
static inline u32 page_attr(u32 a)
{
    if ((a >> 24) != 2 && (a >> 24) != 3) return 0;
    u32 at = attr2[(a - 0x02000000) >> 12];
    if (!(cp_ctrl & 4)) at &= ~5u;
    if (!(cp_ctrl & 0x1000)) at &= ~2u;
    return at;
}

// ---------------------------------------------------------------- cache model
// ARM946E-S: D-cache 4 KB, I-cache 8 KB, 4-way, 32-byte lines, read-allocate.
// Memory here always holds the CPU's latest data; the model only tracks what
// another reader (instruction fetch, DMA) would see differently:
//  - D line dirty bytes (write-back region): a fetch or DMA read of them reads
//    old memory on the DSi -> hazard.
//  - I line: a copy of the line at fill; a hit whose copy differs from memory
//    executes old code on the DSi -> hazard.
// Replacement: round-robin per set (the DSi may use random replacement: a
// reported hazard is a real missing clean/invalidate; one not reported may
// still exist under another eviction order).
#define DSETS 32
#define ISETS 64
typedef struct { u32 tag; u8 valid; u32 dirty; } dline_t;           // dirty: byte mask
typedef struct { u32 tag; u8 valid; u8 used; u8 data[32]; } iline_t;   // used: words fetched since the fill (line use, 2026-12-13)
static u32 *tw_cnt;   // A9SIM_TIERDUMP=file: tier words executed (file.bin: code, file.cnt: u32 counts)
static u32 *fill_ram, *fill_nw;   // A9SIM_FILLFN=n: I-fills per main-RAM / NWRAM line (probe windows), top n functions
static u64 il_fills[4], il_words[4], fp_lines[4]; static u32 *fp_stamp, fp_frame, fp_frames;   // fp: distinct I-lines per probe (footprint)
static u64 probes;   // per region of the line (0 other, 1 arena, 2 tier, 3 itcm): evicted lines, words used
static dline_t dc[DSETS][4]; static u8 dc_rr[DSETS];
static iline_t ic[ISETS][4]; static u8 ic_rr[ISETS];
static u64 hz_count[4];
static const char *hz_name[4] = { "FETCH_DIRTY_DCACHE", "STALE_ICACHE", "DMA_READ_DIRTY", "DCACHE_INVALIDATE_DIRTY" };
typedef struct { u32 pc, addr; int kind; u64 n; } hz_t;
static hz_t hz[64]; static int nhz;
static void hazard(int kind, u32 addr)
{
    hz_count[kind]++;
    for (int i = 0; i < nhz; i++) if (hz[i].pc == last_pc && hz[i].kind == kind) { hz[i].n++; return; }
    if (nhz < 64) { hz[nhz].pc = last_pc; hz[nhz].addr = addr; hz[nhz].kind = kind; hz[nhz].n = 1; nhz++;
        fprintf(stderr, "A9SIM_HAZARD %s pc=%s addr=%08x lr=%s\n", hz_name[kind], symfmt(last_pc), addr, symfmt(C.r[14])); }
}
static bool cache_check = true;
// Line fills by source (0 main RAM, 1 NWRAM / WRAM 0x03, 2 other): I-cache and D-cache. DSi costs
// per fill: fitted to 24 DSi A/B results (v149f->h, h->i; rms 0.51 fps-%): I main RAM 50, NWRAM 25,
// D main RAM 80, D NWRAM 25 (BENCH3 single-fill costs 93 / 40: fills overlap with other work).
static u64 miss_ic[3], miss_dc[3];
// A9SIM_PAGES=1: main-RAM line fills per 4 KB page (D and I) and D fills per static symbol, probe runs only
static u32 *pg_d, *pg_i, *pg_dt; static u64 *pg_dsym; static u32 pg_heap0;
// fills per region of the executing instruction (0 other code, 1 arena = translated in main RAM, 2 NWRAM tier, 3 ITCM)
// x type (0 I main, 1 I NWRAM, 2 D main, 3 D NWRAM): which code causes which fills (window/probe only)
static u32 *pg_unn;                                   // unnamed static data: D fills per 32-byte line (index (a >> 5) & 0x3FFFF)
static u8 cur_reg; static u64 rfill[4][4], rins[4]; static u32 tier0 = 0x0370F3A8, reg_heap0 = 0x02100000;
static u32 probe_ret;
static int sym_idx(u32 a);
static inline void pg_count(u32 a, bool ifetch)
{
    if (!pg_d || !probe_ret || (a >> 24) != 2) return;
    (ifetch ? pg_i : pg_d)[(a >> 12) & 0xFFF]++;
    if (!ifetch && (cur_reg == 1 || cur_reg == 2)) pg_dt[(a >> 12) & 0xFFF]++;
    if (!ifetch && a < pg_heap0) {                   // symbol only inside its size (size 0: 4 bytes); else the unnamed bucket
        int k = sym_idx(a);
        if (k >= 0 && a < syms[k].addr + (syms[k].size ? syms[k].size : 4)) pg_dsym[k]++; else { pg_dsym[nsyms]++; pg_unn[(a >> 5) & 0x3FFFF]++; }
    }
}
static inline int miss_src(u32 a) { u32 r = a >> 24; return (r == 2 || r == 0xC || r == 0xD) ? 0 : r == 3 ? 1 : 2; }
static dline_t *dc_find(u32 a)
{
    u32 tag = a >> 5, s = tag & (DSETS - 1);
    for (int w = 0; w < 4; w++) if (dc[s][w].valid && dc[s][w].tag == tag) return &dc[s][w];
    return NULL;
}
static void dc_read(u32 a)                     // read-allocate
{
    if (!(page_attr(a) & 1) || dc_find(a)) return;
    { int ms = miss_src(a); miss_dc[ms]++; if (ms < 2 && probe_ret) rfill[cur_reg][2 + ms]++; } pg_count(a, false);
    u32 tag = a >> 5, s = tag & (DSETS - 1), w = dc_rr[s]++ & 3;
    dc[s][w].tag = tag; dc[s][w].valid = 1; dc[s][w].dirty = 0;   // eviction writes back (memory is current here)
}
static inline void dc_write(u32 a, int size)
{
    u32 at = page_attr(a);
    if (!(at & 1)) return;
    dline_t *l = dc_find(a);
    if (!l) return;                            // write miss: no allocate, goes to memory
    if (at & 4) l->dirty |= ((1u << size) - 1) << (a & 31);
}
static void dc_clean(dline_t *l) { l->dirty = 0; }
static void dc_inval(dline_t *l) { if (l->dirty) hazard(3, l->tag << 5); l->valid = 0; l->dirty = 0; }
static inline void fetch_check(u32 a, int size)
{
    u32 at = page_attr(a);
    dline_t *d = dc_find(a);
    if (d && (d->dirty >> (a & 31)) & ((1u << size) - 1)) hazard(0, a);
    if (!(at & 2)) return;
    u32 tag = a >> 5, s = tag & (ISETS - 1);
    if (probe_ret) {                            // footprint: first fetch from this line in this probe
        if (!fp_stamp) fp_stamp = calloc(1u << 20, 4);
        u32 fi = tag & 0xFFFFF;
        if (fp_stamp[fi] != fp_frame) { fp_stamp[fi] = fp_frame;
            u32 la = a & ~31u; fp_lines[(la >> 24) == 2 ? (la >= reg_heap0) : (la >> 20) == 0x037 ? (la >= tier0 ? 2 : 0) : (la >> 24) == 1 ? 3 : 0]++; }
    }
    u8 *h = host(a & ~31u, false);
    for (int w = 0; w < 4; w++) if (ic[s][w].valid && ic[s][w].tag == tag) {
        if (memcmp(ic[s][w].data + (a & 31), h + (a & 31), size)) {
            hazard(1, a);
            memcpy(ic[s][w].data, h, 32);      // report once per change
        }
        ic[s][w].used |= 1u << ((a & 31) >> 2);
        return;
    }
    { int ms = miss_src(a); miss_ic[ms]++; if (ms < 2 && probe_ret) rfill[cur_reg][ms]++; } pg_count(a, true);
    if (probe_ret && fill_ram) { if ((a >> 24) == 2) fill_ram[(a & 0xFFFFFF) >> 5]++; else if ((a >> 20) == 0x037) fill_nw[(a & 0xFFFFF) >> 5]++; }
    u32 w = ic_rr[s]++ & 3;
    if (ic[s][w].valid && probe_ret) {          // line use of the evicted line, by its region
        u32 la = ic[s][w].tag << 5;
        int r = (la >> 24) == 2 ? (la >= reg_heap0) : (la >> 20) == 0x037 ? (la >= tier0 ? 2 : 0) : (la >> 24) == 1 ? 3 : 0;
        il_fills[r]++; il_words[r] += (u64)__builtin_popcount(ic[s][w].used);
    }
    ic[s][w].tag = tag; ic[s][w].valid = 1; ic[s][w].used = (u8)(1u << ((a & 31) >> 2)); memcpy(ic[s][w].data, h, 32);
}
static void dma_read_check(u32 a, u32 bytes)
{
    if (!cache_check) return;
    for (u32 x = a & ~31u; x < a + bytes; x += 32) {
        dline_t *d = dc_find(x);
        if (d && d->dirty) { hazard(2, x); return; }
    }
}

// ---------------------------------------------------------------- CPU access
static inline void wr_track(u32 a, int size)
{
    if (cache_check && ((a >> 24) == 2 || (a >> 24) == 3)) dc_write(a, size);
}
u32 mem_r32(u32 a)
{
    if ((a >> 24) == 4) return io_read(a, 4);
    if (cache_check && ((a >> 24) == 2 || (a >> 24) == 3)) dc_read(a);
    u8 *h = host(a, false);
    if (!h) { if ((a >> 24) >= 8 && (a >> 24) <= 0xA) return 0xFFFFFFFF; sim_fatal("read32 unmapped %08x", a); }
    u32 v; memcpy(&v, h, 4); return v;
}
u32 mem_r16(u32 a)
{
    if ((a >> 24) == 4) return io_read(a, 2);
    if (cache_check && ((a >> 24) == 2 || (a >> 24) == 3)) dc_read(a);
    u8 *h = host(a, false);
    if (!h) { if ((a >> 24) >= 8 && (a >> 24) <= 0xA) return 0xFFFF; sim_fatal("read16 unmapped %08x", a); }
    u16 v; memcpy(&v, h, 2); return v;
}
u32 mem_r8(u32 a)
{
    if ((a >> 24) == 4) return io_read(a, 1);
    if (cache_check && ((a >> 24) == 2 || (a >> 24) == 3)) dc_read(a);
    u8 *h = host(a, false);
    if (!h) { if ((a >> 24) >= 8 && (a >> 24) <= 0xA) return 0xFF; sim_fatal("read8 unmapped %08x", a); }
    return *h;
}
static u32 watch_w = 1;              // A9SIM_WATCHW=addr: log every 32-bit write there (pc, value, icount)
void mem_w32(u32 a, u32 v)
{
    if (watch_w == 1) { const char *e = getenv("A9SIM_WATCHW"); watch_w = e ? (u32)strtoul(e, NULL, 16) : 0; }
    if (watch_w && (a & ~3u) == watch_w) fprintf(stderr, "A9SIM_WATCHW at=%08x v=%08x pc=%s icount=%llu\n", a, v, symfmt(last_pc), (unsigned long long)C.icount);
    if ((a >> 24) == 4) { io_write(a, v, 4); return; }
    u8 *h = host(a, true);
    if (!h) { if ((a >> 24) >= 8 && (a >> 24) <= 0xA) return; sim_fatal("write32 unmapped %08x = %08x", a, v); }
    wr_track(a, 4); memcpy(h, &v, 4);
}
void mem_w16(u32 a, u16 v)
{
    if ((a >> 24) == 4) { io_write(a, v, 2); return; }
    u8 *h = host(a, true);
    if (!h) { if ((a >> 24) >= 8 && (a >> 24) <= 0xA) return; sim_fatal("write16 unmapped %08x = %04x", a, v); }
    wr_track(a, 2); memcpy(h, &v, 2);
}
void mem_w8(u32 a, u8 v)
{
    if ((a >> 24) == 4) { io_write(a, v, 1); return; }
    if ((a >> 24) == 6) return;                // VRAM: no 8-bit writes from the ARM9
    u8 *h = host(a, true);
    if (!h) { if ((a >> 24) >= 8 && (a >> 24) <= 0xA) return; sim_fatal("write8 unmapped %08x = %02x", a, v); }
    wr_track(a, 1); *h = v;
}
u32 mem_fetch32(u32 a)
{
    last_pc = a;
    u8 *h = host(a, false);
    if (!h || (a >> 24) == 4) sim_fatal("fetch from %08x", a);
    if (cache_check) fetch_check(a, 4);
    u32 v; memcpy(&v, h, 4); return v;
}
u16 mem_fetch16(u32 a)
{
    last_pc = a;
    u8 *h = host(a, false);
    if (!h || (a >> 24) == 4) sim_fatal("fetch from %08x", a);
    if (cache_check) fetch_check(a, 2);
    u16 v; memcpy(&v, h, 2); return v;
}

// ---------------------------------------------------------------- CP15
u32 cp15_read(u32 crn, u32 crm, u32 op1, u32 op2)
{
    (void)op1;
    switch (crn) {
    case 0: return op2 == 1 ? 0x0F0D2112 : op2 == 2 ? 0x00140180 : 0x41059461;   // ID, cache type, TCM size
    case 1: return cp_ctrl;
    case 2: return op2 ? cp_icache : cp_dcache;
    case 3: return cp_wbuf;
    case 5: return 0;
    case 6: return cp_reg[crm & 7];
    case 9: return op2 ? cp_itcm : cp_dtcm;
    default: return 0;
    }
}
void cp15_write(u32 crn, u32 crm, u32 op1, u32 op2, u32 v)
{
    (void)op1;
    switch (crn) {
    case 1: cp_ctrl = v; mpu_xupdate(); return;
    case 2: if (op2) cp_icache = v; else cp_dcache = v; mpu_update(); return;
    case 3: cp_wbuf = v; mpu_update(); return;
    case 5:                                              // T42: instruction permissions (reads still return 0)
        if (op2 == 3) cp_iperm = v;
        else if (op2 == 1) { cp_iperm = 0; for (int r = 0; r < 8; r++) cp_iperm |= ((v >> (2 * r)) & 3) << (4 * r); }
        mpu_xupdate(); return;
    case 6: cp_reg[crm & 7] = v; mpu_update(); mpu_xupdate(); return;
    case 9: if (crm == 1) { if (op2) cp_itcm = v; else cp_dtcm = v; } return;
    case 7: break;
    default: return;
    }
    // c7: cache operations, wait for interrupt
    switch ((crm << 4) | op2) {
    case 0x04: case 0x82: return;                                              // wait for interrupt: no IRQs here
    case 0x50: memset(ic, 0, sizeof ic); return;                               // invalidate I all
    case 0x51: { u32 tag = v >> 5, s = tag & (ISETS - 1); for (int w = 0; w < 4; w++) if (ic[s][w].tag == tag) ic[s][w].valid = 0; return; }
    case 0x60: for (int s = 0; s < DSETS; s++) for (int w = 0; w < 4; w++) if (dc[s][w].valid) dc_inval(&dc[s][w]); return;
    case 0x61: { dline_t *l = dc_find(v); if (l) dc_inval(l); return; }
    case 0xA1: { dline_t *l = dc_find(v); if (l) dc_clean(l); return; }
    case 0xA2: { u32 s = (v >> 5) & (DSETS - 1), w = v >> 30; dc_clean(&dc[s][w]); return; }
    case 0xA4: return;                                                         // drain write buffer
    case 0xE1: { dline_t *l = dc_find(v); if (l) { l->dirty = 0; l->valid = 0; } return; }
    case 0xE2: { u32 s = (v >> 5) & (DSETS - 1), w = v >> 30; dc[s][w].dirty = 0; dc[s][w].valid = 0; return; }
    case 0xD1: return;                                                         // prefetch I line
    default: return;
    }
}

// ---------------------------------------------------------------- I/O
static u64 frames;                     // emulated VBlanks (swiWaitForVBlank and friends)
static u32 tm_reload[4], tm_ctl[4]; static u64 tm_start[4];
#define BUS_TICKS() (C.icount / 4)     // ~33.5 MHz bus from ~134 M instructions/s (no timing model)
static u32 timer_val(int n, u64 *ovf)
{
    u32 ctl = tm_ctl[n];
    if (!(ctl & 0x80)) { *ovf = 0; return tm_reload[n]; }
    u64 t;
    if ((ctl & 4) && n) { u64 o; timer_val(n - 1, &o); t = o; }
    else { static const int ps[4] = { 0, 6, 8, 10 }; t = (BUS_TICKS() - tm_start[n]) >> ps[ctl & 3]; }
    u32 per = 0x10000 - tm_reload[n];
    u64 first = per;
    if (t < first) { *ovf = 0; return tm_reload[n] + (u32)t; }
    t -= first; *ovf = 1 + t / per;
    return tm_reload[n] + (u32)(t % per);
}
static void do_dma(u32 src, u32 dst, u32 cnt, u32 ctl, bool ndma)
{
    (void)ndma;
    bool w = ctl & 0x400;
    int ds = (ctl >> 5) & 3, ss = (ctl >> 7) & 3, step = w ? 4 : 2;
    if (!cnt) cnt = 0x200000;
    dma_read_check(src, cnt * step);
    for (u32 i = 0; i < cnt; i++) {
        if (w) mem_w32(dst & ~3u, mem_r32(src & ~3u)); else mem_w16(dst & ~1u, (u16)mem_r16(src & ~1u));
        if (ss == 0) src += step; else if (ss == 1) src -= step;
        if (ds == 0 || ds == 3) dst += step; else if (ds == 1) dst -= step;
    }
}
static void div_update(void)
{
    u32 cnt = *(u32 *)&io[0x280] & 3;
    s64 num = cnt == 0 ? (s32)*(u32 *)&io[0x290] : *(s64 *)&io[0x290];
    s64 den = cnt == 1 || cnt == 0 ? (s32)*(u32 *)&io[0x298] : *(s64 *)&io[0x298];
    s64 q, r;
    if (den == 0) { q = num < 0 ? 1 : -1; r = num; *(u32 *)&io[0x280] |= 0x4000; }
    else if (num == INT64_MIN && den == -1) { q = num; r = 0; }
    else { q = num / den; r = num % den; *(u32 *)&io[0x280] &= ~0x4000u; }
    if (cnt == 0 && den) { s32 n32 = (s32)num, d32 = (s32)den; q = (n32 == INT32_MIN && d32 == -1) ? (s64)(u32)n32 : n32 / d32; r = n32 % (d32 ? d32 : 1); }
    *(s64 *)&io[0x2A0] = q; *(s64 *)&io[0x2A8] = r;
}
static void sqrt_update(void)
{
    u64 v = (*(u32 *)&io[0x2B0] & 1) ? *(u64 *)&io[0x2B8] : *(u32 *)&io[0x2B8];
    u64 r = 0, b = 1ull << 62;
    while (b > v) b >>= 2;
    while (b) { if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; }
    *(u32 *)&io[0x2B4] = (u32)r;
}
static u32 io_read(u32 a, int size)
{
    u32 o = a & 0xFFFFFF;
    if (o >= 0x100000) {                         // 0x04100000: IPC FIFO receive, gamecard data
        return 0;
    }
    if (o >= 0x10000) return 0;
    switch (o & ~1u) {
    case 0x004: {                                 // DISPSTAT: VBlank/HBlank from a fake line clock
        u32 line = (u32)((C.icount / 2000) % 263);
        u32 lyc = (*(u16 *)&io[4] >> 8) | ((*(u16 *)&io[4] & 0x80) << 1);
        u32 v = (*(u16 *)&io[4] & ~0x47u) | (line >= 192 && line < 262 ? 1 : 0) | ((C.icount / 1000) & 1 ? 2 : 0)
              | (line == lyc ? 4 : 0) | 0x40;    // bit 6 (DSi): LCD initialization ready
        return size == 1 ? (a & 1 ? v >> 8 : v & 0xFF) : v;
    }
    case 0x006: { u32 v = (u32)((C.icount / 2000) % 263); return size == 1 ? (a & 1 ? v >> 8 : v & 0xFF) : v; }
    case 0x100: case 0x104: case 0x108: case 0x10C:
        if (!(o & 2)) { u64 ov; u32 v = timer_val((int)((o - 0x100) >> 2), &ov) & 0xFFFF;
            if (size == 4) return v | (u32)tm_ctl[(o - 0x100) >> 2] << 16;
            return v; }
        break;
    case 0x130: return 0x03FF;                    // KEYINPUT: no keys
    case 0x184: return 0x0101 | (*(u16 *)&io[0x184] & 0x8404);   // IPC FIFO: send and receive empty
    case 0x280: return *(u32 *)&io[0x280] & ~0x8000u;            // DIVCNT: never busy
    case 0x2B0: return *(u32 *)&io[0x2B0] & ~0x8000u;            // SQRTCNT
    }
    if (size == 4) return *(u32 *)&io[o & ~3u];
    if (size == 2) return *(u16 *)&io[o & ~1u];
    return io[o];
}
static void io_write(u32 a, u32 v, int size)
{
    u32 o = a & 0xFFFFFF;
    if (o >= 0x10000) return;
    if (size == 4) *(u32 *)&io[o & ~3u] = v; else if (size == 2) *(u16 *)&io[o & ~1u] = (u16)v; else io[o] = (u8)v;
    u32 w = o & ~3u;
    // DMA 0-3 (0x040000B0 + 12 n): immediate start only
    if (w >= 0xB0 && w < 0xE0 && (w - 0xB0) % 12 == 8 && (o | (size == 4 ? 3 : 0)) >= w + 2) {
        u32 b = w - 8;
        u32 cnt = *(u32 *)&io[w];
        u32 ctl = cnt >> 16;
        if ((ctl & 0x8000) && ((ctl >> 11) & 7) == 0) {
            do_dma(*(u32 *)&io[b], *(u32 *)&io[b + 4], cnt & 0x1FFFFF, ctl, false);
            *(u32 *)&io[w] &= 0x7FFFFFFF;
        }
    }
    if (w >= 0x100 && w < 0x110) {                // timers: reload and control
        int n = (int)((w - 0x100) >> 2);
        u16 rl = *(u16 *)&io[w], ct = *(u16 *)&io[w + 2];
        if ((o & ~1u) == w || size == 4) tm_reload[n] = rl;
        if ((o | 1) >= w + 2 || size == 4) {
            if ((ct & 0x80) && !(tm_ctl[n] & 0x80)) tm_start[n] = BUS_TICKS();
            tm_ctl[n] = ct;
        }
    }
    if (w >= 0x280 && w < 0x2B0) div_update();
    if (w >= 0x2B0 && w < 0x2C0) sqrt_update();
    // NDMA (DSi, 0x04004104 + 0x1C n: src, dst, total, count, fill, ctl at +0x18)
    if (w >= 0x4104 && w < 0x4104 + 4 * 0x1C && (w - 0x4104) % 0x1C == 0x18) {
        u32 b = w - 0x18, ctl = *(u32 *)&io[w];
        if ((ctl & 0x80000000u) && ((ctl >> 24) & 0x1F) >= 0x10) {   // start: immediate (0x10)
            u32 src = *(u32 *)&io[b], dst = *(u32 *)&io[b + 4], n = *(u32 *)&io[b + 12];
            int ds = (ctl >> 10) & 3, ss = (ctl >> 13) & 3;
            for (u32 i = 0; i < n; i++) {
                u32 val = ss == 3 ? *(u32 *)&io[b + 16] : mem_r32(src);
                mem_w32(dst, val);
                if (ss == 0) src += 4; else if (ss == 1) src -= 4;
                if (ds == 0) dst += 4; else if (ds == 1) dst -= 4;
            }
            *(u32 *)&io[w] &= 0x7FFFFFFF;
        }
    }
}

// ================================================================ BIOS calls (DS ARM9 BIOS, by function)
void sim_swi(u32 n, bool thumb)
{
    if (!thumb) n = (n >> 16) & 0xFF;
    switch (n) {
    case 0x03: return;                            // WaitByLoop
    case 0x04: case 0x05: case 0x06: frames++; return;   // IntrWait / VBlankIntrWait / Halt
    case 0x09: {                                  // Div
        s32 a = (s32)C.r[0], b = (s32)C.r[1];
        if (!b) sim_fatal("swi Div by 0");
        s32 q = a / b, r = a % b; C.r[0] = (u32)q; C.r[1] = (u32)r; C.r[3] = (u32)(q < 0 ? -q : q); return; }
    case 0x0B: case 0x0C: {                       // CpuSet / CpuFastSet
        u32 s = C.r[0], d = C.r[1], c = C.r[2], cnt = c & 0x1FFFFF;
        bool fill = c & (1u << 24), w = n == 0x0C || (c & (1u << 26));
        if (n == 0x0C) cnt = (cnt + 7) & ~7u;
        for (u32 i = 0; i < cnt; i++) {
            if (w) { mem_w32(d, mem_r32(s)); d += 4; if (!fill) s += 4; }
            else { mem_w16(d, (u16)mem_r16(s)); d += 2; if (!fill) s += 2; }
        }
        return; }
    case 0x0D: { u32 v = C.r[0], r = 0; while ((u64)(r + 1) * (r + 1) <= v) r++; C.r[0] = r; return; }
    case 0x0E: {                                  // GetCRC16
        u16 crc = (u16)C.r[0]; u32 p = C.r[1], len = C.r[2];
        for (u32 i = 0; i < len; i++) { crc ^= (u16)mem_r8(p + i); for (int k = 0; k < 8; k++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1; }
        C.r[0] = crc; return; }
    case 0x0F: C.r[0] = 0; return;                // IsDebugger
    default: sim_fatal("swi 0x%02x not implemented", n);
    }
}

// ================================================================ HLE (functions replaced by host code)
static char sdroot[1024];
static bool stop_now; static int exit_code;
static u32 ret_trap;                              // stop when PC reaches it (the autorun's return)
static u32 arg(int i) { return i < 4 ? C.r[i] : mem_r32(C.r[13] + 4 * (u32)(i - 4)); }
static void cstr(u32 a, char *out, size_t n)
{
    size_t i = 0; for (; i + 1 < n; i++) { u8 c = (u8)mem_r8(a + (u32)i); out[i] = (char)c; if (!c) return; }
    out[i] = 0;
}
static void hostpath(u32 a, char *out, size_t n)
{
    char p[512]; cstr(a, p, sizeof p);
    const char *q = p;
    if (!strncmp(q, "sd:", 3)) q += 3; else if (!strncmp(q, "fat:", 4)) q += 4;
    snprintf(out, n, "%s%s%s", sdroot, *q == '/' ? "" : "/", q);
}
static void ret_val(u32 v) { C.r[0] = v; }
static int verbose;
static const char *count_sym, *profsym;
static bool count_r1mem, count_r1val;   // -count1: key = word at [r1]; -countv: key = r1
static const char *peek_sym[8]; static int npeek;          // -peek SYM: the u32 at SYM at the end (A9SIM_PEEK)

typedef void (*hle_fn)(void);
static void h_nop(void) { }                       // return, no register change
static void h_ret0(void) { ret_val(0); }
static void h_ret1(void) { ret_val(1); }
static void h_open(void)
{
    char p[1100]; hostpath(arg(0), p, sizeof p);
    u32 f = arg(1); int hf = (int)(f & 3);
    if (f & 0x40) hf |= O_CREAT; if (f & 0x200) hf |= O_TRUNC; if (f & 0x400) hf |= O_APPEND; if (f & 0x800) hf |= O_EXCL;
    int fd = open(p, hf, 0644);
    if (verbose) fprintf(stderr, "a9sim: open %s flags %x -> %d\n", p, f, fd);
    ret_val((u32)fd);
}
static void h_close(void) { u32 fd = arg(0); ret_val(fd > 2 ? (u32)close((int)fd) : 0); }
static void h_read(void)
{
    int fd = (int)arg(0); u32 buf = arg(1), n = arg(2);
    u8 *t = malloc(n ? n : 1); ssize_t r = read(fd, t, n);
    for (ssize_t i = 0; i < r; i++) mem_w8(buf + (u32)i, t[i]);
    free(t); ret_val((u32)r);
}
static void h_write(void)
{
    int fd = (int)arg(0); u32 buf = arg(1), n = arg(2);
    u8 *t = malloc(n ? n : 1);
    for (u32 i = 0; i < n; i++) t[i] = (u8)mem_r8(buf + i);
    ssize_t r = fd <= 2 ? (ssize_t)fwrite(t, 1, n, stderr) : write(fd, t, n);
    free(t); ret_val((u32)r);
}
static void h_lseek(void) { ret_val((u32)lseek((int)arg(0), (off_t)(s32)arg(1), (int)arg(2))); }
static void h_stat(void)
{
    char p[1100]; hostpath(arg(0), p, sizeof p);
    struct stat st; int r = stat(p, &st);
    if (r == 0) {
        u32 b = arg(1);
        for (u32 i = 0; i < 104; i += 4) mem_w32(b + i, 0);
        mem_w32(b + 8, S_ISDIR(st.st_mode) ? 0x4000 | 0755 : 0x8000 | 0644);
        mem_w32(b + 36, (u32)st.st_size);
    }
    ret_val((u32)r);
}
static void h_mkdir(void) { char p[1100]; hostpath(arg(0), p, sizeof p); int r = mkdir(p, 0755); ret_val(r == 0 || errno == EEXIST ? (u32)r : (u32)-1); }
static void h_unlink(void) { char p[1100]; hostpath(arg(0), p, sizeof p); ret_val((u32)unlink(p)); }
static void h_rename(void) { char a[1100], b[1100]; hostpath(arg(0), a, sizeof a); hostpath(arg(1), b, sizeof b); ret_val((u32)rename(a, b)); }
static void h_opendir(void) { char p[1100]; hostpath(arg(0), p, sizeof p); sim_fatal("opendir(%s) not implemented", p); }
static void h_vblank(void) { frames++; }
static void h_timing(void) { ret_val((u32)BUS_TICKS()); }       // cpuGetTiming: bus ticks
static void h_tm_ms(void) { ret_val((u32)(C.icount / 134000)); }
// odsi_crc32 natively (2026-12-13): the end-of-run state CRC (~420 KB, bytewise) fell inside the
// bench window (up to 8 % of est on fast ROMs; the DSi fps excludes it: frame timestamps).
static void h_crc32(void)
{
    u32 crc = ~arg(0), b = arg(1), n = arg(2);
    for (u32 i = 0; i < n; i++) { crc ^= mem_r8(b + i); for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & -(crc & 1)); }
    ret_val(~crc);
}
static void h_stop(void) { stop_now = true; exit_code = (int)arg(0); }
// afterrun_restart takes a success boolean, unlike exit(status) (review T1).
static void h_afterrun(void) { stop_now = true; exit_code = arg(0) ? 0 : 1; }
static void h_autorun(void) { ret_trap = C.r[14] & ~1u; }       // runs on (pass-through); stop at its return
static bool probe_seen;
static u64 probes;
static u64 probe_i0, probe_icount;
// -profc: profile weights = instructions + the fitted fill costs, at the instruction that caused them
static bool prof_cost; static u32 *pslot; static u64 pw0;
static inline u64 fill_cost(void) { return 50 * miss_ic[0] + 25 * (miss_ic[1] + miss_dc[1]) + 80 * miss_dc[0]; }
static u64 pm0[6], pmiss[6];                       // fills at the probe start; fills in probe runs
// A9SIM_POKE=sym=v[,sym=v]: 32-bit words written at each probe start (release A/B knobs: same binary, one variable)
static void poke_apply(void)
{
    const char *e = getenv("A9SIM_POKE");
    if (!e) return;
    char buf[512]; snprintf(buf, sizeof buf, "%s", e);
    for (char *t = strtok(buf, ","); t; t = strtok(NULL, ",")) {
        char *q = strchr(t, '='); if (!q) continue; *q = 0;
        u32 a = sym_addr(t);
        if (!a) { fprintf(stderr, "a9sim: A9SIM_POKE no symbol %s\n", t); exit(2); }
        mem_w32(a, (u32)strtoul(q + 1, NULL, 0));
        if (probes == 1) fprintf(stderr, "A9SIM_POKE %s=%08x at %08x\n", t, (u32)strtoul(q + 1, NULL, 0), a);
    }
}
static void h_probe(void) { probe_seen = true; probes++; probe_ret = C.r[14] & ~1u; probe_i0 = C.icount; poke_apply();
    if (!pg_d && getenv("A9SIM_PAGES")) { pg_d = calloc(4096, 4); pg_i = calloc(4096, 4); pg_dt = calloc(4096, 4); pg_dsym = calloc((size_t)nsyms + 1, 8); pg_unn = calloc(0x40000, 4);
        pg_heap0 = sym_addr("__twl_end__"); if (!pg_heap0) pg_heap0 = 0x02100000; }
    for (int i = 0; i < 3; i++) { pm0[i] = miss_ic[i]; pm0[3 + i] = miss_dc[i]; }
    if (probes == 1) { memset(rfill, 0, sizeof(rfill)); memset(rins, 0, sizeof(rins)); memset(il_fills, 0, sizeof(il_fills)); memset(il_words, 0, sizeof(il_words)); if (fill_ram) { memset(fill_ram, 0, 0x80000 * 4); memset(fill_nw, 0, 0x8000 * 4); } } }    // pass-through
// -prof: instructions per 4-byte code address while a probe runs (ITCM, main RAM 4 MB, NWRAM 1 MB)
static u32 *prof_itcm, *prof_ram, *prof_nw; static bool prof_on;
// A9SIM_BLOCKS=1 (with -profc): translated-code est by guest block. At each frame of the window the
// translator's live block table (atab, release layout: 32 bytes) is read raw (no cache model, no est
// change); each block's host words get its key. ARM RAM blocks: words of the link epilogue (register
// stores up to 'ldr pc, [lr]') and of the linked entry's register loads are marked (T18).
static u32 *bk_itcm, *bk_ram, *bk_nw; static u8 *bt_itcm, *bt_ram, *bt_nw; static bool blocks_on;
static u32 bk_sh[8192][3];
static u32 rr32(u32 a) { u8 *h = host(a, false); return h ? (u32)h[0] | h[1] << 8 | h[2] << 16 | (u32)h[3] << 24 : 0; }
static u32 *bk_slot(u32 a, u8 **t)
{
    if ((a >> 24) == 1) { *t = &bt_itcm[(a & 0x7FFF) >> 1]; return &bk_itcm[(a & 0x7FFF) >> 1]; }
    if ((a >> 24) == 2) { *t = &bt_ram[(a & 0xFFFFFF) >> 1]; return &bk_ram[(a & 0xFFFFFF) >> 1]; }
    if ((a >> 20) == 0x037) { *t = &bt_nw[(a & 0xFFFFF) >> 1]; return &bk_nw[(a & 0xFFFFF) >> 1]; }
    return NULL;
}
static void bk_mark(u32 a, u32 key, u8 kind) { u8 *t; u32 *k = bk_slot(a, &t); if (k) { k[0] = k[1] = key; t[0] = t[1] = kind; } }
static bool epi_word(u32 w)
{
    return (w & 0xFFFF0000) == 0xE58C0000 || w == 0xE10F0000 || w == 0xE38E0001 || (w & 0xFFFF0000) == 0xE88C0000 ||
           (w & 0xFFFF0000) == 0xE88E0000 || (w & 0xFFFFF000) == 0xE28CE000;
}
static bool ent_word(u32 w) { return (w & 0xFFFF0000) == 0xE59C0000 || (w & 0xFFFF0000) == 0xE89C0000 || (w & 0xFFFF0000) == 0xE89E0000 || (w & 0xFFFFF000) == 0xE28CE000; }
static void blocks_snap(void)
{
    u32 ap = sym_addr("atab"), at = ap ? rr32(ap) : 0;
    if (!at) return;
    for (u32 i = 0; i < 8192; i++) {
        u32 e = at + 32 * i, key = rr32(e), code = rr32(e + 4), lent = rr32(e + 24), nw = rr32(e + 28) >> 16;
        if (!key || !code || !nw) continue;
        if (bk_sh[i][0] == key && bk_sh[i][1] == code && bk_sh[i][2] == lent) continue;
        bk_sh[i][0] = key; bk_sh[i][1] = code; bk_sh[i][2] = lent;
        u32 lo = (lent && lent < code) ? lent : code, hi = lo + 4 * (nw < 16384 ? nw : 16384);
        for (u32 a = lo; a < hi; a += 4) bk_mark(a, key, 0);
        if ((key & 1) || (key >> 24) < 2 || (key >> 24) > 3) continue;   // ARM RAM blocks: link epilogue and linked-entry loads
        for (u32 a = lo; a < hi; a += 4) {
            if (rr32(a) != 0xE59EF000) continue;                         // ldr pc, [lr]: through the slot
            bk_mark(a, key, 1);
            for (u32 b = a - 4, n = 0; b >= lo && n < 32 && epi_word(rr32(b)); b -= 4, n++) bk_mark(b, key, 1);
        }
        if (lent) for (u32 a = lent, n = 0; a < hi && n < 64; a += 4, n++) {
            if (rr32(a) != 0xE128F00E) continue;                         // msr cpsr_f, lr (flags), then the register loads
            if ((rr32(a - 4) & 0xFFFFF000) == 0xE59CE000) bk_mark(a - 4, key, 2);
            bk_mark(a, key, 2);
            for (u32 b = a + 4, m = 0; b < hi && m < 32 && ent_word(rr32(b)); b += 4, m++) bk_mark(b, key, 2);
            break;
        }
    }
}
static u64 prof_other;
static u32 cnt_lr[64]; static u64 cnt_n[64]; static int ncnt; static u64 cnt_total, cnt_in_probe;
static void h_count(void)                         // -count sym: calls and callers (pass-through)
{
    cnt_total++; if (probe_ret) cnt_in_probe++;
    u32 lr = count_r1val ? C.r[1] : count_r1mem ? mem_r32(C.r[1]) : C.r[14] & ~1u; int k = 0;   // -count1: key = word at [r1] (e.g. *ppc)
    while (k < ncnt && cnt_lr[k] != lr) k++;
    if (k == ncnt && ncnt < 64) { cnt_lr[ncnt] = lr; cnt_n[ncnt] = 0; ncnt++; }
    if (k < ncnt) cnt_n[k]++;
}
static void h_crash_poll(void) { if (probe_seen) stop_now = true; }
// A9SIM_WINDOW=n: count only from the n-th GBA frame of the probe run (gbav_present calls), like the
// DSi bench window (S+120 .. S+420): instructions, fills, -prof/-profc and A9SIM_PAGES restart there.
static u32 win_from, win_calls; static bool win_set;
static void h_present(void)
{
    if (!win_from || !probe_ret) return;
    fp_frame++; if (probe_ret) fp_frames++;
    if (blocks_on && win_set) blocks_snap();
    if (++win_calls != win_from) return;
    win_set = true; probe_i0 = C.icount;
    for (int i = 0; i < 3; i++) { pm0[i] = miss_ic[i]; pm0[3 + i] = miss_dc[i]; }
    if (prof_itcm) { memset(prof_itcm, 0, 0x4000 * 4); memset(prof_ram, 0, 0x800000 * 4); memset(prof_nw, 0, 0x80000 * 4); prof_other = 0; }
    if (pg_d) { memset(pg_d, 0, 4096 * 4); memset(pg_i, 0, 4096 * 4); memset(pg_dt, 0, 4096 * 4); memset(pg_dsym, 0, ((size_t)nsyms + 1) * 8); memset(pg_unn, 0, 0x40000 * 4); }
    memset(rfill, 0, sizeof(rfill)); memset(rins, 0, sizeof(rins)); memset(il_fills, 0, sizeof(il_fills)); memset(il_words, 0, sizeof(il_words)); if (fill_ram) { memset(fill_ram, 0, 0x80000 * 4); memset(fill_nw, 0, 0x8000 * 4); }
}   // main loop after the autorun's probe runs

typedef struct { const char *name; hle_fn fn; bool pass; } hle_t;
static const hle_t hle_list[] = {
    { "open", h_open, 0 }, { "close", h_close, 0 }, { "read", h_read, 0 }, { "write", h_write, 0 },
    { "lseek", h_lseek, 0 }, { "stat", h_stat, 0 }, { "mkdir", h_mkdir, 0 }, { "unlink", h_unlink, 0 },
    { "rename", h_rename, 0 }, { "opendir", h_opendir, 0 },
    { "fatInitDefault", h_ret1, 0 }, { "crash_init", h_ret0, 0 },
    { "net_start", h_ret0, 0 }, { "net_linked", h_ret0, 0 }, { "net_off_or_failed", h_ret1, 0 },
    { "net_pause", h_ret0, 0 }, { "net_resume", h_ret0, 0 }, { "net_poll", h_ret0, 0 }, { "net_alive", h_ret0, 0 },
    { "net_shutdown", h_ret0, 0 }, { "net_set_quiet", h_ret0, 0 }, { "net_status", h_ret0, 0 }, { "net_reinit", h_ret0, 0 },
    { "net_retry", h_ret0, 0 }, { "net_reboot", h_stop, 0 }, { "net_close", h_ret0, 0 },
    { "odsi_crc32", h_crc32, 0 }, { "fifoSendValue32", h_ret1, 0 }, { "fifoSendAddress", h_ret1, 0 }, { "fifoSendDatamsg", h_ret1, 0 },
    { "fifoCheckValue32", h_ret0, 0 }, { "fifoCheckDatamsg", h_ret0, 0 }, { "fifoCheckAddress", h_ret0, 0 },
    { "fifoGetValue32", h_ret0, 0 }, { "fifoMutexAcquire", h_ret0, 0 }, { "fifoMutexRelease", h_ret0, 0 },
    { "swiWaitForVBlank", h_vblank, 0 }, { "swiIntrWait", h_vblank, 0 },
    { "cpuGetTiming", h_timing, 0 }, { "tm_ms", h_tm_ms, 0 },
    { "afterrun_restart", h_afterrun, 0 }, { "_exit", h_stop, 0 }, { "exit", h_stop, 0 },
    { "autorun", h_autorun, 1 },
    { "IPCSync", h_nop, 0 },
    { "read_dir", h_ret0, 0 },
    { "cothread_yield_irq", h_vblank, 0 },         // wait for an IRQ: none here (counts as a VBlank)
    { "gba_run_probe", h_probe, 1 }, { "crash_poll", h_crash_poll, 0 }, { "gbav_present", h_present, 1 },                    // main.c menu file list: empty (probe runs use autorun)                      // crt0: ARM7 handshake (no ARM7 here)
};
static const hle_t count_hle = { "count", h_count, 1 };
static void h_trace(void)                         // A9SIM_TRACE=sym,sym: log each call (r0-r2, lr, icount), pass-through
{
    fprintf(stderr, "A9SIM_TRACE %s r0=%08x r1=%08x r2=%08x lr=%08x icount=%llu\n", sym_name(C.r[15] & ~1u, &(u32){0}), C.r[0], C.r[1], C.r[2], C.r[14], (unsigned long long)C.icount);
}
static const hle_t trace_hle = { "trace", h_trace, 1 };
#define HLE_HASH 1024
static struct { u32 addr; const hle_t *h; } hle_tab[HLE_HASH];
static u8 hle_bits[0x80000];                      // (pc >> 1) & 0x3FFFFF
static void hle_add(u32 a, const hle_t *h)
{
    u32 i = (a >> 1) & (HLE_HASH - 1);
    while (hle_tab[i].addr) i = (i + 1) & (HLE_HASH - 1);
    hle_tab[i].addr = a; hle_tab[i].h = h;
    u32 b = (a >> 1) & 0x3FFFFF; hle_bits[b >> 3] |= (u8)(1u << (b & 7));
}
static const hle_t *hle_find(u32 a)
{
    u32 b = (a >> 1) & 0x3FFFFF;
    if (!(hle_bits[b >> 3] & (1u << (b & 7)))) return NULL;
    for (u32 i = (a >> 1) & (HLE_HASH - 1); hle_tab[i].addr; i = (i + 1) & (HLE_HASH - 1))
        if (hle_tab[i].addr == a) return hle_tab[i].h;
    return NULL;
}

// ================================================================ ELF
static void load_elf(const char *path)
{
    FILE *f = fopen(path, "rb"); if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    u8 *e = malloc((size_t)sz); if (fread(e, 1, (size_t)sz, f) != (size_t)sz) { perror("read"); exit(1); } fclose(f);
    u32 phoff = *(u32 *)(e + 28), shoff = *(u32 *)(e + 32);
    u16 phnum = *(u16 *)(e + 44), shnum = *(u16 *)(e + 48), shentsize = *(u16 *)(e + 46);
    for (int i = 0; i < phnum; i++) {
        u8 *ph = e + phoff + 32 * i;
        u32 type = *(u32 *)ph, off = *(u32 *)(ph + 4), paddr = *(u32 *)(ph + 12), fsz = *(u32 *)(ph + 16);
        if (type != 1 || !fsz) continue;
        for (u32 k = 0; k < fsz; k++) { u8 *h = host(paddr + k, true); if (!h) { fprintf(stderr, "a9sim: segment at %08x unmapped\n", paddr); exit(1); } *h = e[off + k]; }
    }
    for (int i = 0; i < shnum; i++) {
        u8 *sh = e + shoff + shentsize * i;
        if (*(u32 *)(sh + 4) != 2) continue;           // SHT_SYMTAB
        u32 off = *(u32 *)(sh + 16), size = *(u32 *)(sh + 20), link = *(u32 *)(sh + 24);
        u8 *str = e + *(u32 *)(e + shoff + shentsize * link + 16);
        int n = (int)(size / 16);
        syms = calloc((size_t)n, sizeof(sym_t));
        for (int k = 0; k < n; k++) {
            u8 *s = e + off + 16 * k;
            u32 name = *(u32 *)s, val = *(u32 *)(s + 4), ssz = *(u32 *)(s + 8); u8 info = s[12];
            if ((info & 15) != 2 && (info & 15) != 1 && (info & 15) != 0) continue;   // func, object, notype
            const char *nm = (const char *)str + name;
            if (!*nm || nm[0] == '$') continue;
            syms[nsyms].addr = (info & 15) == 2 ? val & ~1u : val; syms[nsyms].size = ssz; syms[nsyms].name = strdup(nm);
            nsyms++;
        }
    }
    qsort(syms, (size_t)nsyms, sizeof(sym_t), sym_cmp);
    C.r[15] = *(u32 *)(e + 24);
    free(e);
}

// ================================================================ main
int main(int argc, char **argv)
{
    if (getenv("A9SIM_FILLFN")) { fill_ram = calloc(0x80000, 4); fill_nw = calloc(0x8000, 4); }
    if (argc < 3) {
        fprintf(stderr, "usage: a9sim arm9.elf sdroot [-n max_instructions] [-v] [-nocache]\n"
                        "  sdroot: a folder used as the SD card (OpenDSi/autorun.txt, roms/...)\n");
        return 1;
    }
    u64 maxn = 400ull * 1000 * 1000 * 1000;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc) maxn = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-v")) verbose = 1;
        else if (!strcmp(argv[i], "-nocache")) cache_check = false;
        else if (!strcmp(argv[i], "-prof")) prof_on = true;
        else if (!strcmp(argv[i], "-profc")) prof_on = prof_cost = true;   // cost-weighted profile (est units)
        else if (!strcmp(argv[i], "-profsym") && i + 1 < argc) { prof_on = true; profsym = argv[++i]; }
        else if (!strcmp(argv[i], "-count") && i + 1 < argc) count_sym = argv[++i];
        else if (!strcmp(argv[i], "-count1") && i + 1 < argc) { count_sym = argv[++i]; count_r1mem = true; }
        else if (!strcmp(argv[i], "-countv") && i + 1 < argc) { count_sym = argv[++i]; count_r1mem = true; count_r1val = true; }
        else if (!strcmp(argv[i], "-peek") && i + 1 < argc && npeek < 8) peek_sym[npeek++] = argv[++i];
    }
    snprintf(sdroot, sizeof sdroot, "%s", argv[2]);
    ram = calloc(1, 0x1000000); wram = calloc(1, 0x1000000); vram = calloc(1, 0x1000000);
    // BIOS exception vectors: a branch-to-self each (an exception is fatal here, see below)
    for (int i = 0; i < 8; i++) *(u32 *)&bios[i * 4] = 0xEAFFFFFE;
    // DSi-mode hardware values the libnds start code reads (GBATEK): SCFG_A9ROM, SCFG_CLK, SCFG_EXT
    *(u32 *)&io[0x4000] = 0x00000001; *(u16 *)&io[0x4004] = 0x0187; *(u32 *)&io[0x4008] = 0x8307F100;
    load_elf(argv[1]);
    // DSi header copy (the DSi loader writes it at 0x02FFE000): arm9i RAM address = where its LMA segment was loaded
    *(u32 *)&ram[0xFFE1C8] = 0x02400000;
    for (size_t i = 0; i < sizeof hle_list / sizeof hle_list[0]; i++) {
        u32 a = sym_addr(hle_list[i].name);
        if (a) hle_add(a, &hle_list[i]); else if (verbose) fprintf(stderr, "a9sim: no symbol %s\n", hle_list[i].name);
    }
    if (getenv("A9SIM_TRACE")) {
        char buf[512]; snprintf(buf, sizeof buf, "%s", getenv("A9SIM_TRACE"));
        for (char *t = strtok(buf, ","); t; t = strtok(NULL, ",")) { u32 a = sym_addr(t); if (a) hle_add(a, &trace_hle); else fprintf(stderr, "a9sim: no symbol %s\n", t); }
    }
    if (count_sym) { u32 a = sym_addr(count_sym); if (!a) { fprintf(stderr, "a9sim: no symbol %s\n", count_sym); return 1; } hle_add(a, &count_hle); }
    if (prof_on) { prof_itcm = calloc(0x4000, 4); prof_ram = calloc(0x800000, 4); prof_nw = calloc(0x80000, 4); }
    if (prof_on && getenv("A9SIM_BLOCKS")) { blocks_on = true; bk_itcm = calloc(0x4000, 4); bk_ram = calloc(0x800000, 4); bk_nw = calloc(0x80000, 4);
        bt_itcm = calloc(0x4000, 1); bt_ram = calloc(0x800000, 1); bt_nw = calloc(0x80000, 1); }
    { u32 ne = sym_addr("__nwfree"); if (!ne) ne = sym_addr("__nwram_end"); if (ne) tier0 = (ne + 0xFFF) & ~0xFFFu; }   // v150g: __nwfree      // xlate.c: tier_base = __nwram_end rounded up to 4 KB
    if (getenv("A9SIM_TIERDUMP")) tw_cnt = calloc(1u << 18, 4);
    reg_heap0 = sym_addr("__twl_end__"); if (!reg_heap0) reg_heap0 = 0x02100000;
    win_from = getenv("A9SIM_WINDOW") ? (u32)atoi(getenv("A9SIM_WINDOW")) : 0;
    if (getenv("A9SIM_MPUCHK") && atoi(getenv("A9SIM_MPUCHK"))) { pc_chk_lim = 0x02000000; mpu_xupdate(); }   // T42
    cpu_set_cpsr(0xD3);                           // SVC, IRQ/FIQ off, ARM
    u32 skip_hle = 0;
    u64 next_report = 2000ull * 1000 * 1000;
    while (!stop_now && C.icount < maxn) {
        u32 pc = C.r[15];
        if (ret_trap && pc == ret_trap) { fprintf(stderr, "a9sim: autorun returned\n"); break; }
        if (pc < pc_chk_lim) {
            if (pc < 0x01000000) sim_fatal("jump to %08x (below ITCM: crash; caller in the branch trail)", pc);
            if (!xok[pc >> 12]) mpu_fatal(pc);           // T42 (A9SIM_MPUCHK only)
        }
        if (pc != skip_hle) {
            const hle_t *h = hle_find(pc);
            if (h) {
                if (verbose > 1) fprintf(stderr, "a9sim: HLE %s\n", h->name);
                h->fn();
                if (h->pass) { skip_hle = pc; continue; }
                u32 lr = C.r[14];
                if (lr & 1) { C.cpsr |= 0x20; C.r[15] = lr & ~1u; } else { C.cpsr &= ~0x20u; C.r[15] = lr & ~3u; }
                C.icount += 10;
                continue;
            }
        }
        skip_hle = 0;
        if (probe_ret && pc == probe_ret) { probe_icount += C.icount - probe_i0; probe_ret = 0;
            for (int i = 0; i < 3; i++) { pmiss[i] += miss_ic[i] - pm0[i]; pmiss[3 + i] += miss_dc[i] - pm0[3 + i]; } }
        if (pslot) { *pslot += (u32)(fill_cost() - pw0); pslot = NULL; }   // -profc: the last instruction's fills
        if (probe_ret) { cur_reg = (pc >> 24) == 2 ? (pc >= reg_heap0) : (pc >> 20) == 0x037 ? (pc >= tier0 ? 2 : 0) : (pc >> 24) == 1 ? 3 : 0; rins[cur_reg]++;
            if (cur_reg == 2 && tw_cnt) { u32 k = (pc - tier0) >> 2; if (k < (1u << 18)) tw_cnt[k]++; } }
        if (prof_on && probe_ret) {
            u32 *sl = (pc >> 24) == 1 ? &prof_itcm[(pc & 0x7FFF) >> 1] : (pc >> 24) == 2 ? &prof_ram[(pc & 0xFFFFFF) >> 1] :
                      (pc >> 20) == 0x037 ? &prof_nw[(pc & 0xFFFFF) >> 1] : NULL;
            if (sl) { (*sl)++; if (prof_cost) { pslot = sl; pw0 = fill_cost(); } }
            else prof_other++;
        }
        u32 before = C.r[15];
        cpu_step();
        if (C.r[15] != before + ((C.cpsr & 0x20) ? 2 : 4)) { trail_from[ntrail & 63] = before; trail_lr[ntrail & 63] = C.r[14]; trail[ntrail++ & 63] = C.r[15];
          static u32 ew_lo = 1, ew_hi; static unsigned long long ew_from;   // A9SIM_ENTERW=lo,hi,icount: branches into [lo,hi) from outside it (not ITCM)
          if (ew_lo == 1) { const char *e = getenv("A9SIM_ENTERW"); ew_lo = 0; if (e) sscanf(e, "%x,%x,%llu", &ew_lo, &ew_hi, &ew_from); }
          if (ew_lo && C.r[15] >= ew_lo && C.r[15] < ew_hi && (before < ew_lo || before >= ew_hi) && (before >> 24) != 1 && C.icount >= ew_from)
              fprintf(stderr, "A9SIM_ENTERW to=%08x from=%s lr=%08x r11=%08x icount=%llu\n", C.r[15], symfmt(before), C.r[14], C.r[11], (unsigned long long)C.icount); }
        if ((C.r[15] >> 16) == 0xFFFF) sim_fatal("exception vector %08x reached", C.r[15]);
        if (C.icount >= next_report) {
            fprintf(stderr, "a9sim: %llu M instructions, pc %s, vblanks %llu\n", (unsigned long long)(C.icount / 1000000), symfmt(C.r[15]), (unsigned long long)frames);
            next_report += 2000ull * 1000 * 1000;
        }
    }
    if (C.icount >= maxn) {
        fprintf(stderr, "a9sim: limit at pc %s lr %s; recent branch targets:\n", symfmt(C.r[15]), symfmt(C.r[14]));
        u32 seen[16]; int ns = 0;
        for (int i = 0; i < 64 && i < ntrail && ns < 16; i++) {
            u32 t = trail[(ntrail - 1 - i) & 63]; bool dup = false; u32 off; const char *nm = sym_name(t, &off);
            for (int k = 0; k < ns; k++) if (syms[seen[k]].name == nm) dup = true;
            if (dup) continue;
            for (int k = 0; k < nsyms; k++) if (syms[k].name == nm) { seen[ns++] = (u32)k; break; }
            fprintf(stderr, "    %s\n", symfmt(t));
        }
        u32 sp = C.r[13];
        fprintf(stderr, "  stack words that look like return addresses:\n");
        for (int i = 0, k = 0; i < 256 && k < 12; i++) { u32 v = mem_r32(sp + 4 * (u32)i); if ((v >> 24) == 2 && v < 0x02031000 && v > 0x02004b00) { fprintf(stderr, "    %s\n", symfmt(v & ~1u)); k++; } }
    }
    if (count_sym) { fprintf(stderr, "A9SIM_COUNT %s calls=%llu in_probe=%llu\n", count_sym, (unsigned long long)cnt_total, (unsigned long long)cnt_in_probe);
        for (int k = 0; k < ncnt; k++) fprintf(stderr, "A9SIM_COUNT   %llu %s %s\n", (unsigned long long)cnt_n[k], count_r1mem ? "[r1]=" : "from", count_r1mem ? symfmt(cnt_lr[k]) + 0 : symfmt(cnt_lr[k])); }
    for (int k = 0; k < npeek; k++) { char nb[96]; snprintf(nb, sizeof(nb), "%s", peek_sym[k]); char *plus = strchr(nb, '+'); u32 off = 0;
        if (plus) { *plus = 0; off = (u32)strtoul(plus + 1, NULL, 0); }
        u32 a = sym_addr(nb); if (a) a += off; fprintf(stderr, "A9SIM_PEEK %s %s=%08x (%u)\n", peek_sym[k], a ? "" : "missing", a ? mem_r32(a) : 0, a ? mem_r32(a) : 0); }
    if (pg_d) {                                   // A9SIM_PAGES: top main-RAM pages by fills, D fills per static symbol
        for (int pass = 0; pass < 3; pass++) {
            u32 *pg = pass == 2 ? pg_dt : pass ? pg_i : pg_d; u64 tot = 0; for (int i = 0; i < 4096; i++) tot += pg[i];
            fprintf(stderr, "A9SIM_PAGES %s total=%llu heap0=%08x\n", pass == 2 ? "tfill" : pass ? "ifill" : "dfill", (unsigned long long)tot, pg_heap0);
            for (int k = 0; k < 48; k++) { int b = -1; for (int i = 0; i < 4096; i++) if (pg[i] && (b < 0 || pg[i] > pg[b])) b = i;
                if (b < 0 || pg[b] * 1000ull < tot) break;
                fprintf(stderr, "A9SIM_PAGE %s %08x %u %s\n", pass == 2 ? "t" : pass ? "i" : "d", 0x02000000u + ((u32)b << 12), pg[b], symfmt(0x02000000u + ((u32)b << 12)));
                pg[b] = 0; }
        }
        for (int k = 0; k < 40; k++) { int b = -1; for (int i = 0; i < nsyms; i++) if (pg_dsym[i] && (b < 0 || pg_dsym[i] > pg_dsym[b])) b = i;
            if (b < 0) break;
            fprintf(stderr, "A9SIM_DSYM %llu %s %08x size=%u\n", (unsigned long long)pg_dsym[b], syms[b].name, syms[b].addr, syms[b].size); pg_dsym[b] = 0; }
        fprintf(stderr, "A9SIM_DSYM %llu (unnamed) 0 size=0\n", (unsigned long long)pg_dsym[nsyms]);
        for (int k = 0; k < 16; k++) { int b = -1; for (int i = 0; i < 0x40000; i++) if (pg_unn[i] && (b < 0 || pg_unn[i] > pg_unn[b])) b = i;   // top unnamed lines
            if (b < 0) break;
            u32 a = 0x02000000u + ((u32)b << 5); fprintf(stderr, "A9SIM_DLINE %08x %u after %s\n", a, pg_unn[b], symfmt(a)); pg_unn[b] = 0; }
    }
    {   static const char *rn[4] = { "other", "arena", "tier", "itcm" };
        { static const char *rn[4] = { "other", "arena", "tier", "itcm" };
          for (int r = 0; r < 4; r++) if (il_fills[r]) fprintf(stderr, "A9SIM_ILINE %s evicted=%llu words=%llu per_line=%.2f\n", rn[r],
              (unsigned long long)il_fills[r], (unsigned long long)il_words[r], (double)il_words[r] / il_fills[r]);
          for (int r = 0; r < 4; r++) fprintf(stderr, "A9SIM_IFOOT %s lines_per_probe=%.1f\n", rn[r], fp_frames ? (double)fp_lines[r] / fp_frames : 0.0); }
        fprintf(stderr, "A9SIM_RFILL tier0=%08x (fills by region of the executing code: I main, I NWRAM, D main, D NWRAM)\n", tier0);
        for (int r = 0; r < 4; r++)
            fprintf(stderr, "A9SIM_RFILL %s ins=%llu imain=%llu inw=%llu dmain=%llu dnw=%llu\n", rn[r], (unsigned long long)rins[r],
                    (unsigned long long)rfill[r][0], (unsigned long long)rfill[r][1], (unsigned long long)rfill[r][2], (unsigned long long)rfill[r][3]); }
    if (tw_cnt) { const char *f = getenv("A9SIM_TIERDUMP"); char fn[512]; u32 n = 1u << 18;
        snprintf(fn, sizeof fn, "%s.cnt", f); FILE *o = fopen(fn, "wb"); if (o) { fwrite(tw_cnt, 4, n, o); fclose(o); }
        snprintf(fn, sizeof fn, "%s.bin", f); o = fopen(fn, "wb");
        if (o) { for (u32 k = 0; k < n; k++) { u8 *h = sim_code_at(tier0 + 4 * k); u32 w = h ? (u32)h[0] | h[1] << 8 | h[2] << 16 | (u32)h[3] << 24 : 0; fwrite(&w, 4, 1, o); } fclose(o); }
        fprintf(stderr, "A9SIM_TIERDUMP base=%08x\n", tier0); }
    if (win_from) fprintf(stderr, "A9SIM_WINDOW from=%u frames=%u set=%d\n", win_from, win_calls >= win_from ? win_calls - win_from : 0, win_set);
    fprintf(stderr, "A9SIM_PROBE runs=%llu instructions=%llu ic_main=%llu ic_nw=%llu dc_main=%llu dc_nw=%llu est=%llu\n",
            (unsigned long long)probes, (unsigned long long)probe_icount, (unsigned long long)pmiss[0], (unsigned long long)pmiss[1],
            (unsigned long long)pmiss[3], (unsigned long long)pmiss[4],
            (unsigned long long)(probe_icount + 50 * pmiss[0] + 80 * pmiss[3] + 25 * (pmiss[1] + pmiss[4])));
    if (prof_on) {   // the translator's ITCM stubs (pointer tables, read now) and its ITCM blocks: own names
        static const char *tabs[] = { "stub_ld", "stub_st", "rstub", "rstub_ld", "stub_ldf", "stub_stf", "stub_ldp", "stub_stp", "stub_st0" };
        u32 ib = sym_addr("itcm_base"), ie = sym_addr("itcm_stub_end");
        u32 base = ib ? mem_r32(ib) : 0, end = base && ie ? base + 4 * mem_r32(ie) : 0;
        fprintf(stderr, "A9SIM_ITCM stubs %08x..%08x free=%u\n", base, end, end ? 0x01008000u - end : 0);
        int extra = 0; sym_t *ns = realloc(syms, sizeof(sym_t) * (size_t)(nsyms + 160));
        if (ns && base) {
            syms = ns;
            for (unsigned t = 0; t < sizeof(tabs) / sizeof(tabs[0]); t++) {
                u32 a = sym_addr(tabs[t]); int sz = 0;
                for (int k = 0; k < nsyms; k++) if (syms[k].addr == a && !strcmp(syms[k].name, tabs[t])) sz = (int)syms[k].size;
                for (int w = 0; a && w < sz / 4 && extra < 150; w++) {
                    u32 v = mem_r32(a + 4 * (u32)w);
                    if (v < base || v >= end) continue;
                    char nm[48]; snprintf(nm, sizeof(nm), "stub:%s[%d]", tabs[t], w);
                    syms[nsyms + extra].addr = v; syms[nsyms + extra].size = 0; syms[nsyms + extra].name = strdup(nm); extra++;
                    if (getenv("A9SIM_CODEDUMP")) fprintf(stderr, "A9SIM_STUBSYM %08x %s\n", v, nm);
                }
            }
            syms[nsyms + extra].addr = base; syms[nsyms + extra].size = 0; syms[nsyms + extra].name = strdup("stub:(other)"); extra++;
            if (end) { syms[nsyms + extra].addr = end; syms[nsyms + extra].size = 0; syms[nsyms + extra].name = strdup("[itcm blocks]"); extra++; }
            nsyms += extra;
            qsort(syms, (size_t)nsyms, sizeof(sym_t), sym_cmp);
        }
    }
    if (blocks_on) {   // A9SIM_BLOCKS: translated est by guest state and region, ARM link overhead (T18)
        blocks_snap();
        u32 heap0 = sym_addr("__twl_end__"); if (!heap0) heap0 = 0x02100000;
        u32 ib = sym_addr("itcm_base"), ie = sym_addr("itcm_stub_end");
        u32 iend = ib && ie ? rr32(ib) + 4 * rr32(ie) : 0x01008000;
        u64 grp[2][4] = { { 0 } }, unm = 0, epi = 0, ent = 0, xl = 0, all = 0;
        typedef struct { u32 k; u64 c; } bc_t; static bc_t top[8192]; int nt = 0;
        for (int reg = 0; reg < 3; reg++) {
            u32 *a = reg == 0 ? prof_itcm : reg == 1 ? prof_ram : prof_nw, *km = reg == 0 ? bk_itcm : reg == 1 ? bk_ram : bk_nw;
            u8 *tm = reg == 0 ? bt_itcm : reg == 1 ? bt_ram : bt_nw;
            u32 n = reg == 0 ? 0x4000 : reg == 1 ? 0x800000 : 0x80000, base = reg == 0 ? 0x01000000 : reg == 1 ? 0x02000000 : 0x03700000;
            for (u32 i = 0; i < n; i++) {
                if (!a[i]) continue;
                all += a[i];
                u32 ad = base + 2 * i;
                bool xlr = reg == 0 ? ad >= iend : reg == 1 ? ad >= heap0 : ad >= tier0;
                if (!xlr) continue;
                xl += a[i];
                u32 k = km[i];
                if (!k) { unm += a[i]; continue; }
                u32 r = k >> 24, g = r == 2 ? 1 : r == 3 ? 2 : r >= 8 ? 0 : 3;
                grp[k & 1][g] += a[i];
                if (tm[i] == 1) epi += a[i]; else if (tm[i] == 2) ent += a[i];
                int j = 0; while (j < nt && top[j].k != k) j++;
                if (j == nt && nt < 8192) { top[nt].k = k; top[nt].c = 0; nt++; }
                if (j < nt) top[j].c += a[i];
            }
        }
        double T = all ? (double)all : 1;
        fprintf(stderr, "A9SIM_BLOCKS total=%llu xl=%llu (%.2f%%) unmapped=%llu (%.2f%%)\n", (unsigned long long)all, (unsigned long long)xl, 100 * xl / T, (unsigned long long)unm, 100 * unm / T);
        fprintf(stderr, "A9SIM_BLOCKS thumb rom=%.2f%% ewram=%.2f%% iwram=%.2f%% | arm rom=%.2f%% ewram=%.2f%% iwram=%.2f%%\n",
                100 * grp[1][0] / T, 100 * grp[1][1] / T, 100 * grp[1][2] / T, 100 * grp[0][0] / T, 100 * grp[0][1] / T, 100 * grp[0][2] / T);
        fprintf(stderr, "A9SIM_BLOCKS arm_link epilogue=%llu (%.2f%%) entry_loads=%llu (%.2f%%)\n", (unsigned long long)epi, 100 * epi / T, (unsigned long long)ent, 100 * ent / T);
        for (int r = 0; r < 12 && r < nt; r++) {
            int b = r; for (int j = r + 1; j < nt; j++) if (top[j].c > top[b].c) b = j;
            bc_t t = top[r]; top[r] = top[b]; top[b] = t;
            fprintf(stderr, "A9SIM_BLOCKS top %08x %.2f%%\n", top[r].k, 100 * top[r].c / T);
        }
    }
    if (prof_on) {   // per symbol; code without a symbol (translated code: arena on the heap, NWRAM tier) by area
        u32 heap0 = sym_addr("__twl_end__"); if (!heap0) heap0 = 0x02100000;
        typedef struct { const char *n; u64 c; } ps_t; static ps_t ps[8192]; int np = 0; u64 xl_arena = 0, xl_tier = 0, tot = 0;
        for (int reg = 0; reg < 3; reg++) {
            u32 *a = reg == 0 ? prof_itcm : reg == 1 ? prof_ram : prof_nw, n = reg == 0 ? 0x4000 : reg == 1 ? 0x800000 : 0x80000;
            u32 base = reg == 0 ? 0x01000000 : reg == 1 ? 0x02000000 : 0x03700000;
            for (u32 i = 0; i < n; i++) {
                if (!a[i]) continue;
                u32 ad = base + i * 2; tot += a[i];
                const char *nm; u32 off;
                if (reg == 1 && ad >= heap0) { xl_arena += a[i]; continue; }          // heap: translated code
                if (reg == 2 && ad >= tier0) { xl_tier += a[i]; continue; }                 // tier (from __nwram_end; was 0x0370F3A8: dma_disp + veneers counted as tier)
                nm = sym_name(ad, &off);
                int k = 0; while (k < np && ps[k].n != nm) k++;
                if (k == np && np < 8192) { ps[np].n = nm; ps[np].c = 0; np++; }
                if (k < np) ps[k].c += a[i];
            }
        }
        if (fill_ram) {                           // I-fills per function (main RAM below the heap, NWRAM below the tier)
            typedef struct { const char *n; u64 c; } pf_t; static pf_t pf[4096]; int nf = 0;
            for (int reg = 0; reg < 2; reg++) for (u32 i = 0; i < (reg ? 0x8000u : 0x80000u); i++) {
                u32 c = reg ? fill_nw[i] : fill_ram[i]; if (!c) continue;
                u32 ad = (reg ? 0x03700000u : 0x02000000u) + i * 32, off;
                const char *nm = (!reg && ad >= heap0) ? "[arena]" : (reg && ad >= tier0) ? "[tier]" : sym_name(ad, &off);
                int k = 0; while (k < nf && pf[k].n != nm) k++;
                if (k == nf && nf < 4096) { pf[nf].n = nm; pf[nf].c = 0; nf++; }
                if (k < nf) pf[k].c += c;
            }
            for (int i = 0; i < nf; i++) for (int j = i + 1; j < nf; j++) if (pf[j].c > pf[i].c) { pf_t t = pf[i]; pf[i] = pf[j]; pf[j] = t; }
            int n = atoi(getenv("A9SIM_FILLFN"));
            for (int i = 0; i < nf && i < n; i++) fprintf(stderr, "A9SIM_FILLFN %s %llu\n", pf[i].n, (unsigned long long)pf[i].c);
        }
        if (profsym) {                            // per-address counts inside one function (for addr2line)
            u32 a0 = sym_addr(profsym), sz = 0;
            for (int k = 0; k < nsyms; k++) if (syms[k].addr == a0) sz = syms[k].size;
            for (u32 ad = a0; ad < a0 + sz; ad += 2) {
                u32 c = (ad >> 24) == 1 ? prof_itcm[(ad & 0x7FFF) >> 1] : (ad >> 24) == 2 ? prof_ram[(ad & 0xFFFFFF) >> 1] : (ad >> 20) == 0x037 ? prof_nw[(ad & 0xFFFFF) >> 1] : 0;
                if (c) fprintf(stderr, "A9SIM_PADDR %08x %u\n", ad, c);
            }
        }
        for (int i = 0; i < np; i++) for (int j = i + 1; j < np; j++) if (ps[j].c > ps[i].c) { ps_t t = ps[i]; ps[i] = ps[j]; ps[j] = t; }
        fprintf(stderr, "A9SIM_PROF total=%llu translated_arena=%llu translated_tier=%llu other=%llu\n", (unsigned long long)tot,
                (unsigned long long)xl_arena, (unsigned long long)xl_tier, (unsigned long long)prof_other);
        int profn = getenv("A9SIM_PROFN") ? atoi(getenv("A9SIM_PROFN")) : 25;   // A9SIM_PROFN=n: more lines (raw weight after the name)
        for (int i = 0; i < np && i < profn; i++) fprintf(stderr, "A9SIM_PROF %6.2f%% %s %llu\n", 100.0 * ps[i].c / (tot ? tot : 1), ps[i].n, (unsigned long long)ps[i].c);
        if (getenv("A9SIM_CODEDUMP")) {     // A9SIM_CODEDUMP=file: every executed halfword: address, weight, code word (end of run)
            char cdf[600]; const char *cd = getenv("A9SIM_CODEDUMP");   // "@": <sd root>/codedump.txt (one file per a9lib job)
            if (!strcmp(cd, "@")) { snprintf(cdf, sizeof cdf, "%s/codedump.txt", sdroot); cd = cdf; }
            FILE *o = fopen(cd, "w");
            for (int reg = 0; o && reg < 3; reg++) {
                u32 *a = reg == 0 ? prof_itcm : reg == 1 ? prof_ram : prof_nw, n = reg == 0 ? 0x4000 : reg == 1 ? 0x800000 : 0x80000;
                u32 base = reg == 0 ? 0x01000000u : reg == 1 ? 0x02000000u : 0x03700000u;
                for (u32 i = 0; i < n; i++) if (a[i]) { u32 ad = base + 2 * i; u8 *h = sim_code_at(ad);
                    fprintf(o, "%08x %u %08x\n", ad, a[i], h ? (u32)h[0] | h[1] << 8 | h[2] << 16 | (u32)h[3] << 24 : 0); }
            }
            if (o) fclose(o);
            fprintf(stderr, "A9SIM_CODEDUMP heap0=%08x tier0=%08x\n", heap0, tier0);
            for (u32 k = 0; tier0 && k < 1024; k++) {   // the tier's veneer pool (ldr pc, [pc, #-4]; .word target)
                u8 *h = sim_code_at(tier0 + 8 * k), *t = sim_code_at(tier0 + 8 * k + 4);
                if (!h || !t || ((u32)h[0] | h[1] << 8 | h[2] << 16 | (u32)h[3] << 24) != 0xE51FF004u) break;
                fprintf(stderr, "A9SIM_VENEER %08x %08x\n", tier0 + 8 * k, (u32)t[0] | t[1] << 8 | t[2] << 16 | (u32)t[3] << 24);
            }
        }
        if (getenv("A9SIM_PROFPC")) {       // A9SIM_PROFPC=sym,sym: weight per instruction of ITCM functions
            char buf[256]; snprintf(buf, sizeof buf, "%s", getenv("A9SIM_PROFPC"));
            for (char *t = strtok(buf, ","); t; t = strtok(NULL, ",")) {
                u32 a0 = sym_addr(t) & ~1u; if ((a0 >> 24) != 1 && (a0 >> 24) != 2 && (a0 >> 20) != 0x037) continue;
                u32 a1 = a0; for (int i = 0; i < nsyms; i++) if ((syms[i].addr & ~1u) == a0 && syms[i].size) a1 = a0 + syms[i].size;
                if (a1 == a0) a1 = a0 + 0x400;
                for (u32 a = a0; a < a1; a += 2) { u32 w = (a >> 24) == 1 ? prof_itcm[(a & 0x7FFF) >> 1] : (a >> 24) == 2 ? prof_ram[(a & 0xFFFFFF) >> 1] : prof_nw[(a & 0xFFFFF) >> 1]; if (w) fprintf(stderr, "A9SIM_PROFPC %s %08x %u\n", t, a, w); }
            }
        }
    }
    fprintf(stderr, "A9SIM_END instructions=%llu vblanks=%llu stop=%s hazards fetch_dirty=%llu stale_icache=%llu dma_dirty=%llu dinval_dirty=%llu\n",
            (unsigned long long)C.icount, (unsigned long long)frames, stop_now ? (probe_seen ? "autorun_done" : "exit") : C.icount >= maxn ? "limit" : "autorun_end",
            (unsigned long long)hz_count[0], (unsigned long long)hz_count[1], (unsigned long long)hz_count[2], (unsigned long long)hz_count[3]);
    return exit_code;
}
