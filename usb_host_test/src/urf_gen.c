/*
 * A4, 600 dpi, 8 bit gray page with a block of diagonal gray ramps. The block is
 * sent as literal pixels to make a few megabytes, and any lost or repeated byte
 * shows up on paper as a break in the stripes.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include "urf_gen.h"

#define WIDTH	4960U
#define HEIGHT	7016U
#define LEFT	1000U
#define RIGHT	4000U
#define TOP	1000U
#define BOTTOM	2200U

/* "UNIRAST", 1 page; 8 bpp, gray, one sided, normal quality; size; 600 dpi */
static const uint8_t header[] = {
	'U', 'N', 'I', 'R', 'A', 'S', 'T', 0, 0, 0, 0, 1,
	8, 0, 1, 4, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, WIDTH >> 8, WIDTH & 0xff, 0, 0, HEIGHT >> 8, HEIGHT & 0xff,
	0, 0, 600 >> 8, 600 & 0xff, 0, 0, 0, 0, 0, 0, 0, 0,
};

/* Encode the next row, or run of identical white rows, into s->line */
static void next_rows(struct urf_stream *s)
{
	uint8_t *p = s->line;
	uint32_t rows = 1;

	if (s->y < TOP || s->y >= BOTTOM) {
		uint32_t end = s->y < TOP ? TOP : HEIGHT;

		rows = end - s->y < 256U ? end - s->y : 256U;
		*p++ = rows - 1U;
	} else {
		*p++ = 0;

		/* White up to the block: runs of at most 128 pixels */
		for (uint32_t n = LEFT; n > 0U;) {
			uint32_t run = n < 128U ? n : 128U;

			*p++ = run - 1U;
			*p++ = 0xff;
			n -= run;
		}

		/* Literal packets: 257 - count, then 2 to 128 pixels */
		for (uint32_t x = LEFT; x < RIGHT;) {
			uint32_t run = RIGHT - x < 128U ? RIGHT - x : 128U;

			*p++ = 257U - run;
			for (; run > 0U; run--, x++) {
				*p++ = (x + s->y) / 2U;
			}
		}
	}

	*p++ = 0x80; /* rest of the line is white */
	s->y += rows;
	s->len = p - s->line;
	s->pos = 0;
}

size_t urf_read(struct urf_stream *s, uint8_t *dst, size_t len)
{
	size_t done = 0;

	if (!s->started) {
		memcpy(s->line, header, sizeof(header));
		s->len = sizeof(header);
		s->started = 1;
	}

	while (done < len) {
		size_t n;

		if (s->pos == s->len) {
			if (s->y >= HEIGHT) {
				break;
			}
			next_rows(s);
		}

		n = s->len - s->pos < len - done ? s->len - s->pos : len - done;
		memcpy(dst + done, s->line + s->pos, n);
		s->pos += n;
		done += n;
	}

	return done;
}
