#!/usr/bin/env python3
"""Run the keypad capture and verify it via the return marker.

The monitor can ignore mailbox writes while a payload runs, and the SRAM
readback is unreliable.  The capture payload returns 0x5a000c00|count, which is
the authoritative signal that the capture arg (0x3004) was actually used.  If
the arg write was lost, the previous arg (which has bit 31 set) makes the
payload echo instantly instead, so a failed attempt is harmless.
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
BUF = 0x02700000
SCRATCH = 0x027E0000
ALIVE = 0x01C000B0
WDT_CTRL = 0x01A02008
WDT_LOAD = 0x01A0200C
WDT_KICK = 0x00010000
ARG = 0x3004
MAGIC = 0x4B455943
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


def fresh(addr, timeout=20):
    end = time.time() + timeout
    while time.time() < end:
        try:
            m = open_mon(5)
            try:
                return m.read32(addr)
            finally:
                m.close()
        except Exception:
            pass
        time.sleep(0.4)
    return None


def dump():
    m = open_mon()
    try:
        raw = m.read_block(BUF, 4 + 2 * 130 * 4)
    finally:
        m.close()
    w = [int.from_bytes(raw[i:i + 4], "little") for i in range(0, len(raw), 4)]
    magic, cnt, idle0, idle1 = w[0], w[1], w[2], w[3]
    print("magic=0x%08x count=%d idle0=0x%08x idle1=0x%08x"
          % (magic, cnt, idle0, idle1))
    if magic != MAGIC:
        print("capture magic missing")
        return False
    for i in range(min(cnt, 130)):
        print("  %2d  K0=0x%08x  K1=0x%08x" % (i, w[4 + i * 2], w[5 + i * 2]))
    return True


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
        if not m.write_block_checked(LOAD, data):
            print("image load failed")
            return 1
        print("image verified (%d bytes)" % len(data))

        # Arg first, then the rest; then trigger.
        wr(m, AC, ARG)
        wr(m, A4, ENTRY)
        wr(m, A8, 0)
        wr(m, A0, 0xFF)
        m.usb.drain(0.3)
        t0 = time.time()
        m.write_internal8(5, 0xFF)
        print("start:", m.wait_event(0xFF000004, 8000))
        print()
        print("=== GUIDED KEY MAP READY ===")
        print("  follow the phone screen.  It will show:")
        print("    press: 0   then 1 2 3 4 5 6 7 8 9 * # OK")
        print("  press the shown key once, release it, then wait")
        print("  for the next prompt.")
        print("============================")
        print()
        done = m.wait_event(0xFF000005, 240000)
        print("done: %s (%.1fs)" % (done, time.time() - t0))
    finally:
        m.close()

    time.sleep(0.6)
    marker = fresh(ALIVE)
    print("marker = %s" % ("0x%08x" % marker if marker is not None else None))
    if marker is None:
        return 1
    if (marker & 0xFFFFFF00) not in (0x5A000C00, 0x5A000D00):
        print("capture arg did not take effect (marker is not a capture marker)")
        print("retry, or power-cycle and hold '0' for a clean monitor")
        return 2
    return 0 if dump() else 1


if __name__ == "__main__":
    sys.exit(main())
