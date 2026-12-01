# Copyright (c) 2026 Mario Paja
# SPDX-License-Identifier: Apache-2.0

import struct
W, H, DPI = 4960, 7016, 600  # A4

def kind(y):  # a square outline and a solid bar, well inside the margins
    if 1000 <= y < 1040 or 2960 <= y < 3000: return ((1000, 3000),)
    if 1040 <= y < 2960: return ((1000, 1040), (2960, 3000))
    if 3500 <= y < 3800: return ((1000, 4000),)
    return ()

def line(spans):
    out, x = bytearray(), 0
    for a, b in spans:
        for n, v in ((a - x, 255), (b - a, 0)):
            while n:
                k = min(n, 128); out += bytes((k - 1, v)); n -= k
        x = b
    out.append(128)  # rest of line is white
    return bytes(out)

data = bytearray(b'UNIRAST\0' + struct.pack('>I', 1))
data += struct.pack('>4B8x3I8x', 8, 0, 1, 4, W, H, DPI)
y = 0
while y < H:
    n = 1
    while n < 256 and y + n < H and kind(y + n) == kind(y): n += 1
    data += bytes((n - 1,)) + line(kind(y)); y += n

# self-check: decode and count lines and pixels
p, rows = 44, 0
while p < len(data):
    rep = data[p] + 1; p += 1; x = 0
    while x < W:
        c = data[p]; p += 1
        if c == 128: x = W
        else: assert c < 128; x += c + 1; p += 1
    assert x == W; rows += rep
assert rows == H
open('test.urf', 'wb').write(data); print(len(data), 'bytes ok')
