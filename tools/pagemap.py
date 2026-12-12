#!/usr/bin/env python3
import sys, struct, math, collections

def ent(b):
    if not b: return 0
    c = collections.Counter(b); n=len(b)
    return -sum((v/n)*math.log2(v/n) for v in c.values())

d = open(sys.argv[1],'rb').read()
base = 0x08000000
P = 0x1000
print(' page     entropy ascii%  ptrs  zeros%  first-bytes')
for off in range(0, len(d), P):
    p = d[off:off+P]
    if len(p) < P: break
    e = ent(p)
    asc = sum(1 for b in p if 32<=b<127 or b in (9,10,13))/len(p)
    ptrs = sum(1 for i in range(0,len(p)-3,4) if 0x08000000 <= struct.unpack_from('<I',p,i)[0] < 0x08400000)
    z = p.count(0)/len(p)
    if e>7.5 and ptrs<20:
        tag='COMPRESSED'
    elif z>0.5:
        tag='ZERO'
    elif asc>0.6:
        tag='TEXT'
    elif ptrs>40:
        tag='PTRTABLE'
    elif e<3.5:
        tag='LOWENT'
    else:
        tag=''
    print(f'{off:07x} {e:5.2f} {asc*100:5.1f} {ptrs:5d} {z*100:5.1f}  {p[:8].hex()} {tag}')
