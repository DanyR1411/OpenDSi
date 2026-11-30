# OpenDSi "magic" plan (2026-11-30): every game at a steady 60 fps

Decision (user, 2026-11-30: "what is closer to magic ... GO WITH THAT"):
the goal is the player's experience: every GBA game and romhack at a steady
60 fps, correct behavior, no crashes. Cycle-exactness against the real
GBA's Game Pak prefetch buffer is invisible to the player and is the main
source of overhead (the early proof of concept translated Thumb at 4.3 DSi
cycles per GBA instruction; the exact model costs ~45). So:

- New branch `magic` (from `timing` HEAD). `timing` stays as the archive of
  the exact model; `main` stays at v70b until `magic` meets its merge rule.
- A simpler, deterministic timing model, the **fast model (FM)**. The Mac
  probe and the DSi use the same model, so every DSi result is still
  checked bit-for-bit against the Mac (new references, made once by a
  script).
- Then native-speed paths that the fast model makes possible.

Read PLAN_SPEED.md sections 2 (rules) and 3 (tools) first: they all still
apply, with one change: "exact" now means "equal to the Mac probe running
the same code (fast model)". The old reference CRCs are no longer valid on
`magic`; use the table made by `src/tools/makerefs.sh` (M0).

## Measured facts (do not repeat)

- DSi time split (release PC sampler, v70c): memory stubs 8-25 %,
  interpreter 11-32 %, I/O in C 5-12 %, dispatcher 4-11 %, events/timing
  6-11 %, the game's translated code only 10-20 %.
- Prefetch credit code alone: 7-13 % (XLNOTIME test).
- Interpreter time = mostly "after a break" re-entry. AW2: 511k refused
  resumes because the pc is ARM code in ROM (ARM-in-ROM is not translated:
  the exact prefetch model is per halfword in the interpreter, per unit in
  the translator). GS2: 463k refused because `t_nseq` was set.
- v73 (resume with t_nseq in RAM code): no gain. v72 (charge N-S): wrong
  (double charge after a ROM data access).

## The fast model (FM), exact definition

Same as today unless listed. All costs are in GBA cycles; the tables
`tn16/ts16/tn32/ts32/tns16` (gba_timing_update) stay as they are.

1. Opcode fetch (sequential): code in the Game Pak (0x08-0x0D) with
   prefetch enabled (WAITCNT bit 14, `g->pf_en`): **1 cycle per halfword**
   (Thumb 1, ARM 2). All other cases: `ts16` (Thumb) / `ts32` (ARM) of the
   code region, as today without prefetch. No N fetch after a data access
   or after a DMA: the `t_nseq` rule is removed (always S).
2. Branch / pc write refill: unchanged (`t_branch`: N + S of the target).
3. Data access: unchanged cost: N of the region for the first access, S for
   the next ones (LDM/STM), + internal cycles (loads +1). No side effects
   on any prefetch state.
4. No prefetch buffer: `pf_c`, `t_pf_run`, the credit cap and every credit
   update are gone (fields may stay in gba_t, unused).
5. MUL m cycles from the operand: unchanged. Events, IRQs, DMA timing,
   spin skips, budgets: unchanged.

Why this is safe for the games: wait states and N/S stay, so the game's
CPU pace stays close to a real GBA (the old 1-cycle model was ~2-3x too
fast). Rule 1 makes prefetch-enabled ROM code a bit faster than real
hardware (the buffer is always ready): heavy scenes lag less than on a
GBA, never more. Everything stays deterministic.

## Phases (in order; one at a time; measure each on the DSi)

### M0. References for the fast model (Mac only)
- `src/tools/makerefs.sh`: runs `src/tools/gbaprobe/gbaprobe` for every
  test (game, frames, keys as used by dsibench.sh, frbench.sh,
  emu_games.sh defaults, the melonDS crash-check set, stress and sw0-sw7
  (600), lines, timing ROMs) and writes `src/tools/refs.txt` (one line per
  test: id frames crc). Use the ROM paths on the Mac (TEST_ROMS/...,
  emu/sd/roms/gba/..., src/tools/stressrom/*.gba). Keys: convert DSi key
  scripts with keys2host.py.
- Change dsibench.sh, frbench.sh (its reference argument), lzbench callers
  and emu_games.sh default refs to read refs.txt (by id), so a model change
  needs only `makerefs.sh` again.
- First run on the unchanged code (exact model): every CRC must equal the
  current references (this proves the script). Commit.

### M1. The fast model in the core and the translator
Branch `magic`. Implement FM in:
- `src/gbacore/gba_timing.h`: t_fetch, t_fetch16_inl (rule 1, no t_nseq,
  no pf_c), t_data (no pf_c/t_nseq side effects), t_pf_run (no-op),
  t_icyc (no credit), t_branch (cost unchanged).
- `src/gbacore/gba_cpu.c`, `gba_mem.c`: every other use of t_nseq / pf_c
  (DMA end sets t_nseq: remove; jit_resume's t_nseq refusal disappears).
- `src/arm9/source/xlate.c`: the translator must charge exactly the same:
  T_SM1 = fetch cost - 1 per instruction (prefetch Game Pak code: 0 for
  Thumb, 1 for ARM; else ts - 1); T_ROMNP / T_NX (N after data) removed;
  tseg/T_K/T_CZERO credit code removed (no emitted credit code);
  stub_time / emit_fe / rstub / xl_io: no pf_c updates (prefetch and
  no-prefetch stub variants become equal: keep the arrays, emit the same);
  rec_w/budget bounds updated to the new costs (T_RMAX, T_DW).
- ARM code in ROM: allow translation also with prefetch on (it was refused
  only because of the per-halfword prefetch model). Check classify/scan and
  `jit_resume` (`!thumb && region not RAM` refusal) and the inner-loop ARM
  hook (`((npc >> 24) - 2) <= 1`): extend them to Game Pak ARM code.
- Rebuild the Mac probe, `makerefs.sh`, commit the new refs.txt.
Tests: Mac probe on all refs (new CRCs, no stop/hang: compare the
`stop=` and frame counts with the old model); melonDS crash check (new
refs); DSi `dsibench.sh <v> <nds> core slow fast` (all EXACT vs the new
refs). Also look at 2-3 screenshots per slow game (DEV SHOTS) to see the
games behave normally.
Expected: +15-30 % on AW2/FE/GS2 (no credit code, ARM-in-ROM native,
fewer refused resumes).

### M2. GBA RAM at native addresses, MPU-guarded native loads
Design first (write it into this file, ask the planner before coding):
- GBA IWRAM at host 0x03000000 (the DSi 32 KB shared WRAM mapped to the
  ARM9) and GBA EWRAM at host 0x02000000 (our ARM9 program and heap moved
  above 0x02040000: linker script / NDS header), so a translated load or
  store with a guessed RAM region is one host instruction.
- Wrong guesses: MPU regions make GBA-only addresses that are not RAM trap
  (data abort) in the mode the translated code runs in; the abort handler
  emulates the access, fixes the cycle count, and resumes. Measure the trap
  cost first (microbenchmark).
- Stores into translated RAM code (SMC): keep a cheap inline page mark for
  stores, or another exact detection; loads need none.
Expected: memory stubs 8-25 % -> ~2 %.

### M3. Direct video memory
GBA palette and OAM writes go straight to DS engine A palette/OAM (same
layout), VRAM bank by bank; remove the per-frame staging where possible.

### M4. Leftovers by the time split
First: a KEYINPUT fast path in odsi_xl_io (AW2: 5.04 M of its 5.6 M native
I/O calls per 3600 frames are KEYINPUT loads; see PLAN_SPEED W3 for the
exact design). Then the other I/O fast paths (W3), dispatcher links (W5),
events (W7), the Golden Sun ROM range loads (W6), the interpreter re-entry
("not hot").

## Merge rule for `magic`
Release build, all tests EXACT vs the fast-model refs.txt, Lazarus >= 60
fps average, and no game in the slow set slower than on v70c. Then `main`
fast-forwards to `magic`.
