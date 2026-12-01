/*
 * Scan into one JPEG image in SDRAM.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef SCAN_IMAGE_H_
#define SCAN_IMAGE_H_

#include <stddef.h>
#include <stdint.h>

#include "escl.h"

/* The image stays valid until scan_image_release(), only call it after success */
int scan_image(const struct escl_window *window, const uint8_t **jpeg, size_t *len);
void scan_image_release(void);

#endif /* SCAN_IMAGE_H_ */
