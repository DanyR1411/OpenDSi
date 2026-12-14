#!/usr/bin/env python3
"""Verify a 59-game DSi run and compare measured and predicted FPS changes.

Run from the project root. Supply labels from fastbench.sh and a9ab.sh.
Example: python3 src/tools/a9verify.py astra15 a_round3b
Use --sim A B when the simulator labels differ from the hardware labels.
"""
import argparse
import math
from pathlib import Path
import re
import statistics as st

ROOT = Path(__file__).resolve().parents[2] / "device_logs"
COUNT = 59


def require(test, message):
    if not test:
        raise ValueError(message)


def rows(path):
    return [s.split("\t") for s in path.read_text().splitlines() if s]


def result(row, name, idx, end, crc):
    require(len(row) >= 12 and row[0] == str(idx) and Path(row[8]).name == name,
            f"Wrong row or game for index {idx} ({name})")
    require(row[11] == "0" and row[5] == "frame_limit" and row[2] == end,
            f"Wrong mode or frame limit for {name}")
    require(row[1] == crc and re.fullmatch("[0-9a-f]{8}", crc),
            f"Wrong reference CRC for {name}")
    return int(row[3]) / 10


def verify(root, device, sim):
    states = root / "states/play"
    jobs = rows(states / f"list_{device}.txt")
    table = rows(root / f"fast/{device}.tsv")
    folder = root / "ab" / sim
    work = rows(folder / "work.tsv")
    require(len(jobs) == len(table) == len(work) == COUNT,
            f"{device} and {sim} must each have {COUNT} games")
    data = {}
    for idx, (job, row, cost) in enumerate(zip(jobs, table, work)):
        game, save, end, keys, start = job
        name = Path(game).name
        require(name not in data and cost[0] == name, f"Duplicate or incorrect game {name}")
        require(int(end) - int(start) == 300, f"Wrong measurement window for {name}")
        token = re.fullmatch(r"/OpenDSi/states/p_([0-9a-f]{12})\.st", save)
        require(token, f"Wrong state name for {name}")
        crc = (states / (token[1] + ".ref")).read_text().strip()
        fps = result(row, name, idx, end, crc)
        require(fps > 0, f"Invalid DSi frame rate for {name}")
        run = folder / "w" / f"r{idx:03d}"
        require(rows(run / "OpenDSi/fast_list.txt") == [job], f"Different test input for {name}")
        batch = rows(run / "OpenDSi/logs/batch.tsv")
        require(len(batch) == 1, f"Expected one simulator result for {name}")
        result(batch[0], name, 0, end, crc)
        log = (run / "sim.txt").read_text(errors="replace")
        require(not re.search(r"^A9SIM_(FATAL|HAZARD)", log, re.M), f"Simulator error for {name}")
        require(re.findall(r"^A9SIM_WINDOW .*", log, re.M) ==
                ["A9SIM_WINDOW from=120 frames=300 set=1"], f"Wrong simulator window for {name}")
        match = re.findall(r"^A9SIM_PROBE runs=1 instructions=(\d+) .* est=(\d+)$", log, re.M)
        require(match == [tuple(cost[1:])] and len(cost) == 3 and int(cost[2]) > 0,
                f"Invalid work table for {name}")
        data[name] = (job, fps, int(cost[2]))
    return data


def compare(a, b):
    require(a.keys() == b.keys(), "Different game sets")
    changes = []
    for name in a:
        job, fps, cost = a[name]
        new_job, measured, new_cost = b[name]
        require(job == new_job, f"State, input or frame range changed for {name}")
        predicted = fps * cost / new_cost
        error = 100 * (predicted - measured) / fps
        changes.append((name, fps, measured, predicted, error))
    return changes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("device", nargs=2)
    parser.add_argument("--sim", nargs=2)
    parser.add_argument("--all", action="store_true", help="show all games")
    args = parser.parse_args()
    try:
        a, b = [verify(ROOT, d, s) for d, s in zip(args.device, args.sim or args.device)]
        changes = compare(a, b)
    except (OSError, ValueError, IndexError) as exc:
        parser.error(str(exc))
    print("Verified 59 games on both platforms for both builds")
    for pos, label in enumerate([*args.device, "predicted"], 1):
        v = [r[pos] for r in changes]
        print(f"{label} median={st.median(v):.2f} mean={st.mean(v):.2f} at_60={sum(x >= 60 for x in v)}")
    err = [r[4] for r in changes]
    print(f"FPS change error in percentage points   bias={st.mean(err):+.2f} "
          f"MAE={st.mean(map(abs, err)):.2f} RMS={math.sqrt(st.mean(x*x for x in err)):.2f}")
    print("     old measured predicted error_pp  game")
    for name, old, measured, pred, error in sorted(changes, key=lambda x: -abs(x[4]))[:None if args.all else 8]:
        print(f"{old:8.1f} {measured:8.1f} {pred:9.2f} {error:+8.2f}  {name}")


if __name__ == "__main__":
    main()
