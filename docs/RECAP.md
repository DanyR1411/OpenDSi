# OpenDSi: project recap (2026-12-12, v149n)

Read this first after a context reset. Then `docs/KNOWLEDGE.md` (facts),
`docs/PLAN_EXACT60.md` (the plan), `docs/DATA.md` (numbers), `docs/HARDWARE.md`
(GBA + DSi reference), `docs/METHODS.md` (how we test).

## 1. What OpenDSi is

| Item | Value |
|---|---|
| Identity | Minimal, fast, clean-room **DSi loader for GBA and NDS games** (never "GBA-only") |
| Purpose | Run GBA games and big decomp romhacks (which GBARunner struggles with) at full speed; fastest and leanest loader |
| Owner rule | Clean-room: GBATEK and ARM manuals only; no code from GBARunner2/3, TWiLight, nds-bootstrap, hiyaCFW, mGBA or other emulators |
| Start | 2026-11-24 as FastDSi 0.1.0; renamed OpenDSi 0.2.0 on 2026-11-25 |
| Size | 324 commits to 2026-12-12; ~17,300 dense lines of C (xlate.c 5,761) |
| Branches | `dev` = work; `main` = only DSi-verified full-run builds |

## 2. How a GBA game runs (v149n)

```
SD card ROM ──► main-RAM page cache (16 MB DSi RAM; paged above ~10 MB)
                    │
GBA core (clean-room, exact)  src/gbacore/  ── interpreter (gba_cpu.c, ITCM)
   │  events: video lines, timers, DMA, IRQ, sound FIFO (gba_run.c, gba_mem.c)
   │
   ├─► block translator (xlate.c): GBA Thumb/ARM blocks -> ARM9 code
   │      arena (main RAM) ──64 runs──► tier (DSi NWRAM WRAM-C + WRAM-B, 476 KB; I-fill ~half the main-RAM cost)
   │      memory stubs + hot C in ITCM (32 KB, full)
   │      MP2K (m4a) sound mixer: native ARM9 version (gba_m4a.c)
   │
   ├─► video: GBA picture drawn by the DS 2D engine (gba_video.c, per-line tables)
   └─► sound: Direct Sound FIFOs + PSG -> DS channels via the ARM7
Wi-Fi debug link (net.c <-> src/tools/opendsi.py): push builds, autorun, pull logs
Telemetry: BOOT.LOG / TRAP.LOG / CRASH.LOG; crash handler; watchdog
```

Exact mode: the DSi result is **bit-identical** to the Mac reference core
(`gbaprobe`, same C core). Since M1 (v80e) the reference uses a fixed
simplified timing model (no prefetch-buffer emulation; ROM opcode fetch 1 cycle
per halfword with prefetch on). Since M3, events are taken only at taken
branches and at I/O that syncs. Fast mode (v147+, user request 2026-12-11) is
a CPU throttle: stall cycles per line, so the GBA program runs slower; it is
**not** the goal.

## 3. History in milestones (numbers: DSi, release builds)

| When | Version | Step | Result |
|---|---|---|---|
| 11-24 | 0.1.0 | loader, telemetry, watchdog, Wi-Fi link | boots, remote control |
| 11-25 | 0.3.3-0.4.0 | interpreter speed work (events, DTCM core, ITCM hot code, threaded dispatch) | FireRed 1.7 -> 28.4 fps |
| 11-25 | 0.3.24 | JIT proof of concept | **4.3 ARM9 cycles per GBA instruction** (interpreter 160) |
| 11-25 | 0.4.0-0.4.1 | block translator (Thumb, ARM), chaining, shared stubs | |
| 11-25 | - | DS 2D-engine video, Direct Sound, frame lock, audio pacing | |
| 11-29 | v16-v30 | translation tier in NWRAM (v30: one 476 KB tier, WRAM-C after the C code + WRAM-B); hot C in NWRAM (v22) | Lazarus 56.9 -> 63.1 fps |
| 11-30 | M1, M3 | M1: deterministic simplified timing model (references rebuilt); M3: due events only at taken branches | DSi all EXACT vs new refs |
| 12-01..12-09 | v70-v143 | native I/O, IRQ paths, DMA, line tables, tier policy (v126/v128) | |
| 12-10 | v144j | 59-ROM gameplay bench with per-game keys (real gameplay) | exact mean ~32 fps |
| 12-11 | v147-v148 | fast mode (throttle) on user request | 44-49/59 at 60 in fast |
| 12-12 | v149a-n | a9sim (real arm9.elf on the Mac, cache model, est); IRQ fast path; m4a filter; link crash root cause | **exact 59/59 EXACT, mean 34.77, 3/59 at 60; fast 49/59 at 60** |

Detailed history: `TEST_LOG.md` (1,800+ lines), `HANDOFF.md`, `git log`.

## 4. Where we are (v149n, 2026-12-12)

| Measure | Value | Source |
|---|---|---|
| Library | 59 GBA ROMs, gameplay windows (S+120..S+420) | `device_logs/library/prof_list.txt`, `src/tools/playkeys.tsv` |
| Exact mode | 59/59 EXACT, mean 34.77 fps, 3 ROMs at 60 | resdb run `v149n_ex` |
| Fast mode | 49/59 at 60, mean 77.5 | resdb run `v149n_fast` |
| DSi cost per GBA instruction | **80 ARM9 cycles (median)** | `docs/DATA.md` A |
| Needed for 60 fps | **43.3 (median)**, 18.8 for the heaviest game | `docs/DATA.md` A |
| Gap | ~2x (median game), up to 5.4x (Doom 2) | `docs/DATA.md` A |

## 5. The one-line diagnosis

The DSi has 8 ARM9 cycles per GBA cycle, so raw speed is enough. We lose the
budget in the work **around** the translated code (dispatch, interpreter,
events, stubs) and in **cache misses** (8 KB I-cache, 4 KB D-cache, 92-cycle
main-RAM miss). Details and numbers: `docs/DATA.md`; the plan:
`docs/PLAN_EXACT60.md`.

| Fact (2026-12-13) | Value | Source |
|---|---|---|
| ARM9 instructions per GBA instruction | 30.3; translated code 5.5, runtime 24.8 | DATA.md 4 |
| Hot C + stubs in ITCM | 55 % of all ARM9 instructions | DATA.md 4 |
| Translated code cost | 18.3 est/GI: 5.5 instructions + 12.8 fill cycles (65 % I-fills) | DATA.md 4 |
| Returns from native code to C | 206 per frame; ~1,200 ARM9 instructions in C per return | DATA.md 5 |
| Why native chains end | event due 39 %, BIOS/other region 27 %, no block 18 %, refused instruction 17 % | DATA.md 5 |
| Runtime = 0 alone | 42 of 58 at 60; plus translated fills / 2: 56 | DATA.md 7 |
