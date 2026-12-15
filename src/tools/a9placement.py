#!/usr/bin/env python3
"""Check the first and last ITCM placements in a9ab release logs.

Run from the project root, e.g. python3 src/tools/a9placement.py build build_old
A failed placement can still pass every state CRC and both sides of an A/B.
The simulator reports free bytes even when no helper fits. Use the actual
address range and the first GBA_STUBMAP (including the Thumb entry) too.
"""
import argparse
from collections import Counter
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2] / "device_logs" / "ab"
LIMIT = 0x01008000


def check_game(job):
    sim = (job / "sim.txt").read_text(errors="replace")
    matches = re.findall(r"^A9SIM_ITCM stubs ([\da-f]+)\.\.([\da-f]+) free=(\d+)$", sim, re.M)
    if len(matches) != 1:
        raise ValueError("missing or duplicate ITCM report")
    start, stop, free = matches[0]
    start, stop, free = int(start, 16), int(stop, 16), int(free)
    if not (0x01000000 <= start < stop <= LIMIT and free == LIMIT - stop):
        raise ValueError("empty or invalid final ITCM range")
    trap = (job / "OpenDSi/logs/TRAP.LOG").read_text(errors="replace")
    first = re.search(r"GBA_STUBMAP base=([\da-f]+) .*? tx=([\da-f]+) end=([\da-f]+)", trap)
    if first is None:
        raise ValueError("missing first ITCM map")
    base, tx, end = [int(x, 16) for x in first.groups()]
    if base != start or not 0 < end <= LIMIT - base:
        raise ValueError("invalid first ITCM range")
    if not 0 < tx < end:
        raise ValueError("Thumb entry outside ITCM on first map")
    return min(free, LIMIT - base - end)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("labels", nargs="+")
    failed = False
    for label in parser.parse_args().labels:
        errors = Counter()
        margins = []
        folder = ROOT / label / "w"
        for index in range(59):
            try:
                margins.append(check_game(folder / f"r{index:03d}"))
            except FileNotFoundError:
                errors["missing log"] += 1
            except ValueError as exc:
                errors[str(exc)] += 1
        print(f"{label} ITCM {len(margins)}/59, minimum free bytes {min(margins, default='unknown')}")
        for reason, count in errors.items():
            print(f"  {count} games with {reason}")
        failed |= bool(errors)
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
