#!/usr/bin/env python3
"""Compare two a9lib runs (same ROM list, same A9SIM_WINDOW): est and its parts per ROM.

Usage: a9cmp.py <a9lib_dir_A> <a9lib_dir_B> [-v]
  est = ARM9 instructions + 50 I-fill(main) + 25 fill(NWRAM) + 80 D-fill(main) (a9sim A9SIM_PROBE line).
  With -profc logs, the end-of-run state CRC (odsi_crc32) is subtracted (it runs after the DSi window).
  Output: per-ROM est change (sorted), then mean / median and the change of each part in est units
  per ROM (mean share of A's est). -v: all ROMs (default: the 8 largest changes each way).
Use: the Mac screen for a change before the DSi (est tracks DSi A/B deltas, KNOWLEDGE F13)."""
import sys, os, re, glob, statistics as st

def load(d):
    out = {}
    for r in sorted(glob.glob(os.path.join(d, 'r[0-9]*'))):
        try:
            name = open(os.path.join(r, 'ref.txt')).read().rstrip('\n').split('\t')[1]
            t = open(os.path.join(r, 'sim.txt'), errors='replace').read()
        except OSError:
            continue
        m = re.search(r'A9SIM_PROBE runs=\d+ instructions=(\d+) ic_main=(\d+) ic_nw=(\d+) dc_main=(\d+) dc_nw=(\d+) est=(\d+)', t)
        if not m:
            continue
        ins, icm, icn, dcm, dcn, est = map(int, m.groups())
        crc = re.search(r'^A9SIM_PROF\s+[\d.]+% odsi_crc32 (\d+)$', t, re.M)
        c = int(crc.group(1)) if crc else 0
        out[name] = dict(est=est - c, ins=ins, icm=50 * icm, nw=25 * (icn + dcn), dcm=80 * dcm)
    return out

a, b = load(sys.argv[1]), load(sys.argv[2])
verbose = '-v' in sys.argv
names = sorted(set(a) & set(b))
if not names:
    sys.exit('no common ROMs')
ch = sorted(((100.0 * (b[n]['est'] / a[n]['est'] - 1), n) for n in names))
show = ch if verbose else ch[:8] + [None] + ch[-8:]
for x in show:
    if x is None:
        print('  ...')
        continue
    print(f"{x[0]:+7.2f}%  {x[1][:50]}")
d = [x[0] for x in ch]
print(f"\nROMs {len(names)}  est change mean {st.mean(d):+.2f}%  median {st.median(d):+.2f}%  "
      f"better<-0.5%: {sum(1 for x in d if x < -0.5)}  worse>+0.5%: {sum(1 for x in d if x > 0.5)}")
for k, lab in (('ins', 'instructions'), ('icm', 'I-fill main x50'), ('nw', 'NWRAM fills x25'), ('dcm', 'D-fill main x80')):
    v = [100.0 * (b[n][k] - a[n][k]) / a[n]['est'] for n in names]
    print(f"  {lab:18} mean {st.mean(v):+.2f}% of est")
