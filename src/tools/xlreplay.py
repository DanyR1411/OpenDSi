#!/usr/bin/env python3
# Cycle-aligned replay: DSi TRACEW (k=5 start cycle, k=3 n/x per native run)
# against a Mac trace (pc, cycle per instruction). Prints native runs whose
# cycles differ from the interpreter. Usage: xlreplay.py host_trace dsi_trc [offset]
import sys,re
H=[(int(a,16),int(b)) for a,b in (l.split() for l in open(sys.argv[1]) if re.match(r'^[0-9a-f]{8} \d+$', l.strip()))]
off=int(sys.argv[3]) if len(sys.argv)>3 else 4
at={}
for i,(p,c) in enumerate(H): at[(p,c)]=i
bad=runs=un=0; start=None
for l in open(sys.argv[2]):
    m=re.search(r'k=5 a=([0-9a-f]+) b=(\d+)',l)
    if m: start=(int(m.group(1),16)&~1,int(m.group(2))); continue
    m=re.search(r'k=3 a=([0-9a-f]+) b=(\d+) c=(\d+)',l)
    if m and start:
        pc,n,x=int(m.group(1),16)&~1,int(m.group(2)),int(m.group(3)); runs+=1
        j=at.get((start[0],start[1]+off))
        if j is None: un+=1; continue
        hc=H[j+n][1]-H[j][1]
        if hc!=n+x:
            bad+=1
            if bad<=6:
                print(f"pc={pc:08x} n={n} native={n+x} host={hc} next_host={H[j+n][0]:08x}")
                print('   ',' '.join(f"{H[i][0]&0xffff:04x}:{H[i+1][1]-H[i][1]}" for i in range(j,min(j+n+1,j+40))))
print("runs",runs,"unaligned",un,"mismatches",bad)
