/*
 * Print jobs: check the data, wrap it in printer commands and keep a history.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef JOB_H_
#define JOB_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Reserve the printer, 0 on success. The source is a string literal. */
int job_begin(const char *source, uint32_t now);

/*
 * Forward job data. The first call needs at least 9 bytes unless the job is
 * shorter, anything but URF or PJL data is rejected.
 */
int job_write(const void *data, size_t len);

/* Close the job on the printer, also after a failure, and release it */
void job_end(bool ok, uint32_t now);

/* Describe the last jobs as text, returns its length */
size_t job_history(char *text, size_t size, uint32_t now);

#endif /* JOB_H_ */
