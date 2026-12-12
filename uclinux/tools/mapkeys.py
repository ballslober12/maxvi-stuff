#!/usr/bin/env python3
"""Turn a capture buffer into keymap lines.

Expected press order (what the capture instructions ask for):
    0 1 2 3 4 5 6 7 8 9 * # OK

The payload records every debounced change, so each physical press is one
nonzero entry followed by a zero entry.  We take the nonzero entries in order
and pair them with the expected keys.  If the counts disagree we print the raw
sequence and refuse to guess.
"""

import sys

sys.path.insert(0, '/home/ballslover/f/maxvi')
import c27mon as C

BUF = 0x02700000
MAGIC = 0x4B455943
EXPECTED = list("0123456789*#") + ["O"]


def main():
    m = C.Monitor(timeout_ms=4000)
    try:
        raw = m.read_block(BUF, 4 + 2 * 130 * 4)
    finally:
        m.close()

    w = [int.from_bytes(raw[i:i + 4], 'little') for i in range(0, len(raw), 4)]
    magic, cnt = w[0], w[1]
    print("magic=0x%08x count=%d" % (magic, cnt))
    if magic != MAGIC:
        print("no capture")
        return 1

    presses = []
    for k in range(min(cnt, 130)):
        k0, k1 = w[4 + k * 2], w[5 + k * 2]
        if k0 or k1:
            presses.append((k0, k1))

    print("nonzero presses: %d" % len(presses))
    for i, (k0, k1) in enumerate(presses):
        print("  %2d  K0=0x%08x K1=0x%08x" % (i, k0, k1))

    if len(presses) != len(EXPECTED):
        print()
        print("expected %d presses, got %d -- not mapping automatically"
              % (len(EXPECTED), len(presses)))
        return 2

    print()
    print("static const struct keyent keymap[] = {")
    for ch, (k0, k1) in zip(EXPECTED, presses):
        print("    { 0x%08xu, 0x%08xu, '%s' }," % (k0, k1, ch))
    print("};")
    return 0


if __name__ == "__main__":
    sys.exit(main())
