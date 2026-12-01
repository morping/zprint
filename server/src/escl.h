/*
 * AirScan (eSCL) for a flatbed scanner delivering color JPEG. Only the protocol,
 * the HTTP server calls in with each request. Portable C.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef ESCL_H_
#define ESCL_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Scan area in 1/1200 inch */
struct escl_window {
	unsigned int dpi;
	uint32_t x;
	uint32_t y;
	uint32_t width;
	uint32_t height;
};

struct escl_ops {
	bool (*present)(void);
	/*
	 * Scan to a JPEG, 0 on success. The image stays valid until release() is
	 * called, which is only done after a success.
	 */
	int (*scan)(const struct escl_window *window, const uint8_t **jpeg, size_t *len);
	void (*release)(void);
	/* Protects the job, shared by all connections */
	void (*lock)(void);
	void (*unlock)(void);
};

struct escl_response {
	const char *status;
	const char *type;
	/* Path of a created job, or empty */
	char location[40];
	const void *body;
	size_t len;
	/* To call once the body has been sent, or NULL */
	void (*release)(void);
};

/*
 * Handle a request for a path below /eSCL/. The request body is a string, text
 * is room for a generated response body.
 */
void escl_handle(const struct escl_ops *ops, const char *method, const char *path,
		 const char *body, char *text, size_t size, struct escl_response *res);

#endif /* ESCL_H_ */
