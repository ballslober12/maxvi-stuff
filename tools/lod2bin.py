#!/usr/bin/env python3
"""Parse a Spreadtrum .lod (hex ASCII) firmware dump into a flat binary image.

Format:
  #$key=value      -- header metadata
  @ADDR            -- 32-bit base address (big-endian text, e.g. @08000000)
  12345678         -- 4 bytes, big-endian hex per line (32-bit words)
"""
import sys, os, re, json

def parse(path):
    meta = {}
    blocks = []          # (addr, bytes)
    cur = None
    curbuf = bytearray()
    with open(path, 'r', errors='replace') as f:
        for ln, line in enumerate(f, 1):
            line = line.strip()
            if not line:
                continue
            if line.startswith('#$'):
                k, _, v = line[2:].partition('=')
                meta[k.strip()] = v.strip()
                continue
            if line.startswith('#'):
                continue
            if line.startswith('@'):
                if cur is not None:
                    blocks.append((cur, bytes(curbuf)))
                cur = int(line[1:], 16)
                curbuf = bytearray()
                continue
            if cur is None:
                continue
            if re.fullmatch(r'[0-9a-fA-F]{1,8}', line):
                # each line is a 32-bit WORD VALUE; memory is little-endian
                import struct
                curbuf += struct.pack('<I', int(line, 16))
            else:
                print(f'! line {ln}: unexpected {line[:40]!r}', file=sys.stderr)
        if cur is not None:
            blocks.append((cur, bytes(curbuf)))
    return meta, blocks

def main():
    src = sys.argv[1]
    out = sys.argv[2] if len(sys.argv) > 2 else None
    meta, blocks = parse(src)
    base = int(meta.get('base', '0x0'), 16)
    lo = min(a for a, _ in blocks)
    hi = max(a + len(b) for a, b in blocks)
    print('meta:')
    for k, v in meta.items():
        print(f'  {k} = {v}')
    print(f'blocks: {len(blocks)}  span: 0x{lo:08x}-0x{hi:08x} ({(hi-lo)/1024:.1f} KiB)')
    gaps = []
    prev_end = lo
    for a, b in sorted(blocks):
        if a > prev_end:
            gaps.append((prev_end, a))
        prev_end = max(prev_end, a + len(b))
    print(f'gaps: {[(f"0x{x:08x}", f"0x{y:08x}", y-x) for x, y in gaps]}')
    if out:
        img = bytearray(b'\xff' * (hi - lo))
        for a, b in blocks:
            img[a - lo:a - lo + len(b)] = b
        with open(out, 'wb') as f:
            f.write(img)
        # block map for later carving
        with open(out + '.map.json', 'w') as f:
            json.dump({'meta': meta, 'base': lo, 'blocks': [[a, len(b)] for a, b in blocks]}, f, indent=1)
        print(f'wrote {out}: {len(img)} bytes')

if __name__ == '__main__':
    main()
