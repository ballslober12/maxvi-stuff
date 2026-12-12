#!/usr/bin/env python3
"""Host-side USB reset for the C27i monitor.

The phone's CPU can be perfectly healthy while its USB endpoint is wedged
(typical after a payload that takes a USB interrupt).  This re-enumerates
the device without rebooting the phone.  It is not a substitute for a power
cycle when the payload itself is stuck.
"""
import ctypes
import ctypes.util
import time

VID, PID = 0x1E04, 0x0900


def main():
    lib = ctypes.CDLL(ctypes.util.find_library("usb-1.0"))
    ctx = ctypes.c_void_p()
    if lib.libusb_init(ctypes.byref(ctx)) != 0:
        raise SystemExit("libusb_init failed")
    lib.libusb_open_device_with_vid_pid.restype = ctypes.c_void_p
    lib.libusb_reset_device.argtypes = [ctypes.c_void_p]
    lib.libusb_close.argtypes = [ctypes.c_void_p]
    h = lib.libusb_open_device_with_vid_pid(ctx, VID, PID)
    if not h:
        raise SystemExit("device %04x:%04x not found" % (VID, PID))
    rc = lib.libusb_reset_device(h)
    lib.libusb_close(h)
    lib.libusb_exit(ctx)
    print("usb reset rc=%d" % rc)
    time.sleep(2.0)


if __name__ == "__main__":
    main()
