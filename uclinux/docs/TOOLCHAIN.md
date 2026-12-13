# Toolchain: building programs that run on the C27i

The target is a MIPS-I (R3000A class), **little-endian**, **no-MMU**, **no FPU**
machine with about 2.8 MB of RAM. That rules out every ordinary Linux
userspace binary, and it dictates every flag below.

There are three layers, and they must all agree:

| Layer    | What                          | Built with                          |
|----------|-------------------------------|-------------------------------------|
| Kernel   | Linux 2.4.0.0pre0, `arch/mipsnommu` | `sdk/toolchain` EGCS 2.91.66 |
| libc     | uClibc 0.9.19, static         | the same EGCS                       |
| Userspace| BusyBox 0.60.5 (`/bin/sh`)    | the same EGCS + uClibc              |

## 1. The compiler

Use the compiler in the tree:

```
uclinux/kernel/blackroolinux/sdk/toolchain/bin/mipsel-linux-gcc
```

It is EGCS 2.91.66 (gcc 2.91.66, 1999) with binutils of the same era. The
kernel, uClibc and BusyBox were all built with it.

```
export PATH=$PWD/uclinux/kernel/blackroolinux/sdk/toolchain/bin:$PATH
export GCC_EXEC_PREFIX=$PWD/uclinux/kernel/blackroolinux/sdk/toolchain/lib/gcc-lib/
```

`GCC_EXEC_PREFIX` is required: this tree is a relocated cross toolchain whose
`cc1` and `libgcc` are found relative to that prefix, not to the compiler
binary.

**Do not use the host `mips-linux-gnu-gcc` or `mipsel-linux-gnu-gcc`.** They
default to MIPS32, generate GP-relative/abicalls code and PIC, and expect a
glibc dynamic loader, an MMU and TLS. The result will not link against this
uClibc and cannot run here.

## 2. The flags that matter

```
-mips1          # R3000A instruction set; MIPS32 instructions trap
-msoft-float    # there is no FPU and no floating point emulator for doubles
-G0             # no small-data section: $gp is not set up by anything
-mno-abicalls   # no $gp-relative calls, no .abicalls
-fno-pic        # no position independent code; there is no loader to relocate
-EL             # little-endian (this toolchain already defaults to it)
```

Compile and link **statically**. There is no dynamic linker, no shared
libraries and no `mmap()` of files.

## 3. Linking: the fixed address window

With no MMU, a program cannot be relocated at load time. `binfmt_fixed.c`
copies the ELF's `PT_LOAD` segment to the address it was linked for, inside a
reserved window:

```
0xa27cf000 .. 0xa27ff000    (192 KB; the initial stack sits at 0xa27fefb8)
```

The top 4 KB page (0x027ff000) is left to the ROM monitor. The window is
`CONFIG_BLACKROO_USER_RESERVE_KB=192` (see `blackroo-user.h`); the heap grows
up from the end of the loaded program and must not reach the stack.

The window is held back from the kernel in
`arch/mipsnommu/c27i/prom/memory.c`; nothing else can allocate it. Every
program must therefore be linked with `userland/blackroo.ld`, which places one
read-write-execute segment at `0xa27cf000` and discards the MIPS metadata
sections that would otherwise create a second segment at the toolchain's
default `0x00400000`.

The BusyBox link line is the recipe for any program:

```
mipsel-linux-gcc -nostdlib -static \
    -Wl,-T,userland/blackroo.ld -Wl,-e,__start -Wl,--gc-sections \
    crt1.o crti.o <objects> libc.a libgcc_nopic.o crtn.o -o program
```

`userland/build.sh` and `bbuild/` hold the working invocations. A binary
whose segment ends above `0xa27ff000` is rejected cleanly by the loader with
`binfmt_fixed: ... outside the reserved window`; it will not overwrite the
kernel.

## 4. The C library

uClibc **0.9.19**, configured for:

* `ARCH=mips`, little-endian, `CONFIG_MIPS_ISA_1=y`
* no MMU (`UCLIBC_HAS_MMU=n`), no threads, no FPU
* `BUILD_STATIC=y`, `HAVE_SHARED=n`
* regex enabled (BusyBox `grep` wants `regcomp`/`regexec`)

Built with `XARCH_CFLAGS="-mips1 -msoft-float -G0 -mno-abicalls -fno-pic"`.
The reproducible script is `/home/ballslover/f/maxvi/bbuild/build-uclibc.sh`
and the installed library is `uclinux/kernel/blackroolinux/userland/uclibc/lib/libc.a`.

Note: this EGCS `libgcc.a` has no `__adddf3`/`__muldf3`/`__divdf3`, so
anything that pulls in double arithmetic fails at link time. BusyBox's `df`
and `more` were changed to integer-only maths for this reason.

## 5. BusyBox

BusyBox **0.60.5** is the period-correct choice: it still builds against
uClibc 0.9.19, has no `mmap` requirement, and is small enough for the window.
The image installs it as `/bin/sh`, and the kernel's init fallback list reaches
it through `execve("/bin/sh")`.

Configuration notes (`bbuild/trim-busybox.py` reproduces them):

* `hush` only; `ash` is disabled under `__uClinux__` because it forks.
* No applets that need `fork()`, `exec()`, sockets or large buffers.
* `ps`, `free`, `uptime` and `fastfetch` are enabled (`BB_PS`, `BB_FREE`,
  `BB_UPTIME`, `BB_FASTFETCH`); the first three read `/proc`, which the kernel
  mounts at boot, and `fastfetch` prints the machine summary.
* `-ffunction-sections -fdata-sections` plus `--gc-sections`, to drop what the
  trimmed config no longer references.

Because the kernel cannot `fork()`, the shell runs its **applets in-process**:
`run_applet_by_name()` longjmps back into `hush` instead of `exit()`ing
(`applets.c`/`hush.c` patches). Builtins and applets work; pipelines,
redirections and running a *separate* ELF still need `fork()` and are not
available yet.

An in-process applet is not a fresh process, and two details matter:

1. **argv must be copied.** `exec()` would give the applet its own argv.
   Here hush's `child->argv` is also the `gl_pathv` that `free_pipe()` passes
   to `globfree()`. Applets legitimately permute argv (`getopt`) or advance
   the pointers (`uname` does `++*argv`); if that hits the shared array,
   `globfree()` frees an interior pointer and corrupts the heap (it shows up
   later as a hang). `bb_run_applet_inprocess()` therefore passes a private
   copy of the pointer array.
2. **getopt state must be reset.** `exec()` would also reset `optind`.
   `bb_run_applet_inprocess()` sets `optind = 0` (uClibc reinitializes it to
   1) before each applet, otherwise one applet's options make the next one
   parse its arguments as garbage.

`/etc/profile` is not installed: the kernel execs `/bin/sh` with
`argv[0] = "sh"`, so hush stays non-login. `PATH` comes from `envp_init` in
`init/main.c`, and the kernel mounts `/proc` itself before exec'ing the
shell.

## 6. "Bash"

GNU bash is not practical here: it is built around `fork()`/`exec()`, job
control, and hundreds of kilobytes of code and heap. On this kernel `/bin/sh`
is BusyBox's Bourne-compatible `hush`, which is what the rest of the system
expects. If a script needs bash-only syntax, the options are to rewrite it for
`hush`/`ash`, or to port bash 1.14 with job control removed — a project of its
own, not a configuration flag.

## 7. Quick reference

```
# kernel
export PATH=.../sdk/toolchain/bin:$PATH
export GCC_EXEC_PREFIX=.../sdk/toolchain/lib/gcc-lib/
make -j4 CROSS_COMPILE=mipsel-linux-
mipsel-linux-objcopy -O binary linux linux.bin

# initrd (stages BusyBox as /bin/sh and hello)
BUSYBOX=$PWD/userland/busybox/busybox ./scripts/make-userspace-initrd.sh

# boot it from the PC
python3 tools/pclink.py --timeout 30 --cmd 'uname -a'
```
