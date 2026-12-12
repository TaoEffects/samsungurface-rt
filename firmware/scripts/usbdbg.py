#!/usr/bin/env python3
"""Talk to the SM-T805Y UsbLogDxe debug channel (1209:0001, interface 1).

    usbdbg.py ping
    usbdbg.py peek ADDR [COUNT]              32-bit words, hex dump
    usbdbg.py dump ADDR LEN [FILE]           raw bytes (to FILE or hex to stdout)
    usbdbg.py poke ADDR VALUE                32-bit MMIO/RAM write
    usbdbg.py reboot [normal|download|recovery]
    usbdbg.py volumes                        FAT volumes (index: device path)
    usbdbg.py pull \\PATH LOCAL [--vol N]     copy from UEFI FAT volume
    usbdbg.py push LOCAL [\\PATH] [--vol N]   copy to UEFI FAT volume + SHA-256 verify
    usbdbg.py type TEXT [--enter]            send ASCII keystrokes to UEFI Shell/Setup
    usbdbg.py key NAME                       send special key (up|down|left|right|enter|esc|tab|bs|del|home|end|pgup|pgdn|f1..f12)

Numbers accept 0x prefixes. Runs concurrently with scripts/usblog.py (interface 0).
Uses libusb-1.0 directly via ctypes (Linux/WSL2 libusb-1.0.so.0 or Windows libusb-1.0.dll).
"""

import ctypes
import hashlib
import os
import struct
import sys
import time

VID, PID = 0x1209, 0x0001
EP_OUT, EP_IN, IFACE = 0x02, 0x82, 1
REQ_MAGIC, RSP_MAGIC = 0x47424455, 0x52424455  # 'UDBG', 'UDBR'
PING, READ, WRITE32, RESET = 1, 2, 3, 4
VOLUMES, FOPEN, FWRITE, FREAD, FCLOSE, KEY = 5, 6, 7, 8, 9, 10
MAX_READ = 4096
CHUNK = 4000          # 16 + 4000 is not a multiple of 512: every request ends short
MODES = {"normal": 0, "download": 1, "recovery": 4}
KEYS = {
    "up": (0x01, 0), "down": (0x02, 0), "right": (0x03, 0), "left": (0x04, 0),
    "home": (0x05, 0), "end": (0x06, 0), "ins": (0x07, 0), "del": (0x08, 0),
    "pgup": (0x09, 0), "pgdn": (0x0A, 0),
    "f1": (0x0B, 0), "f2": (0x0C, 0), "f3": (0x0D, 0), "f4": (0x0E, 0),
    "f5": (0x0F, 0), "f6": (0x10, 0), "f7": (0x11, 0), "f8": (0x12, 0),
    "f9": (0x13, 0), "f10": (0x14, 0), "f11": (0x15, 0), "f12": (0x16, 0),
    "esc": (0x17, 0), "enter": (0, 0x0D), "tab": (0, 0x09), "bs": (0, 0x08),
    "space": (0, 0x20),
}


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
            lib = ctypes.CDLL(name)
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
            lib.libusb_release_interface.argtypes = [ctypes.c_void_p, ctypes.c_int]
            lib.libusb_release_interface.restype = ctypes.c_int
            lib.libusb_close.argtypes = [ctypes.c_void_p]
            lib.libusb_error_name.argtypes = [ctypes.c_int]
            lib.libusb_error_name.restype = ctypes.c_char_p
            if lib.libusb_init(None) != 0:
                sys.exit("libusb_init failed")
            return lib
        except OSError as exc:
            last_err = exc
    sys.exit(
        f"Failed to load libusb-1.0 ({last_err}). "
        "Install libusb-1.0-0 on Linux/WSL2 or place libusb-1.0.dll next to usbdbg.py on Windows."
    )


def num(s):
    return int(s, 0)


class Dbg:
    def __init__(self, lib):
        self.lib = lib
        self.h = lib.libusb_open_device_with_vid_pid(None, VID, PID)
        if not self.h:
            sys.exit("1209:0001 not found - tablet not in UEFI, missing driver, or not root?")
        rc = lib.libusb_claim_interface(self.h, IFACE)
        if rc:
            sys.exit(f"claim interface {IFACE}: {lib.libusb_error_name(rc).decode()}")

    def close(self):
        self.lib.libusb_release_interface(self.h, IFACE)
        self.lib.libusb_close(self.h)

    def call(self, cmd, a0=0, a1=0, expect=0, payload=b""):
        assert (16 + len(payload)) % 512 != 0
        req = struct.pack("<IIII", REQ_MAGIC, cmd, a0, a1) + payload
        done = ctypes.c_int(0)
        rc = self.lib.libusb_bulk_transfer(
            self.h, EP_OUT, req, len(req), ctypes.byref(done), 2000
        )
        if rc:
            sys.exit(f"send: {self.lib.libusb_error_name(rc).decode()}")
        buf = ctypes.create_string_buffer(16 + expect)
        rc = self.lib.libusb_bulk_transfer(
            self.h, EP_IN, buf, 16 + expect, ctypes.byref(done), 3000
        )
        if rc:
            sys.exit(f"receive: {self.lib.libusb_error_name(rc).decode()}")
        magic, status, length, efi = struct.unpack_from("<IIII", buf.raw)
        if magic != RSP_MAGIC:
            sys.exit(f"bad reply magic {magic:#x}")
        if status:
            sys.exit(f"device error {status}" + (f" (EFI status {efi:#x})" if efi else ""))
        return buf.raw[16 : 16 + length]

    def read(self, addr, length):
        out = b""
        while length:
            n = min(length, MAX_READ)
            out += self.call(READ, addr, n, expect=n)
            addr += n
            length -= n
        return out


def pull_bytes(d, remote, vol):
    d.call(FOPEN, vol, payload=remote.encode())
    out = b""
    while True:
        chunk = d.call(FREAD, CHUNK, expect=CHUNK)
        out += chunk
        if not chunk:
            break
    d.call(FCLOSE)
    return out


def push(d, local, remote, vol):
    with open(local, "rb") as fp:
        data = fp.read()
    d.call(FOPEN, vol | 0x100, payload=remote.encode())
    t = time.monotonic()
    off = 0
    while off < len(data):
        n = min(CHUNK, len(data) - off)
        if (16 + n) % 512 == 0:
            n -= 1
        d.call(FWRITE, payload=data[off : off + n])
        off += n
        if off % (CHUNK * 256) < CHUNK:
            print(f"  {off}/{len(data)} bytes", flush=True)
    d.call(FCLOSE)
    secs = max(time.monotonic() - t, 1e-6)
    print(f"wrote {len(data)} bytes in {secs:.1f} s ({len(data) / secs / 1024:.0f} KiB/s)")
    back = pull_bytes(d, remote, vol)
    ok = hashlib.sha256(back).digest() == hashlib.sha256(data).digest()
    print(f"verify: {'OK' if ok else 'MISMATCH'} (sha256 {hashlib.sha256(data).hexdigest()[:16]})")
    if not ok:
        sys.exit(1)


def hexdump(addr, data, words):
    for off in range(0, len(data), 16):
        chunk = data[off : off + 16]
        if words:
            cols = " ".join(
                f"{w:08x}" for w in struct.unpack_from(f"<{len(chunk) // 4}I", chunk)
            )
        else:
            cols = " ".join(f"{b:02x}" for b in chunk)
        print(f"{addr + off:08x}: {cols}")


def main(argv):
    if not argv:
        sys.exit(__doc__)
    cmd, args = argv[0], argv[1:]
    lib = load_libusb()

    if cmd == "reboot":
        mode = args[0] if args else "normal"
        if mode not in MODES:
            sys.exit(f"unknown reboot mode '{mode}' (use normal|download|recovery)")
        d = Dbg(lib)
        d.call(RESET, MODES[mode])
        d.close()
        print(f"rebooting ({mode})")
        return

    d = Dbg(lib)
    try:
        if cmd == "ping":
            print(d.call(PING, expect=4).decode())
        elif cmd == "peek":
            addr = num(args[0]) & ~3
            count = num(args[1]) if len(args) > 1 else 1
            hexdump(addr, d.read(addr, count * 4), words=True)
        elif cmd == "dump":
            addr, length = num(args[0]), num(args[1])
            data = d.read(addr, length)
            if len(args) > 2:
                with open(args[2], "wb") as fp:
                    fp.write(data)
                print(f"{len(data)} bytes -> {args[2]}")
            else:
                hexdump(addr, data, words=False)
        elif cmd == "poke":
            d.call(WRITE32, num(args[0]), num(args[1]))
        elif cmd == "type":
            add_enter = False
            if "--enter" in args:
                add_enter = True
                args = [a for a in args if a != "--enter"]
            text = " ".join(args).replace("\\r", "\r").replace("\\n", "\r").replace("\\t", "\t").replace("\\e", "\x1b")
            if add_enter:
                text += "\r"
            payload = text.encode("ascii")
            for off in range(0, len(payload), 128):
                d.call(KEY, 0, 0, payload=payload[off : off + 128])
        elif cmd == "key":
            name = args[0].lower()
            if name not in KEYS:
                sys.exit(f"unknown key '{name}' (valid: {', '.join(sorted(KEYS))})")
            scan, uni = KEYS[name]
            d.call(KEY, scan, uni)
        elif cmd in ("volumes", "push", "pull"):
            vol = 0
            if "--vol" in args:
                i = args.index("--vol")
                vol = num(args[i + 1])
                del args[i : i + 2]
            if cmd == "volumes":
                print(d.call(VOLUMES, expect=MAX_READ).decode(), end="")
            elif cmd == "push":
                remote = args[1] if len(args) > 1 else "\\" + os.path.basename(args[0])
                push(d, args[0], remote, vol)
            else:
                data = pull_bytes(d, args[0], vol)
                with open(args[1], "wb") as fp:
                    fp.write(data)
                print(f"{len(data)} bytes -> {args[1]}")
        else:
            sys.exit(__doc__)
    finally:
        d.close()


if __name__ == "__main__":
    main(sys.argv[1:])
