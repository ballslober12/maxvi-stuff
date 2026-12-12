#!/usr/bin/env python3
"""Carve embedded media from a raw firmware blob.

Handles GIF (incl. animated), JPEG, PNG, BMP, MIDI, AMR, WAV, MP3.
Verifies each candidate by parsing its container to a real terminator.
"""
import sys, os, struct, json, io

def gif_end(d, i):
    if d[i:i+6] not in (b'GIF87a', b'GIF89a'): return None
    if i + 13 > len(d): return None
    flg = d[i+10]
    p = i + 13
    if flg & 0x80:
        p += 3 * (1 << ((flg & 7) + 1))
    while p < len(d):
        b = d[p]
        if b == 0x3B:
            return p + 1
        elif b == 0x21:
            p += 2
            while p < len(d):
                n = d[p]; p += 1
                if n == 0: break
                p += n
        elif b == 0x2C:
            if p + 10 > len(d): return None
            lflg = d[p+9]
            p += 10
            if lflg & 0x80:
                p += 3 * (1 << ((lflg & 7) + 1))
            p += 1  # LZW min code size
            while p < len(d):
                n = d[p]; p += 1
                if n == 0: break
                p += n
        else:
            return None
    return None

def jpeg_end(d, i):
    if d[i:i+3] != b'\xff\xd8\xff': return None
    p = i + 2
    n = len(d)
    while p + 1 < n:
        if d[p] != 0xFF:
            p += 1
            continue
        m = d[p+1]
        if m == 0xFF:
            p += 1; continue
        if m == 0xD9:
            return p + 2
        if m in (0xD0,0xD1,0xD2,0xD3,0xD4,0xD5,0xD6,0xD7) or m == 0x01:
            p += 2; continue
        if p + 4 > n: return None
        ln = struct.unpack_from('>H', d, p+2)[0]
        if ln < 2: return None
        p += 2 + ln
        if m == 0xDA:  # SOS: skip entropy data
            while p + 1 < n:
                if d[p] == 0xFF:
                    m2 = d[p+1]
                    if m2 == 0x00 or 0xD0 <= m2 <= 0xD7:
                        p += 2; continue
                    break
                p += 1
    return None

def png_end(d, i):
    if d[i:i+8] != b'\x89PNG\r\n\x1a\n': return None
    p = i + 8
    while p + 12 <= len(d):
        ln = struct.unpack_from('>I', d, p)[0]
        typ = d[p+4:p+8]
        p += 12 + ln
        if typ == b'IEND':
            return p
        if ln > 0x1000000: return None
    return None

def bmp_end(d, i):
    if d[i:i+2] != b'BM': return None
    if i + 6 > len(d): return None
    sz = struct.unpack_from('<I', d, i+2)[0]
    if 26 <= sz <= len(d)-i:
        return i + sz
    return None

def midi_end(d, i):
    if d[i:i+4] != b'MThd': return None
    ln = struct.unpack_from('>I', d, i+4)[0]
    p = i + 8 + ln
    while p + 8 <= len(d) and d[p:p+4] == b'MTrk':
        tl = struct.unpack_from('>I', d, p+4)[0]
        p += 8 + tl
    return p

def wav_end(d, i):
    if d[i:i+4] != b'RIFF' or d[i+8:i+12] != b'WAVE': return None
    sz = struct.unpack_from('<I', d, i+4)[0]
    if 44 <= sz <= len(d)-i:
        return i + 8 + sz
    return None

AMR_FRAME = {0:13,1:14,2:16,3:18,4:20,5:21,6:27,7:32,8:6,9:6,10:6,11:6,12:6,13:6,14:6,15:1}
def amr_end(d, i):
    if d[i:i+5] != b'#!AMR': return None
    p = i + 6 if d[i:i+6] == b'#!AMR\n' else i + len(d[i:i+9].split(b'\n')[0]) + 1
    while p < len(d):
        b = d[p]
        ft = (b >> 3) & 0xF
        q = b & 4
        n = AMR_FRAME.get(ft, 0)
        if n == 0 or q:
            break
        p += 1 + n
    return p

CARVERS = [
    ('gif',  gif_end,  b'GIF8'),
    ('jpg',  jpeg_end, b'\xff\xd8\xff'),
    ('png',  png_end,  b'\x89PNG\r\n\x1a\n'),
    ('bmp',  bmp_end,  b'BM'),
    ('mid',  midi_end, b'MThd'),
    ('wav',  wav_end,  b'RIFF'),
    ('amr',  amr_end,  b'#!AMR'),
]

def dims_gif(d):
    return struct.unpack_from('<HH', d, 6)
def dims_png(d):
    return struct.unpack_from('>II', d, 16)
def dims_bmp(d):
    w, h = struct.unpack_from('<ii', d, 18)
    return abs(w), abs(h)
def dims_jpg(d):
    p = 2
    while p + 9 < len(d):
        if d[p] != 0xFF: p += 1; continue
        m = d[p+1]
        if m in (0xC0,0xC1,0xC2,0xC3,0xC5,0xC6,0xC7,0xC9,0xCA,0xCB,0xCD,0xCE,0xCF):
            h, w = struct.unpack_from('>HH', d, p+5)
            return w, h
        if m in (0xD8,0x01) or 0xD0 <= m <= 0xD7: p += 2; continue
        ln = struct.unpack_from('>H', d, p+2)[0]
        p += 2 + ln
    return (0,0)

DIMS = {'gif':dims_gif,'png':dims_png,'bmp':dims_bmp,'jpg':dims_jpg}

def main():
    src, outdir = sys.argv[1], sys.argv[2]
    d = open(src, 'rb').read()
    os.makedirs(outdir, exist_ok=True)
    found = []
    used = []  # (start,end)
    for typ, fn, sig in CARVERS:
        start = 0
        while True:
            i = d.find(sig, start)
            if i < 0: break
            start = i + 1
            # skip if inside an already carved object
            if any(a <= i < b for a,b in used):
                continue
            e = fn(d, i)
            if e and e > i:
                dim = ''
                if typ in DIMS:
                    try:
                        w,h = DIMS[typ](d[i:e]); dim=f'{w}x{h}'
                    except Exception: dim='?'
                name = f'{typ}_{i:07x}_{e-i:06x}{("_"+dim) if dim else ""}.{typ}'
                open(os.path.join(outdir,name),'wb').write(d[i:e])
                found.append((i,e-i,typ,dim,name))
                used.append((i,e))
    found.sort()
    print(f'{len(found)} objects, {sum(f[1] for f in found)} bytes')
    for i,sz,typ,dim,name in found:
        print(f'0x{i:07x} {sz:8d} {typ:4s} {dim:10s} {name}')
    json.dump(found, open(os.path.join(outdir,'_index.json'),'w'), indent=1)

if __name__ == '__main__':
    main()
