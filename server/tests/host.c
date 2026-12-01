/*
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Run the IPP server on the host, "printing" into a file. */
#include <arpa/inet.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

#include "ipp.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t job = PTHREAD_MUTEX_INITIALIZER;
static const char *out_path;

static int h_recv(void *conn, void *buf, size_t len) { return recv(*(int *)conn, buf, len, 0); }
static int h_send(void *conn, const void *buf, size_t len)
{
	return send(*(int *)conn, buf, len, 0) == (ssize_t)len ? 0 : -1;
}
static bool h_present(void) { return true; }
static int h_begin(void) { return pthread_mutex_lock(&job); }
static int h_write(const void *data, size_t len)
{
	FILE *f = fopen(out_path, "ab");
	size_t n = fwrite(data, 1, len, f);

	fclose(f);
	return len <= IPP_CHUNK_SIZE && n == len ? 0 : -1;
}
static int ends_ok, ends_bad;
static void h_end(bool ok)
{
	ok ? ends_ok++ : ends_bad++;
	pthread_mutex_unlock(&job);
}
static size_t h_status(char *text, size_t size)
{
	return snprintf(text, size, "ok %d bad %d\n", ends_ok, ends_bad);
}
static uint32_t h_uptime(void) { return 100; }
static void h_lock(void) { pthread_mutex_lock(&lock); }
static void h_unlock(void) { pthread_mutex_unlock(&lock); }

/* A scanner which returns the window it was asked for as the image */
static int scans, released;
static bool s_present(void) { return true; }
static int s_scan(const struct escl_window *w, const uint8_t **jpeg, size_t *len)
{
	static char image[100000];

	snprintf(image, sizeof(image), "scan %d: %u dpi %u %u %u %u, released %d", ++scans,
		 w->dpi, w->x, w->y, w->width, w->height, released);
	*jpeg = (const uint8_t *)image;
	*len = sizeof(image);
	return 0;
}
static void s_release(void) { released++; }
static pthread_mutex_t scan_lock = PTHREAD_MUTEX_INITIALIZER;
static void s_lock(void) { pthread_mutex_lock(&scan_lock); }
static void s_unlock(void) { pthread_mutex_unlock(&scan_lock); }
static const struct escl_ops scan_ops = {s_present, s_scan, s_release, s_lock, s_unlock};

static const struct ipp_ops ops = {
	.recv = h_recv, .send = h_send, .printer_present = h_present, .job_begin = h_begin,
	.job_write = h_write, .job_end = h_end, .status = h_status, .uptime = h_uptime,
	.lock = h_lock, .unlock = h_unlock, .escl = &scan_ops,
};

static void *worker(void *arg)
{
	struct ipp_conn *c = calloc(1, sizeof(*c));

	ipp_serve(c, &ops, arg);
	close(*(int *)arg);
	free(arg);
	free(c);
	return NULL;
}

int main(int argc, char **argv)
{
	struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(atoi(argv[1])),
				   .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;

	out_path = argv[2];
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (bind(s, (void *)&addr, sizeof(addr)) || listen(s, 4)) {
		return 1;
	}
	while (1) {
		int *fd = malloc(sizeof(int));
		pthread_t t;

		*fd = accept(s, NULL, NULL);
		pthread_create(&t, NULL, worker, fd);
		pthread_detach(t);
	}
}
