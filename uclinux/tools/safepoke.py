#!/usr/bin/env python3
"""Cache-safe payload runner for the C27i ROM monitor.

The ROM exec stub invalidates only the D-cache.  A payload loaded at an
address that previously executed code can run stale I-cache instructions.
This tool:

  1. optionally runs a tiny I-cache invalidate payload at a fresh SRAM slot,
  2. loads the real payload at a different fresh slot,
  3. executes it and optionally waits for a marker word.

Slots live in SRAM 0x1c0c000..0x1c0d700, below the stack at 0x1c0e000.
After a power cycle the I-cache is cold; run with --reset to restart at slot 0.

    python3 tools/safepoke.py payload.bin --reset
    python3 tools/safepoke.py payload.bin --arg 1000000 --marker 0x2500000
"""

import argparse
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.abspath(os.path.join(HERE, "..", "..")))

import c27mon as C  # noqa: E402

BASE = 0x1C0C000
SLOT = 0x100
NSLOTS = 8
STACK = 0x1C0E000
STATE = os.path.join("/tmp/opencode", "payload_slot")

# 0xbc000001 = cache 0,1($zero): invalidate I-cache on this core
ICACHE_FLUSH = bytes.fromhex("010000bc0800e00300000000")


def next_slot(reset=False):
    n = 0
    if not reset:
        try:
            n = int(open(STATE).read().strip())
        except Exception:
            n = 0
    n = (n + 1) % NSLOTS
    try:
        open(STATE, "w").write(str(n))
    except Exception:
        pass
    return n


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image")
    ap.add_argument("--arg", default="0", help="value passed in $a0")
    ap.add_argument("--stack", default=hex(STACK))
    ap.add_argument("--marker", help="address to poll after execution")
    ap.add_argument("--reset", action="store_true", help="restart slot counter (cold cache)")
    ap.add_argument("--no-flush", action="store_true", help="skip I-cache invalidate")
    args = ap.parse_args()

    data = open(args.image, "rb").read()
    arg = int(args.arg, 0)
    stack = int(args.stack, 0)

    try:
        m = C.Monitor(timeout_ms=2000)
    except SystemExit as e:
        print("monitor not available: %s" % e)
        print("power-cycle the phone and hold '0' at the Mass Storage screen")
        return 1

    try:
        print("alive: 0x%08x" % m.read32(0x1C000B0))

        if not args.no_flush:
            slot = next_slot(args.reset)
            addr = BASE + slot * SLOT
            print("I-cache invalidate @0x%08x" % addr)
            m.write_block(addr, ICACHE_FLUSH)
            m.execute(addr, stack, 0, verify=True)
            time.sleep(0.02)
        else:
            next_slot(args.reset)

        slot = next_slot()
        addr = BASE + slot * SLOT
        print("payload %d bytes @0x%08x  arg=0x%x" % (len(data), addr, arg))
        m.write_block(addr, data)
        if m.read_block(addr, len(data)) != data:
            print("readback mismatch")
            return 1
        # verify=True consumes the monitor's exec event packet.  It does NOT
        # wait for the payload to return, so it is safe for non-returning code.
        m.execute(addr, stack, arg, verify=True)
        print("executed")
        time.sleep(0.3)

        if args.marker:
            mkaddr = int(args.marker, 0)
            try:
                print("marker @0x%08x = 0x%08x" % (mkaddr, m.read32(mkaddr)))
            except Exception as e:
                print("marker read failed (payload may still be running): %s" % e)
        try:
            print("alive after: 0x%08x" % m.read32(0x1C000B0))
        except Exception as e:
            print("monitor did not return: %s" % e)
    finally:
        try:
            m.close()
        except Exception:
            pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
