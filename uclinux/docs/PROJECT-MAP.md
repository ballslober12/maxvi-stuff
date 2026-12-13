# Project map

There are two generations of work in this repository. Know which one you are
looking at before changing anything.

## Current: real Linux from RAM (what works now)

```
kernel/blackroolinux/
  blackroo/                  Linux 2.4.0.0pre0, arch/mipsnommu, C27i board port
    arch/mipsnommu/c27i/     timer, IRQ, console, PC-link handoff
    drivers/char/brcon.c     LCD + keypad console driver
    fs/binfmt_fixed.c        fixed-address ELF loader (one window, no MMU)
    fs/proc/                 procfs, mounted by init before the shell
    include/asm-mipsnommu/   c27i.h, blackroo-user.h, processor.h
  userland/
    brsh.c                   the original freestanding shell, raw syscalls
    busybox/busybox          BusyBox 0.60.5 /bin/sh, applets run in-process
    uclibc/                  uClibc 0.9.19 headers + static libc.a
    minic/                   small C runtime + the `run` overlay loader
  scripts/make-userspace-initrd.sh   builds BusyBox + overlays + ext2 initrd
  sdk/toolchain/             EGCS 2.91.66 mipsel cross compiler
  output/initrd.img          generated: 256 KB ext2 root filesystem

tools/
  pclink.py                  THE entry point: boot Linux and type at `pc>`
  linuxrun.py                load/run the kernel once, without the PC link
  c27log.py                  read the PSRAM kernel log after a reset
  c27mon.py                  ROM monitor USB protocol (imported by the above)
  ...                        older hardware probes, kept for reference

docs/
  HARDWARE.md                recovered register map and boot-ROM behaviour
  FEASIBILITY.md             what a full port still needs
  PROJECT-MAP.md             this file
  TOOLCHAIN.md               compiler, libc and link flags for userspace
  SD-CARD.md                 why SD boot/rootfs is not wired up yet
```

Read `README.md` first, then `docs/HARDWARE.md` if you are touching hardware.

## Legacy: the bare-metal shell (superseded, kept for history)

```
boot/                        stage-0 entry, link script, trampolines
minikernel/                  freestanding kernel-ish shell (LCD + keypad)
build/                       its build output
Makefile                     builds the bare-metal image
```

The top-level `Makefile` still builds the old bare-metal minikernel with a
different toolchain (`mips-linux-gnu-`). It is not part of the Linux port.
Nothing in `kernel/blackroolinux` depends on it.

## Reference only

```
sdkwork/GPRS_C_SDK-master/   vendored Coolsand SDK (hardware documentation,
                             ROM symbol addresses, iomux/timer definitions)
```

`sdkwork/` is large, third-party, and not needed to build Linux. It is ignored
by `.gitignore`; keep a local copy or publish it separately.

## Generated files

Build products are ignored by `.gitignore`: `*.o`, `*.a`, `linux`,
`linux.bin`, `System.map`, `output/initrd.img`, `userland/brsh`,
`userland/minic/*.o`, and the test overlays. A fresh checkout builds them.
