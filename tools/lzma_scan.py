#!/usr/bin/env python3
"""Find and decode LZMA 'alone' streams embedded in the image."""
import sys, struct, lzma, os

d = open(sys.argv[1],'rb').read()
outdir = sys.argv[2]
os.makedirs(outdir, exist_ok=True)

# LZMA-alone header: 0x5d props, 4-byte dict, 8-byte uncompressed size
cands = []
start = 0
while True:
    i = d.find(b'\x5d\x00\x00\x00\x02', start)
    if i < 0: break
    start = i+1
    props = d[i]
    dic = struct.unpack_from('<I', d, i+1)[0]
    usize = struct.unpack_from('<Q', d, i+5)[0] if i+13 <= len(d) else 0
    cands.append((i, dic, usize))
print(f'{len(cands)} candidate headers')
for i, dic, usize in cands:
    print(f'0x{i:07x} dict=0x{dic:x} usize=0x{usize:x} ({usize})')

for i, dic, usize in cands:
    if not (0 < usize < 0x800000):
        continue
    try:
        dec = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE)
        out = dec.decompress(d[i:], max_length=usize+16)
    except Exception as e:
        print(f'0x{i:07x} FAIL {e}')
        continue
    print(f'0x{i:07x} -> {len(out)} bytes (declared {usize}), eof={dec.eof}')
    if len(out) > 64 and (dec.eof or abs(len(out)-usize) < 4096):
        open(os.path.join(outdir, f'lzma_{i:07x}_{len(out):x}.bin'),'wb').write(out)
