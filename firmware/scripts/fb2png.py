#!/usr/bin/env python3
"""Convert a raw 2560x1600x32bpp BGRA framebuffer dump to PNG."""
import struct
import sys
import zlib


def main():
    if len(sys.argv) < 3:
        sys.exit("usage: fb2png.py INPUT.raw OUTPUT.png [WIDTH] [HEIGHT]")
    inp, outp = sys.argv[1], sys.argv[2]
    w = int(sys.argv[3]) if len(sys.argv) > 3 else 2560
    h = int(sys.argv[4]) if len(sys.argv) > 4 else 1600
    raw = open(inp, "rb").read()
    stride = w * 4
    rows = bytearray()
    for y in range(h):
        rows.append(0)
        row = raw[y * stride : (y + 1) * stride]
        rgb = bytearray(w * 3)
        rgb[0::3] = row[2::4]
        rgb[1::3] = row[1::4]
        rgb[2::3] = row[0::4]
        rows.extend(rgb)

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    png = (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(bytes(rows), 1))
        + chunk(b"IEND", b"")
    )
    open(outp, "wb").write(png)
    print(f"Wrote {outp} ({w}x{h}, {len(png)} bytes)")


if __name__ == "__main__":
    main()
