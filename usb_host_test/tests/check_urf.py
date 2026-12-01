#!/usr/bin/env python3
# Copyright (c) 2026 Mario Paja
# SPDX-License-Identifier: Apache-2.0
"""Host check of src/urf_gen.c: build it, generate the page and decode it."""
import pathlib, struct, subprocess, tempfile

src = pathlib.Path(__file__).resolve().parent.parent / 'src'
main = '''#include <stdio.h>
#include "urf_gen.h"
int main(void) {
    static struct urf_stream s; static unsigned char b[16384]; size_t n;
    do { n = urf_read(&s, b, sizeof(b)); fwrite(b, 1, n, stdout); } while (n == sizeof(b));
    return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    d = pathlib.Path(d)
    (d / 'main.c').write_text(main)
    subprocess.run(['cc', '-Wall', '-Werror', f'-I{src}', d / 'main.c', src / 'urf_gen.c', '-o', d / 't'], check=True)
    page = subprocess.run([d / 't'], capture_output=True, check=True).stdout

assert page[:12] == b'UNIRAST\0\0\0\0\1'
w, h, dpi = struct.unpack('>3I', page[24:36])
assert (w, h, dpi) == (4960, 7016, 600)
p, y = 44, 0
while p < len(page):
    rows = page[p] + 1; p += 1
    line = bytearray()
    while len(line) < w:
        c = page[p]; p += 1
        if c == 128:
            line += b'\xff' * (w - len(line))
        elif c < 128:
            line += page[p:p + 1] * (c + 1); p += 1
        else:
            line += page[p:p + 257 - c]; p += 257 - c
    assert len(line) == w, y
    block = bytes((x + y) // 2 & 0xff for x in range(1000, 4000)) if 1000 <= y < 2200 else b'\xff' * 3000
    assert line == b'\xff' * 1000 + block + b'\xff' * 960, y
    y += rows
assert y == h and p == len(page)
print(f'OK: {len(page)} bytes, {y} rows')
