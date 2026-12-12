#!/usr/bin/env python3
"""Receive live UEFI boot logs from UsbLogDxe (1209:0001, bulk IN 0x81).

Waits for the SM-T805Y (chagalllte), prints every DEBUG() byte captured since
PrePi entry as it arrives, appends it to <log-dir>/boot-YYYYmmdd-HHMMSS.log,
and automatically reconnects across reboots.

Uses libusb-1.0 directly via ctypes (no pip packages required):
  - Linux / WSL2 (via usbipd): libusb-1.0.so.0 (run with sudo or a udev rule)
  - Windows (WinUSB via Zadig): libusb-1.0.dll (in PATH or next to this script)

Usage:
    python3 scripts/usblog.py [log-dir]
"""

import ctypes
import os
import sys
import time

VID, PID, EP_IN = 0x1209, 0x0001, 0x81
LIBUSB_ERROR_TIMEOUT = -7


def load_libusb():
    script_dir = os.path.dirname(os.path.abspath(__file__))
    if os.name == "nt":
        candidates = [
            os.path.join(script_dir, "libusb-1.0.dll"),
            "libusb-1.0.dll",
        ]
    elif sys.platform == "darwin":
        candidates = ["libusb-1.0.dylib", "/opt/homebrew/lib/libusb-1.0.dylib"]
    else:
        candidates = ["libusb-1.0.so.0", "libusb-1.0.so"]

    last_err = None
    for name in candidates:
        try:
            return ctypes.CDLL(name)
        except OSError as exc:
            last_err = exc
    sys.exit(
        f"Failed to load libusb-1.0 ({last_err}). "
        "Install libusb-1.0-0 on Linux/WSL2 or place libusb-1.0.dll next to usblog.py on Windows."
    )


def update_latest_pointer(logdir, name):
    latest = os.path.join(logdir, "latest.log")
    try:
        if os.path.lexists(latest):
            os.unlink(latest)
        os.symlink(name, latest)
    except OSError:
        with open(os.path.join(logdir, "latest.txt"), "w", encoding="utf-8") as fp:
            fp.write(name + "\n")


def main():
    lib = load_libusb()
    lib.libusb_init.argtypes = [ctypes.c_void_p]
    lib.libusb_init.restype = ctypes.c_int
    lib.libusb_open_device_with_vid_pid.restype = ctypes.c_void_p
    lib.libusb_open_device_with_vid_pid.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint16,
        ctypes.c_uint16,
    ]
    lib.libusb_bulk_transfer.argtypes = [
        ctypes.c_void_p,
        ctypes.c_ubyte,
        ctypes.c_char_p,
        ctypes.c_int,
        ctypes.POINTER(ctypes.c_int),
        ctypes.c_uint,
    ]
    lib.libusb_bulk_transfer.restype = ctypes.c_int
    lib.libusb_claim_interface.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.libusb_claim_interface.restype = ctypes.c_int
    lib.libusb_close.argtypes = [ctypes.c_void_p]

    default_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "logs")
    logdir = sys.argv[1] if len(sys.argv) > 1 else default_dir
    os.makedirs(logdir, exist_ok=True)

    if lib.libusb_init(None) != 0:
        sys.exit("libusb_init failed")

    print(
        f"--- waiting for SM-T805Y UsbLogDxe ({VID:04x}:{PID:04x} EP 0x{EP_IN:02x})...",
        file=sys.stderr,
        flush=True,
    )

    buf = ctypes.create_string_buffer(16384)
    try:
        while True:
            h = lib.libusb_open_device_with_vid_pid(None, VID, PID)
            if not h:
                time.sleep(0.5)
                continue
            if lib.libusb_claim_interface(h, 0) != 0:
                lib.libusb_close(h)
                time.sleep(0.5)
                continue

            name = time.strftime("boot-%Y%m%d-%H%M%S.log")
            path = os.path.join(logdir, name)
            update_latest_pointer(logdir, name)
            print(f"--- connected, logging to {path}", file=sys.stderr, flush=True)

            with open(path, "ab", buffering=0) as out:
                while True:
                    got = ctypes.c_int(0)
                    rc = lib.libusb_bulk_transfer(
                        h, EP_IN, buf, len(buf), ctypes.byref(got), 1000
                    )
                    if got.value:
                        data = buf.raw[: got.value]
                        out.write(data)
                        sys.stdout.write(data.decode("ascii", "replace"))
                        sys.stdout.flush()
                    if rc not in (0, LIBUSB_ERROR_TIMEOUT):
                        break

            lib.libusb_close(h)
            print("\n--- disconnected, waiting for reconnect...", file=sys.stderr, flush=True)
    except KeyboardInterrupt:
        print("\n--- stopped", file=sys.stderr)


if __name__ == "__main__":
    main()
