#!/usr/bin/env python3
"""Read and decode the C27i LCD framebuffer through the ROM monitor.

The kernel console draws an 8x8 font at 128x160.  This reads a slice of the
framebuffer out of PSRAM/LCD memory and recovers the text, which is useful
when printing to the LCD continues but the PSRAM log stops.

    python3 tools/lcdread.py                 # bottom 8 text rows
    python3 tools/lcdread.py --rows 20       # whole screen
    python3 tools/lcdread.py --save /tmp/opencode/lcd.bin
"""
import argparse
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
sys.path.insert(0, os.path.abspath(os.path.join(ROOT, "..")))

import c27mon as C  # noqa: E402

FB = 0x023FF000
W = 128
STRIDE = 256          # bytes per pixel row
H = 160

FONT_C = os.path.join(ROOT, "kernel", "blackroolinux", "blackroo",
                      "arch", "mipsnommu", "c27i", "font8x8.h")


def load_font():
    txt = open(FONT_C).read()
    body = txt[txt.index("{"):]
    glyphs = []
    for m in re.finditer(r"\{([^}]*)\}", body):
        vals = [int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", m.group(1))]
        if len(vals) == 8:
            glyphs.append(vals)
    if len(glyphs) != 95:
        raise SystemExit("font parse: got %d glyphs" % len(glyphs))
    return glyphs


def read_fb(m, start, length, chunk=256):
    out = bytearray()
    while len(out) < length:
        n = min(chunk, length - len(out))
        prev = None
        got = None
        for attempt in range(12):
            try:
                cur = m.read_block(FB + start + len(out), n)
            except Exception:
                time.sleep(0.02)
                continue
            if prev is not None and cur == prev:
                got = cur
                break
            prev = cur
        if got is None:
            got = prev
        if got is None or len(got) != n:
            raise SystemExit("read failed at offset 0x%x" % (start + len(out)))
        out += got
    return bytes(out)


def decode(fb, font, first_row, nrows):
    lines = []
    base = first_row * 8 * STRIDE
    for r in range(first_row, first_row + nrows):
        y0 = r * 8
        cells = []
        for c in range(W // 8):
            x0 = c * 8
            bits = []
            empty = True
            for yy in range(8):
                off = (y0 + yy) * STRIDE - base + x0 * 2
                row = fb[off:off + 16]
                if len(row) < 16:
                    row = row + b"\0" * (16 - len(row))
                for xx in range(8):
                    p = row[xx * 2] | (row[xx * 2 + 1] << 8)
                    if p:
                        empty = False
                    bits.append(1 if p else 0)
            if empty:
                cells.append(" ")
                continue
            best, bestd = "?", 999
            for i, g in enumerate(font):
                d = 0
                for yy in range(8):
                    for xx in range(8):
                        want = 1 if (g[yy] & (0x80 >> xx)) else 0
                        if want != bits[yy * 8 + xx]:
                            d += 1
                if d < bestd:
                    bestd, best = d, chr(32 + i)
            cells.append(best)
        lines.append("".join(cells).rstrip())
    return lines


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rows", type=int, default=8,
                    help="number of 8-pixel text rows from the bottom (default 8)")
    ap.add_argument("--save", help="save the raw framebuffer slice")
    args = ap.parse_args()

    nrows = max(1, min(20, args.rows))
    first = 20 - nrows
    start = first * 8 * STRIDE
    length = nrows * 8 * STRIDE

    m = C.Monitor(timeout_ms=2500)
    try:
        fb = read_fb(m, start, length)
    finally:
        try:
            m.close()
        except Exception:
            pass

    if args.save:
        with open(args.save, "wb") as f:
            f.write(fb)
        print("saved %d bytes to %s" % (len(fb), args.save))

    font = load_font()
    lines = decode(fb, font, first, nrows)
    print("-" * 16)
    for line in lines:
        print("|%-16s|" % line)
    print("-" * 16)
    return 0


if __name__ == "__main__":
    sys.exit(main())
