#!/usr/bin/env python3
"""Load and run the stage-0 bare-metal image on the C27i from RAM.

Rules that keep the phone (and the host xhci controller) alive:

  * never stop the watchdog - the image kicks it
  * never issue a USB read while the image is still running
  * the image returns to the monitor after a bounded number of rounds
  * use the exec mailbox directly so we control every step

    python3 tools/runstage0.py                 # default 20000 rounds
    python3 tools/runstage0.py --rounds 500    # quick, ~1 s
    python3 tools/runstage0.py --rounds 0      # image default
"""

import argparse
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
sys.path.insert(0, os.path.abspath(os.path.join(ROOT, "..")))

import c27mon as C  # noqa: E402

# The monitor can only write the physical window, so the flat image is loaded
# at 0x02500000.  The kernel is linked at the KSEG1 uncached alias of the same
# bytes, 0xa2500000: KSEG0 data loads from PSRAM reset this core, KSEG1 does
# not.  Entries are therefore KSEG1 while loads stay physical.
LOAD = 0x02500000          # physical load address (monitor-visible)
ENTRY = 0xA2500000         # KSEG1 alias: where the image actually runs
TRAMP = 0x02580000         # obsolete I-cache trampoline (KSEG0, unused)
TRAMP_IMAGE = os.path.join(ROOT, "build", "tramp.bin")
STACK = 0x00000000         # 0 = let start.S install its own stack
ALIVE = 0x01C000B0
# Real watchdog block (verified from the Coolsand SDK): control +8, load +12.
# 0x01a00020 is a different peripheral and kicking it does nothing.
WDT_CTRL = 0x01A02008
WDT_LOAD = 0x01A0200C
WDT_KICK = 0x00010000


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--image", default=os.path.join(ROOT, "build", "minikernel.bin"))
    ap.add_argument("--rounds", type=lambda s: int(s, 0), default=20000,
                    help="exec argument (a0) = polling rounds; 0 = image default")
    ap.add_argument("--wait", type=float, default=60.0,
                    help="max seconds to wait for the image to return")
    ap.add_argument("--entry", type=lambda s: int(s, 0), default=None,
                    help="execution entry address (default: KSEG1 0xa2500000)")
    ap.add_argument("--tramp", action="store_true",
                    help="enter via the obsolete KSEG0 I-cache trampoline")
    ap.add_argument("--no-tramp", action="store_true",
                    help="(compatibility) enter the image directly")
    args = ap.parse_args()
    if args.entry is not None:
        entry = args.entry
    elif args.tramp:
        entry = TRAMP
    else:
        entry = ENTRY

    data = open(args.image, "rb").read()
    print("image %s  %d bytes" % (args.image, len(data)))

    try:
        m = C.Monitor(timeout_ms=3000)
    except SystemExit as e:
        print("monitor not available: %s" % e)
        print("power-cycle the phone, boot, and hold '0' at the Mass Storage screen")
        return 1

    try:
        print("alive 0x%08x" % m.read32(ALIVE))

        # Pre-flight: the real watchdog block must be readable before we touch
        # it.  If this bus-errors, stop instead of guessing.
        try:
            ctrl = m.read32(WDT_CTRL)
            load = m.read32(WDT_LOAD)
            print("WDT ctrl=0x%08x load=0x%08x%s"
                  % (ctrl, load, " (running)" if ctrl & 8 else " (stopped)"))
        except (IOError, OSError) as e:
            print("cannot read watchdog at 0x%08x: %s" % (WDT_CTRL, e))
            return 1

        # Program a long watchdog period and kick it, so a slow payload gets
        # the maximum possible margin.  (The image reprograms it too.)
        m.write32(WDT_LOAD, 0x00FFFFFE)
        m.write32(WDT_CTRL, WDT_KICK)

        # Fire-and-forget writes can time out silently, so retry until the
        # whole image reads back correctly.
        if not m.write_block_checked(LOAD, data):
            print("READBACK MISMATCH (image never verified)")
            return 1
        print("loaded and verified at 0x%08x" % LOAD)

        if entry == TRAMP:
            tramp = open(TRAMP_IMAGE, "rb").read()
            m.write_block(TRAMP, tramp)
            if m.read_block(TRAMP, len(tramp)) != tramp:
                print("TRAMPOLINE READBACK MISMATCH")
                return 1
            print("trampoline %d bytes at 0x%08x (I-cache invalidate)" %
                  (len(tramp), TRAMP))

        print("launching: entry=0x%08x rounds=%d, sp=%s" %
              (entry, args.rounds,
               "image default" if not STACK else hex(STACK)))

        # flush any stale packets before the trigger
        m.usb.drain(0.3)

        # Verify the mailbox stuck before triggering: a dropped write would
        # silently re-run with the previous entry/stack/arg.
        if not m.set_mailbox(entry, STACK, args.rounds):
            print("exec mailbox did not verify; not triggering")
            return 1
        t0 = time.time()
        m.write_internal8(5, 0xFF)

        start = m.wait_event(0xFF000004, 8000)
        print("start event: %s  (%.2fs)" % (start, time.time() - t0))
        if not start:
            print("no start event; not launching reads")
            return 1

        # The done event is a one-slot mailbox in the monitor; a very fast
        # payload can return before the USB task consumes the start event, in
        # which case the done event is dropped.  Wait briefly for it, then
        # fall through to a read that blocks until the monitor is free.
        try:
            done = m.wait_event(0xFF000005, min(3000, int(args.wait * 1000)))
            print("done event:  %s  (%.2fs)" % (done, time.time() - t0))
        except (IOError, OSError) as e:
            print("USB dropped during payload (%.2fs): %s" % (time.time() - t0, e))
            print("the phone reset; power-cycle and hold '0' to get the monitor back")
            return 1

        # Reads poll in 100 ms slices with a single overall budget, so a slow
        # image cannot produce the cancelled-URB xhci wedge.
        m.timeout_ms = int(args.wait * 1000)
        try:
            v = m.read32(ALIVE)
            print("alive after 0x%08x  (%.2fs)" % (v, time.time() - t0))
        except (IOError, OSError) as e:
            print("monitor not answering after %.1fs: %s" % (args.wait, e))
            print("phone is probably still running the image; look at its screen")
            return 1

        if done:
            print("RESULT: image ran and returned to the monitor")
        else:
            print("RESULT: no done event (image may still be running or the")
            print("        event mailbox was busy; check the phone screen)")
        return 0
    finally:
        try:
            m.close()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())
