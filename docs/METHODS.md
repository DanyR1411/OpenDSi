# Testing method, measurement method and tools: review (2026-12-12)

Purpose: what we trust, why, where it is weak, and the fix for each weak point.

## 1. The test chain (what each step proves)

| Step | Tool | Time | Proves | Does not prove |
|---|---|---|---|---|
| 1. Build | `source env.sh; cd src; make` (`DEV=1`, `XDEF=-D...`) | 1 min | compiles | - |
| 2. Gate | `src/tools/a9games.sh <elf>` (a9sim: real arm9.elf on the Mac) | 20-45 s | FireRed + Lazarus state = Mac reference; no cache hazard | speed |
| 3. Library exact | `src/tools/a9lib.sh <elf>` | 3-4 min | 59/59 EXACT, no crash, no hazard; `est` per ROM | DSi speed (est is a model) |
| 4. Crash-risk check | melonDS (`emu_games.sh`) | 15+ min | runs in a second emulator | DSi timing |
| 5. DSi speed | `src/tools/fastbench.sh <label> <nds>` | ~20 min per pass | real fps on 59 ROMs, real gameplay windows, state = Mac | small effects across builds (layout noise) |
| 6. Record | `resdb.py run` (certain results only) | - | history, trend, targets | - |

Strengths (keep):
- **Bit-exact reference.** Every DSi run ends with a state CRC equal to the Mac
  core's. A speed change that breaks timing is caught at once.
- **Same-binary A/B.** Autorun knobs (`EXTRA="KNOB;..."`) switch a feature at run
  time; both sides have the same code layout.
- **Deterministic DSi.** Repeat runs of one build give the same fps to ~0.1
  (TEST_LOG §1d); a single full-run drop needs one repeat (Tang Tang v148y).
- **Real gameplay windows** with per-game keys (`playkeys.tsv`, v144j) and a
  measured picture rate (`picrate.py`).

## 2. Weak points found (evidence) and fixes

| ID | Weak point | Evidence | Fix | State |
|---|---|---|---|---|
| W1 | **Layout noise** between builds: +-3 %/game, up to +7 % | v148m: a 96 KB malloc changed exact by +7 %; v149c: ITCM overflow -6 % | same-binary knobs for every A/B; pin hot code/data addresses (plan P0.3); always grep `WARN` and `__itcm_end` | partly |
| W2 | a9sim counted the whole probe call (setup, 120 warm-up frames, end CRC); the DSi counts frames 120-420 only | a9lib.sh doc; translator share inflated | `A9SIM_WINDOW=120` (a9sim, 2026-12-12) | **fixed**; the end-of-run CRC (`odsi_crc32`) is still inside: subtract it |
| W3 | `est` is a relative model (fit on A/B deltas); absolute DSi time / est = ~1.4 and varies by game | `docs/DATA.md` C | add branch count (3 cycles each, [TRM9E]) and load-use interlocks to a9sim; re-fit on all DSi runs | open (plan P0.2) |
| W4 | Raw 12-bit immediates (`E(... \| OFF_X)`) not checked mechanically | v149n link crash: `brk` offset 0x16AC > 4095; 8+ DSi runs before the root cause | `ldr_g/str_g` check (DEV), static assert for `brk`; add a script that checks every `OFF_` use | **fixed** 2026-12-13: `src/tools/offchk.py` (95 uses, _Static_assert with the cross compiler; mutation test catches the v146d bug) runs first in `a9games.sh` |
| W5 | No guest-side demand per game: fps alone mixes "game does more" with "we are slower" | new `docs/data/demand.tsv` | `demand.py`; HC/I (ARM9 cycles per guest instruction) per ROM in every report | **fixed** 2026-12-12 |
| W6 | Mean fps is a weak goal metric (fast games pull it up; a 30->35 gain counts like 90->95) | - | report: ROMs at 60 (main metric, owner decision 2026-12-08) + **total gap** = sum over ROMs of max(0, HC/I / need - 1) + median HC/I | **adopted** in DATA.md |
| W7 | Hot-data misses were unmeasured ("idea: not possible; use A/B", TEST_LOG v148) | - | `A9SIM_PAGES=1`: D/I fills per 4 KB page and per static symbol | **fixed** 2026-12-12 |
| W8 | Hardware facts spread over TEST_LOG; no single cited reference | - | `docs/HARDWARE.md` with source tags | **fixed** |
| W9 | Knowledge spread over HANDOFF/TEST_LOG/PLAN_* (4,000+ lines); lost on context reset | - | `docs/KNOWLEDGE.md` (fact IDs, status, evidence) + resdb findings | **fixed** |
| W10 | A hypothesis is sometimes built before the measurement (e.g. v149i: fewer instructions, no DSi gain: NWRAM I-fills) | resdb finding v149i | rule: every change starts from a measured cost (DATA.md row or a9sim profile) and a predicted gain; the DSi decides | rule |
| W11 | a9sim cache model replaces lines round-robin; the DSi runs pseudo-random replacement (CP15 c1 bit 14 = 0, F6) | a9sim.c `dc_rr`/`ic_rr`; BENCH2 c1 = 0005307d | H1 A/B on the DSi (`CACHERR 0/1`, same binary) decides: if the policies differ on the DSi, add a random mode to a9sim or switch the DSi to round-robin | A/B done (F36): round-robin is faster; make it the boot default -> the DSi then matches the model |
| W12 | a9sim put the NWRAM tier start at a fixed 0x0370F3A8; the real tier starts at `__nwram_end` rounded up to 4 KB (0x03710000 in v149n) | `xlate.c` tier setup; nm v149o: `dma_disp` + 6 veneers in 0x0370F3A8-0x0370FC08 | tier start from the ELF symbol (a9sim, 2026-12-12); profiles before this date count `dma_disp` and the veneers as translated tier | **fixed** |
| W13 | No split of the translated-code cost into instruction fills and data fills | - | `A9SIM_RFILL` (fills by region of the executing code x fill type) + `A9SIM_PAGE t` (D-fill pages caused by translated code) | **fixed** 2026-12-12 |

## 3. Measurement rules (from the evidence above)

1. **One question, one measurement.** Write the expected result before the run.
2. **Same binary for A/B** whenever the change can be a runtime knob.
3. **Cross-build comparisons** only for effects > 3 % per game, or with
   `est` from a9sim as the screen (est tracks the DSi with rms ~1-1.6 pts).
4. **Exactness first**: a9games gate before any DSi run; a9lib before a full run.
5. **Every 3 runs**: data gaps, sanity check, resdb update, native-rate check.
6. **Record only certain results** in resdb (full runs, confirmed A/B).
7. **Facts need a source** (HARDWARE.md tags) or a measurement (KNOWLEDGE.md F-IDs).

## 4. Tool index (src/tools)

Core loop (used every day):

| Tool | Job |
|---|---|
| `a9sim/` + `a9games.sh` + `a9lib.sh` | Mac runs of the real arm9.elf: gate, library exactness, est, profiles (`-prof`, `-profc`, `-count`, `-peek`), `A9SIM_WINDOW` (count from the n-th frame), `A9SIM_PAGES` (fill pages, D-fill symbols, translated-code D pages), `A9SIM_PROFN` (profile lines), `A9SIM_RFILL` lines (always: fills by code region) |
| `gbaprobe/` | Mac reference core: states, CRCs, IOHIST, PICRATE, TRACE, SNAP |
| `fastbench.sh` | DSi 59-ROM bench (savestates from the Mac, BATCH1 in one boot) |
| `opendsi.py` | Wi-Fi link: ping, push, pull, reboot, autorun |
| `resdb.py` | results DB: runs, ROM rows, profiles, findings, native rates |
| `profagg.py` | DSi PC-sampler profile -> categories and symbols |
| `demand.py` (new) | guest instructions per frame in the bench window |
| `correlate.py` (new) | DATA.md tables: demand x DSi x a9sim |
| `a9cmp.py` (new) | two a9lib runs: est change per ROM and per part (instructions, I-fill, NWRAM, D-fill); the Mac screen before the DSi |
| `playkeys.py/.tsv`, `playstatus.tsv`, `picrate.py`, `playcheck.py` | gameplay windows and their checks |

Occasional: `abcmp.py`, `abrepeat.sh`, `modecmp.py`, `fastcmp.py`,
`layoutcheck.py`, `hotlayout.py`, `iprofagg.py`, `pcmap.py`, `stubprof.py`,
`libbatch.sh`, `libreport.py`, `libtriage.py`, `compatlist.py`, `emu_*.sh`
(melonDS), `makerefs.sh`/`refs.sh`, `savetest.sh`, `xlasm`, `xlbench`,
`xlreplay.py`, `varsweep.sh`, `keyexplore.py`, `playsearch.py`, `playfilm.py`,
`shotsheet.py`, `mkdist.py`.

Old or single-use (no change since 2026-11-27; keep, do not extend):
`lzbench.sh`, `frbench.sh`, `dsibench.sh`, `ab_series.sh`, `pending_dsi.sh`,
`device_session.sh`, `after_install.sh`, `mhrun.sh`, `mh2run.sh`,
`fake_dsi.py`, `sd_clean.py`, `sd_migrate.py`, `keys2host.py`, `pcscat.py`,
`emu_gdb.sh`, `psgtest`, `stressrom`, `timingrom`.
