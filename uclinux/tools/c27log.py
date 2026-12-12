#!/usr/bin/env python3
"""Read the C27i Linux boot/crash log out of PSRAM.

The C27i kernel keeps its console log in PSRAM at physical 0x02684000 (top
of the staging window, reserved from the page allocator), because PSRAM
survives a watchdog reset and the ROM monitor owns USB while a payload runs.
After Linux panics or hangs, power-cycle the phone, hold '0' during boot to
reach monitor mode, and run this.  Nothing is written to flash, and this
script only reads PSRAM.

    python3 tools/c27log.py
    python3 tools/c27log.py --save boot.log
"""

import argparse
import os
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
sys.path.insert(0, os.path.abspath(os.path.join(ROOT, "..")))

import c27mon as C  # noqa: E402

LOG = 0x02684000
MAGIC = 0xC27C0DE5
HDR = 16
MAXLEN = 0x8000 - HDR
CHUNK = 64

BUSY_HINT = (
    "Could not read the monitor.  Power-cycle the phone, then hold '0'\n"
    "while it boots to reach ROM monitor mode (USB 1e04:0900)."
)


def read_bytes(m, addr, size):
    out = b""
    while len(out) < size:
        n = min(CHUNK, size - len(out))
        chunk = read_chunk(m, addr + len(out), n)
        if chunk is None or len(chunk) != n:
            break
        out += chunk
    return out


def read_chunk(m, addr, n):
    """Read one small block, requiring two identical reads.

    The monitor's bulk read path occasionally returns a single corrupted
    byte.  Reading twice and comparing turns that into a retry instead of
    a mystery in the kernel log.
    """
    prev = None
    for _ in range(8):
        got = None
        for _try in range(2):
            try:
                got = m.read_block(addr, n)
                break
            except Exception:
                time.sleep(0.05)
        if got is None:
            continue
        if prev is not None and got == prev:
            return got
        prev = got
    return prev


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--save", help="also write the raw log text to this file")
    args = ap.parse_args()

    try:
        m = C.Monitor(timeout_ms=2500)
    except BaseException as e:
        sys.exit("monitor did not open: %s\n%s" % (e, BUSY_HINT))

    try:
        raw = read_bytes(m, LOG, HDR)
        if len(raw) < HDR:
            sys.exit("short read of log header (%d bytes)" % len(raw))
        magic, length, seq, _pad = struct.unpack("<IIII", raw)
        if magic != MAGIC:
            print("warning: log header magic is 0x%08x, expected 0x%08x"
                  % (magic, MAGIC))
            print("         (reading anyway; the text is NUL terminated)")
        else:
            print("C27i Linux log: %d bytes (seq %d)" % (length, seq))
        print("-" * 60)

        # The kernel writes the text NUL terminated and keeps its own write
        # position, so the length field is not trusted and not needed.
        text = b""
        while len(text) < MAXLEN:
            chunk = read_chunk(m, LOG + HDR + len(text),
                               min(CHUNK, MAXLEN - len(text)))
            if not chunk:
                break
            nul = chunk.find(b"\0")
            if nul >= 0:
                text += chunk[:nul]
                break
            text += chunk

        sys.stdout.write(text.decode("utf-8", "replace"))
        if text and not text.endswith(b"\n"):
            sys.stdout.write("\n")
        print("-" * 60)
        print("read %d bytes of text" % len(text))
        if args.save:
            with open(args.save, "wb") as f:
                f.write(text)
            print("saved to %s" % args.save)
    finally:
        try:
            m.close()
        except Exception:
            pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
