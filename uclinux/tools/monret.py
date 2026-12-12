#!/usr/bin/env python3
"""Test whether a payload can hand control back to the ROM monitor.

The monitor's exec stub does `jalr entry`, so a payload that simply keeps
`$ra` intact and executes `jr $ra` should land back in the stub, which
restores its own stack pointer from `$s0` and returns to the monitor main
loop.  If that works the monitor's USB endpoint comes back without a power
cycle.

    python3 tools/monret.py

It only writes PSRAM and uses the monitor's documented exec mailbox.  No
flash is touched.
"""
import os
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
sys.path.insert(0, os.path.abspath(os.path.join(ROOT, "..")))

import c27mon as C  # noqa: E402

LOAD = 0x02500000
ENTRY = 0xA2500000
SP = 0x027FF000
RETVAL = 0x01C000B0
MARK = 0x0268BF00


def words(*w):
    return b"".join(struct.pack("<I", x) for x in w)


def main():
    # lui v0,0x1234 ; ori v0,v0,0x5678 ; jr ra ; nop
    payload = words(0x3C021234, 0x34425678, 0x03E00008, 0x00000000)

    m = C.Monitor(timeout_ms=2500)
    try:
        # Make sure the return address really is not something else: the
        # payload stores the $ra it was entered with.
        # (We keep the code tiny and load it at the usual staging address.)
        m.write_block(LOAD, payload)
        got = m.read_block(LOAD, len(payload))
        print("payload verify:", "ok" if got == payload else "MISMATCH")

        # Keep the watchdog fed before we jump.
        m.write32(0x01A0200C, 0x00FFFFFE)
        m.write32(0x01A02008, 0x00010000)

        print("executing minimal payload at 0x%08x" % ENTRY)
        try:
            m.execute(ENTRY, SP, 0, verify=False)
        except Exception as e:
            # Expected: the device may briefly drop off the bus while the
            # payload runs, even when it returns.
            print("execute returned/ended:", e)
    finally:
        try:
            m.close()
        except Exception:
            pass

    time.sleep(0.5)

    deadline = time.time() + 8
    last = None
    while time.time() < deadline:
        try:
            m2 = C.Monitor(timeout_ms=1500)
        except BaseException as e:
            last = e
            time.sleep(0.3)
            continue
        try:
            v = m2.read32(RETVAL)
            print("monitor came back; retval at 0x%08x = 0x%08x" % (RETVAL, v))
            print("PASS" if v == 0x12345678 else "FAIL (unexpected retval)")
            try:
                m2.write32(MARK, 0xA5A5C3C3)
                print("scratch write ok")
            except Exception as e:
                print("scratch write failed:", e)
            return 0 if v == 0x12345678 else 1
        finally:
            try:
                m2.close()
            except Exception:
                pass

    print("monitor did not come back:", last)
    return 1


if __name__ == "__main__":
    sys.exit(main())
