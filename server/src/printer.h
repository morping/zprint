/*
 * USB printer on the host port.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PRINTER_H_
#define PRINTER_H_

#include <stdbool.h>
#include <stddef.h>

/* Largest write, a multiple of the bulk packet size */
#define PRINTER_CHUNK_SIZE 16384

int printer_init(void);
bool printer_present(void);

/* Reserve the printer so that two jobs cannot interleave, 0 on success */
int printer_job_begin(void);
void printer_job_end(void);

/* Send data to the printer, blocks while the printer is busy */
int printer_write(const void *data, size_t len);

#endif /* PRINTER_H_ */
