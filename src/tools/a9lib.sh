#!/bin/bash
# Library exactness run on the Mac: the real arm9.elf in a9sim, the same
# autorun as fastbench.sh (KEYS, MEASURE, BATCH1 with one list line per ROM,
# Mac savestates and reference CRCs from device_logs/states/play), one a9sim
# process per ROM, in parallel. Checks: state CRC = Mac reference (exact
# mode), no crash, no cache hazard. Speed numbers here mean nothing (no
# timing model): speed comes from the DSi (fastbench.sh).
# Usage: src/tools/a9lib.sh arm9.elf [list] (default device_logs/library/prof_list.txt)
#   EXTRA="LINE;LINE": more autorun lines (e.g. DEV knobs). JOBS: parallel runs (default: a fifth of the cores, nice 10: the Mac stays usable).
#   Exit status: 0 only if every job has one row, stop=frame_limit, CRC = reference, no fatal/hazard
#   (and, for the default list, all 59 rows: review T1).
#   SIMARGS: a9sim options (-prof). A9SIM_BIN: another a9sim binary. Output logs/work.tsv: ROM, ARM9 instructions in the probe run, est (instructions + cache fill cycles).
# Needs the states of fastbench.sh's step 1 (run it once per list: it builds them on the Mac).
set -u
cd "$(dirname "$0")/../.."
ELF=$1; LIST=${2:-device_logs/library/prof_list.txt}
ST=${A9ST:-device_logs/states/play}   # A9ST: another states folder (new refs after a model change)
SIM=${A9SIM_BIN:-src/tools/a9sim/a9sim}   # A9SIM_BIN: another a9sim build (T15 build tests; no rebuild check)
[ -n "${A9SIM_BIN:-}" ] || { [ -x $SIM ] && [ $SIM -nt src/tools/a9sim/a9sim.c ] && [ $SIM -nt src/tools/a9sim/cpu.c ]; } || src/tools/a9sim/build.sh || exit 1
W=$(mktemp -d "${TMPDIR:-/tmp}/a9lib.XXXXXX") || exit 1
python3 - "$LIST" "$ST" "$W" <<'P' || exit 1
import sys, os, hashlib
sys.path.insert(0, 'src/tools'); import playkeys
lst, st, w = sys.argv[1:4]
T = playkeys.table()
roms = [l.rstrip('\n') for l in open(lst) if l.strip()]
miss = 0
with open(f'{w}/jobs.txt', 'w') as jobs:
    for i, p in enumerate(roms):
        n = os.path.basename(p); k = playkeys.keys_for(n, T); S = playkeys.start_for(n, T)
        h = hashlib.md5(f'{n}|{k}|{S}'.encode()).hexdigest()[:12]
        if not os.path.exists(f'{st}/{h}.st') or not os.path.exists(f'{st}/{h}.ref'): miss += 1; continue
        d = f'{w}/r{i:03d}'
        os.makedirs(f'{d}/OpenDSi/logs', exist_ok=True); os.makedirs(f'{d}/OpenDSi/states', exist_ok=True)
        os.makedirs(os.path.dirname(f'{d}{p}'), exist_ok=True)
        os.symlink(os.path.abspath('GBA_NDS_ROMS_FOR_TESTING/GBA/' + n), f'{d}{p}')
        os.symlink(os.path.abspath(f'{st}/{h}.st'), f'{d}/OpenDSi/states/p_{h}.st')
        open(f'{d}/OpenDSi/fast_list.txt', 'w').write(f'{p}\t/OpenDSi/states/p_{h}.st\t{S + 420}\t{k}\t{S + 120}\n')
        extra = os.environ.get('EXTRA', '')
        open(f'{d}/OpenDSi/autorun.txt', 'w').write('WIFIOFF ON\nKEYS START@300/90*36:4,A@330/45*72:4\nMEASURE 1500\n'
            + (extra.replace(';', '\n') + '\n' if extra else '') + 'BATCH1 1800 /OpenDSi/fast_list.txt\n')
        open(f'{d}/ref.txt', 'w').write(open(f'{st}/{h}.ref').read().strip() + '\t' + n + '\n')
        jobs.write(d + '\n')
print(f'jobs: {len(roms) - miss} of {len(roms)} (missing states: {miss}; run fastbench.sh once for them)', file=sys.stderr)
if lst == 'device_logs/library/prof_list.txt' and len(roms) != 59:
    sys.exit(f'A9LIB FAIL: the default list has {len(roms)} rows, not 59')
if not roms or miss:
    sys.exit('A9LIB FAIL: empty list or missing states')
P
t0=$(date +%s)
xargs -P ${JOBS:-$(( $(sysctl -n hw.ncpu) / 5 ))} -S 4096 -I{} nice -n 10 sh -c "$SIM $ELF {} ${SIMARGS:-} > {}/sim.txt 2>&1" < "$W/jobs.txt" ||
    echo "a9lib: some a9sim jobs returned nonzero (the summary decides)" >&2
python3 - "$W" <<'P' || st=1
import sys, os, glob, re
w = sys.argv[1]
ok = bad = 0
for d in sorted(glob.glob(f'{w}/r[0-9]*')):
    ref, name = open(f'{d}/ref.txt').read().rstrip('\n').split('\t')
    sim = open(f'{d}/sim.txt', errors='replace').read()
    tsv = f'{d}/OpenDSi/logs/batch.tsv'
    row = [l.rstrip('\n').split('\t') for l in open(tsv)] if os.path.exists(tsv) else []
    row = [r for r in row if r[:1] and r[0][:1].isdigit()]
    crc = row[0][1] if row else 'none'; stop = row[0][5] if row else 'no_row'
    fat = re.findall(r'^A9SIM_FATAL.*$', sim, re.M); hz = re.findall(r'^A9SIM_HAZARD.*$', sim, re.M)
    good = (len(row) == 1 and re.fullmatch('[0-9a-f]{8}', crc) is not None and crc == ref
            and stop == 'frame_limit' and not fat and not hz)
    ok += bool(good); bad += not good
    if not good:
        print(f'{name[:44]:44} crc={crc} ref={ref} stop={stop} {fat[0][:120] if fat else ""}')
        for h in hz[:3]: print('    ' + h[:160])
n = ok + bad
work = []
for d in sorted(glob.glob(f'{w}/r[0-9]*')):
    ref, name = open(f'{d}/ref.txt').read().rstrip('\n').split('\t')
    m = re.search(r'A9SIM_PROBE runs=\d+ instructions=(\d+)(?:.*? est=(\d+))?', open(f'{d}/sim.txt', errors='replace').read())
    if m: work.append(f'{name}\t{m.group(1)}' + (f'\t{m.group(2)}' if m.group(2) else ''))
open(f'{w}/work.tsv', 'w').write('\n'.join(work) + '\n')
print(f'A9LIB rows={n} ok={ok} bad={bad} mode=exact logs={w}')
if bad or not n or n != len(open(f'{w}/jobs.txt').readlines()):
    sys.exit(1)
P
echo "time $(( $(date +%s) - t0 )) s"
exit ${st:-0}
