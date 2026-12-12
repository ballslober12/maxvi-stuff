#!/usr/bin/env python3
"""Load a flat MIPS image into PSRAM over the phone's ROM monitor and jump.

The image is expected to be linked at the same address it is loaded to.
Nothing is written to flash; the image lives only in RAM.

    python3 tools/ramrun.py build/minikernel.bin 0x02080000

The phone must be in monitor mode (USB 1e04:0900: power-cycle, hold '0' at
the Mass Storage screen).  If the image never returns, the monitor will not
come back; power-cycle the phone to recover.
"""

import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.abspath(os.path.join(HERE, "..", "..")))

import c27mon as C  # noqa: E402

DEFAULT_ADDR = 0x02080000
DEFAULT_STACK = 0x027FF000


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image")
    ap.add_argument("addr", nargs="?", default=hex(DEFAULT_ADDR))
    ap.add_argument("--stack", default=hex(DEFAULT_STACK))
    ap.add_argument("--no-exec", action="store_true", help="only load, do not jump")
    args = ap.parse_args()

    addr = int(args.addr, 0)
    stack = int(args.stack, 0)
    data = open(args.image, "rb").read()

    m = C.Monitor(timeout_ms=2500)
    try:
        print("monitor alive: 0x%08x" % m.read32(0x1C000B0))
        print("loading %d bytes -> 0x%08x" % (len(data), addr))
        m.write_block(addr, data)
        check = m.read_block(addr, min(16, len(data)))
        if check != data[:len(check)]:
            print("readback mismatch: %s" % check.hex())
            return 1
        print("readback ok")
        if args.no_exec:
            print("not executing (--no-exec)")
            return 0
        print("jumping to 0x%08x, stack 0x%08x" % (addr, stack))
        print("(the monitor will not return if the image does not return)")
        try:
            m.execute(addr, stack, 0, verify=False)
        except Exception as e:
            print("exec path ended: %s" % e)
    finally:
        try:
            m.close()
        except Exception:
            pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
