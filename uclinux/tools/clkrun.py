#!/usr/bin/env python3
"""Load the minikernel and run one command, reading results via small control
transfers only.

The C27i ROM monitor's bulk endpoints can wedge (especially after a payload
takes a USB interrupt).  Large bulk reads then time out even though the CPU
and the monitor are healthy.  This tool loads without block-read verification,
triggers the exec mailbox, waits the expected wall time, then reads the
payload's persisted results (VSCRATCH) with 4-byte reads, and performs a
host-side USB reset if the endpoint is wedged.

Usage:
    python3 tools/clkrun.py "clkdemo 2"
    python3 tools/clkrun.py --no-load "clkdemo 2"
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
CMD = 0x02680000
SCRATCH = 0x027E0000
WDT_CTRL = 0x01A02008
WDT_LOAD = 0x01A0200C
WDT_KICK = 0x00010000
A0, A4, A8, AC = 0x01C000A0, 0x01C000A4, 0x01C000A8, 0x01C000AC
ARG = 0x9004
VSCRATCH = 0xA2683010
RES = dict(jiffies=56, other=57, pend=58, cause=59, up_delta=60,
           up0=61, up1=62, marker=63)


def usbreset():
    import ctypes
    import ctypes.util
    lib = ctypes.CDLL(ctypes.util.find_library("usb-1.0"))
    ctx = ctypes.c_void_p()
    lib.libusb_init(ctypes.byref(ctx))
    lib.libusb_open_device_with_vid_pid.restype = ctypes.c_void_p
    lib.libusb_reset_device.argtypes = [ctypes.c_void_p]
    lib.libusb_close.argtypes = [ctypes.c_void_p]
    h = lib.libusb_open_device_with_vid_pid(ctx, 0x1E04, 0x0900)
    if h:
        lib.libusb_reset_device(h)
        lib.libusb_close(h)
    lib.libusb_exit(ctx)
    time.sleep(2.0)


def idle(m):
    try:
        m.write32(SCRATCH, 0xA5A5C3C3)
        time.sleep(0.03)
        return m.read32(SCRATCH) == 0xA5A5C3C3
    except Exception:
        return False


def load(m):
    data = open(os.path.join(ROOT, "build", "minikernel.bin"), "rb").read()
    off = 0
    while off < len(data):
        n = min(512, len(data) - off)
        m.write_block(LOAD + off, data[off:off + n])
        off += n
        time.sleep(0.006)
    time.sleep(0.1)
    # Spot-check with control reads (large bulk reads are the fragile path).
    bad = 0
    for off in range(0, len(data), 4096):
        w = data[off:off + 4]
        if len(w) < 4:
            w = w + b"\0" * (4 - len(w))
        if m.read32(LOAD + off) != int.from_bytes(w, "little"):
            bad += 1
    print("loaded %d bytes, spot-check bad=%d" % (len(data), bad))
    return len(data)


def trigger(m, arg):
    for _ in range(4):
        m.write32(A4, ENTRY)
        time.sleep(0.02)
        m.write32(A8, 0)
        m.write32(A0, 0xFF)
        time.sleep(0.02)
        m.write32(AC, arg)
        time.sleep(0.03)
    m.write_internal8(5, 0xFF)


def read_results(m, tries=8):
    for attempt in range(tries):
        try:
            vals = {}
            for name, idx in RES.items():
                vals[name] = m.read32(VSCRATCH + idx * 4)
            if vals["marker"] == 0xC1C00001:
                return vals
        except Exception:
            pass
        time.sleep(0.7)
    return None


def main():
    no_load = "--no-load" in sys.argv
    wait = 3.0
    argv = []
    i = 1
    while i < len(sys.argv):
        if sys.argv[i] == "--no-load":
            i += 1
        elif sys.argv[i] == "--wait":
            wait = float(sys.argv[i + 1])
            i += 2
        else:
            argv.append(sys.argv[i])
            i += 1
    if not argv:
        raise SystemExit(__doc__)
    cmd = argv[0]

    m = C.Monitor(timeout_ms=2500)
    if not idle(m):
        raise SystemExit("monitor not idle (power-cycle the phone)")
    m.write32(WDT_LOAD, 0x00FFFFFE)
    m.write32(WDT_CTRL, WDT_KICK)
    if not no_load:
        load(m)

    # Clear the persistence marker before running.
    m.write32(VSCRATCH + RES["marker"] * 4, 0)
    m.write_block(CMD, cmd.encode()[:255] + b"\0")
    m.write32(0x02681000, 0)      # OUT[0] = 0
    time.sleep(0.05)
    trigger(m, ARG)
    print("triggered: %s" % cmd)

    # Wait for the payload to finish without hammering the monitor.
    time.sleep(wait)
    vals = read_results(m)
    if vals is None:
        print("no results yet; resetting USB and retrying")
        m.close()
        usbreset()
        m = C.Monitor(timeout_ms=2500)
        vals = read_results(m)
    if vals is None:
        print("FAILED: no result marker (payload stuck or monitor dead)")
        m.close()
        return 2

    names = ["jiffies", "other", "pend", "cause", "up_delta", "up0", "up1"]
    for n in names:
        v = vals[n]
        print("%-8s = 0x%08x (%d)" % (n, v, v))
    if vals["up_delta"]:
        print("hz       ~ %d" % (vals["jiffies"] * 32768 // vals["up_delta"]))
    # In-run telemetry: heartbeat, non-timer IRQs, exit reason, last uptime.
    try:
        base = 0xA2683800
        c = [m.read32(base + i * 4) for i in range(8)]
        print("CLKRES: jiffies=%d other=%d pend=0x%08x cause=0x%08x "
              "up0=%d reason=%d last_up=%d marker=0x%08x"
              % (c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7]))
    except Exception as e:
        print("CLKRES read failed:", e)
    m.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
