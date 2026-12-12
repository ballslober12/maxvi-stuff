#!/usr/bin/env python3
"""Interactive PC shell for the MAXVI C27i (RDA8809), over the USB monitor.

Why it works this way: the ROM monitor runs a payload synchronously and does
not service USB while it runs.  So we cannot stream keystrokes into a running
program.  Instead each command is one short payload run:

    PC writes command -> PSRAM 0x02680000
    PC sets the exec mailbox and triggers
    payload executes, writes text -> PSRAM 0x02681000, returns
    PC reads the output and prints it

Nothing writes flash; the payload always returns to the monitor.

The monitor's USB endpoint sometimes wedges after a timer payload even though
the phone's CPU is fine.  This shell detects that, performs a host-side USB
reset, reopens the device and continues; RAM (including the loaded image) is
not lost, so no phone reboot is needed.

  python3 tools/pcshell.py                 # interactive shell
  python3 tools/pcshell.py --run dmesg     # one command, print, exit
  python3 tools/pcshell.py --check         # is the monitor idle?
  python3 tools/pcshell.py --no-load       # skip reloading the image
"""

import argparse
import ctypes
import ctypes.util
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
OUT = 0x02681000
STATE = 0x02683000
SCRATCH = 0x027E0000
ALIVE = 0x01C000B0
WDT_CTRL = 0x01A02008
WDT_LOAD = 0x01A0200C
WDT_KICK = 0x00010000
ARG = 0x9004          # 0x8000 remote | 0x1000 PSRAM stack | stage 4
A0, A4, A8, AC = 0x01C000A0, 0x01C000A4, 0x01C000A8, 0x01C000AC

EV_START = 0xFF000004
EV_DONE = 0xFF000005

CHUNK = 64            # small reads are reliable; 1 KiB+ bulk reads can wedge

BUSY_HINT = (
    "The phone is busy (a payload is running).\n"
    "Power-cycle it, then hold '0' while it boots to reach the ROM monitor,\n"
    "and run this again."
)


def open_mon(timeout=30):
    end = time.time() + timeout
    last = None
    while time.time() < end:
        try:
            m = C.Monitor(timeout_ms=1500)
            return m
        except BaseException as e:
            last = e
        time.sleep(1.2)
    raise SystemExit("monitor did not open: %s" % last)


def usbreset():
    """Host-side USB reset.  Does not reboot the phone."""
    try:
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
        return True
    except Exception as e:
        print("usb reset failed: %s" % e)
        return False


def wr(m, addr, val, n=3, delay=0.018):
    for _ in range(n):
        m.write32(addr, val)
        time.sleep(delay)


def probe(m):
    """True = monitor idle, False = payload running, None = link dead."""
    try:
        m.write32(SCRATCH, 0xA5A5C3C3)
        time.sleep(0.03)
        return m.read32(SCRATCH) == 0xA5A5C3C3
    except Exception:
        return None


def is_idle(m):
    return probe(m) is True


def recover(m):
    try:
        m.close()
    except Exception:
        pass
    usbreset()
    return open_mon(10)


def load_image(m):
    """Load the payload and verify it in 64-byte pieces (small reads only)."""
    data = open(os.path.join(ROOT, "build", "minikernel.bin"), "rb").read()

    off = 0
    while off < len(data):
        n = min(512, len(data) - off)
        m.write_block(LOAD + off, data[off:off + n])
        off += n
        time.sleep(0.006)
    time.sleep(0.1)

    bad_blocks = set()
    for off in range(0, len(data), 64):
        want = data[off:off + 64]
        got = None
        for _ in range(2):
            try:
                got = m.read_block(LOAD + off, len(want))
                break
            except Exception:
                time.sleep(0.05)
        if got != want:
            bad_blocks.add((off // 512) * 512)

    for base in sorted(bad_blocks):
        m.write_block(LOAD + base, data[base:base + 512])
    if bad_blocks:
        time.sleep(0.1)

    return len(data), bad_blocks


def read_output(m, timeout=4.0):
    """Read the payload's output buffer in small pieces."""
    end = time.time() + timeout
    raw = b""
    while time.time() < end and len(raw) < 2048 - CHUNK:
        try:
            chunk = m.read_block(OUT + len(raw), CHUNK)
        except Exception:
            time.sleep(0.1)
            continue
        raw += chunk
        if b"\0" in chunk:
            break
    if not raw:
        return None
    return raw.split(b"\0", 1)[0].decode("utf-8", "replace")


def run_cmd(m, cmd, timeout=12.0):
    """Run one command.  Returns text, or None if the link/command failed."""
    p = probe(m)
    if p is None:
        raise IOError("monitor link timed out")
    if p is False:
        raise RuntimeError("phone busy")

    payload = cmd.encode("utf-8", "replace")[:511] + b"\0"
    m.write_block(CMD, payload)
    m.write_block(CMD, payload)
    m.write32(OUT, 0)

    wr(m, AC, ARG)
    wr(m, A4, ENTRY)
    wr(m, A8, 0)
    wr(m, A0, 0xFF)
    m.usb.drain(0.15)
    m.write_internal8(5, 0xFF)

    done = m.wait_event(EV_DONE, int(timeout * 1000))
    text = read_output(m, timeout=3.0)
    if text is None and done:
        time.sleep(0.3)
        text = read_output(m, timeout=2.0)
    if text is None and not done:
        return None
    return text


def prepare(args):
    m = open_mon()
    p = probe(m)
    if p is None:
        print("monitor link is down; resetting USB...")
        m = recover(m)
        p = probe(m)
    if p is False:
        print(BUSY_HINT)
        m.close()
        sys.exit(2)
    if not args.no_load:
        n, bad = load_image(m)
        print("loaded %d bytes at 0x%08x (bad blocks: %d)"
              % (n, LOAD, len(bad)))
    m.write32(WDT_LOAD, 0x00FFFFFE)
    m.write32(WDT_CTRL, WDT_KICK)
    print("phone monitor ready, image at 0x%08x" % LOAD)
    return m


HELP = """\
phone commands (run on the C27i):
  help uname dmesg free mem ping
  uptime              clocksource + jiffies/hz
  sleepms <n>         wait n ms on the 32.768 kHz clocksource
  clkdemo <sec>       interrupt-driven 100 Hz tick, reports jiffies/hz
  tickisr <per> <n>   one-shot timer, ISR re-arm, <n> ticks
  tickp <per> <n>     thread-context re-arm variant
  tickscan            scan timer periods
  peek <addr>         hexdump RAM
  poke <addr> <val>   write a word
  cp0 cp0s            CP0 dump / status
  wdt                 watchdog state
  echo <text>
local commands:
  .reload             reload the payload image
  .reset              host-side USB reset (keeps phone running)
  .status             report monitor state
  quit / exit         leave this shell
"""


def main():
    ap = argparse.ArgumentParser(description="PC shell for the C27i")
    ap.add_argument("--run", action="append", default=[],
                    help="run one command (may be repeated) and exit")
    ap.add_argument("--check", action="store_true",
                    help="only check that the monitor is idle")
    ap.add_argument("--no-load", action="store_true",
                    help="do not reload the payload image")
    ap.add_argument("--cmd-timeout", type=float, default=12.0,
                    help="seconds to wait for one phone command to finish")
    args = ap.parse_args()

    if args.check:
        m = open_mon()
        try:
            p = probe(m)
            print("idle" if p is True else "busy" if p is False else "link-down")
        finally:
            m.close()
        return 0

    m = prepare(args)

    if args.run:
        rc = 0
        for cmd in args.run:
            text = None
            for _ in range(2):
                try:
                    text = run_cmd(m, cmd, timeout=args.cmd_timeout)
                except IOError:
                    print("link down; resetting USB...")
                    m = recover(m)
                    continue
                except RuntimeError as e:
                    print(str(e))
                    print(BUSY_HINT)
                    rc = 1
                    break
                if text is not None:
                    break
                print("no response; resetting USB and retrying...")
                m = recover(m)
            if text is None:
                print("command failed: %s" % cmd)
                rc = 1
                break
            sys.stdout.write(text)
            if not text.endswith("\n"):
                sys.stdout.write("\n")
        m.close()
        return rc

    print()
    print("=== C27i PC shell (commands execute on the phone) ===")
    print("type 'help' for commands, 'quit' to leave")
    print("====================================================")
    try:
        text = run_cmd(m, "uname")
        if text:
            sys.stdout.write(text)
    except Exception as e:
        print("warm-up failed: %s" % e)
        m.close()
        return 1

    while True:
        try:
            line = input("c27> ")
        except (EOFError, KeyboardInterrupt):
            print()
            break
        line = line.strip()
        if not line:
            continue
        if line in ("quit", "exit", "q"):
            break
        if line == "help":
            sys.stdout.write(HELP)
            continue
        if line == ".reload":
            try:
                n, bad = load_image(m)
                print("reloaded %d bytes (bad blocks: %d)" % (n, len(bad)))
            except Exception as e:
                print("reload failed: %s" % e)
            continue
        if line == ".reset":
            m = recover(m)
            print("usb link reset")
            continue
        if line == ".status":
            p = probe(m)
            print("idle" if p is True else "busy" if p is False else "link-down")
            continue

        text = None
        for _ in range(2):
            try:
                text = run_cmd(m, line, timeout=args.cmd_timeout)
            except IOError:
                print("link down; resetting USB...")
                m = recover(m)
                continue
            except RuntimeError as e:
                print(str(e))
                print(BUSY_HINT)
                text = None
                break
            if text is not None:
                break
            print("no response; resetting USB and retrying...")
            m = recover(m)
        if text is None:
            continue
        sys.stdout.write(text)
        if not text.endswith("\n"):
            sys.stdout.write("\n")

    m.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
