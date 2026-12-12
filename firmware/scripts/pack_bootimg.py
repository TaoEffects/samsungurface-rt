#!/usr/bin/env python3
"""
Package CHAGALLLTE_UEFI.fd into a flashable Samsung SM-T805Y (chagalllte) boot.img.

What this script does (100% standalone — no external mkbootimg required!):
  1. Prepends a 4 KB (0x1000) ARM32 Linux zImage header stub matching SM-T805Y:
       - 0x00..0x1C : 8 x ARM NOP (0xE1A00000)
       - 0x20       : 0xEA0003F6 (b +0xFE0 -> jumps cleanly to +0x1000 = 0x20009000)
       - 0x24       : 0x016F2818 (ARM zImage magic)
       - 0x28       : 0x00000000 (_start)
       - 0x2C       : 0x1000 + len(fd) (_end)
       - 0x30..0xFFF: zero padding
  2. Wraps the resulting zImage in an Android v0 boot.img with SM-T805Y offsets:
       --base           0x10000000
       --kernel_offset  0x00008000  (header kernel_addr = 0x10008000; S-Boot loads at 0x20008000)
       --ramdisk_offset 0x01000000  (header ramdisk_addr = 0x11000000)
       --tags_offset    0x00000100  (header tags_addr = 0x10000100)
       --pagesize       2048
  3. Appends Samsung's mandatory 16-byte "SEANDROIDENFORCE" trailer (from hardware/samsung/mkbootimg.mk).
  4. Validates final boot.img size <= 8,388,608 bytes (BOARD_BOOTIMAGE_PARTITION_SIZE).
"""

import argparse
import hashlib
import os
import struct
import sys

BOOT_MAGIC = b"ANDROID!"
PAGE_SIZE = 2048
BASE_ADDR = 0x10000000
KERNEL_ADDR = BASE_ADDR + 0x00008000
RAMDISK_ADDR = BASE_ADDR + 0x01000000
SECOND_ADDR = 0x00000000
TAGS_ADDR = BASE_ADDR + 0x00000100
MAX_BOOT_PART_SIZE = 8388608  # 8 MiB (mmcblk0p9)
ZIMAGE_STUB_SIZE = 0x1000     # 4 KB aligned -> CHAGALLLTE_UEFI.fd lands at 0x20009000


def pad_to_page(data: bytes, page_size: int = PAGE_SIZE) -> bytes:
    rem = len(data) % page_size
    if rem == 0:
        return data
    return data + b"\x00" * (page_size - rem)


def build_zimage(fd_bytes: bytes) -> bytes:
    total_size = ZIMAGE_STUB_SIZE + len(fd_bytes)
    stub = bytearray(ZIMAGE_STUB_SIZE)

    # 8 x ARM NOP (mov r0, r0) at 0x00..0x1C (matches live SM-T805Y zImage)
    for i in range(8):
        struct.pack_into("<I", stub, i * 4, 0xE1A00000)

    # At offset 0x20: branch to CPU/Watchdog/Cache sanitizer at +0x40
    # PC = 0x28, target = 0x40 -> delta = 0x18 -> imm24 = 6 -> 0xEA000006
    struct.pack_into("<I", stub, 0x20, 0xEA000006)
    struct.pack_into("<I", stub, 0x24, 0x016F2818)  # ARM zImage magic
    struct.pack_into("<I", stub, 0x28, 0x00000000)  # _start
    struct.pack_into("<I", stub, 0x2C, total_size)  # _end

    # ARM32 CPU / Watchdog / MMU / Cache Sanitizer at +0x40 (preserves r1/r2):
    # Matches J0SH1X/Exynos5Pkg BootShim safety guarantees before entering PrePi at +0x1000.
    sanitizer = [
        0xE3A000D3,  # +0x40: mov  r0, #0xD3            ; SVC mode, IRQ + FIQ masked
        0xE12FF000,  # +0x44: msr  CPSR_cxsf, r0
        0xE3004000,  # +0x48: movw r4, #0x0000
        0xE341401D,  # +0x4C: movt r4, #0x101D          ; r4 = 0x101D0000 (s3c2410-wdt)
        0xE5940000,  # +0x50: ldr  r0, [r4]             ; WTCON
        0xE3C00025,  # +0x54: bic  r0, r0, #0x25        ; clear ENABLE|INTEN|RSTEN
        0xE5840000,  # +0x58: str  r0, [r4]             ; stop S-Boot watchdog
        0xEE110F10,  # +0x5C: mrc  p15, 0, r0, c1, c0, 0 ; read SCTLR
        0xE3C00007,  # +0x60: bic  r0, r0, #0x07        ; M=0 (MMU off), A=0, C=0 (D-cache off)
        0xE3C00A02,  # +0x64: bic  r0, r0, #0x2000      ; V=0 (low vectors)
        0xE3C00203,  # +0x68: bic  r0, r0, #0x30000000  ; TRE=0, AFE=0
        0xE3800C18,  # +0x6C: orr  r0, r0, #0x1800      ; I=1 (I-cache on), Z=1 (branch pred)
        0xEE010F10,  # +0x70: mcr  p15, 0, r0, c1, c0, 0 ; write SCTLR
        0xE3A00000,  # +0x74: mov  r0, #0
        0xEE080F17,  # +0x78: mcr  p15, 0, r0, c8, c7, 0 ; TLBIALL
        0xEE070FD5,  # +0x7C: mcr  p15, 0, r0, c7, c5, 6 ; BPIALL
        0xEE070F15,  # +0x80: mcr  p15, 0, r0, c7, c5, 0 ; ICIALLU
        0xF57FF04F,  # +0x84: dsb  sy
        0xF57FF06F,  # +0x88: isb  sy
        # Enable VFPv4 / NEON before PrePi (GCC -mfpu=neon-vfpv4 emits vmov/vstr in PeiUniCore):
        0xEE110F50,  # +0x8C: mrc  p15, 0, r0, c1, c0, 2 ; read CPACR
        0xE380060F,  # +0x90: orr  r0, r0, #0x00F00000   ; CP10 + CP11 full access (PL1 & PL0)
        0xE3C00103,  # +0x94: bic  r0, r0, #0xC0000000   ; clear ASEDIS (31) and D32DIS (30)
        0xEE010F50,  # +0x98: mcr  p15, 0, r0, c1, c0, 2 ; write CPACR
        0xF57FF06F,  # +0x9C: isb  sy
        0xE3A00101,  # +0xA0: mov  r0, #0x40000000       ; FPEXC.EN = 1
        0xEEE80A10,  # +0xA4: vmsr fpexc, r0
        0xF57FF06F,  # +0xA8: isb  sy
        0xEA0003D3,  # +0xAC: b    +0x1000               ; 0xAC + 8 + 0x3D3*4 = 0x1000 -> 0x20009000
    ]
    for idx, word in enumerate(sanitizer):
        struct.pack_into("<I", stub, 0x40 + idx * 4, word)

    return bytes(stub) + fd_bytes


def build_bootimg(zimage: bytes, ramdisk: bytes = b"", cmdline: str = "") -> bytes:
    # Compute Android boot v0 SHA-1 ID (32-byte field, first 20 bytes = SHA-1)
    sha = hashlib.sha1()
    sha.update(zimage)
    sha.update(struct.pack("<I", len(zimage)))
    sha.update(ramdisk)
    sha.update(struct.pack("<I", len(ramdisk)))
    sha.update(b"")
    sha.update(struct.pack("<I", 0))
    boot_id = sha.digest() + b"\x00" * 12

    board_name = b"\x00" * 16
    cmdline_bytes = cmdline.encode("ascii")[:511]
    cmdline_padded = cmdline_bytes + b"\x00" * (512 - len(cmdline_bytes))
    extra_cmdline = b"\x00" * 1024

    # Android boot_img_hdr_v0 layout
    header = struct.pack(
        "<8sIIIIIIIIII16s512s32s1024s",
        BOOT_MAGIC,
        len(zimage),
        KERNEL_ADDR,
        len(ramdisk),
        RAMDISK_ADDR,
        0,             # second_size
        SECOND_ADDR,
        TAGS_ADDR,
        PAGE_SIZE,
        0,             # unused / header_version = 0
        0,             # os_version
        board_name,
        cmdline_padded,
        boot_id,
        extra_cmdline,
    )

    bootimg = bytearray()
    bootimg += pad_to_page(header)
    bootimg += pad_to_page(zimage)
    if ramdisk:
        bootimg += pad_to_page(ramdisk)

    # Mandatory Samsung S-Boot trailer (hardware/samsung/mkbootimg.mk)
    bootimg += b"SEANDROIDENFORCE"
    return bytes(bootimg)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Package Exynos5420Pkg CHAGALLLTE_UEFI.fd into SM-T805Y boot.img"
    )
    parser.add_argument(
        "--fd",
        required=True,
        help="Path to compiled CHAGALLLTE_UEFI.fd",
    )
    parser.add_argument(
        "--out-zimage",
        default=None,
        help="Optional output path for intermediate zImage",
    )
    parser.add_argument(
        "--out",
        required=True,
        help="Output path for flashable boot.img",
    )
    args = parser.parse_args()

    if not os.path.isfile(args.fd):
        print(f"ERROR: FD file not found: {args.fd}", file=sys.stderr)
        return 1

    with open(args.fd, "rb") as f:
        fd_bytes = f.read()

    if len(fd_bytes) == 0:
        print("ERROR: FD file is empty", file=sys.stderr)
        return 1

    zimage = build_zimage(fd_bytes)
    if args.out_zimage:
        with open(args.out_zimage, "wb") as f:
            f.write(zimage)
        print(f"Wrote zImage ({len(zimage)} bytes) -> {args.out_zimage}")

    bootimg = build_bootimg(zimage)
    if len(bootimg) > MAX_BOOT_PART_SIZE:
        print(
            f"ERROR: boot.img size ({len(bootimg)} bytes) exceeds "
            f"BOARD_BOOTIMAGE_PARTITION_SIZE ({MAX_BOOT_PART_SIZE} bytes)!",
            file=sys.stderr,
        )
        return 1

    with open(args.out, "wb") as f:
        f.write(bootimg)

    print(f"SUCCESS: Packaged SM-T805Y boot.img -> {args.out}")
    print(f"  FD input size     : {len(fd_bytes)} bytes (XIP @ 0x20009000)")
    print(f"  zImage stub + FD  : {len(zimage)} bytes (S-Boot load/jump @ 0x20008000)")
    print(f"  Final boot.img    : {len(bootimg)} bytes / {MAX_BOOT_PART_SIZE} max (+SEANDROIDENFORCE)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
