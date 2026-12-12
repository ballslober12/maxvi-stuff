# Feasibility: uClinux on the MAXVI C27i (RDA8809)

## Verdict

A full uClinux boot with `dmesg` and a `login:` prompt is a **multi-month,
from-scratch port**, not an overnight task. No existing kernel tree builds for
this SoC, and the CPU has no MMU. I am not going to pretend otherwise by
faking a boot log.

## The three hard facts

1. **No MMU.** Mainline Linux/MIPS requires a TLB. The core reports
   `Config[14:13] = 0` (MMU type none), and the ROM never executes a TLB
   instruction. MIPS no-MMU Linux support was never upstreamed; Buildroot
   removed the option in 2014 with: *"MIPS nommu never took off, the only MIPS
   processors without MMU are microcontrollers and the only uclinux effort for
   them has non-upstream patches against very very old versions."*
2. **No board support.** The RDA8809 is a custom Coolsand SoC: PSRAM
   controller, IRQ controller at `0x01a01000`, watchdog at `0x01a02000`,
   UART at `0x01a15000`, "Gouda" LCD at `0x01a21000`, and a custom USB device
   controller. There are no mainline drivers, no device tree, and no public
   datasheet.
3. **No console.** `dmesg` and `login` need a TTY. A UART block exists, but it
   is not known whether TX/RX are bonded out. The alternatives are an
   LCD + keypad console (two new drivers) or a from-scratch USB gadget driver
   for the Coolsand controller.

## What a real port requires

1. **Boot stub** (already in this tree): watchdog fed (never stopped), stack, BSS clear, jump
   to the kernel. RAM only.
2. **No-MMU MIPS kernel base**:
   - resurrect Linux 2.4/2.6 plus the old out-of-tree no-MMU MIPS patch, or
   - write a new `arch/mips` no-MMU port: exception vectors, syscall path,
     context switch, cache handling, flat-binary/`elf2flt` loader.
3. **Board port**: memory map, clockevent/timer, irqchip, early console.
4. **Drivers**: UART or LCD+keypad or USB gadget; GPIO; optionally flash.
5. **Userspace**: no-MMU static uClibc/uclibc-ng, busybox, `init`, `getty`,
   `login` in an initramfs (fits in the 8 MiB of RAM).
6. **Recovery**: RAM-only boot means a bad kernel hangs the phone until a
   power cycle. No flash write is strictly required.

## Effort estimate

| Milestone | Effort |
|---|---|
| Stage 0: own the machine, WDT off, visible/console boot log | days |
| Timer + IRQ + working console | 1-3 weeks after stage 0 |
| Minimal no-MMU kernel reaching `init` | 1-3 months, depending on docs |
| `dmesg` + `login:` over a real TTY | after the above |
| A custom bare-metal shell (not Linux) | days-weeks, realistic |

## Recommended path

**Short term:** finish stage 0 (watchdog, timer, UART or LCD console) and build
a small interactive shell that runs on the phone from RAM. That is a real
"shell on the phone" and does not pretend to be Linux.

**Long term:** if Linux is still the goal, the only sane base is an ancient
no-MMU MIPS tree; treat it as a research port. A modern no-MMU MIPS port is a
larger project than the original uClinux effort.

## What is needed from the owner

- Power-cycle the phone (it stopped enumerating after the watchdog test) and
  hold `0` at the Mass Storage screen so `1e04:0900` comes back.
- Ideally, locate UART TX/RX test pads, or confirm the USB pins can be muxed to
  UART. A serial console changes this from "very hard" to "hard".
- Decide whether to pursue the custom shell first or commit to the multi-month
  Linux port.

## What already exists

- Full 4 MiB flash dump, parsed firmware, 422 carved resources.
- RAM monitor client (`c27mon.py`) and interactive shell (`c27sh.py`).
- Recovered register map (`HARDWARE.md`), including the watchdog driver.
- Cross toolchain (`gcc-mips-linux-gnu`), stage-0 boot stub, freestanding
  minikernel, linker script and RAM loader (`tools/ramrun.py`) — all built.
