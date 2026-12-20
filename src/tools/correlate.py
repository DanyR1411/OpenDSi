#!/usr/bin/env python3
"""Data correlations for docs/DATA.md: GBA-side demand (demand.py) x DSi speed (resdb runs,
batch TSV phases) x a9sim cost model (a9lib.sh logs with A9SIM_WINDOW=120, -profc, A9SIM_PAGES=1;
optional second a9lib run with -prof for the instruction-only split).

Usage: correlate.py <ex_label> <fast_label> <a9lib_dir_profc> [a9lib_dir_prof [a9lib_dir_dev]] > docs/data/correlations.md
  a9lib_dir_dev: a9lib run of the DEV elf (batchpcs.txt GBA_XLRATES: translator entries and why chains end, window only)
  ex/fast_label: resdb run labels (device_logs/fast/<label>.tsv must exist for the exact run)
All per-instruction values are per EXECUTED guest instruction (skipped spin-loop passes excluded)."""
import sys, os, re, csv, glob, sqlite3, statistics as st, math
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
F9 = 134055928.0                      # DSi ARM9 Hz (GBATEK DSi SCFG)
BUDGET = F9 / 59.8261                 # ARM9 cycles per DS frame (GBATEK DS LCD timing)
WIN = 300                             # measured frames (S+120 .. S+420)
ex_label, fast_label, simc = sys.argv[1:4]
simp = sys.argv[4] if len(sys.argv) > 4 else None
simd = sys.argv[5] if len(sys.argv) > 5 else None

def short(n): return re.sub(r'\.gba$', '', n)[:30]
def corr(a, b):
    ma, mb = st.mean(a), st.mean(b)
    d = math.sqrt(sum((p - ma) ** 2 for p in a) * sum((q - mb) ** 2 for q in b))
    return sum((p - ma) * (q - mb) for p, q in zip(a, b)) / d if d else 0.0

dem = {r['rom']: r for r in csv.DictReader(open(os.path.join(ROOT, 'docs/data/demand.tsv')), delimiter='\t')}
db = sqlite3.connect(os.path.join(ROOT, 'device_logs/results.db'))
rid = lambda lab: db.execute('select id from runs where label=?', (lab,)).fetchone()[0]
ex = {n: (f, p) for n, f, p in db.execute('select name, fps, played from rom where run=?', (rid(ex_label),))}
fa = {n: f for n, f in db.execute('select name, fps from rom where run=?', (rid(fast_label),))}
pic = {n: m for n, m in db.execute('select name, measured from games')}
PH = ['interp', 'native', 'xl', 'transl', 'halt', 'sync', 'frame', 'sd', 'other']
RG = ['itcm', 'arena', 'main', 'nwram+other']
tsv = {}
for l in open(os.path.join(ROOT, 'device_logs/fast', ex_label + '.tsv')):
    f = l.rstrip('\n').split('\t')
    if len(f) > 10 and f[0].isdigit():
        tsv[f[8].split('/')[-1]] = ([int(x) for x in f[9].split(',')], [int(x) for x in f[10].split(',')])

def sim_dir(d):
    """per ROM: probe counters, window, fills by class, function costs"""
    out = {}
    for r in sorted(glob.glob(os.path.join(d, 'r[0-9]*'))):
        name = open(os.path.join(r, 'ref.txt')).read().rstrip('\n').split('\t')[1]
        t = open(os.path.join(r, 'sim.txt'), errors='replace').read()
        m = re.search(r'A9SIM_PROBE runs=\d+ instructions=(\d+) ic_main=(\d+) ic_nw=(\d+) dc_main=(\d+) dc_nw=(\d+) est=(\d+)', t)
        if not m: continue
        v = dict(zip(['instr', 'ic_main', 'ic_nw', 'dc_main', 'dc_nw', 'est'], map(int, m.groups())))
        w = re.search(r'A9SIM_WINDOW from=\d+ frames=(\d+) set=1', t)
        v['frames'] = int(w.group(1)) if w else None
        v['prof'] = {mm.group(1): int(mm.group(2)) for mm in re.finditer(r'^A9SIM_PROF\s+[\d.]+% (\S+) (\d+)$', t, re.M)}
        pt = re.search(r'A9SIM_PROF total=(\d+) translated_arena=(\d+) translated_tier=(\d+)', t)
        if pt: v['prof']['[translated arena]'] = int(pt.group(2)); v['prof']['[translated tier]'] = int(pt.group(3)); v['proftot'] = int(pt.group(1))
        heap = None
        tl = os.path.join(r, 'OpenDSi/logs/TRAP.LOG')
        if os.path.exists(tl):
            hm = re.findall(r'GBA_HEAP ewram=(\w+) vram=(\w+) arena=\w+ cache=(\w+)', open(tl, errors='replace').read())
            if hm: heap = [int(x, 16) for x in hm[-1]]
        h0 = re.search(r'A9SIM_PAGES dfill total=\d+ heap0=(\w+)', t)
        v['dpages'] = [(int(a, 16), int(c)) for a, c in re.findall(r'^A9SIM_PAGE d (\w+) (\d+)', t, re.M)]
        v['ipages'] = [(int(a, 16), int(c)) for a, c in re.findall(r'^A9SIM_PAGE i (\w+) (\d+)', t, re.M)]
        v['dsym'] = [(s, int(c)) for c, s in re.findall(r'^A9SIM_DSYM (\d+) (\S+)', t, re.M)]
        v['dline'] = [(a, int(n), w) for a, n, w in re.findall(r'^A9SIM_DLINE (\w+) (\d+) after (\S+)', t, re.M)]
        v['tpages'] = [(int(a, 16), int(c)) for a, c in re.findall(r'^A9SIM_PAGE t (\w+) (\d+)', t, re.M)]
        v['rfill'] = {m2.group(1): [int(x) for x in m2.groups()[1:]] for m2 in re.finditer(r'^A9SIM_RFILL (\w+) ins=(\d+) imain=(\d+) inw=(\d+) dmain=(\d+) dnw=(\d+)', t, re.M)}
        v['heap'] = heap
        v['crc'] = v['prof'].pop('odsi_crc32', 0)   # end-of-run state CRC: after the DSi window, not in its fps
        if v.get('proftot'): v['proftot'] -= v['crc']
        v['heap0'] = int(h0.group(1), 16) if h0 else 0x02100000
        out[name] = v
    return out

def dclass(addr, v):
    """main-RAM D-fill page -> data class (page start; pools are 4 KB aligned + offset: edge pages split)"""
    if not v['heap']: return 'unknown'
    ew, vr, ca = v['heap']; iw = ew + 0x40000
    parts = []
    for lo, hi, c in ((ew - 2048, ew, 'emu: written-page marks'), (ew, iw, 'GBA EWRAM'), (iw, iw + 0x8000, 'GBA IWRAM'),
                      (vr, vr + 0x18000, 'GBA VRAM copy'), (ca, 0x03000000, 'GBA ROM page cache')):
        ov = max(0, min(addr + 4096, hi) - max(addr, lo))
        if ov: parts.append((c, ov / 4096))
    rest = 1 - sum(p for _, p in parts)
    if rest > 0.01: parts.append(('emu: static data (.bss/.data)' if addr < v['heap0'] else 'emu: heap (arena literals, tables)', rest))
    return parts

c = sim_dir(simc)
p = sim_dir(simp) if simp else {}
rows = []
for n, (fps, played) in ex.items():
    if n not in dem or 'utility' in (played or ''): continue
    ins = float(dem[n]['ins_f']); hc = F9 / fps
    rows.append(dict(n=n, fps=fps, fast=fa.get(n), ins=ins, hc=hc, hci=hc / ins, need=BUDGET / ins, played=played, pic=pic.get(n)))
rows.sort(key=lambda r: -r['hci'] / r['need'])

P = print
P('# Generated by src/tools/correlate.py; do not edit by hand\n')
P(f'Runs: exact `{ex_label}`, fast `{fast_label}` (DSi, resdb); a9sim release -profc `{os.path.basename(simc)}`' + (f', release -prof `{os.path.basename(simp)}`' if simp else '')
  + (f', DEV `{os.path.basename(simd)}`' if simd else '') + '; demand `docs/data/demand.tsv`. a9sim runs: 300-frame window (A9SIM_WINDOW) at the playkeys.tsv start frame.')
P(f'Budget: {BUDGET:,.0f} ARM9 cycles per DS frame (134.056 MHz / 59.8261 Hz). HC/I = DSi ARM9 cycles per executed guest instruction = 134.056e6 / fps / (guest instructions per frame).\n')
P('## A. Demand vs. budget per ROM (exact mode)\n')
P('| ROM | exact fps | fast fps | guest instr/frame | DSi Mcyc/frame | HC/I now | HC/I for 60 | factor needed | picture rate |')
P('|---|---|---|---|---|---|---|---|---|')
for r in rows:
    P(f"| {short(r['n'])} | {r['fps']:.1f} | {r['fast'] or 0:.1f} | {r['ins']:,.0f} | {r['hc'] / 1e6:.2f} | {r['hci']:.1f} | {r['need']:.1f} | {max(1, r['hci'] / r['need']):.2f} | {r['pic'] or '?'} |")
x = [r['ins'] for r in rows]; y = [r['fps'] for r in rows]; z = [r['hci'] for r in rows]
P(f"\nN = {len(rows)} ROMs (utility ROM excluded). Median HC/I now {st.median(z):.1f}, needed {st.median([r['need'] for r in rows]):.1f}. "
  f"corr(fps, guest instr/frame) = {corr(y, x):.2f}; corr(fps, HC/I) = {corr(y, z):.2f}; corr(guest instr/frame, HC/I) = {corr(x, z):.2f}.")
P(f"Total gap (sum over ROMs of max(0, HC/I / need - 1)): {sum(max(0, r['hci'] / r['need'] - 1) for r in rows):.1f}; mean factor needed {st.mean([max(1, r['hci'] / r['need']) for r in rows]):.2f}.")
for f in (1.0, 1.25, 1.5, 2.0, 2.5, 3.0, 4.0):
    P(f"- with HC/I / {f:g}: {sum(1 for r in rows if r['hci'] / f <= r['need'])} ROMs at 60" if f > 1 else f"- now: {sum(1 for r in rows if r['hci'] <= r['need'])} ROMs at 60")

P('\n## B. DSi time per guest instruction by phase and by code region (PC sampler, exact run)\n')
P('| phase | mean HC/I | median | max | share |'); P('|---|---|---|---|---|')
ph = {k: [] for k in PH}; rg = {k: [] for k in RG}; tot = []
for r in rows:
    if r['n'] not in tsv: continue
    a, b = tsv[r['n']]; tot.append(r['hci'])
    for k, v in zip(PH, a): ph[k].append(r['hci'] * v / 1000)
    for k, v in zip(RG, b): rg[k].append(r['hci'] * v / 1000)
mt = st.mean(tot)
for k in PH: P(f"| {k} | {st.mean(ph[k]):.1f} | {st.median(ph[k]):.1f} | {max(ph[k]):.1f} | {100 * st.mean(ph[k]) / mt:.1f}% |")
P(f"| **total** | **{mt:.1f}** | {st.median(tot):.1f} | {max(tot):.1f} | 100% |")
P('\n| PC region | mean HC/I | share |'); P('|---|---|---|')
for k in RG: P(f"| {k} | {st.mean(rg[k]):.1f} | {100 * st.mean(rg[k]) / mt:.1f}% |")

if c:
    P('\n## C. a9sim cost model per guest instruction (window frames only)\n')
    P('est = ARM9 instructions + 50 x I-fill(main) + 25 x fill(NWRAM) + 80 x D-fill(main) (fitted on 24 DSi A/B points). The end-of-run state CRC (odsi_crc32, after the DSi window) is subtracted.')
    P('"DSi/est" = measured DSi cycles / est: the part of the DSi time the model does not see (multi-cycle instructions, interlocks, branches, write buffer, uncached I/O).\n')
    P('| ROM | ARM9 instr/GI | I-fill main cyc/GI | fill NWRAM cyc/GI | D-fill main cyc/GI | est/GI | DSi HC/I | DSi/est |')
    P('|---|---|---|---|---|---|---|---|')
    acc = {k: [] for k in ('ins', 'icm', 'nw', 'dcm', 'est', 'ratio')}
    for r in rows:
        v = c.get(r['n'])
        if not v or not v['frames']: continue
        gi = r['ins'] * v['frames']
        ci = p[r['n']]['crc'] if p.get(r['n']) else v['crc']      # CRC instructions (-prof run) or its est weight
        q = dict(ins=(v['instr'] - ci) / gi, icm=50 * v['ic_main'] / gi, nw=25 * (v['ic_nw'] + v['dc_nw']) / gi, dcm=80 * v['dc_main'] / gi, est=(v['est'] - v['crc']) / gi)
        q['ratio'] = r['hci'] / q['est']
        for k in acc: acc[k].append(q[k])
        P(f"| {short(r['n'])} | {q['ins']:.1f} | {q['icm']:.1f} | {q['nw']:.1f} | {q['dcm']:.1f} | {q['est']:.1f} | {r['hci']:.1f} | {q['ratio']:.2f} |")
    if acc['est']:
        P(f"| **mean** | **{st.mean(acc['ins']):.1f}** | **{st.mean(acc['icm']):.1f}** | **{st.mean(acc['nw']):.1f}** | **{st.mean(acc['dcm']):.1f}** | **{st.mean(acc['est']):.1f}** | | **{st.mean(acc['ratio']):.2f}** |")
        e = st.mean(acc['est'])
        P(f"\nShares of est (mean over ROMs): instructions {100 * st.mean(acc['ins']) / e:.0f}%, I-fill main {100 * st.mean(acc['icm']) / e:.0f}%, "
          f"NWRAM fills {100 * st.mean(acc['nw']) / e:.0f}%, D-fill main {100 * st.mean(acc['dcm']) / e:.0f}%. DSi/est ratio: mean {st.mean(acc['ratio']):.2f}, "
          f"min {min(acc['ratio']):.2f}, max {max(acc['ratio']):.2f}.")
        hc = [r['hci'] for r in rows if c.get(r['n']) and c[r['n']]['frames']]
        P(f"corr(DSi HC/I, est/GI) = {corr(hc, acc['est']):.2f}; corr(DSi HC/I, ARM9 instr/GI) = {corr(hc, acc['ins']):.2f}; corr(DSi HC/I, D-fill cyc/GI) = {corr(hc, acc['dcm']):.2f}.")

    P('\n## D. Where main-RAM D-fills come from (a9sim pages, window)\n')
    P('Mean over ROMs of the share of main-RAM D-fills per data class, and fills per 1000 guest instructions.\n')
    cls = {}; nrom = 0
    for r in rows:
        v = c.get(r['n'])
        if not v or not v['frames'] or not v['dpages']: continue
        tot_d = v['dc_main'] or 1; nrom += 1; gi = r['ins'] * v['frames']
        seen = {}
        for a, cnt in v['dpages']:
            for k, fr in dclass(a, v): seen[k] = seen.get(k, 0) + cnt * fr
        seen['(pages below 0.1 %)'] = tot_d - sum(seen.values())
        for k, val in seen.items():
            s = cls.setdefault(k, [0.0, 0.0]); s[0] += val / tot_d; s[1] += 1000 * val / gi
    P('| data class | share of D-fills | D-fills per 1000 GI | cycles per GI (x80) |'); P('|---|---|---|---|')
    for k, (sh, per) in sorted(cls.items(), key=lambda x: -x[1][0]):
        P(f"| {k} | {100 * sh / nrom:.1f}% | {per / nrom:.1f} | {per / nrom * 0.08:.2f} |")
    P('\nTop static symbols by D-fills (sum over ROMs, window):\n')
    ds = {}
    for v in c.values():
        for s, n in v['dsym']: ds[s] = ds.get(s, 0) + n
    tot_all = sum(v['dc_main'] for v in c.values()) or 1
    P('| symbol | share of all main-RAM D-fills |'); P('|---|---|')
    for s, n in sorted(ds.items(), key=lambda x: -x[1])[:20]: P(f"| `{s}` | {100 * n / tot_all:.1f}% |")
    dl = {}
    for v in c.values():
        for a, n, w in v.get('dline', []): dl[(a, w)] = dl.get((a, w), 0) + n
    if dl:
        P('\nD-fills outside every symbol\'s size ("(unnamed)" above): top 32-byte lines (sum over ROMs; address = v149n map):\n')
        P('| line | after symbol | share of all main-RAM D-fills |'); P('|---|---|---|')
        for (a, w), n in sorted(dl.items(), key=lambda x: -x[1])[:12]: P(f"| {a} | `{w}` | {100 * n / tot_all:.2f}% |")
    P('\n## E. Where main-RAM I-fills come from (a9sim pages, window)\n')
    ia = {'static code (.text)': 0, 'heap (translated arena)': 0}; ti = 0
    for v in c.values():
        for a, n in v['ipages']: ia['static code (.text)' if a < v['heap0'] else 'heap (translated arena)'] += n
        ti += v['ic_main']
    P('| source | share of main-RAM I-fills |'); P('|---|---|')
    for k, n in ia.items(): P(f"| {k} | {100 * n / (ti or 1):.1f}% |")
    P(f"| (pages below 0.1 %) | {100 * (ti - sum(ia.values())) / (ti or 1):.1f}% |")

    P('\n## F. a9sim cost by function (mean share of est over ROMs, window; split instructions / fills if the -prof run is given)\n')
    agg = {}; nr = 0
    for r in rows:
        v = c.get(r['n'])
        if not v or not v.get('proftot'): continue
        nr += 1
        for f, w in v['prof'].items():
            s = agg.setdefault(f, [0.0, 0.0]); s[0] += w / v['proftot']
            if p.get(r['n']) and p[r['n']].get('proftot'):
                s[1] += p[r['n']]['prof'].get(f, 0) / v['proftot']
    P('| function | share of est | of which instructions | of which cache fills |'); P('|---|---|---|---|')
    for f, (sh, ins) in sorted(agg.items(), key=lambda x: -x[1][0])[:45]:
        P(f"| `{f}` | {100 * sh / nr:.1f}% | " + (f"{100 * ins / nr:.1f}% | {100 * (sh - ins) / nr:.1f}% |" if p else '- | - |'))

def pcat(n):
    """same categories as profagg.py (DSi PC sampler), for a9sim function names"""
    if n.startswith('stub:') or n == '[itcm blocks]': return 'mem stubs (ITCM)'
    if n.startswith('[translated'): return 'translated code'
    if n in ('run_arm', 'run_thumb', 'exec_arm', 'gba_run', 'jit_resume', 'pipe_fetch', 'spin_check', 'spin_timer', 'spin_vblank', 'spin_vcount',
             'fwin_fill', 'loop_sync', 'do_swi', 'enter_irq', 'set_cpsr', 'gba_set_mode', 'gba_fold') or n.startswith('t_') and n not in ('t_fetch', 't_data'):
        return 'interpreter loop'
    if n in ('xlate_enter', 'get_block', 'xl_link', 'xl_cpsr_changed', 'm4a_try', 'xv_find', 'xv_save', 'afind', 'aset', 'dtab_a_put', 'xl_want'): return 'dispatcher'
    if n in ('xtranslate', 'scan', 'classify', 'emit_block', 'arena_reset', 'tier_move', 'stubs_rebuild', 'slots_evict', 'E', 'rpage_gen') or n.startswith('emit_'): return 'translate (incl. slots_evict)'
    if 'xl_io' in n or n in ('xl_timer_ctl', 'io_write16', 'io_read16', 'io_read_cpu', 'gba_read16', 'gba_read8', 'gba_read32', 'gba_write16', 'gba_write8',
                             'gba_write32', 'xl_pending', 'odsi_xl_io'): return 'I/O + slow memory (C)'
    if n in ('gba_tick', 'event_dist_full', 'gba_event_dist', 'gba_sync', 'gba_obs_dist', 'gba_line_dist', 'tm_update', 'dma_trigger', 'dma_run',
             'dma_fast', 'irq_raise', 'gba_vbl_dist', 'gba_timer_advance', 'dma_disp') or n.startswith('t_fetch') or n.startswith('t_data'): return 'events/timing/DMA'
    if n.startswith('gbaa') or n.startswith('psg') or n.startswith('snd') or 'm4a' in n: return 'sound'
    if n.startswith('stage_') or n.startswith('ln_') or n.startswith('gbav') or 'copy_vram' in n or 'render' in n: return 'video'
    if n in ('bios_irq_fast', 'bios_irq_hle', 'lz77', 'cpu_set', 'huff', 'rle', 'bit_unpack', 'diff_unfilter', 'gba_hle_swi', 'swiIntrWait', 'swiWaitForVBlank') or 'bios' in n: return 'BIOS HLE / IRQ entry'
    if 'memcpy' in n or 'memset' in n or 'wordset' in n or n.startswith('__ndsabi_') or 'divsi3' in n or 'udivsi3' in n or 'div0' in n: return 'memcpy/memset/divide'
    return 'other C'

if c and p:
    P('\n## F2. a9sim cost by category (mean over ROMs, window; est units per guest instruction)\n')
    P('| category | share of est | est/GI | instructions/GI | fill cycles/GI |'); P('|---|---|---|---|---|')
    cs = {}; nr = 0
    for r in rows:
        v = c.get(r['n']); w = p.get(r['n'])
        if not v or not w or not v.get('proftot') or not v['frames']: continue
        nr += 1; gi = r['ins'] * v['frames']
        for f, wt in v['prof'].items():
            k = cs.setdefault(pcat(f), [0.0, 0.0, 0.0]); k[0] += wt / v['proftot']; k[1] += wt / gi; k[2] += w['prof'].get(f, 0) / gi
    for k, (sh, e, i) in sorted(cs.items(), key=lambda x: -x[1][0]):
        P(f"| {k} | {100 * sh / nr:.1f}% | {e / nr:.1f} | {i / nr:.1f} | {(e - i) / nr:.1f} |")
    P(f"\nN = {nr} ROMs. Only the top {os.environ.get('A9SIM_PROFN', '400')} functions per ROM are listed by a9sim; the rest is not in this table.")

if c and any(v.get('rfill') for v in c.values()):
    P('\n## F3. Cost by region of the executing code (a9sim, window; est units per guest instruction)\n')
    P('Region of the instruction that causes the fill: arena = translated code in main RAM, tier = translated code in NWRAM, '
      'itcm = stubs + hot C in ITCM, other = C code in main RAM and NWRAM. Fill costs: I main x50, NWRAM x25, D main x80.\n')
    P('| region | instructions/GI | I-fill main | I-fill NWRAM | D-fill main | D-fill NWRAM | est/GI | share of est |'); P('|---|---|---|---|---|---|---|---|')
    acc = {}; nr = 0; tot_e = []
    for r in rows:
        v = c.get(r['n'])
        if not v or not v.get('rfill') or not v['frames']: continue
        nr += 1; gi = r['ins'] * v['frames']; te = 0
        for reg, (ins, im, inw, dm, dnw) in v['rfill'].items():
            q = [ins / gi, 50 * im / gi, 25 * inw / gi, 80 * dm / gi, 25 * dnw / gi]
            a = acc.setdefault(reg, [0.0] * 5)
            for i in range(5): a[i] += q[i]
            te += sum(q)
        tot_e.append(te)
    E_ = sum(sum(a) for a in acc.values())
    for reg in ('arena', 'tier', 'itcm', 'other'):
        if reg not in acc: continue
        a = [x / nr for x in acc[reg]]
        P(f"| {reg} | {a[0]:.1f} | {a[1]:.1f} | {a[2]:.1f} | {a[3]:.1f} | {a[4]:.1f} | {sum(a):.1f} | {100 * sum(acc[reg]) / E_:.1f}% |")
    tr = [acc[k] for k in ('arena', 'tier') if k in acc]
    if tr:
        t5 = [sum(a[i] for a in tr) / nr for i in range(5)]; tf = sum(t5[1:])
        P(f"\nTranslated code (arena + tier): {sum(t5):.1f} est/GI = {t5[0]:.1f} instructions + {tf:.1f} fill cycles. "
          f"Its fills: I-fills {100 * (t5[1] + t5[2]) / tf:.0f}%, D-fills main RAM {100 * t5[3] / tf:.0f}%, D-fills NWRAM {100 * t5[4] / tf:.0f}%. N = {nr} ROMs.")
    cls = {}; nrom = 0
    for r in rows:
        v = c.get(r['n'])
        if not v or not v.get('tpages') or not v['heap']: continue
        nrom += 1; tot = sum(n for _, n in v['tpages']) or 1
        for a, n in v['tpages']:
            for k, f in dclass(a, v): cls[k] = cls.get(k, 0) + f * n / tot
    if nrom:
        P('\nMain-RAM D-fills caused by translated code, by data class (mean share over ROMs; pages >= 0.1 %):\n')
        P('| data class | share |'); P('|---|---|')
        for k, val in sorted(cls.items(), key=lambda x: -x[1]): P(f"| {k} | {100 * val / nrom:.1f}% |")

P('\n## G. Exact vs. fast mode\n')
rr = [(r['fast'] / r['fps'], r) for r in rows if r['fast']]
P(f"fast/exact fps ratio: median {st.median([a for a, _ in rr]):.2f}, min {min(a for a, _ in rr):.2f}, max {max(a for a, _ in rr):.2f}. "
  f"Fast mode stalls the GBA CPU (fewer guest instructions per frame): the ratio shows how much CPU time fast mode removes, not a speed-up of the emulator.")

if simd:
    P('\n## H. Translator entries and chain ends (DEV build in a9sim, window, per frame)\n')
    P('enter = calls of xlate_enter (each = one return from the interpreter loop into native code). '
      'GI/enter = executed guest instructions per entry. end_* = why a native chain stopped and went back to C '
      '(budget = an event is due; region = left translatable code; noblock = no translation yet; n0 = first instruction not run; cpsr = mode change).\n')
    keys = ['enter', 'runs', 'end_budget', 'end_region', 'end_noblock', 'end_n0', 'end_cpsr', 'end_declined', 'rk_cpsr', 'rk_arm_dyn', 'rk_t_dyn', 'rk_t_static', 'rk_miss', 'blocks', 'evicted', 'flushes', 'tier_moved', 'tier_resets', 'slot_exits']
    P('| ROM | GI/frame | enter/frame | GI/enter | ' + ' | '.join(k + '/f' for k in keys[1:]) + ' | dispatch+loop cyc/enter (est x1.62) | ARM9 instr per call: xlate_enter/enter, xlate_enter/run, get_block/enter, run_thumb+run_arm/enter, gba_run/enter |')
    P('|' + '---|' * (len(keys) + 5))
    loopf = ('xlate_enter', 'get_block', 'slots_evict', 'run_thumb', 'run_arm', 'gba_run', 'spin_check', 'spin_vblank', 'spin_vcount', 'jit_resume', 'loop_sync', 'xl_want')
    sums = {k: [] for k in keys}; gpe = []; cpe = []
    for d in sorted(glob.glob(os.path.join(simd, 'r[0-9]*'))):
        name = open(os.path.join(d, 'ref.txt')).read().rstrip('\n').split('\t')[1]
        bp = os.path.join(d, 'OpenDSi/logs/batchpcs.txt')
        r = next((x for x in rows if x['n'] == name), None)
        if not r or not os.path.exists(bp): continue
        t = open(bp, errors='replace').read()
        m = re.search(r'GBA_XLRATES (.*)', t)
        if not m: continue
        kv = dict((a, int(b)) for a, b in re.findall(r'(\w+)=(\d+)', m.group(1)))
        fr = WIN; ent = kv.get('enter', 0) / fr
        g = r['ins'] / ent if ent else 0; gpe.append(g)
        v = c.get(name); cost = ''
        if v and v.get('prof') and ent:
            lw = sum(v['prof'].get(f, 0) for f in loopf) / (v['frames'] or WIN)
            cpe.append(1.62 * lw / ent); cost = f"{1.62 * lw / ent:.0f}"
        for k in keys: sums[k].append(kv.get(k, 0) / fr)
        if cost: sums.setdefault('_loopshare', []).append(ent * float(cost) / BUDGET)
        ipc = ''
        w = p.get(name) if p else None
        if w and w['frames'] and ent and kv.get('runs'):
            pf = lambda f: w['prof'].get(f, 0) / w['frames']
            q5 = (pf('xlate_enter') / ent, pf('xlate_enter') / (kv['runs'] / fr), pf('get_block') / ent, (pf('run_thumb') + pf('run_arm')) / ent, pf('gba_run') / ent)
            sums.setdefault('_ipc', []).append(q5)
            ipc = ', '.join(f"{x:.0f}" for x in q5)
        P(f"| {short(name)} | {r['ins']:,.0f} | {ent:,.0f} | {g:.1f} | " + ' | '.join(f"{kv.get(k, 0) / fr:,.0f}" for k in keys[1:]) + f" | {cost} | {ipc} |")
    if gpe:
        P(f"\nMedian GI/enter {st.median(gpe):.1f}; median entries per frame {st.median(sums['enter']):,.0f}; "
          + (f"median dispatch+loop cost per entry {st.median(cpe):.0f} DSi cycles. " if cpe else '')
          + (f"median C-loop time per frame (entries x cost per entry) = {100 * st.median(sums['_loopshare']):.0f} % of the 60-fps frame budget. " if sums.get('_loopshare') else '')
          + (("median ARM9 instructions per call (release -prof): xlate_enter per entry %.0f, per native run %.0f; get_block per entry %.0f; run_thumb+run_arm per entry %.0f; gba_run per entry %.0f. "
               % tuple(st.median(x[i] for x in sums['_ipc']) for i in range(5))) if sums.get('_ipc') else '')
          + 'Mean share of chain ends: ' + ', '.join(f"{k} {100 * sum(sums[k]) / max(1, sum(sums['enter'])):.0f}%" for k in keys[2:8]) + '.')

if c and p:
    P('\n## I. Ceiling projections (model, per ROM)\n')
    P('Projected DSi HC/I = (this ROM\'s DSi/est ratio) x (est/GI after the cut). "runtime" = all est outside translated code '
      '(interpreter loop, dispatcher, stubs, events, I/O, translate, video, sound, other C). "tr. fills" = cache-fill part of translated code. '
      'Assumption: each ROM keeps its DSi/est ratio (not tested for large changes; P0.2).\n')
    sc = [('now', 1, 1), ('runtime / 1.5', 1 / 1.5, 1), ('runtime / 2', 0.5, 1), ('runtime / 2, tr. fills / 2', 0.5, 0.5),
          ('runtime / 4, tr. fills / 2', 0.25, 0.5), ('runtime = 0 (translated code as now)', 0, 1), ('runtime = 0, tr. fills / 2', 0, 0.5)]
    res = {k: [] for k, _, _ in sc}; trs = []
    for r in rows:
        v = c.get(r['n']); w = p.get(r['n'])
        if not v or not w or not v['frames'] or not v.get('proftot'): continue
        gi = r['ins'] * v['frames']
        est = (v['est'] - v['crc']) / gi; ratio = r['hci'] / est
        te = (v['prof'].get('[translated arena]', 0) + v['prof'].get('[translated tier]', 0)) / gi
        ti = (w['prof'].get('[translated arena]', 0) + w['prof'].get('[translated tier]', 0)) / gi
        tf = te - ti; rt = est - te
        trs.append((te, ti, rt))
        for k, a, b in sc: res[k].append((ratio * (ti + b * tf + a * rt), r['need']))
    P('| scenario | ROMs at 60 (of %d) | median projected HC/I | median need |' % len(trs)); P('|---|---|---|---|')
    for k, _, _ in sc:
        P(f"| {k} | {sum(1 for h, n in res[k] if h <= n)} | {st.median(h for h, _ in res[k]):.1f} | {st.median(n for _, n in res[k]):.1f} |")
    if trs:
        P(f"\nTranslated code now: median {st.median(t[0] for t in trs):.1f} est/GI ({st.median(t[1] for t in trs):.1f} instructions + "
          f"{st.median(t[0] - t[1] for t in trs):.1f} fill cycles); runtime median {st.median(t[2] for t in trs):.1f} est/GI.")
