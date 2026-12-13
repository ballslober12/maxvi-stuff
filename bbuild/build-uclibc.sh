#!/bin/bash
#
# build-uclibc.sh - build uClibc 0.9.19 for the C27i (MIPS-I, no MMU).
#
# Toolchain: the EGCS 2.91.66 cross compiler in the Blackroo tree.  It is the
# only compiler here that targets MIPS-I and Linux 2.4 by default.  The
# resulting libc is static only: no MMU means no shared libraries.
#
# Done outside the repository: uClibc is third-party source and the build
# products are large.  Point OUT at a scratch directory.
#
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="${OUT:-$HERE/uclibc-out}"
VER=0.9.19
TOP="$OUT/uClibc-$VER"
SRC_TAR="$HERE/uClibc-$VER.tar.bz2"
KERNEL="${KERNEL:-/home/ballslover/f/maxvi/uclinux/kernel/blackroolinux/blackroo}"
TC="${TC:-/home/ballslover/f/maxvi/uclinux/kernel/blackroolinux/sdk/toolchain}"
URL="https://www.uclibc.org/downloads/old-releases/uClibc-$VER.tar.bz2"

mkdir -p "$OUT"
[ -f "$SRC_TAR" ] || curl -fsSL "$URL" -o "$SRC_TAR"

if [ ! -d "$TOP" ]; then
	tar xjf "$SRC_TAR" -C "$OUT"
fi

cd "$TOP"

# 1. mipsel + no MMU must include asm-mipsnommu, not the MMU header set.
python3 - <<'PY'
p = 'Makefile'
s = open(p).read()
old = '''\telif [ "$(TARGET_ARCH)" = "mipsel" ];then \\
\t    ln -fs $(KERNEL_SOURCE)/include/asm-mips include/asm; \\'''
new = '''\telif [ "$(TARGET_ARCH)" = "mipsel" ];then \\
\t    if [ "$(UCLIBC_HAS_MMU)" != "y" ] && [ -d $(KERNEL_SOURCE)/include/asm-mipsnommu ]; then \\
\t        ln -fs $(KERNEL_SOURCE)/include/asm-mipsnommu include/asm; \\
\t    else \\
\t        ln -fs $(KERNEL_SOURCE)/include/asm-mips include/asm; \\
\t    fi; \\'''
if old in s:
    s = s.replace(old, new)
    open(p, 'w').write(s)
PY

# 2. EGCS 2.91's intmax_t is long long while its UINTMAX_MAX is 32-bit.
#    The aliases then collide with inttypes.h; none are needed here.
python3 - <<'PY'
p = 'libc/stdlib/stdlib.c'
s = open(p).read()
s = s.replace('#if ULONG_MAX == UINTMAX_MAX', '#if 0 /* EGCS 2.91 intmax_t mismatch */')
s = s.replace('#if (ULLONG_MAX == UINTMAX_MAX)', '#if 0 /* EGCS 2.91 intmax_t mismatch */')
s = s.replace('strong_alias(strtoll,strtoq)\n', '')
s = s.replace('strong_alias(strtoull,strtouq)\n', '')
open(p, 'w').write(s)

p = 'libc/sysdeps/linux/mips/cacheflush.c'
s = open(p).read()
if '#define __NR_cachectl' not in s:
    s = s.replace('#include <sys/syscall.h>',
                  '#include <sys/syscall.h>\n\n#ifndef __NR_cachectl\n#define __NR_cachectl 148\n#endif')
    open(p, 'w').write(s)
PY

# 3. Config: static, no MMU, no floats, no constructors, simple malloc.
cp extra/Configs/Config.mipsel.default .config
sed -i \
	-e 's/^UCLIBC_HAS_MMU=y/# UCLIBC_HAS_MMU is not set/' \
	-e 's/^UCLIBC_HAS_FLOATS=y/# UCLIBC_HAS_FLOATS is not set/' \
	-e 's/^HAS_FPU=y/# HAS_FPU is not set/' \
	-e 's/^DO_C99_MATH=y/# DO_C99_MATH is not set/' \
	-e "s|^KERNEL_SOURCE=.*|KERNEL_SOURCE=\"$KERNEL\"|" \
	-e 's/^DOPIC=y/DOPIC=n/' \
	-e 's/^HAVE_SHARED=y/HAVE_SHARED=n/' \
	-e 's/^BUILD_UCLIBC_LDSO=y/BUILD_UCLIBC_LDSO=n/' \
	-e 's/^UCLIBC_HAS_THREADS=y/UCLIBC_HAS_THREADS=n/' \
	-e 's/^UCLIBC_HAS_LFS=y/UCLIBC_HAS_LFS=n/' \
	-e 's/^UCLIBC_CTOR_DTOR=y/# UCLIBC_CTOR_DTOR is not set/' \
	-e 's/^HAS_SHADOW=y/HAS_SHADOW=n/' \
	-e 's/^UCLIBC_HAS_REGEX=y/UCLIBC_HAS_REGEX=n/' \
	-e 's/^# MALLOC is not set/MALLOC=y/' \
	-e 's/^MALLOC_930716=y/# MALLOC_930716 is not set/' \
	-e 's/^DODEBUG=y/DODEBUG=n/' \
	.config

# The config tool is a host program: build it with host gcc/as before the
# cross toolchain goes on PATH (otherwise host gcc emits x86 asm and the
# mipsel assembler rejects it).
( cd "$TOP" && PATH=/usr/bin:/bin make -C extra/config conf HOSTCC=/usr/bin/gcc >/dev/null )

export PATH="$TC/bin:$PATH"
unset GCC_EXEC_PREFIX

# The compiler was installed under /usr/local; make that path reachable so
# its fixed include directory exists even after the tree moves.
mkdir -p /usr/local/lib/gcc-lib/mipsel-linux
ln -sfn "$TC/lib/gcc-lib/mipsel-linux/egcs-2.91.66" \
	/usr/local/lib/gcc-lib/mipsel-linux/egcs-2.91.66

make oldconfig CROSS=mipsel-linux- HOSTCC=/usr/bin/gcc < /dev/null
make headers CROSS=mipsel-linux- HOSTCC=/usr/bin/gcc
XARCH="-mips1 -msoft-float -G0 -mno-abicalls -fno-pic"
make -C libc -j1 CROSS=mipsel-linux- HOSTCC=/usr/bin/gcc XARCH_CFLAGS="$XARCH"

echo
echo "uClibc static library: $TOP/lib/libc.a"
ls -l "$TOP/lib/libc.a" "$TOP/lib/crt1.o"
