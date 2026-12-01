/*
 * Streaming generator for a large A4 URF test page.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef URF_GEN_H_
#define URF_GEN_H_

#include <stddef.h>
#include <stdint.h>

#define URF_LINE_MAX 3200

/* Zero initialize to start a new page */
struct urf_stream {
	uint8_t line[URF_LINE_MAX];
	size_t len;
	size_t pos;
	uint32_t y;
	int started;
};

/* Copy the next bytes of the page, less than len only at the end of the page */
size_t urf_read(struct urf_stream *s, uint8_t *dst, size_t len);

#endif /* URF_GEN_H_ */
