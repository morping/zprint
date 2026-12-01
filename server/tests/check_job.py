#!/usr/bin/env python3
# Copyright (c) 2026 Mario Paja
# SPDX-License-Identifier: Apache-2.0
"""Host check of src/job.c with a printer that records what it receives."""
import pathlib, subprocess, tempfile

src = pathlib.Path(__file__).resolve().parent.parent / 'src'
test = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "job.h"
#include "printer.h"

static char got[512];
static size_t got_len;
static int held, fail;

int printer_job_begin(void) { return held++; }
void printer_job_end(void) { held--; }
int printer_write(const void *d, size_t n)
{
	if (fail) return -1;
	memcpy(got + got_len, d, n);
	got_len += n;
	return 0;
}

#define UEL "\033%-12345X"
#define EXPECT(s) assert(got_len == sizeof(s) - 1 && !memcmp(got, s, got_len)); got_len = 0

int main(void)
{
	char text[1024];

	/* URF is wrapped */
	assert(!job_begin("a", 1) && !job_write("UNIRAST\0abc", 11) && !job_write("def", 3));
	job_end(true, 3);
	EXPECT(UEL "@PJL ENTER LANGUAGE=URF\r\nUNIRAST\0abcdef" UEL);
	/* driver jobs pass unchanged, and an aborted one is still closed */
	assert(!job_begin("b", 4) && !job_write(UEL "@PJL x", 15));
	job_end(false, 5);
	EXPECT(UEL "@PJL x" UEL);
	/* junk never reaches the printer */
	for (int i = 0; i < 2; i++) {
		assert(!job_begin("c", 6) && job_write(i ? "GET / HTTP/1.1" : "x", i ? 14 : 1));
		job_end(false, 6);
		assert(got_len == 0);
	}
	/* printer failure, and more jobs than the history holds */
	fail = 1;
	for (int i = 0; i < 10; i++) {
		assert(!job_begin("d", 7) && job_write("UNIRAST", 8));
		job_end(true, 8);
	}
	assert(held == 0);
	assert(job_history(text, sizeof(text), 9) == strlen(text));
	assert(strstr(text, "14 jobs") && strstr(text, "#14 ") && !strstr(text, "#6 "));
	assert(strstr(text, "incomplete"));
	assert(job_history(text, 40, 9) == 39);
	puts("OK");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    d = pathlib.Path(d)
    (d / 't.c').write_text(test)
    subprocess.run(['cc', '-Wall', '-Werror', '-fsanitize=address,undefined', f'-I{src}', d / 't.c',
                    src / 'job.c', '-o', d / 't'], check=True)
    subprocess.run([d / 't'], check=True)
