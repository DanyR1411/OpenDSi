#!/bin/bash
# FireRed gameplay benchmark on the DSi (scripted intro + Oak + bedroom walk,
# 8600 frames, no speed cap). Expected state CRC: ${2:-897eaf76} (Mac core).
# Usage: src/tools/frbench.sh [label]   (installs src/OpenDSi.nds = DEV build)
cd "$(dirname "$0")/../.."
OUT="device_logs/frbench_$(date +%H%M%S)_${1:-run}"; mkdir -p "$OUT"
printf "WIFIOFF ON\n${EXTRA:+$EXTRA\n}" > "$OUT/autorun.txt"; printf 'KEYS %s\nGBAPROBE 8600 /roms/gba/Pokemon - FireRed Version (USA).gba\n' "$(cat src/tools/frbench_keys.txt)" >> "$OUT/autorun.txt"
timeout 1200 python3 -u src/tools/opendsi.py --wait 600 ping push:src/OpenDSi.nds:/OpenDSi.nds push:src/OpenDSi.nds:/boot.nds reboot ping \
    push:"$OUT/autorun.txt":/OpenDSi/autorun.txt reboot ping wait:240 logs:"$OUT/after" reboot > "$OUT/link.txt" 2>&1
python3 - "$OUT/after/TRAP.LOG" "${2:-897eaf76}" <<'PY'
import sys,re
L=open(sys.argv[1]).read().splitlines()
end=[l for l in L if 'GBA_RUN_END' in l][-1]
g=lambda k,l: int(re.search(k+r'=(\d+)',l).group(1))
crc=re.search(r'state_crc=([0-9a-f]+)',end).group(1)
start=max(i for i,l in enumerate(L) if 'GBA_RUN_BEGIN' in l)
fr=[l for l in L[start:] if 'GBA_FRAME' in l]
w=[]
for a,b in zip(fr,fr[1:]):
    dt=g('real_ms',b)-g('real_ms',a); w.append(60000/dt if dt else 0)
w.sort()
print(f"frames={g('frames',end)} real_ms={g('real_ms',end)} avg_fps={g('fps_x10',end)/10} min={w[0]:.1f} p10={w[len(w)//10]:.1f} median={w[len(w)//2]:.1f} full60={sum(x>=59 for x in w)*100//len(w)}% misses={g('page_misses',end)} miss_ms={g('miss_ms',end)} crc={crc} {'EXACT' if crc==sys.argv[2] else 'DIFF'}")
PY
echo "$OUT"
