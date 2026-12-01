/*
 * Scanner of the Samsung M2070 on its vendor specific USB interface. Commands
 * are 1b a8 <code> <length>, replies start with a8 and carry their length.
 *
 * Partly derived from the xerox_mfp backend of SANE (https://sane-project.org),
 * which provided the scan protocol: command and status codes, the scan window
 * layout and the order of the commands.
 *   Copyright 2008-2016 ABC <abc@telekom.ru>
 *   Copyright 2010 Alexander Kuznetsov <acca(at)cpan.org>
 *   Color scanning by Laxmeesh Onkar Markod <m.laxmeesh@samsung.com>
 * Rewritten for Zephyr, 2026:
 *   Copyright (c) 2026 Mario Paja
 *
 * This file is free software, you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 2 of the License, or (at your option) any later
 * version. It is distributed without any warranty. See LICENSES/GPL-2.0.txt.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>

#include "usbh_class.h"
#include "scanner.h"
#include "usb_bulk.h"

LOG_MODULE_REGISTER(scanner, LOG_LEVEL_INF);

#define SCANNER_VID	0x04e8
#define SCANNER_PID	0x3469
#define SCANNER_IFACE	0

#define CMD_ABORT		0x06
#define CMD_INQUIRY		0x12
#define CMD_RESERVE_UNIT	0x16
#define CMD_RELEASE_UNIT	0x17
#define CMD_SET_WINDOW		0x24
#define CMD_READ		0x28
#define CMD_READ_IMAGE		0x29
#define CMD_OBJECT_POSITION	0x31

#define STATUS_CHECK	0x02
#define STATUS_CANCEL	0x04
#define STATUS_BUSY	0x08

#define MSG_SCANNING_PARAM	0x30
#define MSG_END_BLOCK		0x81

/* State bits that waiting does not clear: no document, jam, cover, lock, area */
#define STATE_FATAL		0x370
#define STATE_NO_ERROR		0x001

#define MODE_RGB24		0x05
#define COMPRESSION_JPEG	0x06
#define SOURCE_FLATBED		0x40

/* Image data is read in pieces of this size */
#define READ_SIZE	8192
#define REPLY_CODE	0xa8
#define MSG_PRODUCT	0x10
#define INQUIRY_LEN	70

static K_SEM_DEFINE(done, 0, 1);
/* Held while the device is in use, so it is not freed under a transfer */
static K_MUTEX_DEFINE(lock);
static struct usb_device *scanner;
static uint8_t ep_in, ep_out;

/* Send a command and read its reply, caller holds the lock */
static int transact(uint8_t *cmd, size_t cmd_len, uint8_t *reply, size_t size)
{
	int ret;

	if (scanner == NULL) {
		return -ENODEV;
	}

	ret = usb_bulk(scanner, ep_out, cmd, cmd_len, &done, K_SECONDS(5));
	if (ret < 0 || reply == NULL) {
		return ret < 0 ? ret : 0;
	}

	ret = usb_bulk(scanner, ep_in, reply, size, &done, K_SECONDS(30));
	if (ret < 3) {
		return ret < 0 ? ret : -EBADMSG;
	}

	return reply[0] == REPLY_CODE && ret == reply[2] + 3 ? ret : -EBADMSG;
}

static int command(uint8_t code, uint8_t *reply, size_t size)
{
	uint8_t cmd[4] = {0x1b, 0xa8, code, 0};

	return transact(cmd, sizeof(cmd), reply, size);
}

/* Check the status byte of a reply to a scanning command */
static int status_of(const uint8_t *reply, size_t state_at)
{
	uint16_t state;

	switch (reply[1]) {
	case STATUS_BUSY:
		return -EBUSY;
	case STATUS_CANCEL:
		return -ECANCELED;
	case STATUS_CHECK:
		state = sys_get_be16(&reply[state_at]);
		if ((state & STATE_FATAL) != 0) {
			LOG_ERR("Scanner state 0x%04x", state);
			return -EIO;
		}

		/* Anything else, such as warming up or still in use, passes */
		return (state & ~STATE_NO_ERROR) != 0 ? -EBUSY : 0;
	default:
		return 0;
	}
}

/* Repeat a command while the scanner is busy, it may be warming up */
static int command_wait(uint8_t code, uint8_t *reply, size_t size, size_t state_at)
{
	int64_t end = k_uptime_get() + 60 * MSEC_PER_SEC;

	while (true) {
		int ret = command(code, reply, size);

		if (ret < 0) {
			return ret;
		}

		ret = status_of(reply, state_at);
		if (ret != -EBUSY || k_uptime_get() > end) {
			return ret;
		}

		k_msleep(100);
	}
}

static int set_window(const struct escl_window *w, uint8_t *reply, size_t size)
{
	uint8_t cmd[25] = {0x1b, 0xa8, CMD_SET_WINDOW, 0x13, MSG_SCANNING_PARAM};
	int64_t end = k_uptime_get() + 60 * MSEC_PER_SEC;
	int ret;

	sys_put_be32(w->width, &cmd[5]);
	sys_put_be32(w->height, &cmd[9]);
	/* Offsets are whole inches and hundredths */
	cmd[15] = w->x / 1200;
	cmd[16] = (w->x % 1200) / 12;
	cmd[17] = w->y / 1200;
	cmd[18] = (w->y % 1200) / 12;
	/* Resolution codes of the device, x and y */
	cmd[13] = cmd[14] = w->dpi == 300 ? 5 : 2;
	cmd[19] = MODE_RGB24;
	cmd[20] = COMPRESSION_JPEG;
	cmd[22] = 2; /* threshold, unused in color */
	cmd[23] = SOURCE_FLATBED;

	while (true) {
		ret = transact(cmd, sizeof(cmd), reply, size);
		ret = ret < 0 ? ret : status_of(reply, 4);
		if (ret != -EBUSY || k_uptime_get() > end) {
			return ret;
		}

		k_msleep(100);
	}
}

/* Pass the data of one block on, chunk is READ_SIZE bytes */
static int read_block(uint32_t left, uint8_t *chunk, const struct scanner_sink *sink, void *ctx)
{
	int ret = command(CMD_READ_IMAGE, NULL, 0);

	while (ret == 0 && left > 0) {
		/* IN transfers take whole packets, the last one may be short */
		size_t want = MIN(ROUND_UP(left, 64), READ_SIZE);
		int got = usb_bulk(scanner, ep_in, chunk, want, &done, K_SECONDS(30));

		if (got <= 0) {
			return got < 0 ? got : -EBADMSG;
		}

		if ((uint32_t)got > left) {
			LOG_WRN("Scanner sent %u bytes too many", got - left);
			got = left;
		}

		left -= got;
		ret = sink->data(ctx, chunk, got);
	}

	return ret;
}

static int scan_locked(const struct escl_window *window, const struct scanner_sink *sink, void *ctx)
{
	static uint8_t chunk[READ_SIZE];
	struct scanner_block block;
	uint8_t r[128];
	int ret;

	ret = command_wait(CMD_RESERVE_UNIT, r, sizeof(r), 4);
	if (ret != 0) {
		return ret;
	}

	ret = set_window(window, r, sizeof(r));
	if (ret != 0) {
		goto release;
	}

	ret = command_wait(CMD_OBJECT_POSITION, r, sizeof(r), 4);
	if (ret != 0) {
		goto release;
	}

	do {
		ret = command_wait(CMD_READ, r, sizeof(r), 12);
		if (ret != 0) {
			break;
		}

		block.len = sys_get_be32(&r[4]);
		block.lines = sys_get_be16(&r[8]);
		block.width = sys_get_be16(&r[10]);
		block.last = r[3] == MSG_END_BLOCK;
		LOG_DBG("Block %u bytes, %u x %u%s", block.len, block.width, block.lines,
			block.last ? ", last" : "");

		ret = sink->block(ctx, &block);
		if (ret == 0 && block.len > 0) {
			ret = read_block(block.len, chunk, sink, ctx);
		}
	} while (ret == 0 && !block.last);

	if (ret != 0) {
		(void)command(CMD_ABORT, r, sizeof(r));
	}

release:
	(void)command(CMD_RELEASE_UNIT, r, sizeof(r));

	return ret;
}

int scanner_scan(const struct escl_window *window, const struct scanner_sink *sink, void *ctx)
{
	int ret;

	k_mutex_lock(&lock, K_FOREVER);
	ret = scanner != NULL ? scan_locked(window, sink, ctx) : -ENODEV;
	k_mutex_unlock(&lock);

	return ret;
}

bool scanner_present(void)
{
	return scanner != NULL;
}

size_t scanner_describe(char *text, size_t size)
{
	uint8_t r[128];
	int ret = -ENODEV;
	size_t len;

	k_mutex_lock(&lock, K_FOREVER);
	if (scanner != NULL) {
		ret = command(CMD_INQUIRY, r, sizeof(r));
	}
	k_mutex_unlock(&lock);

	if (ret == -ENODEV) {
		len = snprintf(text, size, "scanner: not connected\n");
	} else if (ret < INQUIRY_LEN || r[3] != MSG_PRODUCT) {
		len = snprintf(text, size, "scanner: inquiry failed %d\n", ret);
	} else {
		/* Window sizes are in 1/1200 inch */
		len = snprintf(text, size,
			       "scanner: %.32s\n"
			       "modes 0x%02x, resolutions 0x%06x, compression 0x%02x, "
			       "line order %u\n"
			       "max window %u x %u, flatbed length %u, ADF 0x%02x\n",
			       (const char *)&r[4], r[0x27],
			       (r[0x37] << 16) | sys_get_be16(&r[0x24]), r[0x32], r[0x31],
			       sys_get_be32(&r[0x28]), sys_get_be32(&r[0x2c]),
			       sys_get_be32(&r[0x3c]), r[0x26]);
	}

	return MIN(len, size - 1);
}

static int scanner_init(struct usbh_class_data *const c_data)
{
	return 0;
}

static int scanner_probe(struct usbh_class_data *const c_data, struct usb_device *const udev,
			 const uint8_t iface)
{
	uint8_t in, out;

	if (iface != SCANNER_IFACE) {
		return -ENOTSUP;
	}

	in = usb_bulk_find(udev, iface, true);
	out = usb_bulk_find(udev, iface, false);
	if (in == 0 || out == 0) {
		return -ENOTSUP;
	}

	k_mutex_lock(&lock, K_FOREVER);
	scanner = udev;
	ep_in = in;
	ep_out = out;
	k_mutex_unlock(&lock);
	LOG_INF("Scanner found, bulk IN 0x%02x OUT 0x%02x", in, out);

	return 0;
}

static int scanner_removed(struct usbh_class_data *const c_data)
{
	k_mutex_lock(&lock, K_FOREVER);
	scanner = NULL;
	k_mutex_unlock(&lock);

	return 0;
}

static struct usbh_class_api scanner_api = {
	.init = scanner_init,
	.probe = scanner_probe,
	.removed = scanner_removed,
};

static const struct usbh_class_filter scanner_filter[] = {
	{.vid = SCANNER_VID, .pid = SCANNER_PID, .flags = USBH_CLASS_MATCH_VID_PID},
	{0},
};

USBH_DEFINE_CLASS(scanner_class, &scanner_api, NULL, scanner_filter);
