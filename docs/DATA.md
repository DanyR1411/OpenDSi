# Where the time goes: data and insights (v149n, 2026-12-12)

All tables: `docs/data/correlations.md`. Generator:

```
python3 src/tools/correlate.py v149n_ex v149n_fast <a9lib -profc> <a9lib -prof> <a9lib DEV> > docs/data/correlations.md
```

| Source | What | Command |
|---|---|---|
| DSi exact run `v149n_ex` (resdb) | fps, phase times, PC regions (59 ROMs, gameplay window S+120..S+420) | `fastbench.sh` |
| DSi fast run `v149n_fast` | fps with the CPU throttle | `fastbench.sh` + `FAST ON` |
| `docs/data/demand.tsv` | executed guest instructions per frame (spin passes excluded) | `src/tools/demand.py` (Mac probe, same window) |
| a9sim release `-profc` | est, fills, cost per function, fill pages, fills per code region | `A9SIM_WINDOW=120 A9SIM_PAGES=1 A9SIM_PROFN=400 SIMARGS=-profc a9lib.sh device_logs/frozen/v149n_rel.elf` |
| a9sim release `-prof` | instructions per function | same with `SIMARGS=-prof` |
| a9sim DEV | translator entries, chain-end reasons, churn (GBA_XLRATES) | `a9lib.sh device_logs/frozen/v149n_dev.elf` |

Units: **GI** = one executed guest (GBA) instruction. **HC/I** = DSi ARM9 cycles
per GI. **est** = a9sim cost = ARM9 instructions + 50 x I-fill(main RAM) +
25 x fill(NWRAM) + 80 x D-fill(main RAM). N = 58 ROMs (the utility ROM is excluded).

---

## 1. Answers first

| # | Question | Answer (data) | Section |
|---|---|---|---|
| 1 | How far from 60 fps? | Median ROM: 80 HC/I now, 43 needed (1.9x). Heaviest: 4.3x. 3 of 58 at 60. Mean factor needed 2.08 | A |
| 2 | Why are some ROMs much slower than others? | They execute more guest instructions per frame (fps vs work r = -0.70). Cost per GI is similar for all ROMs (fps vs HC/I r = -0.21) | A |
| 3 | Does the cost model work? | est vs DSi cycles: r = 0.99 over 58 ROMs. DSi = 1.62 x est (1.48-1.92) | C |
| 4 | Where do the ARM9 instructions go? | 30.3 per GI. Translated code 5.5 (18 %). The runtime executes the rest: C loop 8.0, events 5.1, stubs 4.8, other 7 | F2 |
| 5 | Where does the translated code lose time? | 18.3 est/GI = 5.5 instructions + 12.8 fill cycles. Fills: 65 % instruction fills, 28 % main-RAM data, 7 % NWRAM data | F3 |
| 6 | How often do we leave native code? | 206 entries per frame (median), 266 GI per entry. Chain ends: event due 39 %, left translatable code 27 %, no block yet 18 %, first instruction refused 17 % | H |
| 7 | What does one return to C cost? | ~1,200 ARM9 instructions per entry (xlate_enter 429, get_block 210, run_thumb/run_arm 372, gba_run 192), median | H |
| 8 | Which data misses the D-cache? | Emulator static data 38 % (hot small globals and tables), GBA IWRAM 14 %, heap tables 9 %, EWRAM 7.5 % | D |
| 9 | Can a runtime cut alone reach the goal? | No. Runtime = 0 with translated code as now: 42 of 58. Translated fills also / 2: 56 of 58 | I |
| 10 | Is fast mode a speed-up of the emulator? | No. It removes GBA CPU work (median 2.26x fps) | G |

---

## 2. Demand vs. budget (section A)

- Budget: 2,240,770 ARM9 cycles per DS frame (134.056 MHz / 59.8261 Hz).
- Guest work: 13.8k-119k GI per frame, median 51.8k. 33 of 58 ROMs also skip
  spin-loop passes (not in GI).
- Need: HC/I <= 2,240,770 / (GI per frame). Median ROM 43.3; NFS Underground 2: 18.8.

| HC/I divided by | 1 | 1.25 | 1.5 | 2 | 2.5 | 3 | 4 |
|---|---|---|---|---|---|---|---|
| ROMs at 60 | 3 | 11 | 20 | 31 | 43 | 50 | 56 |

**Insight A1.** The goal is one number per ROM: HC/I. A uniform cut of 2x gives
31 ROMs; 3x gives 50. The heaviest ROMs (NFS x2, Super Monkey Ball, Doom 2,
Star Wars, 1942) need HC/I near 19-24.

## 3. The model (section C)

| per GI (mean) | ARM9 instructions | I-fill main | NWRAM fills | D-fill main | est |
|---|---|---|---|---|---|
| value | 30.2 | 5.3 | 7.7 | 9.1 | 52.1 |
| share | 58 % | 10 % | 15 % | 18 % | 100 % |

- corr(DSi HC/I, est/GI) = 0.99; with instructions alone 0.92.
- DSi/est = 1.62 mean. The spread (1.48-1.92) does not correlate with any cost
  category (abs(r) <= 0.37). The missing 62 % is not one area. Open: P0.2.

## 4. Cost by category and by code region (sections F, F2, F3)

| category | share of est | est/GI | instructions/GI | fill cycles/GI |
|---|---|---|---|---|
| translated code | 36.4 % | 18.3 | 5.5 | 12.8 |
| events/timing/DMA | 11.0 % | 6.0 | 5.1 | 0.9 |
| interpreter loop | 11.0 % | 6.0 | 4.7 | 1.3 |
| memory stubs (ITCM) | 10.4 % | 5.0 | 4.8 | 0.1 |
| dispatcher | 9.7 % | 5.3 | 3.3 | 2.0 |
| other C | 5.7 % | 3.1 | 1.6 | 1.5 |
| I/O + slow memory (C) | 5.3 % | 3.0 | 2.1 | 1.0 |
| translate (incl. `slots_evict`) | 4.7 % | 2.5 | 1.3 | 1.2 |
| video | 2.2 % | 1.1 | 0.7 | 0.4 |
| memcpy/memset/divide | 1.3 % | 0.7 | 0.3 | 0.4 |
| sound | 1.2 % | 0.6 | 0.4 | 0.3 |
| BIOS HLE / IRQ entry | 0.9 % | 0.5 | 0.4 | 0.1 |

| code region (where the instruction runs) | instructions/GI | I-fill main | I-fill NWRAM | D-fill main | D-fill NWRAM | est/GI | share |
|---|---|---|---|---|---|---|---|
| arena (translated, main RAM) | 1.7 | 4.1 | 0 | 1.7 | 0.1 | 7.6 | 14.3 % |
| tier (translated, NWRAM) | 3.8 | 0 | 4.2 | 1.9 | 0.8 | 10.7 | 20.0 % |
| ITCM (stubs + hot C) | 16.7 | 0 | 0 | 3.0 | 0.2 | 19.9 | 37.2 % |
| other C (main RAM + NWRAM) | 9.1 | 1.2 | 2.0 | 2.6 | 0.4 | 15.2 | 28.5 % |

Main-RAM D-fills caused by translated code: GBA IWRAM 31 %, arena literals and
heap tables 24 %, GBA EWRAM 20 %, emulator static data 13 %, ROM page cache 11 %.

**Insight F1.** The ITCM code executes 55 % of all ARM9 instructions (16.7 of
30.3 per GI). ITCM has no fill cost, so these are pure instruction counts:
the runtime's hot paths (dispatcher, interpreter loop, events, stubs) do too
much work per guest instruction.

**Insight F2.** Translated code is cheap in instructions (5.5 per GI) and
expensive in fills (12.8). Two thirds of its fill cost is instruction fills
(arena 4.1 + tier 4.2): the hot translated code does not fit the 8 KB I-cache.

**Insight F3.** `slots_evict` (1.8 %) and the `slot_list`/`slot_tgt` reads are
caused by tier moves (1-3 per frame), not by evictions (0 per frame).

## 5. Leaving native code (section H, DEV counters, window)

| median | value |
|---|---|
| native entries per frame | 206 |
| GI per entry | 266 |
| native runs per entry | 1.71 (1.04-14.5) |
| ARM9 instructions per entry in xlate_enter / get_block / run_thumb+run_arm / gba_run | 429 / 210 / 372 / 192 |
| xlate_enter instructions per native run | 257 |

| chain end reason | mean share | where it goes next (code) |
|---|---|---|
| budget: an event is due at a taken branch | 39 % | `xl_due` -> `loop_sync` (gba_cpu.c:1476), then the interpreter runs to the next taken branch, then `jit_arm` again |
| region: target outside translatable memory (BIOS, I/O, video RAM) | 27 % | interpreter / BIOS HLE; IRQ-heavy ROMs: ~200-230 per frame |
| noblock: no translated block yet | 18 % | interpreter |
| n0: the block refused its first instruction | 17 % | interpreter (memory/I/O access the native path declined) |
| CPSR change / declined | 0 % | - |

**Insight H1.** At 206 entries x ~1,200 instructions, the C loop runs ~250k
ARM9 instructions per frame (median), before fills: 11 % of a 60-fps frame
in instructions alone (41 % with fills and the 1.62 factor, a9sim estimate).

**Insight H2.** Chain-heavy ROMs pay per native run in C: Star Wars 943
instructions per run in xlate_enter and 4,342 per entry in get_block (8.4 runs
per entry, ARM dynamic exits). A native link costs a few instructions.

## 6. Data placement (sections D, E)

| main-RAM D-fill class | share | D-fills per 1000 GI |
|---|---|---|
| emulator static data (.bss/.data) | 37.9 % | 45.2 |
| pages below 0.1 % each | 24.3 % | 26.9 |
| GBA IWRAM | 14.2 % | 16.0 |
| emulator heap (arena literals, tables) | 8.8 % | 9.8 |
| GBA EWRAM | 7.5 % | 8.7 |
| GBA ROM page cache | 3.6 % | 3.8 |
| GBA VRAM copy | 3.1 % | 3.0 |

Top static symbols (share of all main-RAM D-fills): `dtab_a` 2.9 %, `thumb_tab`
2.7 %, `dtab` 2.6 %, `jita_stats` 1.9 %, `jita_m4a_on` 1.9 %, `slot_list` 1.9 %,
`rpgen` 1.7 %, `slot_tgt` 1.6 %, `atab` 1.2 %, `gba_dbg_breaks` 1.1 %,
`tier_base` 1.0 %, then `ln_log`, `gba_rdirty`, `dma_count_mask`, `xl_epoch`,
`jita_samp_w`, `rm_ok`, `gfields`, `started`, `tx_entry` (0.7-0.9 % each).

Main-RAM I-fills: translated arena 50 %, static C code 19 %, small pages 30 %.

**Insight D1.** Small hot variables (one word each) cost a full 92-cycle miss
each time the D-cache lost them. The top 20 symbols (7 tables, 13 small
variables) are 27.5 % of all main-RAM D-fills (tables 14.6 %, variables 12.9 %).

## 7. Ceiling projections (section I; model, per-ROM DSi/est kept)

| scenario | ROMs at 60 | median HC/I |
|---|---|---|
| now | 3 | 80.3 |
| runtime / 1.5 | 11 | 63.3 |
| runtime / 2 | 15 | 53.8 |
| runtime / 2 and translated fills / 2 | 25 | 44.7 |
| runtime / 4 and translated fills / 2 | 42 | 31.8 |
| runtime = 0, translated code as now | 42 | 29.2 |
| runtime = 0 and translated fills / 2 | 56 | 18.8 |

**Insight I1.** Two lines are necessary: the runtime (31 est/GI) and the fills
of the translated code (12.5 est/GI). Neither alone reaches 50+ ROMs.

## 8. Exact vs. fast (section G)

fast/exact fps ratio: median 2.26 (0.98-6.82). Fast mode lets the GBA CPU skip
work. It does not make the emulator faster. Owner decision D4: target exact.

## 9. Why the DSi can do it (facts, not hope)

| Fact | Value | Source |
|---|---|---|
| ARM9 cycles per GBA cycle | 7.98 | F1 |
| Translated code instruction cost now | 5.5 ARM9 instructions per GI | F2 table |
| Proof-of-concept hot loop | 4.3 ARM9 cycles per GI | F40 |
| Needed (median ROM / heaviest) | 43 / 18.8 cycles per GI | A |

The translated code without fills is ~5.5 x 1.62 = ~9 cycles per GI, below the
heaviest ROM's need (18.8). The gap is the runtime around it and the cache
fills, both measured above, both general (no per-title work).
