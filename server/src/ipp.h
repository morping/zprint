/*
 * Minimal IPP over HTTP server for one URF printer (AirPrint). Portable C, the
 * platform provides the I/O.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef IPP_H_
#define IPP_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "escl.h"

#define IPP_CHUNK_SIZE 16384

struct ipp_ops {
	/* Connection: bytes received, 0 on close, negative on error or timeout */
	int (*recv)(void *conn, void *buf, size_t len);
	/* Connection: send everything, 0 on success */
	int (*send)(void *conn, const void *buf, size_t len);
	bool (*printer_present)(void);
	/* Reserve the printer for one job, waits a while, 0 on success */
	int (*job_begin)(void);
	/* At most IPP_CHUNK_SIZE bytes */
	int (*job_write)(const void *data, size_t len);
	/* ok is false if the document did not arrive or print completely */
	void (*job_end)(bool ok);
	/* Text answered to a web browser, returns its length */
	size_t (*status)(char *text, size_t size);
	/* AirScan requests on the same server, may be NULL */
	const struct escl_ops *escl;
	/* Seconds since boot */
	uint32_t (*uptime)(void);
	/* Protects the job table, shared by all connections */
	void (*lock)(void);
	void (*unlock)(void);
};

/* Work memory of one connection */
struct ipp_conn {
	const struct ipp_ops *ops;
	void *conn;
	uint8_t rx[1024];
	size_t rx_pos;
	size_t rx_len;
	/* HTTP request body */
	bool chunked;
	bool body_done;
	uint64_t left;
	char host[64];
	uint8_t out[4096];
	size_t out_len;
	bool overflow;
	uint8_t chunk[IPP_CHUNK_SIZE];
};

/* Serve HTTP requests on a connection until it closes or misbehaves */
void ipp_serve(struct ipp_conn *c, const struct ipp_ops *ops, void *conn);

#endif /* IPP_H_ */
