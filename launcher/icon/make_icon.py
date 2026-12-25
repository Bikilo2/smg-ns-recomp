# SPDX-License-Identifier: GPL-3.0-or-later
"""Draws this launcher's icon, a plain gold star on a night-blue disc, into ../src-tauri/icons. Standard library only."""
import math
import os
import struct
import zlib

OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'src-tauri', 'icons')
STAR = [(math.sin(i * math.pi / 5) * r, -math.cos(i * math.pi / 5) * r + 0.04)
        for i in range(10) for r in [0.78 if i % 2 == 0 else 0.35]]


def inside(x, y):
    hit = False
    for (x1, y1), (x2, y2) in zip(STAR, STAR[1:] + STAR[:1]):
        if (y1 > y) != (y2 > y) and x < x1 + (y - y1) * (x2 - x1) / (y2 - y1):
            hit = not hit
    return hit


def sample(x, y):
    if x * x + y * y > 1:
        return (0, 0, 0, 0)
    return (255, 201, 40, 255) if inside(x, y) else (24, 34, 84, 255)


def png(path, size, n=3):
    rows = bytearray()
    for py in range(size):
        rows.append(0)
        for px in range(size):
            s = [sample((px + (i + .5) / n) / size * 2 - 1, (py + (j + .5) / n) / size * 2 - 1) for i in range(n) for j in range(n)]
            a = sum(c[3] for c in s)
            rows += bytes([round(sum(c[k] * c[3] for c in s) / a) if a else 0 for k in range(3)] + [round(a / len(s))])

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', size, size, 8, 6, 0, 0, 0))
                + chunk(b'IDAT', zlib.compress(bytes(rows), 9)) + chunk(b'IEND', b''))


if __name__ == '__main__':
    os.makedirs(OUT, exist_ok=True)
    for name, size in (('32x32.png', 32), ('128x128.png', 128), ('128x128@2x.png', 256)):
        png(os.path.join(OUT, name), size)
