#!/usr/bin/env python3
"""Gap-weighted est compare of two a9lib result folders (work.tsv: game, instructions, est).
Per-part detail (instructions, fills): a9cmp.py on the a9lib work folders.
Usage: a9gap.py <base_dir> <new_dir> [threshold_%]
Prints games whose est changed by >= threshold (default 0.3 %) and two totals:
  total: sum of est;  gap-weighted: mean change weighted by each game's fps gap to 60
  (fps from the latest all59 exact DSi run in device_logs/results.db). Negative = faster.
Layout noise: a code change alone moves est by about +-2-3 % per game, +-0.3 % gap-weighted.
A same-binary A/B (A9SIM_POKE) has no layout noise."""
import sys, sqlite3, os
def rd(d): return {l.split('\t')[0]: int(l.rstrip('\n').split('\t')[2]) for l in open(os.path.join(d, 'work.tsv')) if l.count('\t') >= 2}
a, b = rd(sys.argv[1]), rd(sys.argv[2]); thr = float(sys.argv[3]) if len(sys.argv) > 3 else 0.3
c = sqlite3.connect(os.path.join(os.path.dirname(__file__), '..', '..', 'device_logs', 'results.db'))
r = c.execute("select id, ver from runs where mode='ex' and list='all59' order by id desc limit 1").fetchone()
fps = dict(c.execute('select name, fps from rom where run=?', (r[0],)).fetchall())
sw = sd = ta = tb = 0
for n in sorted(a):
    if n not in b: continue
    d = 100 * (b[n] - a[n]) / a[n]; ta += a[n]; tb += b[n]
    w = max(0, (59.8 - fps.get(n, 60)) / 59.8); sw += w; sd += w * d
    if abs(d) >= thr: print(f'{n[:34]:34s} {fps.get(n, 0):5.1f} {a[n]:>11d} {b[n]:>11d} {d:+6.2f}%')
print(f'fps from {r[1]}: total {100 * (tb - ta) / ta:+.3f}%  gap-weighted {sd / sw if sw else 0:+.3f}%  n={len(set(a) & set(b))}')
