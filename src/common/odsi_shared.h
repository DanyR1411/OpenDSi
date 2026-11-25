// OpenDSi - shared ARM9/ARM7 definitions. Clean-room code.
#ifndef ODSI_SHARED_H
#define ODSI_SHARED_H

#include <stdint.h>

#define ODSI_VERSION "0.4.0"

// FIFO channel for OpenDSi commands (ARM9 -> ARM7).
#define ODSI_FIFO           FIFO_USER_01
#define ODSI_CMD_PING       0x01  // ARM7 answers with heartbeat value
#define ODSI_CMD_BOOT       0x02  // ARM7 moves to the VRAM stub and boots
#define ODSI_CMD_CRASHTEST  0x03  // ARM7 executes an undefined instruction
#define ODSI_CMD_SND_START  0x04  // ARM7 starts the two GBA sound streams (mailbox snd_*)
#define ODSI_CMD_SND_STOP   0x05  // ARM7 stops them
#define ODSI_CMD_SND_RATE   0x06  // ARM7 sets both channel timers to mailbox snd_timer

// Mailbox in main RAM. ARM7 has no cache. ARM9 must flush the range.
// DSi mode (16 MB): above the ARM9 heap end (0x02E80000) and the ARM7 TWL
//   area (0x02E80000-0x02EF0000), below DTCM (0x02FF4000).
// DS mode (4 MB): the top 64 KB below the system area (0x023FF000).
#define ODSI_MBOX_ADDR_DSI  0x02F80000u
#define ODSI_MBOX_ADDR_DS   0x023F0000u
#define ODSI_MBOX_ADDR      (isDSiMode() ? ODSI_MBOX_ADDR_DSI : ODSI_MBOX_ADDR_DS)
// The boot command line (argv) sits 1 KB above the mailbox.
#define ODSI_ARGV_OFFSET    0x400u
#define ODSI_MBOX_MAGIC     0x4953444Fu  // "ODSI"

enum {
    BOOT7_IDLE = 0,
    BOOT7_IN_STUB = 1,   // ARM7 runs from VRAM, IRQs off
    BOOT7_COPIED = 2,    // ARM7 binary is at its destination
    BOOT9_GO = 3,        // ARM9 tells ARM7 to jump
    BOOT9_IN_STUB = 4,   // ARM9 runs from ITCM, IRQs off: ARM7 may copy
};

typedef struct {
    uint32_t magic;
    // ARM7 heartbeat (incremented by ARM7 each VBlank).
    volatile uint32_t arm7_heartbeat;
    // ARM7 crash record. ARM7 writes it in its exception handler.
    volatile uint32_t arm7_crash_valid;
    volatile uint32_t arm7_regs[17];   // R0-R15, CPSR
    volatile uint32_t arm7_spsr;
    // Boot handshake.
    volatile uint32_t boot_state;
    uint32_t arm7_src, arm7_dst, arm7_len, arm7_entry;
    uint32_t arm7i_src, arm7i_dst, arm7i_len;
    uint32_t mbk_arm7[3];      // MBK6..MBK8 for ARM7 (0 = keep)
    uint32_t mbk_global[5];    // MBK1..MBK5 (0 = keep)
    uint32_t mbk9;
    uint32_t apply_mbk;        // 1 = apply DSi MBK settings
    uint32_t stub7_errors;
    // GBA Direct Sound streams (ARM9 writes, flushes, then ODSI_CMD_SND_START).
    uint32_t snd_src[2];       // ring buffers: 8-bit signed PCM, looped
    uint32_t snd_words;        // ring length in words
    uint32_t snd_timer;        // DS channel timer value (0x10000 - period)
    uint8_t snd_vol[2], snd_pan[2];
} odsi_mbox_t;

#define ODSI_MBOX ((odsi_mbox_t *)ODSI_MBOX_ADDR)

#endif
