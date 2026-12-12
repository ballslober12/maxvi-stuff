#!/usr/bin/env python3
"""
c27sh.py - interactive shell for the MAXVI C27i (RDA8809) monitor.

Talk to the phone's RAM monitor over USB and poke at the live system:
read/write memory, dump/load, search, disassemble, execute MIPS payloads,
push images/text to the LCD framebuffer.

The phone only exposes this while it is in monitor mode (USB 1e04:0900),
i.e. hold '0' at the Mass Storage screen.

Usage:
    python3 c27sh.py                 # interactive
    python3 c27sh.py --script cmds   # run commands from a file
    python3 c27sh.py -c "peek 0x1c00000 64"

Nothing here writes to flash; all writes go to RAM / MMIO.
"""

import cmd
import os
import shlex
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import c27mon as C  # noqa: E402

try:
    import readline  # noqa: F401  (enables history/editing in input())
except Exception:
    readline = None

try:
    from PIL import Image, ImageDraw, ImageFont
    HAVE_PIL = True
except Exception:
    HAVE_PIL = False

FB0 = 0x23FF000          # layer 0 framebuffer (visible)
FB1 = 0x2409000          # layer 1 framebuffer
FB_SIZE = 128 * 160 * 2
CODE = 0x1C0C000         # scratch code address
STACK = 0x1C0E000        # scratch stack

FONT_CANDIDATES = [
    "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/TTF/DejaVuSans.ttf",
]


def num(s, default=None):
    """Parse 0x.. / decimal / bare hex."""
    s = s.strip().replace("_", "")
    if s.startswith("$"):
        s = "0x" + s[1:]
    try:
        return int(s, 0)
    except ValueError:
        return int(s, 16) if all(c in "0123456789abcdefABCDEF" for c in s) else default


def hexdump(data, addr=0):
    out = []
    for i in range(0, len(data), 16):
        chunk = data[i:i + 16]
        hexs = " ".join("%02x" % b for b in chunk)
        asc = "".join(chr(b) if 32 <= b < 127 else "." for b in chunk)
        out.append("%08x  %-47s  %s" % (addr + i, hexs, asc))
    return "\n".join(out)


def rgb565_image(path, w=128, h=160):
    """Load an image and return raw little-endian RGB565 bytes."""
    im = Image.open(path).convert("RGB").resize((w, h))
    buf = bytearray()
    for r, g, b in list(im.getdata()):
        v = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
        buf += struct.pack("<H", v)
    return bytes(buf)


def render_text(text, fg=(255, 255, 255), bg=(0, 0, 0), size=18):
    w, h = 128, 160
    im = Image.new("RGB", (w, h), bg)
    d = ImageDraw.Draw(im)
    font = None
    for p in FONT_CANDIDATES:
        if os.path.exists(p):
            try:
                font = ImageFont.truetype(p, size)
                break
            except Exception:
                pass
    if font is None:
        font = ImageFont.load_default()
    # simple word wrap
    words = text.split(" ")
    lines, cur = [], ""
    for wd in words:
        test = (cur + " " + wd).strip()
        try:
            tw = d.textbbox((0, 0), test, font=font)[2]
        except Exception:
            tw = len(test) * 8
        if tw > w - 8 and cur:
            lines.append(cur)
            cur = wd
        else:
            cur = test
    if cur:
        lines.append(cur)
    y = 6
    for ln in lines:
        d.text((4, y), ln, font=font, fill=fg)
        y += size + 4
        if y > h - size:
            break
    buf = bytearray()
    for r, g, b in list(im.getdata()):
        v = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
        buf += struct.pack("<H", v)
    return bytes(buf)


class Shell(cmd.Cmd):
    intro = (
        "\n MAXVI C27i monitor shell  (c27sh)\n"
        " type 'help' for commands, 'quit' to exit.\n"
        " NOTE: monitor mode only (USB 1e04:0900).\n"
    )
    prompt = "c27i> "

    def __init__(self, timeout=2500):
        super().__init__()
        self.timeout = timeout
        self.m = None
        self._connect(silent=True)

    # -- connection -----------------------------------------------------
    def _connect(self, silent=False):
        try:
            self.m = C.Monitor(timeout_ms=self.timeout)
            return True
        except Exception as e:
            self.m = None
            if not silent:
                print("connect failed: %s" % e)
            return False

    def _need(self):
        if self.m is None and not self._connect():
            print("!! no monitor found (need USB 1e04:0900: power-cycle, hold 0)")
            return False
        return True

    def _reopen(self):
        try:
            if self.m:
                self.m.close()
        except Exception:
            pass
        return self._connect()

    # -- helpers --------------------------------------------------------
    def _read(self, addr, size):
        return self.m.read_block(addr, size)

    def _write(self, addr, data):
        self.m.write_block(addr, data)

    def _exec(self, addr, stack=STACK):
        if not self._need():
            return False
        try:
            ev = self.m.execute(addr, stack, verify=True)
            print("exec @0x%08x  event=%s" % (addr, ev))
            return ev
        except Exception as e:
            print("exec failed: %s" % e)
            self._reopen()
            return False

    # -- commands -------------------------------------------------------
    def do_help(self, arg):
        """help [cmd]  - list commands"""
        if arg:
            return super().do_help(arg)
        print(__doc__)
        print("commands:")
        for name in sorted(self.get_names()):
            if name.startswith("do_"):
                fn = getattr(self, name)
                doc = (fn.__doc__ or "").strip().splitlines()[0]
                print("  %-10s %s" % (name[3:], doc))

    def do_alive(self, arg):
        """alive  - check the monitor is responding"""
        if not self._need():
            return
        try:
            print("monitor word @0x1c000b0 = 0x%08x" % self.m.read32(0x1C000B0))
        except Exception as e:
            print("no response: %s" % e)
            self.m = None

    def do_info(self, arg):
        """info  - monitor/boot info and LCD layer registers"""
        if not self._need():
            return
        try:
            print("monitor  @0x1c000b0 = 0x%08x" % self.m.read32(0x1C000B0))
            print("boot magic @0x1c00278 = 0x%08x" % self.m.read32(0x1C00278))
            print("LCD layer0: addr=%08x ctrl=%08x size=%08x" % (
                self.m.read32(0x1A61050), self.m.read32(0x1A61040),
                self.m.read32(0x1A61048)))
            print("LCD layer1: addr=%08x ctrl=%08x size=%08x" % (
                self.m.read32(0x1A61064), self.m.read32(0x1A61054),
                self.m.read32(0x1A6105C)))
        except Exception as e:
            print("error: %s" % e)

    def do_peek(self, arg):
        """peek ADDR [LEN]  - hex dump memory (default 128 bytes)"""
        a = shlex.split(arg)
        if not a:
            return print("usage: peek ADDR [LEN]")
        addr = num(a[0]); size = num(a[1], 128) if len(a) > 1 else 128
        if not self._need():
            return
        try:
            print(hexdump(self._read(addr, size), addr))
        except Exception as e:
            print("read error: %s" % e)

    def do_r32(self, arg):
        """r32 ADDR  - read 32-bit word"""
        if not self._need(): return
        for x in shlex.split(arg):
            print("0x%08x = 0x%08x" % (num(x), self.m.read32(num(x))))

    def do_r16(self, arg):
        """r16 ADDR  - read 16-bit halfword"""
        if not self._need(): return
        for x in shlex.split(arg):
            print("0x%08x = 0x%04x" % (num(x), self.m.read16(num(x))))

    def do_r8(self, arg):
        """r8 ADDR  - read byte"""
        if not self._need(): return
        for x in shlex.split(arg):
            print("0x%08x = 0x%02x" % (num(x), self.m.read8(num(x))))

    def do_w32(self, arg):
        """w32 ADDR VAL  - write 32-bit word"""
        a = shlex.split(arg)
        if len(a) != 2: return print("usage: w32 ADDR VAL")
        if not self._need(): return
        self.m.write32(num(a[0]), num(a[1]) & 0xFFFFFFFF)
        print("wrote 0x%08x <- 0x%08x" % (num(a[0]), num(a[1]) & 0xFFFFFFFF))

    def do_w16(self, arg):
        """w16 ADDR VAL  - write 16-bit halfword"""
        a = shlex.split(arg)
        if len(a) != 2: return print("usage: w16 ADDR VAL")
        if not self._need(): return
        self.m.write16(num(a[0]), num(a[1]) & 0xFFFF)

    def do_w8(self, arg):
        """w8 ADDR VAL  - write byte"""
        a = shlex.split(arg)
        if len(a) != 2: return print("usage: w8 ADDR VAL")
        if not self._need(): return
        self.m.write8(num(a[0]), num(a[1]) & 0xFF)

    def do_dump(self, arg):
        """dump ADDR LEN FILE  - read memory to a file"""
        a = shlex.split(arg)
        if len(a) != 3: return print("usage: dump ADDR LEN FILE")
        addr, size, path = num(a[0]), num(a[1]), a[2]
        if not self._need(): return
        t = time.time()
        data = self._read(addr, size)
        open(path, "wb").write(data)
        print("dumped %d bytes 0x%08x..0x%08x -> %s (%.1fs)" % (
            len(data), addr, addr + len(data), path, time.time() - t))

    def do_load(self, arg):
        """load ADDR FILE  - write a file into memory"""
        a = shlex.split(arg)
        if len(a) != 2: return print("usage: load ADDR FILE")
        addr, path = num(a[0]), a[1]
        data = open(path, "rb").read()
        if not self._need(): return
        self._write(addr, data)
        print("loaded %d bytes -> 0x%08x" % (len(data), addr))

    def do_find(self, arg):
        """find PATTERN [START] [SIZE]  - search bytes/ascii"""
        a = shlex.split(arg)
        if not a: return print("usage: find PATTERN [START] [SIZE]")
        pat = a[0].encode()
        start = num(a[1], 0x2000000) if len(a) > 1 else 0x2000000
        size = num(a[2], 0x800000) if len(a) > 2 else 0x800000
        if not self._need(): return
        data = self._read(start, size)
        hits = []
        i = 0
        while True:
            i = data.find(pat, i)
            if i < 0: break
            hits.append(start + i)
            i += 1
            if len(hits) >= 40: break
        print("%d hit(s)" % len(hits))
        for h in hits:
            print("  0x%08x" % h)

    def do_exec(self, arg):
        """exec ADDR [STACK]  - jump to MIPS code in RAM"""
        a = shlex.split(arg)
        if not a: return print("usage: exec ADDR [STACK]")
        self._exec(num(a[0]), num(a[1], STACK) if len(a) > 1 else STACK)

    def do_run(self, arg):
        """run FILE [STACK]  - load a raw MIPS binary at 0x1c0c000 and exec"""
        a = shlex.split(arg)
        if not a: return print("usage: run FILE [STACK]")
        data = open(a[0], "rb").read()
        if not self._need(): return
        if len(data) > 0x2000:
            print("refusing: payload > 8 KB (would reach the stack)")
            return
        self._write(CODE, data)
        print("loaded %d bytes @0x%08x" % (len(data), CODE))
        self._exec(CODE, num(a[1], STACK) if len(a) > 1 else STACK)

    def do_disasm(self, arg):
        """disasm ADDR [LEN]  - disassemble live memory (MIPS32)"""
        a = shlex.split(arg)
        if not a: return print("usage: disasm ADDR [LEN]")
        addr = num(a[0]); size = num(a[1], 64) if len(a) > 1 else 64
        if not self._need(): return
        data = self._read(addr, size)
        with tempfile.NamedTemporaryFile(delete=False, suffix=".bin") as f:
            f.write(data); path = f.name
        try:
            r = subprocess.run(
                ["mips-linux-gnu-objdump", "-D", "-b", "binary", "-m",
                 "mips:isa32", "-M", "regnames", "--adjust-vma=0x%x" % addr,
                 path], capture_output=True, text=True)
            lines = r.stdout.splitlines()
            keep = [l for l in lines if l.strip() and "file format" not in l]
            print("\n".join(keep))
        except FileNotFoundError:
            print("mips-linux-gnu-objdump not installed")
        finally:
            os.unlink(path)

    def do_cls(self, arg):
        """cls  - clear the phone screen (black)"""
        self.do_fill("0")

    def do_fill(self, arg):
        """fill COLOR  - fill framebuffer with RGB565 value (hex) or name"""
        names = {"black": 0x0000, "white": 0xFFFF, "red": 0xF800,
                 "green": 0x07E0, "blue": 0x001F, "cyan": 0x07FF,
                 "yellow": 0xFFE0, "magenta": 0xF81F}
        v = names.get(arg.strip().lower(), num(arg, 0))
        if not self._need(): return
        frame = struct.pack("<H", v) * (128 * 160)
        self._write(FB0, frame)
        print("filled 0x%08x with 0x%04x" % (FB0, v))

    def do_lcd(self, arg):
        """lcd IMAGE  - show a PNG/BMP/JPG (resized to 128x160)"""
        if not HAVE_PIL:
            return print("Pillow not installed")
        a = shlex.split(arg)
        if not a: return print("usage: lcd IMAGE")
        if not self._need(): return
        frame = rgb565_image(a[0])
        self._write(FB0, frame)
        print("image pushed to 0x%08x" % FB0)

    def do_text(self, arg):
        """text STRING  - render text to the phone framebuffer"""
        if not HAVE_PIL:
            return print("Pillow not installed")
        a = shlex.split(arg)
        if not a: return print("usage: text STRING")
        if not self._need(): return
        frame = render_text(" ".join(a))
        self._write(FB0, frame)
        print("text pushed to 0x%08x" % FB0)

    def do_layers(self, arg):
        """layers  - dump LCD layer descriptors"""
        if not self._need(): return
        for base, tag in ((0x1A61040, "layer0"), (0x1A61054, "layer1"),
                          (0x1A61068, "layer2")):
            try:
                vals = [self.m.read32(base + 4 * i) for i in range(5)]
                print("%s: ctrl=%08x ?=%08x size=%08x fmt=%08x addr=%08x" %
                      (tag, *vals))
            except Exception as e:
                print("%s: error %s" % (tag, e))

    def do_live(self, arg):
        """live  - check whether the OS is still drawing (framebuffer changes)"""
        if not self._need(): return
        a = self._read(0x2406000, 256)
        time.sleep(1.0)
        b = self._read(0x2406000, 256)
        print("UI region changed:", a != b)

    def do_quit(self, arg):
        """quit  - leave the shell"""
        print("bye")
        return True
    do_exit = do_quit
    do_EOF = do_quit

    def emptyline(self):
        pass

    def default(self, line):
        print("unknown command: %s (try 'help')" % line)


def run_script(shell, path):
    for line in open(path):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        print("%s%s" % (shell.prompt, line))
        shell.onecmd(line)


def main():
    import argparse
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("-c", "--command", help="run one command then exit")
    ap.add_argument("--script", help="run commands from a file")
    ap.add_argument("--timeout", type=int, default=2500)
    args = ap.parse_args()

    sh = Shell(timeout=args.timeout)
    if args.command:
        sh.onecmd(args.command)
        return
    if args.script:
        run_script(sh, args.script)
        return
    try:
        sh.cmdloop()
    except KeyboardInterrupt:
        print("\nbye")


if __name__ == "__main__":
    main()
