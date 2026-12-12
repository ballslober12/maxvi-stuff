#!/usr/bin/env python3
"""
c27mon.py - native Linux RAM monitor client for the MAXVI C27i (RDA8809).

Speaks the fplink "AD" packet protocol directly over libusb, so no Windows,
no fpupgrade, and no vendor ramrun .lod stub are needed.

USB IDs used by the phone's boot monitor:
    1e04:0900   (Usb0 monitor)
    1e04:0904   (Usb1 monitor)
Normal firmware / mass-storage mode is 1e04:0920 and is NOT usable here.

Everything here only touches RAM through the monitor.  It never issues a
flash erase/program command.

Run `python3 c27mon.py --help` for commands.
"""

import argparse
import ctypes
import ctypes.util
import os
import struct
import sys
import time

VID = 0x1E04
MONITOR_PIDS = (0x0900, 0x0904)

# libusb error codes
LIBUSB_SUCCESS = 0
LIBUSB_ERROR_IO = -1
LIBUSB_ERROR_INVALID_PARAM = -2
LIBUSB_ERROR_ACCESS = -3
LIBUSB_ERROR_NO_DEVICE = -4
LIBUSB_ERROR_NOT_FOUND = -5
LIBUSB_ERROR_BUSY = -6
LIBUSB_ERROR_TIMEOUT = -7
LIBUSB_ERROR_OVERFLOW = -8
LIBUSB_ERROR_PIPE = -9
LIBUSB_ERROR_INTERRUPTED = -10
LIBUSB_ERROR_NO_MEM = -11
LIBUSB_ERROR_NOT_SUPPORTED = -12

EP_OUT = 0x01
EP_IN = 0x81

MAX_BLOCK = 0x400          # fplink splits block transfers/reads at 0x400
READ_ID = 0x80             # getRequestId() always returns 0x80
EVENT_ID = 0x00


# --------------------------------------------------------------------------
# libusb wrapper
# --------------------------------------------------------------------------
class Usb:
    def __init__(self):
        name = ctypes.util.find_library("usb-1.0") or "libusb-1.0.so.0"
        self.lib = ctypes.CDLL(name)
        self._proto()
        self.ctx = ctypes.c_void_p()
        rc = self.lib.libusb_init(ctypes.byref(self.ctx))
        if rc != 0:
            raise RuntimeError("libusb_init failed: %d" % rc)
        self.handle = None
        self._leftover = b""

    def _proto(self):
        L = self.lib
        L.libusb_init.argtypes = [ctypes.POINTER(ctypes.c_void_p)]
        L.libusb_init.restype = ctypes.c_int
        L.libusb_exit.argtypes = [ctypes.c_void_p]
        L.libusb_exit.restype = None
        L.libusb_open_device_with_vid_pid.argtypes = [
            ctypes.c_void_p, ctypes.c_uint16, ctypes.c_uint16]
        L.libusb_open_device_with_vid_pid.restype = ctypes.c_void_p
        for fn in ("libusb_set_configuration", "libusb_claim_interface",
                   "libusb_release_interface", "libusb_detach_kernel_driver",
                   "libusb_attach_kernel_driver", "libusb_reset_device"):
            getattr(L, fn).argtypes = [ctypes.c_void_p, ctypes.c_int]
            getattr(L, fn).restype = ctypes.c_int
        L.libusb_bulk_transfer.argtypes = [
            ctypes.c_void_p, ctypes.c_ubyte, ctypes.c_void_p, ctypes.c_int,
            ctypes.POINTER(ctypes.c_int), ctypes.c_uint]
        L.libusb_bulk_transfer.restype = ctypes.c_int
        L.libusb_close.argtypes = [ctypes.c_void_p]
        L.libusb_close.restype = None
        try:
            L.libusb_set_auto_detach_kernel_driver.argtypes = [ctypes.c_void_p,
                                                               ctypes.c_int]
            L.libusb_set_auto_detach_kernel_driver.restype = ctypes.c_int
        except AttributeError:
            pass

    # -- device discovery ---------------------------------------------------
    @staticmethod
    def list_devices():
        found = []
        base = "/sys/bus/usb/devices"
        try:
            names = os.listdir(base)
        except OSError:
            return found
        for n in names:
            try:
                vid = int(open(os.path.join(base, n, "idVendor")).read().strip(), 16)
                pid = int(open(os.path.join(base, n, "idProduct")).read().strip(), 16)
            except (OSError, ValueError):
                continue
            if vid == VID:
                try:
                    prod = open(os.path.join(base, n, "product")).read().strip()
                except OSError:
                    prod = ""
                found.append((n, pid, prod))
        return found

    # -- open/claim ---------------------------------------------------------
    def open(self, pids=MONITOR_PIDS):
        for pid in pids:
            h = self.lib.libusb_open_device_with_vid_pid(self.ctx, VID, pid)
            if h:
                self.handle = h
                self.pid = pid
                break
        if not self.handle:
            present = self.list_devices()
            if any(p == 0x0920 for _, p, _ in present):
                raise SystemExit(
                    "Phone is in mass-storage/file-explorer mode (1e04:0920).\n"
                    "On the phone open: Menu -> Settings -> (Connectivity/USB) ->\n"
                    "\"Open Usb Download\", then re-run.  It should re-appear as\n"
                    "1e04:0900 or 1e04:0904.")
            raise SystemExit(
                "No RDA8809 monitor device (1e04:0900/0904) found.\n"
                "Devices seen: %r" % (present,))

        # On newer libusb, let it detach kernel drivers automatically.
        try:
            self.lib.libusb_set_auto_detach_kernel_driver(self.handle, 1)
        except AttributeError:
            pass
        # Detach a kernel driver if one grabbed the interface.
        rc = self.lib.libusb_detach_kernel_driver(self.handle, 0)
        if rc not in (0, LIBUSB_ERROR_NOT_FOUND, LIBUSB_ERROR_NOT_SUPPORTED,
                      LIBUSB_ERROR_INVALID_PARAM):
            pass
        # Try to claim first: re-issuing SET_CONFIGURATION on an already
        # configured device makes xhci re-add endpoints and can wedge the
        # host controller ("Trying to add endpoint 0x81 without dropping it").
        rc = self.lib.libusb_claim_interface(self.handle, 0)
        if rc != 0:
            for cfg in (1, 0):
                rc = self.lib.libusb_set_configuration(self.handle, cfg)
                if rc == 0:
                    break
            rc = self.lib.libusb_claim_interface(self.handle, 0)
        if rc != 0:
            self.lib.libusb_close(self.handle)
            self.handle = None
            raise SystemExit("claim_interface(0) failed: %s"
                             % self.errstr(rc))
        # Flush anything the monitor queued before we started.
        self.drain(0.25)

    @staticmethod
    def errstr(rc):
        return {
            -1: "I/O", -2: "invalid param", -3: "access denied",
            -4: "no device", -5: "not found", -6: "busy",
            -7: "timeout", -8: "overflow", -9: "pipe error",
            -10: "interrupted", -11: "no memory", -12: "not supported",
        }.get(rc, "error %d" % rc)

    def close(self):
        if self.handle:
            self.lib.libusb_release_interface(self.handle, 0)
            self.lib.libusb_close(self.handle)
            self.handle = None
        if self.ctx:
            self.lib.libusb_exit(self.ctx)
            self.ctx = ctypes.c_void_p()

    # -- raw transfers ------------------------------------------------------
    def _bulk(self, ep, data, timeout_ms):
        if not data:
            return b""
        buf = ctypes.create_string_buffer(bytes(data), len(data))
        transferred = ctypes.c_int(0)
        rc = self.lib.libusb_bulk_transfer(
            self.handle, ep, ctypes.cast(buf, ctypes.c_void_p), len(data),
            ctypes.byref(transferred), timeout_ms)
        if rc < 0:
            if rc == LIBUSB_ERROR_TIMEOUT:
                if transferred.value:
                    return bytes(buf.raw[:transferred.value])
                return None
            raise IOError("bulk %02x: %s" % (ep, self.errstr(rc)))
        return bytes(buf.raw[:transferred.value])

    def send(self, raw, timeout_ms=2000):
        out = self._bulk(EP_OUT, raw, timeout_ms)
        return out

    def read_raw(self, size, timeout_ms=2000):
        return self._bulk(EP_IN, b"\x00" * size, timeout_ms)

    # -- packet layer -------------------------------------------------------
    def _read_more(self, timeout_ms):
        chunk = self.read_raw(0x40, timeout_ms)
        if chunk:
            self._leftover += chunk
        return bool(chunk)

    def _pop_packet(self):
        buf = self._leftover
        while len(buf) >= 3:
            if buf[0] != 0xAD:
                i = buf.find(b"\xAD")
                if i < 0:
                    buf = b""
                    break
                buf = buf[i:]
                continue
            ln = (buf[1] << 8) | buf[2]
            total = 3 + ln + 1
            if len(buf) < total:
                break
            pkt = buf[:total]
            buf = buf[total:]
            ck = 0
            for b in pkt[3:3 + ln]:
                ck ^= b
            if ck != pkt[3 + ln]:
                continue          # bad checksum, resync
            if pkt[3] != 0xFF:
                continue
            self._leftover = buf
            return {
                "raw": pkt,
                "id": pkt[4],
                "value": pkt[5:3 + ln],   # payload after id, checksum excluded
            }
        self._leftover = buf
        return None

    def drain(self, seconds=0.25):
        end = time.time() + seconds
        while time.time() < end:
            if not self._read_more(30):
                continue
            while self._pop_packet():
                pass

    def recv_until(self, pred, timeout_ms=2000):
        end = time.time() + timeout_ms / 1000.0
        while True:
            pkt = self._pop_packet()
            if pkt is not None:
                if pred(pkt):
                    return pkt
                continue
            remain = int((end - time.time()) * 1000)
            if remain <= 0:
                return None
            if not self._read_more(min(remain, 100)):
                continue


# --------------------------------------------------------------------------
# protocol
# --------------------------------------------------------------------------
def frame(payload):
    """payload must already start with 0xFF. Returns AD-framed packet."""
    if len(payload) > 0xFFFF:
        raise ValueError("payload too large")
    ck = 0
    for b in payload:
        ck ^= b
    return bytes([0xAD, (len(payload) >> 8) & 0xFF, len(payload) & 0xFF]) \
        + bytes(payload) + bytes([ck])


def _u32(v):
    return struct.pack("<I", v & 0xFFFFFFFF)


def pkt_write8(addr, val):
    return frame(b"\xFF\x80" + _u32(addr) + bytes([val & 0xFF]))


def pkt_write16(addr, val):
    return frame(b"\xFF\x81" + _u32(addr) + struct.pack("<H", val & 0xFFFF))


def pkt_write32(addr, val):
    return frame(b"\xFF\x82" + _u32(addr) + _u32(val))


def pkt_writeblock(addr, data):
    return frame(b"\xFF\x82" + _u32(addr) + bytes(data))


def pkt_write_internal8(idx, val):
    return frame(b"\xFF\x84" + _u32(idx) + bytes([val & 0xFF]))


def pkt_read8(addr):
    return frame(b"\xFF\x00" + _u32(addr) + bytes([READ_ID]))


def pkt_read16(addr):
    return frame(b"\xFF\x01" + _u32(addr) + bytes([READ_ID]))


def pkt_read32(addr):
    return frame(b"\xFF\x02" + _u32(addr) + bytes([READ_ID]))


def pkt_readblock(addr, size):
    # NOTE: fplink writes the length big-endian here ([eax+0xa]=high,
    # [eax+0xb]=low). Little-endian made the device try to read 0x1000 bytes
    # and time out.
    return frame(b"\xFF\x03" + _u32(addr) + bytes([READ_ID])
                 + struct.pack(">H", size & 0xFFFF))


def pkt_read_internal8(idx):
    return frame(b"\xFF\x04" + _u32(idx) + bytes([READ_ID]))


class Monitor:
    def __init__(self, timeout_ms=2000):
        self.usb = Usb()
        self.usb.open()
        self.timeout_ms = timeout_ms

    def close(self):
        self.usb.close()

    # writes never get an explicit ack
    def write8(self, addr, val):
        self.usb.send(pkt_write8(addr, val), self.timeout_ms)

    def write16(self, addr, val):
        self.usb.send(pkt_write16(addr, val), self.timeout_ms)

    def write32(self, addr, val):
        self.usb.send(pkt_write32(addr, val), self.timeout_ms)

    def write_internal8(self, idx, val):
        self.usb.send(pkt_write_internal8(idx, val), self.timeout_ms)

    # Writes are fire-and-forget: _bulk() returns None on a timeout and the
    # packet is lost with no error.  Use these for anything critical (the
    # exec mailbox in particular - a lost arg silently re-runs the previous
    # payload configuration).
    def write32_checked(self, addr, val, tries=12):
        val &= 0xFFFFFFFF
        for _ in range(tries):
            self.write32(addr, val)
            if self.read32(addr) == val:
                return True
        return False

    def write_block_checked(self, addr, data, tries=12):
        data = bytes(data)
        for _ in range(tries):
            self.write_block(addr, data)
            if self.read_block(addr, len(data)) == data:
                return True
        return False

    def set_mailbox(self, entry, stack, arg, settle=0.05, repeats=10):
        """Write entry/stack/arg to the exec mailbox, pacing and repeating.

        The monitor drops rapid back-to-back OUT transfers and silently ignores
        mailbox writes while a payload is running; a lost arg write re-runs the
        previous payload configuration.  Write each field as a burst of
        identical writes with spacing, and write the argument last.  Do NOT
        verify by reading 0x1c000a4..ac in this session: those SRAM reads often
        return stale/foreign words.  Verify from a fresh session, or trust the
        payload's return marker (0x01c000b0)."""
        entry &= 0xFFFFFFFF
        stack &= 0xFFFFFFFF
        arg &= 0xFFFFFFFF
        for _ in range(repeats // 2):
            self.write32(0x1C0000A4, entry)
            time.sleep(settle)
        for _ in range(repeats // 2):
            self.write32(0x1C0000A8, stack)
            time.sleep(settle)
        self.write32(0x1C0000A0, 0xFF)
        time.sleep(settle)
        for _ in range(repeats):
            self.write32(0x1C0000AC, arg)
            time.sleep(settle)
        return True

    def write_block(self, addr, data):
        data = bytes(data)
        off = 0
        while off < len(data):
            n = min(MAX_BLOCK, len(data) - off)
            self.usb.send(pkt_writeblock(addr + off, data[off:off + n]),
                          self.timeout_ms)
            off += n
            if off < len(data):
                time.sleep(0.002)

    def _read(self, req, count):
        self.usb.send(req, self.timeout_ms)
        pkt = self.usb.recv_until(
            lambda p: p["id"] == READ_ID and len(p["value"]) >= count,
            self.timeout_ms)
        if pkt is None:
            raise IOError("read timed out / no response")
        return pkt["value"][:count]

    def read8(self, addr):
        return self._read(pkt_read8(addr), 1)[0]

    def read16(self, addr):
        return struct.unpack("<H", self._read(pkt_read16(addr), 2))[0]

    def read32(self, addr):
        return struct.unpack("<I", self._read(pkt_read32(addr), 4))[0]

    def read_internal8(self, idx):
        return self._read(pkt_read_internal8(idx), 1)[0]

    def read_block(self, addr, size):
        out = bytearray()
        while len(out) < size:
            n = min(MAX_BLOCK, size - len(out))
            out += self._read(pkt_readblock(addr + len(out), n), n)
        return bytes(out)

    # events ---------------------------------------------------------------
    def wait_event(self, code, timeout_ms=None):
        timeout_ms = timeout_ms if timeout_ms is not None else self.timeout_ms
        if timeout_ms < 0:
            timeout_ms = 0x7FFFFFFF
        pkt = self.usb.recv_until(
            lambda p: p["id"] == EVENT_ID and len(p["value"]) >= 4
            and struct.unpack("<I", p["value"][:4])[0] == (code & 0xFFFFFFFF),
            timeout_ms)
        return pkt is not None

    # RAM execution (exactly what fplink targetExecuteAndJump does) --------
    def execute(self, entry, arg1=0, arg2=0, verify=True):
        self.write32(0x1C000A0, 0xFF)
        self.write32(0x1C000A4, entry)
        self.write32(0x1C000A8, arg1)
        self.write32(0x1C000AC, arg2)
        self.write_internal8(5, 0xFF)
        if verify:
            return self.wait_event(0xFF000004, self.timeout_ms)
        return True


# --------------------------------------------------------------------------
# commands
# --------------------------------------------------------------------------
def parse_num(s):
    return int(s, 0)


def cmd_list(args):
    devs = Usb.list_devices()
    if not devs:
        print("no 1e04:* device found")
        return 1
    for name, pid, prod in devs:
        tag = "MONITOR" if pid in MONITOR_PIDS else (
            "mass-storage" if pid == 0x0920 else "")
        print("1e04:%04x  %-22s %-12s (%s)" % (pid, prod or "?", tag, name))
    return 0


def cmd_info(m, args=None):
    magic = m.read32(0x1C00278)
    word = m.read32(0x1C0027C)
    ctrl = m.read32(0x1A000A0)
    print("boot sector @0x1c00278 = 0x%08x  (expected 0xb0075ec7)" % magic)
    print("boot sector @0x1c0027c = 0x%08x" % word)
    print("ebc/ctrl    @0x1a000a0 = 0x%08x" % ctrl)
    print()
    print("boot config block 0x1c00260..0x1c0029f:")
    for i in range(0, 0x40, 16):
        chunk = m.read_block(0x1C00260 + i, 16)
        print("  %08x  %-47s" % (0x1C00260 + i, chunk.hex(" ")))
    print("system block 0x1a000a0..0x1a000df:")
    for i in range(0, 0x40, 16):
        chunk = m.read_block(0x1A000A0 + i, 16)
        print("  %08x  %-47s" % (0x1A000A0 + i, chunk.hex(" ")))
    print()
    print("monitor ok:", magic == 0xB0075EC7)
    return 0 if magic == 0xB0075EC7 else 2


def cmd_read(m, args):
    data = m.read_block(parse_num(args.addr), args.size)
    print(data.hex())
    return 0


def cmd_dump(m, args):
    addr = parse_num(args.addr)
    data = m.read_block(addr, args.size)
    with open(args.file, "wb") as f:
        f.write(data)
    print("read %d bytes from 0x%08x -> %s" % (len(data), addr, args.file))
    return 0


def cmd_peek(m, args):
    addr = parse_num(args.addr) & 0xFFFFFFF0
    data = m.read_block(addr, args.size)
    for i in range(0, len(data), 16):
        chunk = data[i:i + 16]
        asc = "".join(chr(c) if 32 <= c < 127 else "." for c in chunk)
        print("%08x  %-47s  %s" % (addr + i, chunk.hex(" "), asc))
    return 0


def cmd_wait(args):
    print("waiting for 1e04:0900/0904 ... (Ctrl-C to stop)")
    try:
        while True:
            devs = Usb.list_devices()
            for name, pid, prod in devs:
                if pid in MONITOR_PIDS:
                    print("found 1e04:%04x %s (%s)" % (pid, prod, name))
                    return 0
            time.sleep(0.25)
    except KeyboardInterrupt:
        return 1


def cmd_watch(args):
    """Wait for the monitor, then run the safe info probe automatically."""
    print("Waiting for 1e04:0900/0904 ...")
    print("On the phone: select \"Open Usb Download\" now.")
    try:
        while True:
            if any(pid in MONITOR_PIDS for _, pid, _ in Usb.list_devices()):
                break
            time.sleep(0.25)
    except KeyboardInterrupt:
        return 1
    print("monitor appeared; letting it settle...")
    time.sleep(1.5)
    for attempt in range(5):
        mon = None
        try:
            mon = Monitor(timeout_ms=args.timeout)
            return cmd_info(mon, args)
        except SystemExit as e:
            print("open failed (attempt %d): %s" % (attempt + 1, e))
            time.sleep(1.0)
        except (IOError, OSError) as e:
            print("probe failed (attempt %d): %s" % (attempt + 1, e))
            time.sleep(1.0)
        finally:
            if mon is not None:
                try:
                    mon.close()
                except Exception:
                    pass
    return 4


def cmd_read32(m, args):
    print("0x%08x" % m.read32(parse_num(args.addr)))
    return 0


def cmd_read16(m, args):
    print("0x%04x" % m.read16(parse_num(args.addr)))
    return 0


def cmd_read8(m, args):
    print("0x%02x" % m.read8(parse_num(args.addr)))
    return 0


def cmd_write32(m, args):
    m.write32(parse_num(args.addr), parse_num(args.value))
    print("ok")
    return 0


def cmd_write16(m, args):
    m.write16(parse_num(args.addr), parse_num(args.value))
    print("ok")
    return 0


def cmd_write8(m, args):
    m.write8(parse_num(args.addr), parse_num(args.value))
    print("ok")
    return 0


def cmd_writeblock(m, args):
    addr = parse_num(args.addr)
    if args.file:
        data = open(args.file, "rb").read()
    else:
        data = bytes.fromhex(args.hex)
    m.write_block(addr, data)
    print("wrote %d bytes to 0x%08x" % (len(data), addr))
    return 0


def cmd_exec(m, args):
    ok = m.execute(parse_num(args.addr), parse_num(args.arg1), parse_num(args.arg2))
    print("event 0xff000004:", "received" if ok else "TIMEOUT")
    return 0 if ok else 3


def cmd_run(m, args):
    addr = parse_num(args.addr)
    data = open(args.file, "rb").read()
    m.write_block(addr, data)
    print("uploaded %d bytes to 0x%08x" % (len(data), addr))
    ok = m.execute(addr, parse_num(args.arg1), parse_num(args.arg2))
    print("event 0xff000004:", "received" if ok else "TIMEOUT")
    return 0 if ok else 3


def cmd_event(m, args):
    ok = m.wait_event(parse_num(args.code), int(args.timeout * 1000))
    print("event: %s" % ("received" if ok else "timeout"))
    return 0 if ok else 3


def cmd_raw(m, args):
    raw = bytes.fromhex(args.hex)
    m.usb.send(raw, m.timeout_ms)
    print("sent:", raw.hex())
    return 0


def cmd_selftest(args):
    """Print reference packets without touching hardware."""
    tests = [
        ("read32 0x1c00278", pkt_read32(0x1C00278)),
        ("write32 0x1c000a0 = 0xff", pkt_write32(0x1C000A0, 0xFF)),
        ("writeInternal8 5 = 0xff", pkt_write_internal8(5, 0xFF)),
        ("readblock 0x1c00000 len 0x40", pkt_readblock(0x1C00000, 0x40)),
    ]
    for name, pkt in tests:
        print("%-32s %s" % (name, pkt.hex()))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="RDA8809 monitor client (RAM only, no flash access)")
    ap.add_argument("--timeout", type=int, default=2000,
                    help="USB timeout in ms (default 2000)")
    sub = ap.add_subparsers(dest="cmd", required=True)

    sp = sub.add_parser("list", help="list 1e04 devices")
    sp.set_defaults(func=cmd_list, needdev=False)

    sp = sub.add_parser("selftest", help="print reference packets, no USB")
    sp.set_defaults(func=cmd_selftest, needdev=False)

    sp = sub.add_parser("wait", help="wait for a monitor device to appear")
    sp.set_defaults(func=cmd_wait, needdev=False)

    sp = sub.add_parser("watch",
                        help="wait for monitor, then run the safe info probe")
    sp.set_defaults(func=cmd_watch, needdev=False)

    sp = sub.add_parser("info", help="read boot-sector magic (safe test)")
    sp.set_defaults(func=cmd_info)

    sp = sub.add_parser("read", help="read bytes")
    sp.add_argument("addr")
    sp.add_argument("size", type=parse_num)
    sp.set_defaults(func=cmd_read)

    sp = sub.add_parser("dump", help="read bytes into a file")
    sp.add_argument("addr")
    sp.add_argument("size", type=parse_num)
    sp.add_argument("file")
    sp.set_defaults(func=cmd_dump)

    sp = sub.add_parser("peek", help="hexdump RAM")
    sp.add_argument("addr")
    sp.add_argument("--size", type=parse_num, default=0x100)
    sp.set_defaults(func=cmd_peek)

    for name, fn in (("read32", cmd_read32), ("read16", cmd_read16),
                     ("read8", cmd_read8)):
        sp = sub.add_parser(name)
        sp.add_argument("addr")
        sp.set_defaults(func=fn)

    for name, fn in (("write32", cmd_write32), ("write16", cmd_write16),
                     ("write8", cmd_write8)):
        sp = sub.add_parser(name)
        sp.add_argument("addr")
        sp.add_argument("value")
        sp.set_defaults(func=fn)

    sp = sub.add_parser("writeblock", help="write a binary blob to RAM")
    sp.add_argument("addr")
    g = sp.add_mutually_exclusive_group(required=True)
    g.add_argument("--file")
    g.add_argument("--hex")
    sp.set_defaults(func=cmd_writeblock)

    sp = sub.add_parser("exec", help="jump to an address already in RAM")
    sp.add_argument("addr")
    sp.add_argument("arg1", nargs="?", default="0")
    sp.add_argument("arg2", nargs="?", default="0")
    sp.set_defaults(func=cmd_exec)

    sp = sub.add_parser("run", help="upload a blob then jump to it")
    sp.add_argument("file")
    sp.add_argument("addr")
    sp.add_argument("arg1", nargs="?", default="0")
    sp.add_argument("arg2", nargs="?", default="0")
    sp.set_defaults(func=cmd_run)

    sp = sub.add_parser("event", help="wait for an event code")
    sp.add_argument("code")
    sp.add_argument("--timeout", type=float, default=5.0)
    sp.set_defaults(func=cmd_event)

    sp = sub.add_parser("raw", help="send a raw packet in hex")
    sp.add_argument("hex")
    sp.set_defaults(func=cmd_raw)

    args = ap.parse_args(argv)

    if not getattr(args, "needdev", True):
        return args.func(args)

    mon = Monitor(timeout_ms=args.timeout)
    try:
        return args.func(mon, args)
    finally:
        mon.close()


if __name__ == "__main__":
    sys.exit(main())
