#!/usr/bin/env python3
"""Prove which exec argument the monitor's ROM stub actually received.

The monitor's mailbox writes are occasionally lost, which silently re-runs the
previous payload configuration.  The kernel has an echo mode: if bit 31 of the
argument is set it returns the argument verbatim, so the value left at
0x01c000b0 must equal the value we asked for.

  python3 tools/argprobe.py 0x1234      # sends 0x80001234, expects it back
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
ALIVE = 0x01C000B0
WDT_CTRL = 0x01A02008
WDT_LOAD = 0x01A0200C
WDT_KICK = 0x00010000


def read_marker(timeout_s=12.0):
    """Read the return marker from a fresh session (avoids stream desync)."""
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        try:
            m = C.Monitor(timeout_ms=3000)
            try:
                return m.read32(ALIVE)
            finally:
                m.close()
        except Exception:
            time.sleep(0.5)
    return None


def main():
    payload = int(sys.argv[1], 0) if len(sys.argv) > 1 else 0x00000001
    arg = 0x80000000 | (payload & 0x7FFFFFFF)
    image = os.path.join(ROOT, "build", "minikernel.bin")
    data = open(image, "rb").read()
    print("image %s  %d bytes" % (image, len(data)))
    print("requested arg = 0x%08x" % arg)

    m = C.Monitor(timeout_ms=4000)
    try:
        print("alive 0x%08x" % m.read32(ALIVE))
        m.write32(WDT_LOAD, 0x00FFFFFE)
        m.write32(WDT_CTRL, WDT_KICK)
        if not m.write_block_checked(LOAD, data):
            print("image load never verified")
            return 1
        print("loaded and verified at 0x%08x" % LOAD)

        m.usb.drain(0.3)
        m.set_mailbox(ENTRY, 0, arg)
        t0 = time.time()
        m.write_internal8(5, 0xFF)
        print("start event: %s" % m.wait_event(0xFF000004, 8000))
        print("done event:  %s  (%.2fs)" % (
            m.wait_event(0xFF000005, 5000), time.time() - t0))
    finally:
        try:
            m.close()
        except Exception:
            pass

    # Give the monitor a moment, then read the marker from a clean session.
    time.sleep(1.0)
    marker = read_marker()
    if marker is None:
        print("no marker: monitor not answering (payload still running?)")
        return 1
    print("marker = 0x%08x" % marker)
    if marker == arg:
        print("MATCH: the stub received the requested argument")
        return 0
    print("MISMATCH: the stub used a different argument (write was lost)")
    return 2


if __name__ == "__main__":
    sys.exit(main())
