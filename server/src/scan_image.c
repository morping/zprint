/*
 * Scan into one JPEG image in SDRAM.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/linker/devicetree_regions.h>
#include <zephyr/logging/log.h>

#include "jpeg_merge.h"
#include "scan_image.h"
#include "scanner.h"

LOG_MODULE_REGISTER(scan_image, LOG_LEVEL_INF);

#define SDRAM __attribute__((section(LINKER_DT_NODE_REGION_NAME(DT_NODELABEL(sdram1)))))

static uint8_t strip[256 * 1024] SDRAM;
static uint8_t image[4 * 1024 * 1024] SDRAM;
static struct jpeg_merge merge;
static size_t strip_len, strip_expected;
/* Held from the scan until the image has been used, the waiting time is bounded */
static K_SEM_DEFINE(image_free, 1, 1);

static int sink_block(void *ctx, const struct scanner_block *block)
{
	if (block->len > sizeof(strip)) {
		return -ENOMEM;
	}

	strip_len = 0;
	strip_expected = block->len;

	return 0;
}

static int sink_data(void *ctx, const void *data, size_t len)
{
	if (len > strip_expected - strip_len) {
		return -EBADMSG;
	}

	memcpy(strip + strip_len, data, len);
	strip_len += len;

	return strip_len == strip_expected ? jpeg_merge_add(&merge, strip, strip_len) : 0;
}

int scan_image(const struct escl_window *window, const uint8_t **jpeg, size_t *len)
{
	static const struct scanner_sink sink = {.block = sink_block, .data = sink_data};
	long size;
	int ret;

	if (k_sem_take(&image_free, K_SECONDS(60)) != 0) {
		return -EBUSY;
	}

	jpeg_merge_init(&merge, image, sizeof(image));
	ret = scanner_scan(window, &sink, NULL);
	size = ret == 0 ? jpeg_merge_finish(&merge) : ret;
	LOG_INF("Scan at %u dpi finished, %ld", window->dpi, size);
	if (size < 0) {
		k_sem_give(&image_free);
		return size;
	}

	*jpeg = image;
	*len = size;

	return 0;
}

void scan_image_release(void)
{
	k_sem_give(&image_free);
}
