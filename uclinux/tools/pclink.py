#!/usr/bin/env python3
"""pclink.py - drive the C27i's Linux shell from the PC over the USB monitor.

Linux has no USB driver, so the kernel and the ROM monitor take turns:

  * the shell prints its output into a mailbox in PSRAM,
  * when it has nothing to do it saves its registers and returns to the
    monitor (arch/mipsnommu/c27i/pclink_asm.s),
  * this program reads the output, asks for a command, drops it into the
    mailbox and starts Linux again at the resume entry.

So every command is real Linux (brsh, uname, fetch, ls, cat, ...), one
command per USB round trip.  No flash is written.

Usage:
    python3 tools/pclink.py                 # load the current image and talk
    python3 tools/pclink.py --build         # rebuild kernel + initrd first
    python3 tools/pclink.py --no-load       # talk to a kernel already running
    python3 tools/pclink.py --cmd 'fetch'   # run one command and exit
    python3 tools/pclink.py --probe         # test a second exec without Linux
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
INITRD_LOAD = 0x025C0000
INITRD_MAGIC = 0x494E5244
ENTRY = 0xA2500000
SDK = os.path.join(BLACKROO, "sdk", "toolchain")
TOOLCHAIN = os.path.join(SDK, "bin")

# The kernel publishes these; keep in step with include/asm-mipsnommu/c27i.h
# and arch/mipsnommu/c27i/pcmail.c.
MBOX = 0xA27CC000
MBOX_MAGIC = 0x50434C4B           # "PCLK"
OFF_MAGIC = 0x00
OFF_SEQ = 0x04
OFF_STATUS = 0x08
OFF_CMDLEN = 0x0C
OFF_OUTLEN = 0x10
OFF_RESUME = 0x14
OFF_CTX = 0x18
OFF_CMD = 0x20
OFF_OUT = 0x420
OUT_MAX = 4096                    # struct c27i_pc_mbox: out[4096]

MARK = 0x0268BC00                 # progress markers in PSRAM
PROBE = 0x02690000                # scratch page for the exec probe

LOG = 0x02684000
LOG_MAGIC = 0xC27C0DE5

# Exec mailbox in the ROM monitor, decoded from the boot ROM stub at
# 0x81e002c0: entry, stack, argument, then trigger.
EXEC_TRIGGER = 0x1C000A0
EXEC_ENTRY = 0x1C000A4
EXEC_SP = 0x1C000A8
EXEC_ARG = 0x1C000AC

BUSY_HINT = (
    "The phone is busy or wedged (a payload is running, or the USB endpoint\n"
    "is stuck).  Power-cycle the phone, then hold '0' while it boots to\n"
    "reach the ROM monitor (USB 1e04:0900) and run this again."
)


# --------------------------------------------------------------------------
# image loading
# --------------------------------------------------------------------------
def build():
    env = dict(os.environ)
    env["PATH"] = TOOLCHAIN + ":" + env.get("PATH", "")
    env["GCC_EXEC_PREFIX"] = os.path.join(SDK, "lib", "gcc-lib") + os.sep
    print("building kernel...")
    r = subprocess.run(["make", "-j4"], cwd=KERNEL_DIR, env=env)
    if r.returncode:
        sys.exit("build failed")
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


def write_block(m, addr, data):
    off = 0
    while off < len(data):
        n = min(0x400, len(data) - off)
        m.write_block(addr + off, data[off:off + n])
        off += n
        time.sleep(0.004)


def read_block(m, addr, n):
    out = b""
    while len(out) < n:
        out += m.read_block(addr + len(out), min(0x400, n - len(out)))
    return out


def load_image(m, data, base, label):
    print("loading %s (%d bytes) at 0x%08x ..." % (label, len(data), base))
    write_block(m, base, data)
    time.sleep(0.05)
    bad = 0
    for off in range(0, len(data), 0x400):
        want = data[off:off + 0x400]
        got = None
        for _ in range(2):
            try:
                got = read_block(m, base + off, len(want))
                break
            except Exception:
                time.sleep(0.05)
        if got != want:
            bad += 1
            write_block(m, base + off, want)
    return bad


def open_monitor(retries=3, quiet=False):
    last = None
    for _ in range(retries):
        try:
            return C.Monitor(timeout_ms=2500)
        except BaseException as e:
            last = e
            time.sleep(0.3)
    if quiet:
        return None
    sys.exit("monitor did not open: %s\n%s" % (last, BUSY_HINT))


def mbox_header(m):
    d = read_block(m, MBOX, 0x20)
    return dict(zip(
        ("magic", "seq", "status", "cmd_len", "out_len",
         "resume", "ctx", "reserved"),
        struct.unpack("<8I", d)))


def handoff_ready(hdr):
    """A real handoff: magic ours, the kernel published its resume address,
    and the shell announced it is idle.  resume==0 rules out catching the
    monitor in the few milliseconds between the exec trigger and the jump."""
    return (hdr["magic"] == MBOX_MAGIC and hdr["resume"] != 0 and
            hdr["status"] == 1)


def wait_handoff(timeout):
    """Wait for the ROM monitor to answer *and* for the mailbox to prove the
    kernel really suspended."""
    t0 = time.time()
    last = None
    while time.time() - t0 < timeout:
        m = open_monitor(retries=1, quiet=True)
        if m is not None:
            try:
                m.read32(0x01C000B0)          # proves the command loop is alive
                hdr = mbox_header(m)
                if handoff_ready(hdr):
                    return m, hdr
                last = "mailbox not ready: %r" % hdr
            except BaseException as e:
                last = str(e)
            try:
                m.close()
            except BaseException:
                pass
        time.sleep(0.25)
    sys.exit("no kernel handoff within %.0f s (last: %s)\n%s"
             % (timeout, last, BUSY_HINT))


# --------------------------------------------------------------------------
# mailbox
# --------------------------------------------------------------------------
def read_output(m, hdr):
    n = hdr["out_len"]
    if n > OUT_MAX:
        n = OUT_MAX
    if n == 0:
        return b""
    return read_block(m, MBOX + OFF_OUT, n)


def send_command(m, hdr, line):
    data = line.encode("utf-8", "replace")[:1023]
    if not m.write_block_checked(MBOX + OFF_CMD, data):
        raise IOError("could not deposit command")
    if not m.write32_checked(MBOX + OFF_CMDLEN, len(data)):
        raise IOError("could not deposit cmd_len")
    if not m.write32_checked(MBOX + OFF_OUTLEN, 0):
        raise IOError("could not clear out_len")
    if not m.write32_checked(MBOX + OFF_STATUS, 0):
        raise IOError("could not clear status")
    if not m.write32_checked(MBOX + OFF_SEQ, (hdr["seq"] + 1) & 0xFFFFFFFF):
        raise IOError("could not bump seq")


def exec_payload(m, entry, sp=0x027FF000, arg=0):
    """Arm the monitor's exec command exactly like c27mon.execute().

    The command byte at EXEC_TRIGGER must be written *first*: it tells the
    monitor which command the following words belong to.  Leaving it out
    happens to work while it still holds 0xFF from a previous run, which is
    why this bug hid for a while - once it is anything else the monitor
    simply ignores the jump and the phone looks crashed.  The byte is not
    readable (reads return unrelated latch data), so it is not verified.
    """
    m.write32(EXEC_TRIGGER, 0xFF)
    for addr, val in ((EXEC_ENTRY, entry), (EXEC_SP, sp), (EXEC_ARG, arg)):
        if not m.write32_checked(addr, val):
            raise IOError("exec mailbox write 0x%08x did not stick" % addr)
    m.write_internal8(5, 0xFF)


def read_kernel_log(m):
    try:
        magic = struct.unpack("<I", read_block(m, LOG, 4))[0]
        if magic != LOG_MAGIC:
            return None
        length = struct.unpack("<I", read_block(m, LOG + 4, 4))[0]
        if length == 0 or length > 0x7FF0:
            return None
        return read_block(m, LOG + 16, length)
    except BaseException:
        return None


# --------------------------------------------------------------------------
# diagnostics
# --------------------------------------------------------------------------
def probe_second_exec(m, hdr, timeout):
    """Second-exec sanity check: a tiny payload that writes a marker and
    returns through the ROM stub ($ra still points into it)."""
    prog = struct.pack("<7I",
                       0x3C08A268,   # lui   t0, 0xa268
                       0x3508B800,   # ori   t0, t0, 0xb800
                       0x3C09600D,   # lui   t1, 0x600d
                       0x3529B00B,   # ori   t1, t1, 0xb00b
                       0xAD090000,   # sw    t1, 0(t0)
                       0x03E00008,   # jr    ra
                       0x00000000)   # nop
    write_block(m, PROBE, prog)
    m.write32(0x0268B800, 0)
    print("probe: executing a return-to-monitor payload ...")
    exec_payload(m, PROBE)
    m.close()

    m2, hdr2 = wait_handoff(timeout)
    try:
        marker = m2.read32(0x0268B800)
    finally:
        m2.close()
    print("probe: monitor came back, marker = 0x%08x %s"
          % (marker, "(ok)" if marker == 0x600DB00B else "(MISSING)"))
    return marker == 0x600DB00B


def dump_markers(m):
    try:
        words = struct.unpack("<8I", read_block(m, MARK, 32))
    except BaseException:
        return
    print("handoff markers: " + " ".join("%08x" % w for w in words))


# --------------------------------------------------------------------------
# main
# --------------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", action="store_true",
                    help="rebuild the kernel and initrd first")
    ap.add_argument("--no-load", action="store_true",
                    help="do not load or start the kernel")
    ap.add_argument("--cmd", default=None,
                    help="run one command and exit")
    ap.add_argument("--probe", action="store_true",
                    help="after boot, test a second exec with a tiny payload")
    ap.add_argument("--timeout", type=float, default=45.0,
                    help="seconds to wait for a kernel handoff")
    args = ap.parse_args()

    if args.build:
        build()

    if not args.no_load:
        kernel = open(IMAGE, "rb").read()
        initrd = open(INITRD_IMAGE, "rb").read()
        blob = struct.pack("<II", INITRD_MAGIC, len(initrd)) + initrd

        m = open_monitor()
        print("monitor alive: 0x%08x" % m.read32(0x01C000B0))
        bad = load_image(m, kernel, LOAD, "kernel")
        bad += load_image(m, blob, INITRD_LOAD, "initrd")
        if bad:
            print("warning: %d blocks still mismatch after retry" % bad)

        # Announce the PC link before Linux starts, and clear every field the
        # kernel will publish, so a stale mailbox from an earlier boot cannot
        # be mistaken for a live handoff.
        m.write32(MBOX + OFF_MAGIC, MBOX_MAGIC)
        m.write32(MBOX + OFF_SEQ, 0)
        m.write32(MBOX + OFF_STATUS, 0)
        m.write32(MBOX + OFF_CMDLEN, 0)
        m.write32(MBOX + OFF_OUTLEN, 0)
        m.write32(MBOX + OFF_RESUME, 0)
        m.write32(MBOX + OFF_CTX, 0)
        m.write32(MARK, 0)
        m.write32(MARK + 4, 0)

        # Keep the watchdog fed while we are still in the monitor.
        m.write32(0x01A0200C, 0x00FFFFFE)
        m.write32(0x01A02008, 0x00010000)
        print("starting Linux; waiting for the first handoff ...")
        exec_payload(m, ENTRY)
        m.close()
        m, hdr = wait_handoff(args.timeout)
    else:
        m = open_monitor()
        print("monitor alive: 0x%08x" % m.read32(0x01C000B0))
        hdr = mbox_header(m)
        if not handoff_ready(hdr):
            sys.exit("mailbox is not a live handoff: %r\nStart the kernel "
                     "with this tool (without --no-load) first." % hdr)

    boot_log = None if args.no_load else read_kernel_log(m)
    out = read_output(m, hdr)
    if boot_log:
        print("\n--- kernel log ---")
        sys.stdout.write(boot_log.decode("latin-1"))
        print("--- end kernel log ---")
    if out:
        sys.stdout.write(out.decode("latin-1"))
    sys.stdout.flush()

    if args.probe:
        m.close()
        probe_second_exec(m, hdr, args.timeout)
        return 0

    if args.cmd is not None:
        send_command(m, hdr, args.cmd)
        exec_payload(m, hdr["resume"])
        m.close()
        m, hdr = wait_handoff(args.timeout)
        sys.stdout.write(read_output(m, hdr).decode("latin-1"))
        sys.stdout.flush()
        m.close()
        return 0

    while True:
        try:
            line = input("pc> ")
        except (EOFError, KeyboardInterrupt):
            print()
            break
        if not line.strip():
            continue
        if line.strip() in ("exit", "quit", ":q"):
            break

        try:
            send_command(m, hdr, line)
            exec_payload(m, hdr["resume"])
        except IOError as e:
            sys.exit("%s\n%s" % (e, BUSY_HINT))
        m.close()

        m, hdr = wait_handoff(args.timeout)
        sys.stdout.write(read_output(m, hdr).decode("latin-1"))
        sys.stdout.flush()

    m.close()
    print("PC link closed; the phone is sitting in its monitor.")
    print("Power-cycle it (or start the kernel again) to get the keypad shell.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
