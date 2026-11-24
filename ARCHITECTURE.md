# FastDSi Architecture

Version: 0.1.0 (2026-11-24)
Target: Nintendo DSi and DSi XL (ARM9 133 MHz, ARM7 33 MHz, 16 MB RAM).

## 1. Code Policy (Hybrid)

| Part | Origin |
|---|---|
| Loader, boot stubs, DLDI patcher, GBA module, UI, telemetry, crash handler, watchdog, link protocol, Mac tools | FastDSi clean-room code |
| SD driver, FAT, IRQ/FIFO core, Wi-Fi driver (DSWiFi + lwIP), crt0, ndstool | BlocksDS SDK 1.25.0 |

FastDSi does not contain code from GBARunner2/3, TWiLight Menu++, nds-bootstrap, or hiyaCFW. The only hardware reference is the public GBATEK document and the public DLDI specification.

## 2. System Map

```
 ┌──────────────── ARM9 (main) ────────────────┐   FIFO    ┌──────── ARM7 ────────┐
 │ main.c       console UI, file list, autorun │ ───────>  │ main.c  input, RTC,  │
 │ nds_loader.c header check, stage, DLDI,     │           │   Wi-Fi, heartbeat,  │
 │              handoff                        │ <── mbox ─│   crash record       │
 │ boot9 stub   (ITCM) copy + jump             │           │ boot7.s (VRAM C)     │
 │ gba.c        GBA check + memory plan        │           │   copy + jump        │
 │ crash.c      exceptions, watchdog           │           └──────────────────────┘
 │ hang.s       hang reporter entry            │
 │ telemetry.c  logs + screen state            │──> SD: /FastDSi/logs/*.LOG
 │ net.c        Wi-Fi debug link              │──> TCP to Mac:7777
 └─────────────────────────────────────────────┘
```

## 3. Memory Map

```
DSi mode (16 MB main RAM)
0x02000000 ┬ FastDSi ARM9 code + data
           │ heap (grows up, must stay below 0x02A00000)
0x02A00000 ┼ STAGE WINDOW (4.5 MB): header 4K | argv 256 | arm9 | arm9i | arm7 | arm7i
0x02E80000 ┼ ARM7 TWL area (BlocksDS)
0x02F80000 ┼ MAILBOX (fdsi_mbox_t) + 0x400 argv area
0x02FF4000 ┼ ARM9 DTCM (stack)  -- loader refuses targets here
0x02FFE000 ┼ DSi header copy (0x1000)
0x02FFFD90 ┼ BIOS exception save area (SPSR, R12, LR)
0x02FFFE00 ┴ NDS header copy (0x170), argv block at 0x02FFFE70

DS mode (4 MB, emulator tests): stage 0x02200000-0x02380000, mailbox 0x023F0000.
```

## 4. Boot Handoff

```
ARM9 main            ARM9 ITCM stub              mbox.state   ARM7 VRAM stub
---------            --------------              ----------   --------------
stage bins, map VRAM C to ARM7, WRAMCNT=3
FIFO BOOT  ──────────────────────────────────────────────────>  enter stub
wait state==1   <──────────────────────────────── 1 ─────────  IRQ off
                     IRQ off, D-cache clean, MPU off
                     state=4 ──────────────────── 4 ────────>  copy arm7 (+7i)
                     copy arm9 (+9i), headers, argv
                     wait state==2 <───────────── 2 ─────────  copied
                     state=3 ──────────────────── 3 ────────>  bx arm7 entry
                     bx arm9 entry
```

The stub in ITCM makes no calls into main RAM (checked in the disassembly).

## 5. Loader Rules

| Check | Fail reason in BOOT.LOG |
|---|---|
| Header CRC16 (0x15E) | `header_crc_mismatch` |
| Secure area encrypted | `secure_area_encrypted_no_decryptor` |
| DSi modcrypt flag | `modcrypt_area_not_supported` |
| DSi-only ROM in DS mode | `dsi_only_rom_in_ds_mode` |
| Destination outside RAM or in DTCM | `outside_ram`, `overlaps_fastdsi_dtcm` |
| Binaries overlap stage window or mailbox | `<bin>_overlaps_stage_window`, `binary_overlaps_mailbox` |
| ARM7 does not answer in 2 s | `arm7_did_not_enter_stub` |

Retail `.nds` files: FastDSi has **no** card-read patch and **no** save redirection. The game reads slot-1 and stops. BOOT.LOG records `NDS_WARN ... expect=hang_at_first_card_read` before the jump. On the next boot, `PREV_SESSION result=no_return_after_jump` records that the last jump did not come back.

## 6. GBA Module (stage 1)

```
open -> header (0x96, complement) -> save tag scan -> memory plan -> STOP
```

The DSi has no GBA hardware. A native-execution core (ARM9 runs GBA code, MPU traps I/O) does not exist yet. The module records `GBA_FAIL stage=execute reason=execution_core_not_implemented`. It never reports a false run.

Fact from the memory plan: a 16 MB GBA ROM does not fit in the ROM cache (about 12 MB). A core must page the ROM from the SD card.

## 7. Telemetry Format

All logs use one line per event:

```
T=<ms since boot> <TAG> key=value key=value ...
```

| File | Tags |
|---|---|
| BOOT.LOG | BOOT, BOOT_DONE, NET, AUTORUN, AUTORUN_RESULT, NDS_BEGIN, NDS_HEADER, NDS_CLASS, NDS_STAGED, NDS_DLDI, NDS_WARN, NDS_DRYRUN, NDS_JUMP, NDS_FAIL, PREV_SESSION, NET_PUT |
| TRAP.LOG | SCREEN (DISPCNT, BGxCNT, MASTER_BRIGHT, BLDCNT, POWCNT), PALETTE (hash, uniform flag, color 0), GBA_* |
| CRASH.LOG | EXCEPTION, HANG, REGS (R0-R15, CPSR, SPSR), STACK (16 words), MEMMAP (MPU regions) |

## 8. Crash Handler and Watchdog

| Event | Detection | Data |
|---|---|---|
| ARM9 undefined instruction | BIOS vector 0x02FFFD9C (libnds entry) | R0-R15, CPSR, SPSR (0x02FFFD90), stack, MPU region |
| ARM9 data / prefetch abort | same | same (ARM946E-S has no fault address register: kind comes from the MPU region of PC) |
| ARM7 exception | ARM7 handler writes mailbox record | R0-R15, CPSR |
| ARM9 main-loop hang | timer 2 IRQ, 4 Hz, 3 s without a beat | IRQ return redirect -> full R0-R15 of the hung code |
| ARM7 hang | heartbeat in mailbox stops for 3 s | heartbeat value, stage |

Two rules from testing:
1. BlocksDS forbids file I/O in an IRQ ("Using TLS from IRQ"). The watchdog IRQ only reads state. It rewrites the BIOS IRQ return address to `hang_entry_*`. The reporter then runs in normal context.
2. The melonDS free BIOS does not call user exception vectors. Exception tests need real hardware.

## 9. Wi-Fi Debug Link

```
 Mac (fastdsi.py, TCP :7777)  <──── DSi dials (host.cfg) ────  FastDSi net.c
      PING / LS / GET / PUT(+CRC32) / RM / RUN / CRASH / SCREEN / REBOOT / BYE
      <──── LOG lines mirrored live ────
```

`/FastDSi/host.cfg`:
```
host=192.168.100.32
port=7777
ssid=        (optional: else the DSi saved Wi-Fi settings are used)
pass=
```

Closed loop:
```
make ─> fastdsi.py push:FastDSi.nds ─> run:/FastDSi.nds ─> reconnect ─> run:<test> ─> logs ─> fix
```

## 10. UI

Top screen: version, mode, SD state, Wi-Fi state, time, key help, last result.
Bottom screen: folder path and a plain list (`/` marks folders, `>` marks the cursor).

| Key | Action |
|---|---|
| A | Start the file / open the folder |
| B | Go up one folder |
| X | Examine the file (no start) |
| Y | Tools (screen capture, crash tests) |
| L / R | Page up / page down |

## 11. Files

```
src/common/fdsi_shared.h     mailbox, FIFO commands
src/arm9/source/*.c, hang.s  ARM9 program
src/arm7/source/main.c       ARM7 program
src/arm7/source/boot7.s      ARM7 boot stub
src/testapp/                 handoff test app
src/tools/fastdsi.py         Mac link tool
src/tools/fake_dsi.py        protocol test peer
src/tools/emu_run.sh         melonDS run + log sync
src/tools/emu_gdb.sh         melonDS + GDB register capture
dist/sd/                     files for the SD card root
env.sh                       toolchain paths (no sudo)
```
