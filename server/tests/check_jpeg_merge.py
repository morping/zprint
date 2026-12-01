#!/usr/bin/env python3
# Copyright (c) 2026 Mario Paja
# SPDX-License-Identifier: Apache-2.0
"""
Host check of src/jpeg_merge.c: merged strips must decode to exactly the pixels
of the single strips. Needs Pillow. Optionally pass files with captured strips,
in order, to check them as well.
"""
import io, pathlib, random, subprocess, sys, tempfile
from PIL import Image

src = pathlib.Path(__file__).resolve().parent.parent / 'src'
main = r'''
#include <stdio.h>
#include <stdlib.h>
#include "jpeg_merge.h"
int main(int argc, char **argv)
{
	static struct jpeg_merge m;
	size_t size = strtoul(argv[1], NULL, 0);
	uint8_t *out = malloc(size);
	long n;

	jpeg_merge_init(&m, out, size);
	for (int i = 2; i < argc; i++) {
		FILE *f = fopen(argv[i], "rb");
		uint8_t *in = malloc(1 << 22);
		size_t len = fread(in, 1, 1 << 22, f);
		/* exact size, so that reading past the end is reported */
		uint8_t *exact = realloc(in, len ? len : 1);

		jpeg_merge_add(&m, exact, len);
		free(exact);
		fclose(f);
	}
	n = jpeg_merge_finish(&m);
	if (n > 0) fwrite(out, 1, n, stdout);
	free(out);
	return n > 0 ? 0 : 2;
}
'''
d = pathlib.Path(tempfile.mkdtemp())
(d / 'main.c').write_text(main)
subprocess.run(['cc', '-g', '-Wall', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                f'-I{src}', d / 'main.c', src / 'jpeg_merge.c', '-o', d / 't'], check=True)


def merge(files, size=1 << 24):
    return subprocess.run([d / 't', str(size), *files], capture_output=True)


def check(files):
    result = merge(files)
    assert result.returncode == 0, result.stderr.decode()
    parts = [Image.open(f).convert('RGB') for f in files]
    whole = Image.open(io.BytesIO(result.stdout))
    whole.load()
    assert whole.size == (parts[0].width, sum(p.height for p in parts)), whole.size
    y = 0
    for p in parts:
        assert whole.crop((0, y, p.width, y + p.height)).tobytes() == p.tobytes(), f'strip at {y}'
        y += p.height
    return whole.size, len(result.stdout)


random.seed(1)
for width, heights, quality, restart in ((1276, [32] * 6, 75, 256), (101, [8, 16, 5], 100, 3),
                                         (640, [32, 32], 10, 0)):
    files = []
    for i, h in enumerate(heights):
        # noise and flat blocks give both long codes and large DC steps
        im = Image.frombytes('RGB', (width, h), random.randbytes(width * h * 3))
        im.paste((255 * (i % 2),) * 3, (0, 0, width // 2, h))
        f = d / f'{width}_{i}.jpg'
        im.save(f, 'JPEG', quality=quality, subsampling=0, restart_marker_blocks=restart)
        files.append(f)
    print('OK synthetic', check(files))

if len(sys.argv) > 1:
    print('OK captured', len(sys.argv) - 1, 'strips', check(sys.argv[1:]))

# damaged input and a small output must be refused without bad memory accesses
good = (d / '1276_0.jpg').read_bytes()
assert merge([d / '1276_0.jpg'], 100).returncode == 2
assert merge([d / '101_2.jpg', d / '101_0.jpg']).returncode == 2
assert merge([d / '1276_0.jpg', d / '640_0.jpg']).returncode == 2
bad = d / 'bad.jpg'
for n in range(600):
    data = bytearray(good)
    if n % 3 == 0:
        data = data[:random.randrange(len(data))]
    else:
        for _ in range(1 + n % 5):
            data[random.randrange(2, 700 if n % 3 == 1 else len(data))] = random.randrange(256)
    bad.write_bytes(data)
    result = merge([bad])
    assert result.returncode in (0, 2), result.stderr.decode()
print('OK damaged input')
