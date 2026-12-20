// a9sim: run the OpenDSi arm9.elf on the Mac (ARM9 CPU, memory map, CP15 with
// the MPU and a cache model, the I/O the probe path needs; SD card, ARM7 and
// Wi-Fi replaced by host code at function level). Purpose: translator and
// memory-layout checks on all test ROMs before the DSi (state_crc vs the Mac
// reference) and cache-maintenance hazards (stale code) that melonDS cannot
// show. Not a timing model: speed is measured on the DSi only.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;

typedef struct {
    u32 r[16];
    u32 n, z, c, v, q;          // flags (0/1)
    u32 cpsr;                   // low byte: I, F, T, mode
    u32 spsr[6];
    u32 bank_r13[6], bank_r14[6];
    u64 icount;
} cpu_t;
extern cpu_t C;

u32 cpu_cpsr(void);
void cpu_set_cpsr(u32 v);
void cpu_step(void);
void cpu_exception(u32 vec, u32 mode, u32 ret);

u32 mem_r32(u32 a); u32 mem_r16(u32 a); u32 mem_r8(u32 a);
void mem_w32(u32 a, u32 v); void mem_w16(u32 a, u16 v); void mem_w8(u32 a, u8 v);
u32 mem_fetch32(u32 a); u16 mem_fetch16(u32 a);
u32 cp15_read(u32 crn, u32 crm, u32 op1, u32 op2);
void cp15_write(u32 crn, u32 crm, u32 op1, u32 op2, u32 v);
void sim_swi(u32 n, bool thumb);
__attribute__((noreturn, format(printf, 1, 2))) void sim_fatal(const char *fmt, ...);
