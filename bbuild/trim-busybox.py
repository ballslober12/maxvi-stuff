#!/usr/bin/env python3
# Trim BusyBox 0.60.5 to a shell plus applets that do not need fork.
#
# The kernel has no fork/exec, so everything runs inside hush.  /proc is
# mounted by the kernel, which is why ps/free/uptime/fastfetch are enabled.
import re

p = 'Config.h'
s = open(p).read()

def off(name):
    global s
    s = re.sub(r'^#define %s\b' % re.escape(name), '//#define %s' % name, s, flags=re.M)

def on(name):
    global s
    s = re.sub(r'^//#define %s\b' % re.escape(name), '#define %s' % name, s, flags=re.M)

# No fork/exec on this kernel; ash is refused by BusyBox under __uClinux__.
off('BB_ASH')
off('BB_FEATURE_SH_IS_ASH')
on('BB_HUSH')
on('BB_FEATURE_SH_IS_HUSH')
on('BB_FEATURE_SH_STANDALONE_SHELL')
on('BB_FEATURE_SH_APPLETS_ALWAYS_WIN')

# Enabled on purpose: /proc is mounted at boot, and fastfetch is the machine
# summary the user asked for.  They all run in-process (no fork).
on('BB_PS')
on('BB_FREE')
on('BB_UPTIME')
on('BB_FASTFETCH')

# Applets that fork, use /proc, or need hardware we do not expose.
for n in ('BB_GZIP', 'BB_GUNZIP', 'BB_TAR', 'BB_CPIO', 'BB_DPKG',
          'BB_DPKG_DEB', 'BB_RPM2CPIO', 'BB_SYSLOGD', 'BB_KLOGD',
          'BB_LOGGER', 'BB_LSMOD', 'BB_MODPROBE', 'BB_MKSWAP',
          'BB_SWAPONOFF', 'BB_CHVT', 'BB_CHROOT', 'BB_FIND', 'BB_XARGS',
          'BB_PIDOF', 'BB_DMESG',
          'BB_INIT', 'BB_HALT', 'BB_POWEROFF', 'BB_REBOOT',
          'BB_FEATURE_COMMAND_EDITING', 'BB_FEATURE_COMMAND_TAB_COMPLETION',
          'BB_FEATURE_LS_COLOR', 'BB_FEATURE_LS_USERNAME',
          'BB_FEATURE_MOUNT_LOOP', 'BB_FEATURE_TAR_GZIP'):
    off(n)

# Keep the image inside the 192 KiB user window.  These are either redundant
# with the shell/minic tools or only useful with a real filesystem hierarchy.
for n in ('BB_FEATURE_VERBOSE_USAGE', 'BB_SED', 'BB_SORT', 'BB_DU',
          'BB_DD', 'BB_CUT', 'BB_HEAD', 'BB_TAIL', 'BB_WC', 'BB_UNIQ',
          'BB_ENV', 'BB_YES', 'BB_WHICH', 'BB_CHGRP', 'BB_FEATURE_AUTOWIDTH',
          'BB_FEATURE_USE_INITTAB', 'BB_FEATURE_LINUXRC',
          'BB_FEATURE_FANCY_PING', 'BB_FEATURE_REMOTE_LOG',
          'BB_FEATURE_TFTP_PUT', 'BB_FEATURE_TFTP_GET',
          'BB_FEATURE_VI_COLON', 'BB_FEATURE_VI_YANKMARK',
          'BB_FEATURE_VI_SEARCH', 'BB_FEATURE_VI_USE_SIGNALS',
          'BB_FEATURE_VI_DOT_CMD', 'BB_FEATURE_VI_READONLY',
          'BB_FEATURE_VI_SETOPTS', 'BB_FEATURE_VI_SET',
          'BB_FEATURE_VI_WIN_RESIZE', 'BB_FEATURE_TELNET_TTYPE'):
    off(n)

open(p, 'w').write(s)
print('BusyBox config trimmed')
