#!/usr/bin/env python3
"""GBA-side work per ROM in the DSi bench window (S+120 .. S+420, the play keys of
playkeys.py), from the exact Mac core (gbaprobe). The DSi exact mode is bit-identical,
so these numbers are the DSi's guest work too.

Two probe runs per ROM (to S+120 and to S+420); window = difference:
  ins_f   executed guest instructions per frame (skipped spin-loop passes excluded)
  spin_f  skipped spin-loop instructions per frame (cost ~0 on the DSi)
  cyc_f   GBA cycles per frame (check: 280,896)
Usage: demand.py [list] [out.tsv]   (list: SD paths, default device_logs/library/prof_list.txt)"""
import sys, os, re, subprocess
from concurrent.futures import ThreadPoolExecutor
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))); import playkeys
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
PROBE = os.path.join(ROOT, 'src/tools/gbaprobe/gbaprobe')
lst = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'device_logs/library/prof_list.txt')
out = sys.argv[2] if len(sys.argv) > 2 else None
T = playkeys.table()
roms = [os.path.basename(l.strip()) for l in open(lst) if l.strip()]

def probe(n, frames, keys):
    e = dict(os.environ, KEYS=playkeys.to_host(keys))
    r = subprocess.run([PROBE, os.path.join(ROOT, 'GBA_NDS_ROMS_FOR_TESTING/GBA', n), str(frames)],
                       capture_output=True, text=True, env=e)
    o = r.stdout + r.stderr
    g = lambda pat: int(re.search(pat, o).group(1)) if re.search(pat, o) else None
    return dict(ins=g(r'PROBE_END .*? instructions=(\d+)'), cyc=g(r'STATE_HASH crc=\w+ cycles=(\d+)'),
                spin=g(r'SPIN_SKIPPED (\d+)'),
                stop=(re.search(r'PROBE_END stop=(\S+)', o) or [None, '?'])[1])

def one(n):
    k, S = playkeys.keys_for(n, T), playkeys.start_for(n, T)
    a, b = probe(n, S + 120, k), probe(n, S + 420, k)
    if None in (a['ins'], b['ins'], a['cyc'], b['cyc'], a['spin'], b['spin']): return n, None
    f = 300.0
    d = lambda key: ((b[key] or 0) - (a[key] or 0)) / f
    return n, dict(ins_f=d('ins') - d('spin'), spin_f=d('spin'), cyc_f=d('cyc'), stop=b['stop'])

with ThreadPoolExecutor(os.cpu_count()) as ex: res = list(ex.map(one, roms))
lines = ['rom\tins_f\tspin_f\tcyc_f\tstop']
for n, v in res:
    lines.append(f'{n}\t' + ('\t'.join(f'{v[x]:.0f}' for x in ('ins_f', 'spin_f', 'cyc_f')) + f'\t{v["stop"]}' if v else 'fail'))
txt = '\n'.join(lines) + '\n'
if out: open(out, 'w').write(txt)
print(txt, end='')
