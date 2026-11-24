// FastDSi - shared ARM9/ARM7 definitions. Clean-room code.
#ifndef FDSI_SHARED_H
#define FDSI_SHARED_H

#include <stdint.h>

#define FDSI_VERSION "0.1.0"

// FIFO channel for FastDSi commands (ARM9 -> ARM7).
#define FDSI_FIFO           FIFO_USER_01
#define FDSI_CMD_PING       0x01  // ARM7 answers with heartbeat value
#define FDSI_CMD_BOOT       0x02  // ARM7 moves to the VRAM stub and boots
#define FDSI_CMD_CRASHTEST  0x03  // ARM7 executes an undefined instruction

// Mailbox in main RAM. ARM7 has no cache. ARM9 must flush the range.
// DSi mode (16 MB): above the ARM9 heap end (0x02E80000) and the ARM7 TWL
//   area (0x02E80000-0x02EF0000), below DTCM (0x02FF4000).
// DS mode (4 MB): the top 64 KB below the system area (0x023FF000).
#define FDSI_MBOX_ADDR_DSI  0x02F80000u
#define FDSI_MBOX_ADDR_DS   0x023F0000u
#define FDSI_MBOX_ADDR      (isDSiMode() ? FDSI_MBOX_ADDR_DSI : FDSI_MBOX_ADDR_DS)
// The boot command line (argv) sits 1 KB above the mailbox.
#define FDSI_ARGV_OFFSET    0x400u
#define FDSI_MBOX_MAGIC     0x49534446u  // "FDSI"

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
} fdsi_mbox_t;

#define FDSI_MBOX ((fdsi_mbox_t *)FDSI_MBOX_ADDR)

#endif
