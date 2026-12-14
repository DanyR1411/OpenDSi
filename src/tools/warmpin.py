#!/usr/bin/env python3
# Warm main-RAM functions at fixed I-cache sets (v152e). The DSi ARM9 I-cache has 2 KB ways:
# a function's sets are its address mod 0x800. Cold code growth before a warm function moves it
# and changes its conflicts (a9lib est +-1 % per build). This places each warm function (I-fills
# in a library profile, A9SIM_FILLFN) right after the hot area, padded to its address mod 0x800
# in a reference build, so later code changes do not move it.
# Usage: src/tools/warmpin.py ref.elf a9lib_logs_dir [min_fills=20000]
#   (the logs: A9SIM_FILLFN=60 A9SIM_WINDOW=120 SIMARGS=-profc src/tools/a9lib.sh ref.elf)
# Writes the WARM_PIN block of src/arm9/ld/odsi_arm9.ld. Check after the build: --check build.elf
import sys, os, re, glob, subprocess, collections
here = os.path.dirname(os.path.abspath(__file__))
ld = os.path.join(here, '..', 'arm9', 'ld', 'odsi_arm9.ld')
BEGIN, END = '        /* WARM_PIN_BEGIN (src/tools/warmpin.py: do not edit by hand) */', '        /* WARM_PIN_END */'

sizes = {}
def nm(elf):
    out = subprocess.run(['arm-none-eabi-nm', '-n', '-S', elf], capture_output=True, text=True).stdout
    syms, names = {}, collections.Counter()
    for l in out.splitlines():
        f = l.split()
        if len(f) >= 3 and f[-2] in 'tTwWaA':
            names[f[-1]] += 1
            syms[f[-1]] = int(f[0], 16)
            if len(f) == 4: sizes[f[-1]] = int(f[1], 16)
    return syms, names

if sys.argv[1] == '--check':
    blk = open(ld).read().split(BEGIN)[1].split(END)[0]
    syms, _ = nm(sys.argv[2])
    bad = 0
    for name, tgt in re.findall(r'\*\(\.text\.(\S+) \.text\.unlikely\.\S+\) /\* (0x[0-9a-f]+) \*/', blk):
        a = syms.get(name)
        ok = a is not None and (a & 0x7FF) == int(tgt, 16)
        bad += not ok
        if not ok: print(f'WARMPIN MOVED {name} {a and hex(a)} want mod 0x800 = {tgt}')
    print(f'WARMPIN check: {bad} moved')
    sys.exit(1 if bad else 0)

ref, logs = sys.argv[1], sys.argv[2]
thr = int(sys.argv[3]) if len(sys.argv) > 3 else 20000
fills = collections.Counter()
for r in glob.glob(logs + '/r*'):
    for l in open(r + '/sim.txt', errors='replace'):
        m = re.match(r'A9SIM_FILLFN (\S+) (\d+)', l)
        if m: fills[m.group(1)] += int(m.group(2))
syms, names = nm(ref)
lo, hi = syms['__hot_main_end'], syms['__text_end']
ok = lambda s: names[s] == 1 and not s.startswith('.') and 'veneer' not in s and '_from_' not in s
pick = {s for s, a in syms.items() if lo <= a < hi and fills[s] >= thr and ok(s)}
# A9SIM_FILLFN gives a line's fills to the function at the line start: the small functions
# that start later in the same line (the last line of a picked function) are hot too.
order = sorted((a, s) for s, a in syms.items() if lo <= a < hi and ok(s))
for k, (a, s) in enumerate(order):
    if s in pick and k + 1 < len(order):
        size = sizes.get(s, 0)
        j = k + 1
        while j < len(order) and order[j][0] < ((a + max(size, 1) + 31) & ~31):
            pick.add(order[j][1]); j += 1
pick = sorted((syms[s], s) for s in pick)
L = [BEGIN]
for i, (a, s) in enumerate(pick):
    L.append(f'        __wp_{i}_pad = ({a & 0x7FF:#05x} - ABSOLUTE(.)) & 0x7FF; . = . + __wp_{i}_pad; '
             f'*(.text.{s} .text.unlikely.{s}) /* {a & 0x7FF:#x} */')
L.append(END)
t = open(ld).read()
if BEGIN in t:
    t = re.sub(r' *?/\* WARM_PIN_BEGIN.*?WARM_PIN_END \*/\n', '\n'.join(L) + '\n', t, flags=re.S)
else:
    k = t.index('        /* HOT_MAIN_END */\n') + len('        /* HOT_MAIN_END */\n')
    t = t[:k] + '\n'.join(L) + '\n' + t[k:]
open(ld, 'w').write(t)
print(f'{len(pick)} warm functions pinned (>= {thr} I-fills): ' + ' '.join(s for _, s in pick))
