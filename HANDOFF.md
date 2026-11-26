# OpenDSi handoff (2026-11-26, checkpoint 2f6e23b on branch `timing`)

## Goal
Stable 60 fps GBA emulation on a real Nintendo DSi with **exact** results:
the DSi build (interpreter + block translator) must give bit-identical state
to the Mac interpreter (`src/tools/gbaprobe`), which is the reference. No
approximate "fast mode". The user wants it to feel like magic; modern hacks
(Monomyth, Unbound) need real GBA cycle timing.

## State
- Branch `timing`: real GBA timing model (`src/gbacore/gba_timing.h`: wait
  states, N/S, Game Pak prefetch credit, refills, MUL m, pipeline rule).
  Translator (`src/arm9/source/xlate.c`) matches it exactly. Main branch =
  old 1-cycle model (fast, inexact on real hardware timing). Not merged yet.
- Exact (Mac vs DSi build): FireRed, Seaglass, Lazarus bench, Monomyth 1800,
  Unbound 1800, timing ROM (52 checks).
- Speed, Lazarus bench on the DSi: main 56.0 fps; timing branch 42.0 fps at
  6ab0592; checkpoint 2f6e23b (tier-2 speculation) NOT yet measured on DSi.
- Where time goes (Lazarus, DSi phase sampler): native ~44 %, "interp" ~28 %
  (includes slow-path bus: DMA/BIOS copies to PAL/VRAM/OAM, 1.4 M per 600
  frames), xl entry/exit ~10 %, sync 6 %, BIOS HLE 3 %, halt 3.5 %.
  95 % of instructions run native; 610 M of 770 M native are ARM (IWRAM mixer).
  Native cost: 25 ARM9 cycles/insn vs 13 on main (stubs, budget checks,
  timing bookkeeping).

## Ideas not done yet (suggestions, not orders)
- Measure tier 2 on the DSi; extend inline accesses (ROM data, stores in RAM
  blocks with the SMC range check), fewer stub calls.
- Bulk DMA / BIOS CpuSet paths (one copy + dirty marking instead of a bus call per unit).
- Link dynamic exits (BX/POP {pc}) with a one-entry inline cache.
- Static prefetch-credit tracking (credit known at compile time after branches).
- Loop budget hoisting.

## Rules (from the user / project)
- Exactness first: every change must keep the CRCs. Never report false results.
- Clean-room: no code from GBARunner2/3, TWiLight Menu++, nds-bootstrap, hiyaCFW; mGBA etc. not copied.
- No `rm` in shell commands (prompts); delete files via python `os.remove`.
- Wi-Fi credentials only on the SD card / gitignored `secrets/`; never commit or publish them.
- `DSI_HARWARE_DUMPS/` (user's BIOS/firmware/NAND) and `emu/` are git-ignored: never commit them.
- Commit + push to branch `timing` after each verified step; message ends with the Co-Authored-By / Claude-Session lines.
- Replies to the user: short, ASD-STE100 style, tables first.

## Tools
- Build: `source env.sh; cd src; make DEV=1` (DEV tools). Release: `make`.
  Options: `IPROF=1` (interpreted-pc profile), `XLPROF=1` (native timing stats).
- Mac reference: `src/tools/gbaprobe/gbaprobe rom frames` (env KEYS, MEMHASH=1,
  MH2LO/MH2HI, IWDUMP/EWDUMP + *FILE, TRACE_FRAME/TRACE_N (pc op cycle), TRACEW).
  `src/tools/keys2host.py` converts DSi KEYS scripts.
- DSi (real, 192.168.100.34): `src/tools/lzbench.sh label <crc>` (Lazarus,
  ref 697b1c60), `src/tools/frbench.sh label` (FireRed, Mac ref 897eaf76),
  `EXTRA="..."` adds autorun lines. `src/tools/opendsi.py` (push/pull/ls/reboot/logs).
  Autorun commands (DEV): KEYS, GBAPROBE n path, MEMHASH, MEMHASH2 lo hi,
  IWDUMP/EWDUMP frame, TRACEW lo hi, XLVERIFY [frame] (exact per-block
  re-run with store journal), XLDUMP key (native code), XLNOLINK, XLHOT n,
  JITA ON/OFF, IPROF lo hi, WIFIOFF ON.
  The DSi sometimes hangs after a reboot/idle: ask the user to power-cycle.
- melonDS: `src/tools/emu_run.sh nds secs shot` with `EMU_DSI=1` (DSi mode with
  the user's dumps), `CLEAN=1`, `AUTORUN="..."`. ROMs in `emu/sd/roms/gba/`
  (firered, seaglass, monomyth, unbound, lazarus, timing).
- Timing test ROM: `src/tools/timingrom/compare.sh` (Mac vs melonDS, must say ALL EXACT).
- `src/tools/xlreplay.py`: cycle-aligned replay of DSi native runs vs Mac trace.
- Logs/measurements: `TEST_LOG.md`; architecture: `ARCHITECTURE.md`.
