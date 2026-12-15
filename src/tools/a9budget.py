#!/usr/bin/env python3
"""Estimate the 59-game median under assumed frame cost reductions.

Run after the matching fastbench and a9ab tests, e.g.
    python3 -B src/tools/a9budget.py a_astra23
The four columns partition simulator cost. Scenarios scale frame time for
each individual game before sorting. The projections are sensitivity tests,
not predicted results for any implementation.
"""
import argparse
from pathlib import Path
import re
from statistics import mean, median
from a9verify import ROOT, verify, require


def shares(path, cost):
    log = path.read_text(errors="replace")
    matches = re.findall(r"^A9SIM_RFILL (other|arena|tier|itcm) ins=(\d+) imain=(\d+) "
                         r"inw=(\d+) dmain=(\d+) dnw=(\d+)$", log, re.M)
    require(len(matches) == 4 and len({row[0] for row in matches}) == 4,
            f"Missing or duplicate region in {path}")
    jit_ins = jit_fill = total_fill = 0
    for region, *values in matches:
        ins, imain, inw, dmain, dnw = map(int, values)
        fill = 50 * imain + 25 * inw + 80 * dmain + 25 * dnw
        total_fill += fill
        if region in ("arena", "tier"):
            jit_ins += ins
            jit_fill += fill
    instructions = int(re.search(r"^A9SIM_PROBE runs=1 instructions=(\d+) ", log, re.M)[1])
    require(instructions + total_fill == cost and jit_ins <= instructions,
            f"Inconsistent cost in {path}")
    # Remaining instructions include HLE, ITCM stubs and dispatcher work.
    return tuple(v / cost for v in (jit_ins, jit_fill, instructions - jit_ins, total_fill - jit_fill))


def projected(games, cuts):
    require(len(cuts) == 4 and all(0 <= c <= 1 for c in cuts), "Invalid cost fraction")
    for _, fps, mix in games:
        saved = sum(c * share for c, share in zip(cuts, mix))
        yield fps / (1 - saved) if saved < 1 else float("inf")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("label", help="matched DSi and simulator build")
    parser.add_argument("--sim", help="different simulator label for the same build")
    parser.add_argument("--cuts", type=float, nargs=4, metavar=("JI", "JF", "OI", "OF"),
                        help="assumed fractional reductions in generated instructions, "
                             "their fills, other instructions and their fills")
    parser.add_argument("--games", action="store_true")
    args = parser.parse_args()
    sim = args.sim or args.label
    data = verify(ROOT, args.label, sim)
    games = []
    for i, (name, (_, fps, cost)) in enumerate(data.items()):
        mix = shares(ROOT / "ab" / sim / "w" / f"r{i:03d}" / "sim.txt", cost)
        games.append((name, fps, mix))
    games.sort(key=lambda g: g[1], reverse=True)
    print("Share of estimated time (%)      JIT ins  JIT fills  other ins  other fills")
    for label, subset in [("All 59", games), ("Ranks 18 to 42", games[17:42]),
                          ("Median game", games[29:30])]:
        print(f"{label:30}", *(f"{100*mean(col):9.2f}" for col in zip(*(g[2] for g in subset))))
    scenarios = [
        ("Measured", (0, 0, 0, 0)),
        ("Half generated instructions", (.5, 0, 0, 0)),
        ("Half generated costs incl. fills", (.5, .5, 0, 0)),
        ("Half all fill costs", (0, .5, 0, .5)),
        ("Half generated + 20% other", (.5, .5, .2, .2)),
        ("Zero generated costs incl. fills", (1, 1, 0, 0)),
    ]
    if args.cuts:
        scenarios.append(("Custom", args.cuts))
    print("Sensitivity test                    median FPS  games >=60")
    for label, cuts in scenarios:
        trial = list(projected(games, cuts))
        print(f"{label:36} {median(trial):9.2f} {sum(v >= 60 for v in trial):11}")
    if args.games:
        print("Rank  FPS  needed %   JIT ins  JIT fills  other ins  other fills  game")
        for i, (name, fps, mix) in enumerate(games, 1):
            print(f"{i:4} {fps:5.1f} {max(0, 100*(1-fps/60)):8.2f}",
                  *(f"{v*100:10.2f}" for v in mix), Path(name).stem)


if __name__ == "__main__":
    main()
