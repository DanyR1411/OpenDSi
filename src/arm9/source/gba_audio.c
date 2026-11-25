// OpenDSi: GBA Direct Sound -> DS sound channels. Clean-room code.
//
// The core calls gbaa_sample() for every byte the GBA plays from FIFO A/B
// (one per overflow of the sound timer). The bytes go into two looped ring
// buffers in main RAM that the ARM7 plays on DS channels 0/1 at the GBA
// sample rate. Play position = time since the start (bus clock), so the
// write position is kept LAT samples ahead of it. If the game runs slower
// than real time, it makes fewer samples than the DS plays: the playback
// rate then follows the buffer level (slightly lower pitch, no gaps). Only
// if the buffer still runs dry, the writer jumps ahead (short silence).
#include <nds.h>
#include <stdlib.h>
#include <string.h>

#include "../../gbacore/gba.h"
#include "../../common/odsi_shared.h"
#include "gba_audio.h"
#include "telemetry.h"

#define RING 8192                       // samples per channel (power of 2)
#define LAT 1800                        // write lead (about 135 ms at 13379 Hz): absorbs SD page loads

static s8 *ring;                        // [2][RING]
static gba_t *ag;
static bool started;
static u32 wpos[2];                     // samples written (absolute)
static u32 ds_period;                   // DS channel timer period now (16.76 MHz ticks)
static u32 ds_nominal;                  // period at the GBA sample rate
static u64 played_fp;                   // samples played, 16.16 fixed point
static u32 gba_period;                  // GBA timer period (16.78 MHz cycles)
static u64 ticks;                       // bus clock ticks since start
static u32 last_t;
static u32 resyncs, rate_changes;

static u32 timer_period(const gba_t *g, int t)
{
    static const u8 shift[4] = { 0, 6, 8, 10 };
    u16 ctl = *(const u16 *)&g->io[0x102 + 4 * t];
    return (0x10000u - g->tm_reload[t]) << shift[ctl & 3];
}

static u8 pan_of(u16 h, int r_bit, int l_bit)
{
    bool r = h & (1u << r_bit), l = h & (1u << l_bit);
    return r && l ? 64 : r ? 127 : 0;
}

static void start(void)
{
    u16 h = *(const u16 *)&ag->io[0x82];
    gba_period = timer_period(ag, (h >> 10) & 1);
    if (!gba_period) return;
    ds_period = (u32)((u64)gba_period * 16756991u / 16777216u);
    if (!ds_period || ds_period > 0xFFFF / 2) return;
    ds_nominal = ds_period;
    played_fp = 0;
    memset(ring, 0, 2 * RING);
    wpos[0] = wpos[1] = LAT;
    DC_FlushRange(ring, 2 * RING);
    odsi_mbox_t *m = ODSI_MBOX;
    m->snd_src[0] = (u32)(uintptr_t)ring;
    m->snd_src[1] = (u32)(uintptr_t)(ring + RING);
    m->snd_words = RING / 4;
    m->snd_timer = 0x10000u - ds_period;
    bool ra = h & 0x300, rb = h & 0x3000;
    m->snd_vol[0] = ra ? ((h & 4) ? 127 : 64) : 0;
    m->snd_vol[1] = rb ? ((h & 8) ? 127 : 64) : 0;
    m->snd_pan[0] = pan_of(h, 8, 9);
    m->snd_pan[1] = pan_of(h, 12, 13);
    DC_FlushRange(m, sizeof(*m));
    ticks = 0;
    last_t = cpuGetTiming();
    fifoSendValue32(ODSI_FIFO, ODSI_CMD_SND_START);
    started = true;
    TRAPLOG("GBA_AUDIO", "start gba_period=%lu rate_hz=%lu vol=%u/%u pan=%u/%u",
            (unsigned long)gba_period, (unsigned long)(16777216u / gba_period),
            m->snd_vol[0], m->snd_vol[1], m->snd_pan[0], m->snd_pan[1]);
}

void gbaa_sample(void *ctx, int ch, s8 v)
{
    (void)ctx;
    if (!started) {
        start();
        if (!started) return;
    }
    ring[ch * RING + (wpos[ch]++ & (RING - 1))] = v;
}

void gbaa_begin(gba_t *g)
{
    ag = g;
    started = false;
    resyncs = rate_changes = 0;
    if (!ring) ring = aligned_alloc(32, 2 * RING);
    g->on_sample = ring ? gbaa_sample : NULL;
}

// Once per GBA frame: keep the writer ahead of the player, flush the ring.
void gbaa_frame(void)
{
    if (!started) return;
    u32 t = cpuGetTiming();
    u32 dt = t - last_t;
    ticks += dt;
    last_t = t;
    u16 h = *(const u16 *)&ag->io[0x82];
    if (timer_period(ag, (h >> 10) & 1) != gba_period) {     // new sample rate: restart
        fifoSendValue32(ODSI_FIFO, ODSI_CMD_SND_STOP);
        started = false;
        return;
    }
    (void)ticks;
    played_fp += ((u64)dt << 16) / (2u * ds_period);
    u32 played = (u32)(played_fp >> 16);
    // Rate control: buffer lead above LAT -> play faster (up to nominal),
    // below -> slower (down to 70 %). Smooth: 1/8 of the error per frame.
    s32 lead = (s32)(wpos[0] - played);
    if (lead >= 64 && lead <= RING - 64) {
        s32 err = lead - LAT;                                    // samples
        u32 want = (u32)((s64)ds_nominal * LAT / (LAT + err));   // period for the current lead
        if (want < ds_nominal * 99 / 100) want = ds_nominal * 99 / 100;   // up to 1 % faster: DS frame lock runs 0.17 % fast
        if (want > ds_nominal * 10 / 7) want = ds_nominal * 10 / 7;
        u32 next = ds_period + ((s32)(want - ds_period) / 8);
        if (next != ds_period && (next > ds_period + ds_period / 200 || next + ds_period / 200 < ds_period)) {
            ds_period = next;
            ODSI_MBOX->snd_timer = 0x10000u - ds_period;
            DC_FlushRange(ODSI_MBOX, sizeof(odsi_mbox_t));
            fifoSendValue32(ODSI_FIFO, ODSI_CMD_SND_RATE);
            rate_changes++;
        }
    }
    for (int ch = 0; ch < 2; ch++) {
        lead = (s32)(wpos[ch] - played);
        if (lead < 32 || lead > RING - 64) {                     // dry or too far ahead: jump
            u32 to = played + LAT;
            for (u32 p = played + 16; p != to; p++) ring[ch * RING + (p & (RING - 1))] = 0;
            wpos[ch] = to;
            resyncs++;
        }
    }
    DC_FlushRange(ring, 2 * RING);
}

void gbaa_end(void)
{
    if (started) fifoSendValue32(ODSI_FIFO, ODSI_CMD_SND_STOP);
    started = false;
    if (ag) ag->on_sample = NULL;
    TRAPLOG("GBA_AUDIO", "end resyncs=%lu rate_changes=%lu period=%lu nominal=%lu",
            (unsigned long)resyncs, (unsigned long)rate_changes, (unsigned long)ds_period,
            (unsigned long)ds_nominal);
}
