# Writes the launcher icon (a 4x4 grid of colored pads) as PNGs, no libraries needed.
import struct, zlib, os, sys

COLORS = [(235, 90, 90), (240, 150, 80), (235, 215, 80), (175, 225, 80),
          (90, 215, 100), (70, 205, 160), (80, 205, 225), (90, 150, 235),
          (110, 110, 235), (165, 100, 235), (220, 95, 220), (235, 90, 160),
          (255, 255, 255), (200, 170, 120), (120, 200, 200), (200, 200, 90)]

def png(path, size):
    px = []
    pad = size // 12
    cell = (size - pad * 2) / 4
    for y in range(size):
        row = bytearray([0])
        for x in range(size):
            r, g, b, a = 24, 25, 36, 255
            cx, cy = x - pad, y - pad
            if 0 <= cx < cell * 4 and 0 <= cy < cell * 4:
                i, j = int(cx // cell), int(cy // cell)
                ix, iy = cx - i * cell, cy - j * cell
                gap = cell * 0.08
                if gap <= ix < cell - gap and gap <= iy < cell - gap:
                    r, g, b = COLORS[j * 4 + i]
            row += bytes([r, g, b, a])
        px.append(bytes(row))
    raw = b"".join(px)
    def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, "wb").write(data)

out = sys.argv[1]
for name, s in (("mdpi", 48), ("hdpi", 72), ("xhdpi", 96), ("xxhdpi", 144), ("xxxhdpi", 192)):
    png(os.path.join(out, "mipmap-" + name, "ic_launcher.png"), s)
png(os.path.join(out, "..", "icon_512.png"), 512)
