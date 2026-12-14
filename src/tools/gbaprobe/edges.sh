#!/bin/bash
set -eu
# Edge cases of the event cache, timers, HBlank DMA and the BIOS IRQ HLE (review T3):
# the translator's C decisions (xl_pending, xl_timer_ctl, HBlank guard) against the
# interpreter's synchronized result, on the Mac, no DSi. Exit 1 on any difference.
cd "$(dirname "$0")/../../.."
d=$(mktemp -d)
trap 'python3 -c "import shutil,sys; shutil.rmtree(sys.argv[1])" "$d"' EXIT
x=src/arm9/source/xlate.c
# Exercise the translator's C decisions without a DSi or host ARM instructions.
{
cat <<'EOF'
#include "gba.h"
#include <stdio.h>
extern u32 gba_noirqhle;
void gba_dbg_slow(u32 a,u32 b,u32 c,bool d,int e,int f) {}
#define gba_xlnotirq 0
#define TMR_MISS(k) return 0
static u32 xl_sink;
EOF
echo '#define XL_CYC_LINE 1232u'
if grep -q '^GBA_WARM static u32 xl_hbl_lim' "$x"; then          # v152d: the native I/O gate's lazy-HBlank limit
    sed -n '/^extern u32 gba_hb_visonly/,/^}/p' "$x"
else
    echo 'static u32 xl_hbl_lim(gba_t *g, u32 lim) { (void)g; return lim; }'
fi
sed -n '/^GBA_HOTREL .*u32 xl_pending(/,/^}/p; /^static const u8 xl_tsh/,/^}/p' "$x"
cat <<'EOF'
static gba_t g;
static int bad;
static void init(void) {
    g=(gba_t){0};
    if (!gba_mem_alloc(&g)) exit(2);
    gba_reset(&g);
}
static void check(const char *id,u32 a,u32 b) {
    printf("%s %08x expected %08x\n",id,a,b);
    bad |= a!=b;
}
static void wait_cyc(u32 n) { g.cycles+=n; g.tick_pending+=n; }
static void compare_load(const char *id,u32 a,u32 n) {
    u32 d=g.next_event, lim=d;
    if (g.hbl_lazy) lim=xl_hbl_lim(&g,lim);         // as xl_io_do (v152d)
    bool direct=n<lim;
    u32 v=direct ? gba_io_read_ns(&g,a,2) : 0;
    wait_cyc(n);
    u32 want=gba_read16(&g,a);
    printf("distance=%u ",d);
    check(id,direct ? v : want,want);
}
int main(void) {
    init();
    IO16(&g,0x200)=0x40; IO16(&g,0x10a)=0x80; IO16(&g,0x10e)=0xc4;
    g.tm_counter[2]=g.tm_reload[2]=0xfff0; g.tm_counter[3]=0xfffe;
    gba_sync(&g);
    gba_write16(&g,0x04000108,0xffff);
    u32 cached=g.next_event;
    g.ev_ok=0;
    check("cascade",cached,gba_event_dist(&g));

    init();
    IO16(&g,0x10a)=0xc0; g.tm_counter[2]=0xfffe;
    gba_tm_lazy(&g,0,0); gba_sync(&g);
    u32 site[]={0xea000000,0xe1cb00b0,0xe3a0e002},saved[15]={0};
    saved[9]=4;
    gba_t ref=g;
    ref.cycles=ref.tick_pending=4;
    gba_write16(&ref,0x0400010a,0);
    u64 hit=xl_timer_ctl(&g,0x10a,0,saved,site);
    wait_cyc(4);
    if (!hit) gba_write16(&g,0x0400010a,0);
    gba_sync(&g);
    check("stop",IO16(&g,0x202),IO16(&ref,0x202));

    init();
    g.vcount=IO16(&g,6)=160; g.line_cycle=950; IO16(&g,4)=1;
    gba_write32(&g,0x040000b0,0x02000000);
    gba_write32(&g,0x040000b4,0x03000000);
    gba_write32(&g,0x040000b8,0xa0000001);
    compare_load("hblank",0x040000ba,16);

    init();
    gba_write32(&g,0x04000100,0x00c3ffff);
    gba_write16(&g,0x04000200,8);
    wait_cyc(10);
    gba_write16(&g,0x04000102,0xc0);
    compare_load("prescale",0x04000202,4);

    u32 pc[2];
    for(int i=0;i<2;i++){
        init(); gba_set_mode(&g,M_IRQ); g.cpsr|=F_I;
        gba_write32(&g,0x03000000,0x03001000);
        gba_write32(&g,0x03007ffc,0x03002000);
        g.r[0]=0x03000004; g.r[15]=0x134; gba_noirqhle=i;
        gba_run(&g,1,1); pc[i]=g.r[15];
    }
    check("irq",pc[0],pc[1]);
    return bad;
}
EOF
} > "$d/test.c"
cc -O2 -Wno-unknown-attributes -include stdlib.h -Isrc/gbacore src/gbacore/*.c "$d/test.c" -lm -o "$d/test"
"$d/test"
