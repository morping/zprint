/*
 * Join JPEG strips of equal width into one JPEG image without loss. The Huffman
 * coded data is rewritten, pixels are never decoded.
 *
 * Supports what the scanner sends: baseline, three components without
 * subsampling, one scan, optionally with restart markers. Portable C.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef JPEG_MERGE_H_
#define JPEG_MERGE_H_

#include <stddef.h>
#include <stdint.h>

struct jpeg_huff {
	/* Canonical code ranges per code length, for decoding */
	int32_t max[17];
	int32_t min[17];
	uint16_t first[17];
	uint8_t symbol[256];
	/* Code of each symbol for encoding, length 0 if it has none */
	uint16_t code[256];
	uint8_t length[256];
	uint8_t defined;
};

struct jpeg_merge {
	uint8_t *out;
	size_t size;
	size_t len;
	/* Offset of the image height in the output */
	size_t height_at;
	uint32_t width;
	uint32_t height;
	/* Bits waiting to be written */
	uint32_t acc;
	unsigned int bits;
	int16_t pred[3];
	struct jpeg_huff huff[2][2];
	/* Header of the first strip, the others have to match it */
	uint8_t header[1536];
	size_t header_len;
	int error;
};

/* Start an image that is written to out */
void jpeg_merge_init(struct jpeg_merge *m, uint8_t *out, size_t size);

/*
 * Append a strip below the previous ones, all but the last need a height which
 * is a multiple of 8. Returns 0, -EINVAL on unsupported or damaged input,
 * -ENOMEM if the output is full. Errors are permanent.
 */
int jpeg_merge_add(struct jpeg_merge *m, const uint8_t *jpeg, size_t len);

/* Complete the image, returns its size or a negative errno */
long jpeg_merge_finish(struct jpeg_merge *m);

#endif /* JPEG_MERGE_H_ */
