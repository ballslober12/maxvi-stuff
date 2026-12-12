#!/usr/bin/env python3
"""Binwalk-lite: signature scan + entropy map for a firmware blob."""
import sys, math, struct, collections

SIGS = {
    'gzip':      b'\x1f\x8b\x08',
    'zlib-best': b'\x78\xda',
    'zlib-def':  b'\x78\x9c',
    'zlib-fast': b'\x78\x01',
    'xz':        b'\xfd7zXZ\x00',
    '7z':        b'7z\xbc\xaf\x27\x1c',
    'zip':       b'PK\x03\x04',
    'rar':       b'Rar!\x1a\x07',
    'bzip2':     b'BZh',
    'lz4':       b'\x04\x22\x4d\x18',
    'lzma':      b'\x5d\x00\x00',
    'png':       b'\x89PNG\r\n\x1a\n',
    'jpg':       b'\xff\xd8\xff',
    'gif':       b'GIF89a',
    'bmp':       b'BM',
    'riff':      b'RIFF',
    'midi':      b'MThd',
    'amr':       b'#!AMR',
    'mp3id3':    b'ID3',
    'fat16':     b'FAT16   ',
    'fat12':     b'FAT12   ',
    'sqlite':    b'SQLite format 3\x00',
    'elf':       b'\x7fELF',
    'uboot':     b'U-Boot',
    'mocor':     b'MOCOR',
    'pxtel':     b'PIXTEL',
    'nucleus':   b'Nucleus',
    'sprd':      b'SPRD',
    'rdafs':     b'RDAFS',
    'ffs':       b'FFS',
    'tar':       None,
}

def entropy(b):
    if not b:
        return 0
    c = collections.Counter(b)
    return -sum((n/len(b))*math.log2(n/len(b)) for n in c.values())

def main():
    path = sys.argv[1]
    data = open(path, 'rb').read()
    print(f'file: {path} size=0x{len(data):x}')
    print('\n== signature hits ==')
    for name, sig in SIGS.items():
        if sig is None:
            continue
        start = 0
        hits = []
        while True:
            i = data.find(sig, start)
            if i < 0:
                break
            hits.append(i)
            start = i + 1
            if len(hits) >= 12:
                break
        if hits:
            print(f'{name:10s} x{len(hits):<3d} @ ' + ', '.join(f'0x{h:x}' for h in hits[:10]))
    print('\n== 16 KiB entropy map (only >6.5 or <1.0 shown, plus section changes) ==')
    step = 0x4000
    prev = None
    for off in range(0, len(data), step):
        e = entropy(data[off:off+step])
        flag = e > 7.0 or e < 0.5
        if flag or prev is None or abs(e - prev) > 1.5:
            print(f'0x{off:08x}  {e:5.2f}  {"#"*int(e*8)}')
        prev = e

if __name__ == '__main__':
    main()
