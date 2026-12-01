/*
 * Print jobs: check the data, wrap it in printer commands and keep a history.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "job.h"
#include "printer.h"

/* Universal Exit Language: ends whatever job the printer is receiving */
#define UEL "\033%-12345X"

#define HISTORY 8

struct entry {
	const char *source;
	const char *result;
	uint32_t start;
	uint32_t seconds;
	size_t bytes;
};

/*
 * shortcut: read without a lock while a job updates it, a line may be stale.
 * Add a mutex if anything but a person reads it.
 */
static struct entry history[HISTORY];
static unsigned int jobs;
static struct entry *current;

int job_begin(const char *source, uint32_t now)
{
	int ret = printer_job_begin();

	if (ret != 0) {
		return ret;
	}

	current = &history[jobs++ % HISTORY];
	*current = (struct entry){.source = source, .result = "printing", .start = now};

	return 0;
}

int job_write(const void *data, size_t len)
{
	int ret;

	if (current->bytes == 0) {
		static const char urf[] = UEL "@PJL ENTER LANGUAGE=URF\r\n";

		if (len >= 8 && memcmp(data, "UNIRAST", 8) == 0) {
			/* Without a language switch the printer cannot tell where the job ends */
			ret = printer_write(urf, sizeof(urf) - 1);
			if (ret != 0) {
				return ret;
			}
		} else if (len < sizeof(UEL) - 1 || memcmp(data, UEL, sizeof(UEL) - 1) != 0) {
			current->result = "rejected: not URF or PJL data";
			return -EINVAL;
		}
	}

	ret = printer_write(data, len);
	if (ret == 0) {
		current->bytes += len;
	}

	return ret;
}

void job_end(bool ok, uint32_t now)
{
	bool rejected = strncmp(current->result, "rejected", 8) == 0;

	/* Nothing may be sent for rejected data */
	if (!rejected) {
		if (printer_write(UEL, sizeof(UEL) - 1) != 0) {
			ok = false;
		}

		current->result = ok ? "sent" : "incomplete";
	}

	current->seconds = now - current->start;
	printer_job_end();
}

size_t job_history(char *text, size_t size, uint32_t now)
{
	size_t len = snprintf(text, size, "uptime %u s, %u jobs since boot\n", (unsigned int)now,
			      jobs);

	for (unsigned int i = jobs > HISTORY ? jobs - HISTORY : 0; i < jobs && len < size; i++) {
		const struct entry *e = &history[i % HISTORY];

		len += snprintf(text + len, size - len, "#%u at %u s, %s, %zu bytes, %u s: %s\n",
				i + 1, (unsigned int)e->start, e->source, e->bytes,
				(unsigned int)e->seconds, e->result);
	}

	return len < size ? len : size - 1;
}
