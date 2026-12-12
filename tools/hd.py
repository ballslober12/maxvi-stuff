#!/usr/bin/env python3
import sys
f, off, n = sys.argv[1], int(sys.argv[2], 0), int(sys.argv[3], 0)
d = open(f, 'rb').read()[off:off+n]
for i in range(0, len(d), 16):
    row = d[i:i+16]
    hexs = ' '.join(f'{b:02x}' for b in row)
    asc = ''.join(chr(b) if 32 <= b < 127 else '.' for b in row)
    print(f'{off+i:08x}  {hexs:<47}  |{asc}|')
