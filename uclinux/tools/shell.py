#!/usr/bin/env python3
"""Load and start the interactive C27i console (RAM only, no flash writes).

The payload never returns while you are using it, so this script only starts
it, waits for the monitor's start event, and detaches.  Press '7' then OK on
the phone (or type 'exit') to return to the ROM monitor.
"""

import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
sys.path.insert(0, os.path.abspath(os.path.join(ROOT, "..")))

import c27mon as C  # noqa: E402

LOAD = 0x02500000
ENTRY = 0xA2500000
SCRATCH = 0x027E0000
ALIVE = 0x01C000B0
WDT_CTRL = 0x01A02008
WDT_LOAD = 0x01A0200C
WDT_KICK = 0x00010000
ARG = 0x5004          # 0x1000 PSRAM stack | 0x4000 shell | stage 4
A0, A4, A8, AC = 0x01C000A0, 0x01C000A4, 0x01C000A8, 0x01C000AC


def open_mon(timeout=40):
    end = time.time() + timeout
    while time.time() < end:
        try:
            return C.Monitor(timeout_ms=4000)
        except BaseException:
            pass
        time.sleep(1.2)
    raise SystemExit("monitor did not open")


def wr(m, addr, val, n=6):
    for _ in range(n):
        m.write32(addr, val)
        time.sleep(0.05)


def load(m, data):
    """Load without block-read verification: large bulk reads are the fragile
    path on this monitor.  Writes are fire-and-forget, so pace them and then
    spot-check a few words with 4-byte control reads."""
    off = 0
    while off < len(data):
        n = min(512, len(data) - off)
        m.write_block(LOAD + off, data[off:off + n])
        off += n
        time.sleep(0.006)
    time.sleep(0.1)
    bad = 0
    for off in range(0, len(data), 4096):
        w = data[off:off + 4]
        if len(w) < 4:
            w = w + b"\0" * (4 - len(w))
        if m.read32(LOAD + off) != int.from_bytes(w, "little"):
            bad += 1
    return bad


def main():
    data = open(os.path.join(ROOT, "build", "minikernel.bin"), "rb").read()
    print("image: %d bytes" % len(data))

    m = open_mon()
    try:
        m.write32(SCRATCH, 0xA5A5C3C3)
        time.sleep(0.05)
        if m.read32(SCRATCH) != 0xA5A5C3C3:
            print("phone is busy; power-cycle and hold '0'")
            return 1
        print("alive 0x%08x" % m.read32(ALIVE))

        m.write32(WDT_LOAD, 0x00FFFFFE)
        m.write32(WDT_CTRL, WDT_KICK)
        bad = load(m, data)
        print("image loaded at 0x%08x (spot-check bad=%d)" % (LOAD, bad))

        wr(m, AC, ARG)
        wr(m, A4, ENTRY)
        wr(m, A8, 0)
        wr(m, A0, 0xFF)
        m.usb.drain(0.3)
        m.write_internal8(5, 0xFF)
        print("start:", m.wait_event(0xFF000004, 8000))
    finally:
        m.close()

    print()
    print("=== C27i CONSOLE STARTED (100 Hz kernel tick live) ===")
    print("  login:  just press OK (any name works)")
    print("  then key + OK runs a command:")
    print("    1 help   2 dmesg   3 free")
    print("    4 uname  5 kpd     6 clear")
    print("    7 exit   8 uptime  9 jiffies")
    print("  type 'sleep 2000' to wait 2 s on the tick")
    print("  '*' backspace; wait ~1 s to commit a letter")
    print("======================================================")
    return 0


if __name__ == "__main__":
    sys.exit(main())
