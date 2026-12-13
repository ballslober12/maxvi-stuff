# MAXVI C27i (RDA8809) — Linux / uClinux bring-up

Status: **real no-MMU Linux boots from RAM and is driven from the PC.**
`/bin/sh` is BusyBox 0.60.5, running from an ext2 initrd in RAM.

## Real Linux over the PC link

`kernel/blackroolinux/blackroo` is a small no-MMU Linux 2.4 tree (Blackroo,
MIPS-I, `arch/mipsnommu`) that boots entirely from PSRAM and runs BusyBox
0.60.5 (`hush`) on the phone's LCD and keypad.  It is genuine Linux:
scheduler, VFS, ext2 initrd, processes, syscalls, timer interrupts and procfs.
The kernel mounts `/proc` itself and then `execve()`s `/bin/sh`.

Linux has no USB driver, and the ROM monitor owns USB while a payload runs.
The two therefore take turns:

1. when the shell is idle it snapshots all registers into PSRAM and returns to
   the ROM monitor (`arch/mipsnommu/c27i/pclink_asm.s`);
2. the PC reads the shell's output from a mailbox, leaves the next command in
   it, and restarts the kernel at the resume entry, which restores the context
   and continues the same `brcon_read()` call.

So every command is the *same* running Linux shell, one USB round trip apart.
Nothing is written to flash.

The kernel also carries a dead-man switch: if userspace runs for about nine
seconds without any console I/O, it hands the machine back to the ROM monitor
instead of leaving USB dead.  Every read and write kicks the deadline forward,
so an idle shell and a long output never trip it.

Start the phone in the ROM monitor (hold `0` while powering on; USB
`1e04:0900`), then:

```
cd uclinux
python3 tools/pclink.py                 # load kernel + initrd, boot, type at pc>
python3 tools/pclink.py --build         # rebuild kernel and initrd first
python3 tools/pclink.py --no-load       # attach to an already-suspended shell
python3 tools/pclink.py --cmd fastfetch # run one command and exit
```

Example session:

```
pc> uname -a
Linux c27i 2.4.0.0pre0 #97 ... mipsnommu unknown
pc> fastfetch

      /\       /\        Blackroo Linux
     |  \_____/  |       --------------
     |   o   o   |       host    c27i
      \    ^    /        kernel  Linux 2.4.0.0pre0
       \  '-'  /         arch    mipsnommu (MIPS-I, no MMU)
        )     (          uptime  9s
       /       \         memory  39.0 MB used of 39.7 MB
      |  .---.  |        free    672 KB
      |  | o |  |        procs   5
      |  '---'  |        shell   BusyBox 0.60.5 hush
       \       / \       display 128x160 LCD + keypad
        |     |   '--.   root    ramdisk (ext2, RAM only)
       _|     |_     '.  link    PC link (ROM monitor)
      (___) (___)______)  Blackroo 2022-2026
```

The applets in the current image are `basename cat chmod chown clear cp date
df dirname echo fastfetch free grep id kill killall ln ls mkdir mknod more
mount mv ps pwd reset rm rmdir sleep sync test touch tty umount uname uptime
whoami`.  There is no `fork()` under `NO_MM`, so applets run **inside** the
shell: pipelines, redirection and starting a separate ELF do not work yet.

If the USB endpoint goes away, power-cycle the phone and hold `0` to get the
monitor back; a power cycle always restores it.

### Building userspace

The only compiler that produces working binaries is the EGCS 2.91.66 toolchain
in the tree:

```
export PATH=$PWD/kernel/blackroolinux/sdk/toolchain/bin:$PATH
mipsel-linux-gcc ...    # EGCS 2.91.66, static, -mips1 -mno-abicalls
```

`docs/TOOLCHAIN.md` has the exact uClibc flags, the fixed-address link script
and the rules an in-process applet must follow.

## What the phone actually is

| Item | Value |
|---|---|
| SoC | Coolsand RDA8809 (`xcv_8809e2`, `pmu_8809`) |
| CPU | MIPS32, little-endian, **no MMU** (CP0 Config[14:13] = 0) |
| RAM | 8 MiB PSRAM at `0x02000000..0x02800000` |
| SRAM | 64 KiB at `0x01c00000..0x01c10000` |
| Boot ROM | 64 KiB at `0x01e00000..0x01e10000` (KSEG0 `0x81e00000`) |
| Flash | 4 MiB SPI at `0x08000000..0x08400000` (dumped: `../work/flash_full_4m.bin`) |
| LCD | 128x160 RGB565, "Gouda" controller at `0x01a21000`, two 40 KiB buffers |
| USB | custom Coolsand device controller; monitor `1e04:0900` |

## Why mainline Linux will not build for this

Linux/MIPS requires a TLB/MMU. This core reports **MMU type 0 (none)**.
The no-MMU Linux variant (uClinux) was merged for several architectures, but
**MIPS no-MMU support was never upstreamed**: Buildroot removed the MIPS nommu
toolchain option in 2014 with the note "MIPS nommu never took off; the only
uClinux effort for them has non-upstream patches against very old versions."

So "port uClinux" means one of:

1. Resurrect an ancient (2.4/2.6-era) out-of-tree no-MMU MIPS tree and port its
   arch code to this custom CP0/core, or
2. Write a new no-MMU MIPS port on a modern kernel (much larger), or
3. Write a small custom OS/kernel instead (realistic short-term option).

None of these is a one-night job, and none of them produces a login prompt
until a console driver exists.

## The real blockers, in order

1. **Console.** There is no standard exposed serial port. The boot ROM has a
   UART monitor and the UART block is at `0x01a15000` (see `docs/HARDWARE.md`).
   If TX/RX are reachable on test pads or the USB pins, a serial console is the
   single biggest enabler. Otherwise the console has to be the LCD + keypad,
   which needs two new drivers.
2. **Watchdog.** Long-running code is reset by the hardware watchdog unless it
   is disabled or fed. Driver found in the SDK; see `docs/HARDWARE.md`.
3. **Interrupts/timer.** IRQ controller `0x01a01000`, timer/tick + watchdog
   `0x01a02000`. Both are custom; Linux needs a clockevent + irqchip driver.
   **Exception vector ownership is solved**: the `BEV=0` vector is
   `0x81c00280`, and the XCPU page-spy write-watch (`0xa1a0c000`, bit 6) must
   be cleared before installing a handler. A real `syscall`, a software
   interrupt, and **real periodic hardware timer interrupts** now reach our
   handler and return (see `docs/HARDWARE.md`).
   * The tick is a **one-shot**: start `0xa1a02000 = 0x61008000`, the ISR
     acks `+0x20 = 1`, then **re-arms from inside the ISR** with the same
     control word. ISR re-arm now works; the old "storms" result came from
     writing the controller clear/EOI registers, not from the re-arm.
   * **Do not write `IC +0x0c`/`+0x14` for the timer.** The timer ack alone
     deasserts the level; the `hal_IrqDispatch` clear-all/EOI sequence leaves
     the ROM monitor's USB dead.
   * **Do not read the live timer/controller block before arming** — the
     reads silently disarm the one-shot. Writes are fine.
   * It arrives on CP0 **IP2** (`Cause = 0x400`); controller pending is
     **bit 10** (`0x400`). Enable source 2 with `0xa1a01020 = 4`.
   * **100 Hz clockevent verified**: `tickp 0x147 1000` produced 1000 ticks
     over 10 s, every interval `0x149` uptime ticks (~10.04 ms), zero jitter.
     A scan from 1 s down to ~2 ms fired at every period.
   * Restoring the monitor's boot baseline (`TIM_CTL = 0x23000010`,
     `TIM+0x18 = 1`, `IC+0x20 = 5`, source left enabled) keeps its USB alive,
     so multiple timer payloads now run in one boot.
   * Also verified at `0x51` (~2.5 ms): 400 ticks, interval `0x53`, zero
     jitter, monitor idle afterwards.
   * No auto-reload control mode exists (`0x23000000` is one-shot too,
     `0x27000000` never fires); thread-context re-arm is required.
   * **Clocksource:** `TIM+0x14` is a free-running 32.768 kHz counter.
     `sleepms 1000` waits exactly `0x8000` ticks, and `uptime` maps it to
     ms/s. This path does not touch the timer control block and is safe.
   * Remaining work: wrap tick + clocksource as a clockevent and drive a
     scheduler from it.
4. **Storage.** No mountable OS filesystem exists. A port has to use an
   initramfs (fits in 8 MiB RAM), not the 4 MiB flash.
5. **USB.** The `1e04:0900` monitor is ROM code with a custom USB device
   controller. A Linux USB gadget driver would have to be written from scratch
   if USB is the console/rootfs transport.

## What is in this directory

```
boot/start.S        stage-0 entry: WDT off, stack, BSS clear, jump to kmain
boot/link.ld        links a RAM image at KSEG1 0xa2500000
minikernel/kmain.c   tiny freestanding "kernel": LCD boot log, capture, shell
minikernel/fbcon.c   8x8 text console on the 128x160 RGB565 panel
minikernel/shell.c   interactive keypad console (multi-tap, RAM only)
minikernel/remote.c  PC-driven command runner (command in / output out of PSRAM)
minikernel/font8x8.h embedded VGA8 font (95 ASCII glyphs)
Makefile            mips-linux-gnu cross build -> flat .bin
tools/pcshell.py    PC-side shell: type on the PC, execute on the phone
tools/shell.py      load + start the on-phone interactive console
tools/capture_now.py guided keypad capture (the phone prompts each key)
tools/mapkeys.py    turn a capture dump into keymap lines
tools/safepoke.py   cache-safe payload runner (fresh SRAM slot + I-cache flush)
HARDWARE.md         register map recovered from the SDK + live phone
FEASIBILITY.md      what a real port needs, with effort estimates
```

Build:

```
make
```

Load into RAM (phone must be in monitor mode, USB `1e04:0900`):

```
python3 tools/ramrun.py build/minikernel.bin 0x02080000
```

The boot-log image returns to the ROM monitor by itself. If an image does hang,
power-cycle and hold `0` at boot to get the monitor back. Nothing here writes
flash.

## Interactive console on the phone

```
python3 tools/shell.py
```

This loads the image at `0x02500000`, runs it from `0xa2500000`, and starts a
console on the LCD:

- at `login:` just press **OK** (any/empty name is accepted)
- **key then OK** runs a command:
  `1` help, `2` dmesg, `3` free, `4` uname, `5` key monitor, `6` clear,
  `7` exit (returns to the ROM monitor), `8` uptime
- typed commands include `uptime` (32.768 kHz clocksource) and `sleep <ms>`
- `*` is backspace
- text entry is multi-tap: letters are on `2`-`9`, and a pending letter commits
  after about one second of no keypress (or when a different key is pressed)

The keymap was captured from the hardware, not guessed:

| key | K0 | K1 |
|---|---|---|
| 0 | `0x04000000` | 0 |
| 1 | `0x00000010` | 0 |
| 2 | `0x00001000` | 0 |
| 3 | `0x00100000` | 0 |
| 4 | 0 | `0x4` |
| 5 | `0x00000400` | 0 |
| 6 | `0x00040000` | 0 |
| 7 | 0 | `0x2` |
| 8 | `0x02000000` | 0 |
| 9 | `0x08000000` | 0 |
| * | 0 | `0x1` |
| OK | `0x01000000` | 0 |

`#` was not captured (its prompt recorded `0` instead), so it is unmapped.

This is a custom bare-metal console, not Linux: there is no MMU, no process
model, and no userland.

## PC-controlled shell (recommended)

Typing on a numeric keypad is painful, so the recommended interface is a shell
that runs on the PC and drives the phone over the existing USB monitor:

```
python3 tools/pcshell.py
```

Then type commands at `c27>`. Examples: `help`, `ping`, `uname`, `dmesg`,
`free`, `keys`, `cpuid`, `peek 0xa1a05000 4`, `echo hi`, `lcd hello`,
`clear`. Local commands are `quit`/`exit` and `.reload`. One-shot mode:

```
python3 tools/pcshell.py --run dmesg
python3 tools/pcshell.py --run "peek 0x02680000 8"
```

**Why one command per run:** the ROM monitor is single-threaded. While a
payload runs, it does not service USB, so a running program cannot receive
streamed keystrokes. Instead each command is one short payload run:

1. the PC writes the command string to PSRAM `0x02680000`;
2. the PC sets the exec mailbox and triggers (`arg = 0x9004`);
3. the payload reads the command, writes text to PSRAM `0x02681000`, returns;
4. the PC reads the output and prints it.

The image at `0x02500000` is loaded once per monitor session; commands then take
roughly 0.3–0.5 s each. The phone screen mirrors the command and its output,
but nothing needs to be typed on the phone.

If the phone was reset, `tools/pcshell.py` reloads the image automatically. If
the phone is stuck in a running payload, power-cycle it and hold `0` while
booting to get the monitor back. Nothing writes flash.

## Addressing rule for RAM payloads

This core resets on a **KUSEG/KSEG0 data access to PSRAM**. A payload loaded at
`0x02500000` can be fetched there, but `lw` from the same address kills the
phone. The monitor itself uses KSEG1.

- Load the flat image at the physical address the monitor can write,
  `0x02500000`.
- Link and execute it at the KSEG1 alias, `0xa2500000`. KSEG1 is uncached, so
  it is safe and also immune to stale I-cache lines.

`boot/link.ld` and `tools/runstage0.py` already do this. The old I-cache
trampoline (`boot/tramp.S`) did not fix the resets and is no longer used; see
`docs/HARDWARE.md`.

## Honest expectation

- Stage 0 (own the machine, UART boot log): days, once the phone is reachable
  and the UART pins are identified.
- A booting no-MMU kernel with a serial console: weeks to months.
- Framebuffer + keypad console instead of UART: additional driver work.
- Full userland/login: after the above.

The keyboard/screen shell on the phone is achievable sooner than Linux, but it
is a custom bare-metal shell, not uClinux.
