#!/usr/bin/env python3
"""Static check of raw gba_t offsets in emitted ARM code (KNOWLEDGE F41, PLAN P0.4).

xlate.c emits instructions as E(0xE5xx0000 | ... | OFF_X ...). An LDR/STR immediate holds
12 bits (0..4095) and an LDRH/STRH/LDRSB/LDRSH immediate 8 bits split in two nibbles. A raw offset
past the field silently changes the instruction (v146d-v148u: brk at 0x16AC -> strb to another
field; 8+ DSi runs before the root cause). This script finds every E(...) with an OFF_ term,
takes the OFF_ part of the immediate, and checks its value for the ARM9 build with the cross
compiler (_Static_assert on offsetof values of the real gba_t).

Usage: offchk.py [xlate.c]   exit 0 = all fit, 1 = a field overflows (message names the line).
Run by a9games.sh (the gate) before the simulator."""
import sys, os, re, subprocess, tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
src = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'src/arm9/source/xlate.c')
text = open(src).read()
lines = text.split('\n')
defs = [l for l in lines if re.match(r'#define OFF_\w+ ', l)]

def split_top(expr, sep='|'):
    out, depth, cur = [], 0, ''
    for ch in expr:
        if ch == '(':
            depth += 1
        elif ch == ')':
            depth -= 1
        if ch == sep and depth == 0:
            out.append(cur)
            cur = ''
        else:
            cur += ch
    out.append(cur)
    return [p.strip() for p in out]

checks = []
for m in re.finditer(r'\bE\(', text):
    i = m.end()
    depth, j = 1, i
    while j < len(text) and depth:
        if text[j] == '(':
            depth += 1
        elif text[j] == ')':
            depth -= 1
        j += 1
    arg = text[i:j - 1]
    if 'OFF_' not in arg:
        continue
    line = text.count('\n', 0, m.start()) + 1
    terms = split_top(arg)
    base = next((t for t in terms if re.fullmatch(r'0x[0-9A-Fa-f]{8}u?', t)), None)
    imm = [t for t in terms if 'OFF_' in t]
    if not base or not imm:
        checks.append((line, None, arg))            # unusual form: report, do not guess
        continue
    op = int(base.rstrip('u'), 16)
    if (op & 0x0E000000) == 0x04000000:              # LDR/STR/LDRB/STRB immediate: 12 bits
        lim = 0xFFF
    elif (op & 0x0E400090) == 0x00400090:            # LDRH/STRH/LDRSB/LDRSH immediate: 8 bits in two nibbles
        lim = 0xF                                    # a raw OR only fits the low nibble
    else:                                            # data processing etc.: rotated immediate, check < 256
        lim = 0xFF
    checks.append((line, lim, ' | '.join(imm)))

bad_form = [c for c in checks if c[1] is None]
c_src = ['#include <stddef.h>', '#include "gba.h"'] + defs
for line, lim, e in checks:
    if lim is None:
        continue
    c_src.append(f'_Static_assert(((long)({e})) >= 0 && ((long)({e})) <= {lim}, "xlate.c:{line}: offset immediate ({e}) outside 0..{lim}");')
cc = os.path.expanduser('~/wonderful/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-gcc')
with tempfile.TemporaryDirectory() as td:
    f = os.path.join(td, 'offchk.c')
    open(f, 'w').write('\n'.join(c_src) + '\n')
    r = subprocess.run([cc, '-mcpu=arm946e-s', '-marm', '-std=gnu17', '-DARM9', '-D__NDS__', '-fsyntax-only',
                        '-I', os.path.join(ROOT, 'src/gbacore'), '-I', os.path.join(ROOT, 'src/arm9/source'),
                        '-I', os.path.join(ROOT, 'src/common'), f], capture_output=True, text=True)
errs = [l for l in r.stderr.split('\n') if 'static assertion failed' in l or 'error' in l]
n = sum(1 for c in checks if c[1] is not None)
for line, _, e in bad_form:
    print(f'OFFCHK note xlate.c:{line}: form not checked: {e[:90]}')
if r.returncode or errs:
    for l in errs[:20]:
        print('OFFCHK FAIL ' + l.split('offchk.c:')[-1][:200])
    sys.exit(1)
print(f'OFFCHK ok: {n} emitted offset immediates fit their fields ({len(bad_form)} unusual forms listed)')
