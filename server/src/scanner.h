/*
 * Scanner of the Samsung M2070 on its vendor specific USB interface.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef SCANNER_H_
#define SCANNER_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "escl.h"

bool scanner_present(void);

/* Ask the scanner what it is and describe the answer, returns the text length */
size_t scanner_describe(char *text, size_t size);

/* One image block as announced by the scanner */
struct scanner_block {
	uint32_t len;
	uint16_t lines;
	uint16_t width;
	bool last;
};

struct scanner_sink {
	/* Both return 0, or a negative errno to cancel the scan */
	int (*block)(void *ctx, const struct scanner_block *block);
	int (*data)(void *ctx, const void *data, size_t len);
};

/* Scan an area of the flatbed in color, JPEG compressed, at 150 or 300 dpi */
int scanner_scan(const struct escl_window *window, const struct scanner_sink *sink, void *ctx);

#endif /* SCANNER_H_ */
