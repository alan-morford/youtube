#!/usr/bin/env python3
"""Write a plain 64x64 launcher icon: rounded red tile with a white play
triangle and the spike's number as pips. Usage: mkicon.py out.png [n]"""
import struct, sys, zlib

def png(path, w, h, px):
    raw = b"".join(b"\0" + bytes(px[y * w * 4:(y + 1) * w * 4]) for y in range(h))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))

out, n = sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 0
W = H = 64
px = [0] * (W * H * 4)
for y in range(H):
    for x in range(W):
        i = (y * W + x) * 4
        r = 12  # corner radius
        cx, cy = min(max(x, r), W - 1 - r), min(max(y, r), H - 1 - r)
        if (x - cx) ** 2 + (y - cy) ** 2 > r * r:
            continue
        col = (204, 32, 32, 255)
        # play triangle
        if 24 <= x <= 44 and abs(y - 30) <= (44 - x) * 0.5:  # apex at x=44
            col = (255, 255, 255, 255)
        # pips for the spike number along the bottom
        for k in range(n):
            px0 = 32 - (n * 8) // 2 + k * 8 + 4
            if (x - px0) ** 2 + (y - 52) ** 2 <= 6:
                col = (255, 255, 255, 255)
        px[i:i + 4] = col
png(out, W, H, px)
