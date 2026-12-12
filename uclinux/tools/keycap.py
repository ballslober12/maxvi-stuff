#!/usr/bin/env python3
"""Capture C27i keypad bitmaps into PSRAM and print the sequence.

The monitor ignores mailbox writes while a payload is running, and the return
marker at 0x01c000b0 keeps its *previous* value during a run, so "is the phone
busy?" cannot be answered by reading that word.  Instead we probe with a
scratch PSRAM write: if it does not stick, the monitor is not servicing the
command loop and we wait.

  python3 tools/keycap.py            # capture, prompt for keys
  python3 tools/keycap.py --dump     # just print the last capture buffer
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
ARG = 0x3004          # bit 0x1000 = PSRAM stack, 0x2000 = capture, stage 4
MAGIC = 0x4B455943


def open_mon(timeout=60):
    end = time.time() + timeout
    last = None
    while time.time() < end:
        try:
            return C.Monitor(timeout_ms=4000)
        except BaseException as e:   # SystemExit too
            last = e
        time.sleep(1.5)
    raise SystemExit("monitor did not open: %s" % last)


def is_idle(m):
    m.write32(SCRATCH, 0xA5A5C3C3)
    time.sleep(0.05)
    return m.read32(SCRATCH) == 0xA5A5C3C3


def wait_idle(timeout=240):
    end = time.time() + timeout
    while time.time() < end:
        try:
            m = open_mon(10)
            try:
                if is_idle(m):
                    return True
            finally:
                m.close()
        except Exception:
            pass
        time.sleep(2)
    return False


def fresh_read(addr, timeout=20):
    end = time.time() + timeout
    while time.time() < end:
        try:
            m = open_mon(5)
            try:
                return m.read32(addr)
            finally:
                m.close()
        except Exception:
            time.sleep(0.5)
    return None


def dump_buffer():
    m = open_mon()
    try:
        raw = m.read_block(BUF, 4 + 2 * 130 * 4)
    finally:
        m.close()
    words = [int.from_bytes(raw[i:i + 4], "little")
             for i in range(0, len(raw), 4)]
    magic, cnt, idle0, idle1 = words[0], words[1], words[2], words[3]
    print("magic=0x%08x count=%d idle0=0x%08x idle1=0x%08x"
          % (magic, cnt, idle0, idle1))
    if magic != MAGIC:
        print("capture magic missing")
        return 1
    for i in range(min(cnt, 130)):
        print("  %2d  K0=0x%08x  K1=0x%08x" % (i, words[4 + i * 2],
                                                words[5 + i * 2]))
    return 0


def main():
    if "--dump" in sys.argv:
        return dump_buffer()

    data = open(os.path.join(ROOT, "build", "minikernel.bin"), "rb").read()
    print("image: %d bytes" % len(data))
    if not wait_idle():
        print("monitor stayed busy; power-cycle and hold '0'")
        return 1

    # Session 1: load the image and set the exec argument.  Verify the arg
    # from a *later* session (same-session SRAM reads are unreliable).
    m = open_mon()
    try:
        print("alive 0x%08x" % m.read32(ALIVE))
        m.write32(WDT_LOAD, 0x00FFFFFE)
        m.write32(WDT_CTRL, WDT_KICK)
        if not m.write_block_checked(LOAD, data):
            print("image load never verified")
            return 1
        print("image verified at 0x%08x" % LOAD)
        m.set_mailbox(ENTRY, 0, ARG)
    finally:
        m.close()

    time.sleep(0.7)
    ac = fresh_read(0x01C000AC)
    print("arg check: 0x%08x (want 0x%08x) %s"
          % (ac if ac is not None else 0, ARG,
             "OK" if ac == ARG else "BAD"))
    if ac != ARG:
        print("argument did not stick; not triggering")
        return 1

    # Session 2: trigger without rewriting the argument.
    m = open_mon()
    try:
        if not is_idle(m):
            print("phone became busy before launch")
            return 1
        for _ in range(4):
            m.write32(0x01C000A4, ENTRY)
            time.sleep(0.04)
            m.write32(0x01C000A8, 0)
            time.sleep(0.04)
        m.write32(0x01C000A0, 0xFF)
        time.sleep(0.05)
        m.usb.drain(0.3)
        t0 = time.time()
        m.write_internal8(5, 0xFF)

        start = m.wait_event(0xFF000004, 8000)
        print("start event: %s" % start)
        if not start:
            return 1

        print()
        print("=== KEY CAPTURE READY ===")
        print("  press 0 to start (the timer begins on the first key),")
        print("  then, one every ~2 s:  1 2 3 4 5 6 7 8 9 * #  OK")
        print("=========================")
        print()

        done = m.wait_event(0xFF000005, 240000)
        print("done event: %s  (%.1fs)" % (done, time.time() - t0))
        if not done:
            print("no done event; check the phone screen")
            return 1
    finally:
        m.close()

    time.sleep(0.5)
    return dump_buffer()


if __name__ == "__main__":
    sys.exit(main())
