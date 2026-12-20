# OpenDSi knowledge base: goals, decisions, rules, proven facts, open questions

The master list for context resets. Status words: **PROVEN** (measured or
from a primary source, evidence given), **REJECTED** (tried, measured, no
gain; do not retry without new evidence), **OPEN** (question with a test).
New entries: append with the next ID; never reuse an ID. Results database:
`python3 src/tools/resdb.py summary` (findings table = the history of A/B
results; this file holds the durable conclusions).

## 1. Goals and owner decisions

| ID | Date | Decision (owner) |
|---|---|---|
| D1 | 2026-11-25 | No approximate fast mode unless everything else fails. Final goal: **stable 60 fps in exact mode**. |
| D2 | 2026-12-08 | Keep the deterministic timing model (M1/M3). Main metric: **number of the 59 library ROMs at 60 fps**. **No per-title rules, ever.** |
| D3 | 2026-12-11 | Fast mode (CPU throttle) added on request (v147+). |
| D4 | 2026-12-12 | "Fast mode sounds like an excuse": target is **exact mode at 60**. Drive by facts and data; if unknown, **test** it. Do not ask for plan approval. |
| D5 | earlier | No ultrareviews (out of reviews). SSID in commit history is fine (no history rewrite). |
| D6 | earlier | LICENSE, tags and GitHub releases need the owner's OK. |

## 2. Standing rules

| ID | Rule |
|---|---|
| R1 | Clean-room: GBATEK + ARM manuals only. No code from GBARunner2/3, TWiLight, nds-bootstrap, hiyaCFW, mGBA, other emulators. |
| R2 | Never `rm` (use python `os.remove`/`shutil`). Never close RustDesk (only `pkill -x melonDS`). |
| R3 | Wi-Fi SSID/password only on the SD and in gitignored `secrets/`; scan the diff against `secrets/*` before each commit. No personal data in external requests. |
| R4 | Never commit `DSI_HARWARE_DUMPS/`, `emu/`, `TEST_ROMS/`, `GBA_NDS_ROMS_FOR_TESTING/`, `src/tools/psgtest/psgtest`, dumps, ROMs. `device_logs/` is gitignored. |
| R5 | DSi: ping first (`opendsi.py --wait 400 ping`); one job at a time (`device_logs/dsi.lock`); never stop a push midway; if the DSi drops, **stop and tell the owner**. |
| R6 | New emitted code goes to the DSi only after the a9sim gate (`a9games.sh`). Do not edit a running bash script. |
| R7 | Branch `dev` = work; `main` = only DSi-verified full-run builds (`git push origin HEAD:main`). Commit trailer: Co-Authored-By + Claude-Session lines. |
| R8 | Report in ASD-STE100, tables first. Autopilot: choose the best option and go on. Keep the DSi busy. Bench windows must be real gameplay. |
| R9 | Every 3 runs: data gaps, sanity check, resdb update (certain results only), native-rate check. Shout **BREAKTHROUGH!** when found. |
| R10 | Test policy: DSi first; melonDS only for crash-risk changes. |

## 3. Proven facts

### 3.1 Hardware (details and sources: docs/HARDWARE.md)

| ID | Fact | Evidence |
|---|---|---|
| F1 | DSi ARM9 = 134.056 MHz; 2,240,770 cycles per DS frame; **7.98 ARM9 cycles per GBA cycle** | GBATEK DSi SCFG, DS LCD; arithmetic |
| F2 | D-cache 4 KB, I-cache 8 KB, 4-way, 32-byte lines, allocate on read miss only; write buffer 16 entries; a D fill drains the write buffer first | GBATEK DS Technical Data; ARM DDI 0155A 3.x, 6.5 |
| F3 | Main-RAM D-miss = 23 bus cycles = 92 ARM9 cycles (GBATEK) = **93.0 measured** | GBATEK DS Memory Timings; BENCH3 (TEST_LOG §1d) |
| F4 | NWRAM: cached line fill 40.3 cycles; uncached load 20.1; code from cached NWRAM 4.37 cycles/instr vs main RAM 9.78 (I-misses) | BENCH3 v10_dev |
| F5 | ARM9E-S: B/BL/BX = 3 cycles; LDR load-use interlock +1, LDRB/LDRH +2; MUL 2 (+1); MSR (non-flag) 3 | ARM DDI 0165B Table 8-2 |
| F6 | CP15 c1 = 0005307d in our runs: MPU, D-cache, I-cache, DTCM, ITCM on; **bit 14 = 0: pseudo-random replacement** | BENCH2 log (`device_logs/`), ARM DDI 0155A |
| F7 | MPU region 6 = main RAM 16 MB, write-back; no free MPU region | BENCH2 (TEST_LOG §1c) |

### 3.2 Measurement and method facts

| ID | Fact | Evidence |
|---|---|---|
| F10 | DSi exact runs are deterministic: identical-run noise per ROM median 0.34 %, mean 0.23 % | fastcmp.py (TEST_LOG v144) |
| F11 | Code/data layout moves per-ROM fps by up to +-7 % between builds | v148m heap +7 %, v149c ITCM overflow -6 % (resdb #31) |
| F12 | Instruction count alone mispredicts DSi speed (cache fills matter) | v149i: a9sim instructions -5 %, DSi +-0 (resdb #40) |
| F13 | a9sim `est` tracks DSi A/B deltas: rms 0.51 (fit), 1.07-1.62 pts out of sample | resdb #42, #44 |
| F14 | **a9sim est per guest instruction vs DSi cycles per guest instruction: r = 0.99 over 58 ROMs**; DSi/est = 1.62 mean (1.48-1.92) | docs/DATA.md C (2026-12-12, A9SIM_WINDOW=120) |

### 3.3 Where the DSi time goes (exact mode, v149n, 58 ROMs; docs/DATA.md)

| ID | Fact | Evidence |
|---|---|---|
| F20 | DSi cost now: **80 ARM9 cycles per executed guest instruction (median)**; needed for 60: 43 (median), 18.8 (heaviest) | DATA.md A |
| F21 | With the cost / 2 -> 31 ROMs at 60; / 3 -> 50; / 4 -> 56 | DATA.md A |
| F22 | Guest work per frame: 13.8k-119k executed guest instructions (median 51.8k); fps correlates with it (r = -0.70); 33 of 58 ROMs also skip spin-loop passes (median 7k, max 87k skipped instructions per frame) | docs/data/demand.tsv |
| F23 | DSi PC time: translated code 33 %, memory stubs 11 %, interpreter 10.7 %, dispatcher 9.2 %, events/timing/DMA 8.9 %, other C 9.7 %, I/O 4.9 %, translate 4.3 %, video 3 % | profagg v149n_ex |
| F24 | a9sim: **30 ARM9 instructions per guest instruction** (58 % of est); D-fill main 18 %, NWRAM fills 15 %, I-fill main 10 % | DATA.md C |
| F25 | Translated code itself is ~1/5 of the executed ARM9 instructions (5.9 of 30.3 per guest instruction); **the runtime around it (dispatch, interpreter loop, events, stubs, I/O) executes ~4/5**. Translated code costs mostly cache fills (12.9 of 18.8 est/GI) | DATA.md F2 (window -prof vs -profc, 58 ROMs, 2026-12-12) |
| F26 | Main-RAM D-fills: emulator static data 38 %, GBA IWRAM 14 %, emulator heap 9 %, GBA EWRAM 7.5 %, ROM 3.6 %, VRAM 3.1 % (24 % in small pages) | DATA.md D |
| F27 | Hot small globals in main RAM miss the D-cache: e.g. `jita_stats` 1.9 %, `jita_m4a_on` 1.9 %, `gba_dbg_breaks` 1.1 %, `tier_base` 1.0 % of all D-fills | DATA.md D |
| F28 | Main-RAM I-fills: translated arena >= 50 %, static C code 19 % | DATA.md E |
| F29 | Interpreted guest instructions are few (median ~1.3k per frame) but the interpreter phase is ~15 % of the time: the cost is per entry, not per instruction | v145 IPROF (TEST_LOG), DATA.md B |
| F30 | Native code is entered **206 times per frame (median)** and runs **266 guest instructions per entry**. Chains end because: an event is due (budget) **39 %**, code left the translatable region 27 %, no translation yet 18 %, the first instruction was refused (n0) 17 %, CPSR change 0 % | DATA.md H (DEV a9lib, window) |
| F31 | In the measured windows no blocks are evicted (evicted/frame = 0 in 56 of 58 ROMs, 1 in Driver 2 and Doom 2). New blocks 0-7 per frame, tier moves 0-3 per frame. **Every tier move calls `slots_evict`, which scans all 768 dynamic-exit entries and all link slots** (`nslots`, up to 8192): `slots_evict` = 1.8 % of est; `slot_list` + `slot_tgt` = 3.5 % of all main-RAM D-fills | DATA.md F, D, H; xlate.c `tier_move` |
| F32 | Ceiling (model): with the runtime cost at 0 and translated code as now, **42 of 58** ROMs reach 60; with the translated-code fills also halved, 55. **Both lines (runtime and translated-code fills) are necessary** | DATA.md I |
| F33 | The DSi/est spread (1.48-1.92) does not correlate with any profile category (abs(r) <= 0.37): the missing DSi cost is not explained by one area | correlation over 58 ROMs (2026-12-12) |
| F34 | fps vs guest instructions per frame r = -0.70, fps vs HC/I r = -0.21: slow ROMs are slow mainly because the game does more work; the emulator's cost per guest instruction is similar for all ROMs (median 80) | DATA.md A |
| F35 | The a9sim cache model replaces lines round-robin; the DSi runs pseudo-random (F6) | a9sim.c `dc_rr`/`ic_rr`; METHODS W11 |
| F36 | **Round-robin cache replacement is faster on the DSi**: +0.48 % mean, median +0.34 %, 37 ROMs up / 17 equal / 5 down (min -0.4 %), Crash 2 +7.3 %, Doom 2 +3.7 %; c1 read back 0005707d. Round-robin also matches the a9sim model (F35) | resdb rr0_v149o / rr1_v149o (2026-12-13); reverse-order repeat rr1b: +0.38 % vs rr0, -0.10 % vs rr1 (repeats) |
| F37 | **`gba_core` must be 256-byte aligned**: the emitter turns written-page marks on only if `g & 0xFF == 0` and EWRAM is 256-aligned (xlate.c `rm_ok`). A 1-byte DTCM variable linked before `gba_core` (0x02FF4008) turned marks off: a9sim est +12.8 % mean, 1943 +99 %, still 59/59 EXACT. Fix: `gba_core` in its own section, first in `.sbss`, aligned(256); `XL_RMOFF` in TRAP.LOG if marks are off | a9lib v150a draft vs v149n (`a9cmp.py`), 2026-12-13 |
| F38 | **No interpreted gap after a budget exit.** `xl_due -> loop_sync -> gba_sync` sets `brk` every time (gba_mem.c gba_sync); the inner loops end on `brk` (`while (!g->brk && --left)`), and the outer loop calls `jit_resume` at once (gba_cpu.c). So PLAN P2.0 (re-enter after the event point) is already in place; Q12 answer: 0 GI except when `jit_resume` declines (pipe_n, Thumb BL second half, `xl_want` false). The cost after a budget exit is the outer-loop pass (IRQ check, `gba_fold`, `jit_resume`): part of P2.1/P2.2 | code read 2026-12-14 |
| F39 | **The tier thrashes when the hot code does not fit.** FIFO tier ring at TIERHITS 16 (448 KB): moves 24.9 k -> 92.5 k, est +13 %; the old full reset hid it with its 30 s throttle. Size the threshold to the tier: 640 KB allows 32 (est -2.1 %), not 16 | a9lib v150e/f 2026-12-13 |
| F40 | **WRAM-A slots 1-3 are free for the ARM9.** ARM7 code uses slot 0 only (.twl + .twl_bss end 0x03009108). MBK9 (ARM7 R/W) protected slots 0-3 (melonDS 0000000f); the ARM7 clears bits 1-3, the ARM9 maps the slots at 0x03780000: tier 640 KB | melonDS v150f; DSi pending |
| F41 | **A batch-run outlier can be a run effect.** v150c TMKEEP 2: 3 Games -10.6 %, Supercampeones -6.9 % in the full run; 4-ROM repeat k1/k2/k1/k2: equal within 0.2 fps. Re-test a big single-ROM change alone before blaming the change | DSi loser4 2026-12-13 |

### 3.4 Proven causes and fixes (history)

| ID | Fact | Evidence |
|---|---|---|
| F40 | JIT proof of concept: 4.3 ARM9 cycles per guest instruction (interpreter 160) | TEST_LOG §1c (0.3.24) |
| F41 | Cross-state link crash (v146d-v148u) = `offsetof(gba_t, brk)` 0x16AC > 12-bit immediate; fix: g+4096 base | resdb #45, v149n |
| F42 | IE/IF/IME stores direct in native I/O: +11 % on IRQ games (v148w); emitted path +7 % (v149e); IRQ fast path in ITCM +6.2 % (v149k) | resdb #18, #33, #41 |
| F43 | Fast-mode runaway root cause: stall inside a sync from native I/O (v149a) | resdb #29 |
| F44 | Cross-state links on: Star Wars +15 %, JP3 / 3 Games / DBZ -2..-3 %; release keeps links off | TEST_LOG v149n |

### 3.5 Rejected (do not retry without new evidence)

| ID | Idea | Result |
|---|---|---|
| X1 | GBA RAM pool cache-set offsets | no effect < 0.6 % (resdb #4) |
| X2 | ROM cache slot count 160-192 | no effect (resdb #6) |
| X3 | IRQ-return fast path after native handlers | 0 (resdb #36) |
| X4 | IRQ stub fast path from NWRAM | 0: NWRAM I-fills ate the gain (resdb #40) |
| X5 | spin_check period reuse | inexact first, then slower (resdb #43) |
| X6 | Frame lock with debt (v146a) | +0.09 %, layout loss -0.8 %; reverted |

## 4. Open questions (each with the test that answers it)

Full list with work items: docs/PLAN_EXACT60.md sections 3-4.

| ID | Question | Test | State |
|---|---|---|---|
| Q1 / H1 | Does round-robin cache replacement change DSi speed? | same-binary A/B `CACHERR 0/1`, 59 ROMs | **answered: F36** (+0.48 %); reverse-order repeat queued |
| Q2 | Native entries per frame and why chains end | DEV a9lib | **answered: F30** |
| Q3 | Cost of one C round trip | a9sim profile / entries | answered: DATA.md H |
| Q4 | Translated code: instructions vs. fills | -prof vs -profc window | **answered: F25** |
| Q5 | Which static data misses at 32-byte resolution | A9SIM_PAGES line mode | open |
| Q6 | Why do links slow JP3 / 3 Games / DBZ (F44) | a9sim -profc, link build vs release | open |
| Q7 | Gain of D-cache lockdown for hot data (H2) | DEV knob, same binary | open |
| Q8 | ARM7 idle time (H6) | ARM7 idle counter in BOOT.LOG | open |
| Q9 | Why translation runs in a warm window | evicted/frame, tier moves | **answered: F31** (tier moves, not evictions) |
| Q10 | Absolute DSi cycle model (the missing 62 %) | a9sim branches + interlocks, refit | open |
| Q11 | Translated-code fills: I or D, which data | A9SIM_RFILL + A9SIM_PAGE t | run 2026-12-12 |
