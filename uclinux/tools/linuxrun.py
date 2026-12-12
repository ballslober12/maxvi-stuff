#!/usr/bin/env python3
"""Load the C27i Linux image into PSRAM over the ROM monitor and start it.

The kernel is linked at KSEG1 0xa2500000 and the monitor loads the flat
image at physical 0x02500000 (the KSEG1 alias of the same bytes).  Nothing
is written to flash.

The monitor does not service USB while a payload runs, and Linux does not
return to the monitor, so after starting the kernel the link goes away by
design.  The kernel keeps a boot/crash log in PSRAM at physical 0x02684000;
after the phone is power-cycled and put back into monitor mode, run
tools/c27log.py to read it.

    python3 tools/linuxrun.py                  # build image, load, execute
    python3 tools/linuxrun.py --no-build       # use existing linux.bin
    python3 tools/linuxrun.py --no-exec        # only load + verify
"""

import argparse
import os
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
sys.path.insert(0, os.path.abspath(os.path.join(ROOT, "..")))

import c27mon as C  # noqa: E402

BLACKROO = os.path.join(ROOT, "kernel", "blackroolinux")
KERNEL_DIR = os.path.join(BLACKROO, "blackroo")
IMAGE = os.path.join(KERNEL_DIR, "linux.bin")
INITRD_IMAGE = os.path.join(BLACKROO, "output", "initrd.img")
LOAD = 0x02500000
INITRD_LOAD = 0x025C0000	# C27I_INITRD_PHYS in asm-mipsnommu/c27i.h
INITRD_MAGIC = 0x494E5244	# "INRD"
ENTRY = 0xA2500000
SDK = os.path.join(BLACKROO, "sdk", "toolchain")
TOOLCHAIN = os.path.join(SDK, "bin")
BUSY_HINT = (
    "The phone is busy or wedged (a payload is running, or the USB endpoint\n"
    "is stuck).  Power-cycle the phone, then hold '0' while it boots to\n"
    "reach the ROM monitor (USB 1e04:0900) and run this again."
)


def build():
    env = dict(os.environ)
    env["PATH"] = TOOLCHAIN + ":" + env.get("PATH", "")
    env["GCC_EXEC_PREFIX"] = os.path.join(SDK, "lib", "gcc-lib") + os.sep
    print("building kernel...")
    r = subprocess.run(["make", "-j4"], cwd=KERNEL_DIR, env=env)
    if r.returncode:
        sys.exit("build failed")
    print("creating flat image...")
    r = subprocess.run(["mipsel-linux-objcopy", "-O", "binary", "linux",
                        "linux.bin"], cwd=KERNEL_DIR, env=env)
    if r.returncode:
        sys.exit("objcopy failed")

    print("building userspace + initrd...")
    env["DEFCONFIG"] = "c27i_defconfig"
    r = subprocess.run([os.path.join(BLACKROO, "scripts",
                                     "make-userspace-initrd.sh")],
                       cwd=BLACKROO, env=env)
    if r.returncode:
        sys.exit("initrd build failed")


def load(m, data, base=LOAD):
    off = 0
    while off < len(data):
        n = min(512, len(data) - off)
        m.write_block(base + off, data[off:off + n])
        off += n
        time.sleep(0.006)
    time.sleep(0.1)

    bad = set()
    for off in range(0, len(data), 64):
        want = data[off:off + 64]
        got = None
        for _ in range(2):
            try:
                got = m.read_block(base + off, len(want))
                break
            except Exception:
                time.sleep(0.05)
        if got != want:
            bad.add((off // 512) * 512)
    for badbase in sorted(bad):
        m.write_block(base + badbase, data[badbase:badbase + 512])
    if bad:
        time.sleep(0.1)
    return len(data), bad


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--no-build", action="store_true",
                    help="use the existing linux.bin")
    ap.add_argument("--no-exec", action="store_true",
                    help="load and verify only")
    ap.add_argument("--wait", type=float, default=6.0,
                    help="seconds to stay connected after starting the kernel")
    args = ap.parse_args()

    if not args.no_build:
        build()
    data = open(IMAGE, "rb").read()
    print("image: %s (%d bytes), load 0x%08x, entry 0x%08x"
          % (IMAGE, len(data), LOAD, ENTRY))

    try:
        m = C.Monitor(timeout_ms=2500)
    except BaseException as e:
        sys.exit("monitor did not open: %s\n%s" % (e, BUSY_HINT))

    try:
        # The monitor leaves a marker in 0x1c000b0; a dead endpoint usually
        # fails this read rather than returning garbage.
        try:
            alive = m.read32(0x1C000B0)
            print("monitor alive: 0x%08x" % alive)
        except Exception:
            sys.exit(BUSY_HINT)

        n, bad = load(m, data)
        print("loaded %d bytes at 0x%08x (bad blocks: %d)" % (n, LOAD, len(bad)))
        if bad:
            print("warning: %d blocks still mismatch after retry" % len(bad))

        initrd = open(INITRD_IMAGE, "rb").read()
        blob = struct.pack("<II", INITRD_MAGIC, len(initrd)) + initrd
        ni, badi = load(m, blob, INITRD_LOAD)
        print("initrd: %s (%d bytes, +8 header) at 0x%08x (bad blocks: %d)"
              % (INITRD_IMAGE, len(initrd), INITRD_LOAD, len(badi)))
        if badi:
            print("warning: %d initrd blocks still mismatch after retry"
                  % len(badi))

        # Keep the watchdog fed while we are still in the monitor.
        m.write32(0x01A0200C, 0x00FFFFFE)
        m.write32(0x01A02008, 0x00010000)

        if args.no_exec:
            print("not executing (--no-exec)")
            return 0

        print("starting kernel at 0x%08x ..." % ENTRY)
        print("(the monitor will not return; USB goes away while Linux runs)")
        try:
            m.execute(ENTRY, 0x027FF000, 0, verify=False)
        except Exception as e:
            print("execute path ended: %s" % e)
        time.sleep(args.wait)
    finally:
        try:
            m.close()
        except Exception:
            pass

    print()
    print("To read the boot log:")
    print("  1. power-cycle the phone")
    print("  2. hold '0' while it boots to reach monitor mode")
    print("  3. python3 tools/c27log.py")
    return 0


if __name__ == "__main__":
    sys.exit(main())
