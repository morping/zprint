/*
 * Minimal IPP over HTTP server for one URF printer (AirPrint).
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "ipp.h"

/* Operations */
#define OP_PRINT_JOB		0x0002
#define OP_VALIDATE_JOB		0x0004
#define OP_CREATE_JOB		0x0005
#define OP_SEND_DOCUMENT	0x0006
#define OP_CANCEL_JOB		0x0008
#define OP_GET_JOB_ATTRS	0x0009
#define OP_GET_JOBS		0x000a
#define OP_GET_PRINTER_ATTRS	0x000b
#define OP_CLOSE_JOB		0x003b

/* Status codes */
#define ST_OK			0x0000
#define ST_BAD_REQUEST		0x0400
#define ST_NOT_POSSIBLE		0x0404
#define ST_NOT_FOUND		0x0406
#define ST_FORMAT		0x040a
#define ST_COMPRESSION		0x040f
#define ST_OPERATION		0x0501
#define ST_DEVICE		0x0504
#define ST_BUSY			0x0507

/* Delimiter and value tags */
#define TAG_OPERATION		0x01
#define TAG_JOB			0x02
#define TAG_END			0x03
#define TAG_PRINTER		0x04
#define TAG_INTEGER		0x21
#define TAG_BOOLEAN		0x22
#define TAG_ENUM		0x23
#define TAG_RESOLUTION		0x32
#define TAG_RANGE		0x33
#define TAG_BEGIN_COLLECTION	0x34
#define TAG_END_COLLECTION	0x37
#define TAG_TEXT		0x41
#define TAG_NAME		0x42
#define TAG_KEYWORD		0x44
#define TAG_URI			0x45
#define TAG_SCHEME		0x46
#define TAG_CHARSET		0x47
#define TAG_LANGUAGE		0x48
#define TAG_MIME		0x49
#define TAG_MEMBER_NAME		0x4a

#define JOB_PENDING_HELD	4
#define JOB_PROCESSING		5
#define JOB_CANCELED		7
#define JOB_ABORTED		8
#define JOB_COMPLETED		9

/* A4 in 1/100 mm and the margins the iPhone accepted */
#define A4_X	21000
#define A4_Y	29700
#define MARGIN	423

struct job {
	int id;
	int state;
	bool cancel;
};

static struct job jobs[8];
static int last_job_id;

struct request {
	uint16_t op;
	uint32_t id;
	int job_id;
	bool last_document;
	bool which_completed;
	char compression[16];
	char format[32];
};

/* ---- HTTP input ---- */

static int rx_byte(struct ipp_conn *c)
{
	if (c->rx_pos == c->rx_len) {
		int n = c->ops->recv(c->conn, c->rx, sizeof(c->rx));

		if (n <= 0) {
			return -1;
		}

		c->rx_pos = 0;
		c->rx_len = n;
	}

	return c->rx[c->rx_pos++];
}

/* Read one CRLF terminated line, fails if it does not fit */
static int rx_line(struct ipp_conn *c, char *line, size_t size)
{
	size_t n = 0;

	while (true) {
		int b = rx_byte(c);

		if (b < 0) {
			return -1;
		}

		if (b == '\n') {
			break;
		}

		if (b != '\r') {
			if (n + 1 >= size) {
				return -1;
			}

			line[n++] = b;
		}
	}

	line[n] = '\0';

	return n;
}

/* Next bytes of the request body: count, 0 at its end, negative on error */
static int body_some(struct ipp_conn *c, uint8_t *dst, size_t len)
{
	size_t n;

	if (c->body_done) {
		return 0;
	}

	if (c->chunked && c->left == 0) {
		char line[64];
		char *end;

		if (rx_line(c, line, sizeof(line)) < 0) {
			return -1;
		}

		c->left = strtoull(line, &end, 16);
		if (end == line) {
			return -1;
		}

		if (c->left == 0) {
			/* Trailers end with an empty line */
			int r;

			do {
				r = rx_line(c, line, sizeof(line));
			} while (r > 0);

			c->body_done = true;

			return r;
		}
	}

	if (c->left == 0) {
		c->body_done = true;
		return 0;
	}

	if (len > c->left) {
		len = c->left;
	}

	if (c->rx_pos < c->rx_len) {
		n = c->rx_len - c->rx_pos;
		n = n < len ? n : len;
		memcpy(dst, c->rx + c->rx_pos, n);
		c->rx_pos += n;
	} else {
		int r = c->ops->recv(c->conn, dst, len);

		if (r <= 0) {
			return -1;
		}

		n = r;
	}

	c->left -= n;

	/* A chunk is followed by an empty line */
	if (c->chunked && c->left == 0) {
		char line[4];

		if (rx_line(c, line, sizeof(line)) != 0) {
			return -1;
		}
	}

	return n;
}

/* Read exactly len bytes of the body, dst may be NULL to skip them */
static int body_exact(struct ipp_conn *c, void *dst, size_t len)
{
	uint8_t skip[64];
	uint8_t *p = dst;

	while (len > 0) {
		size_t want = len;
		int n;

		if (dst == NULL && want > sizeof(skip)) {
			want = sizeof(skip);
		}

		n = body_some(c, dst != NULL ? p : skip, want);
		if (n <= 0) {
			return -1;
		}

		len -= n;
		p = dst != NULL ? p + n : p;
	}

	return 0;
}

/* ---- IPP request ---- */

static uint32_t be(const uint8_t *p, size_t n)
{
	uint32_t v = 0;

	while (n-- > 0) {
		v = (v << 8) | *p++;
	}

	return v;
}

static void copy_string(char *dst, size_t size, const uint8_t *src, size_t len)
{
	len = len < size - 1 ? len : size - 1;
	memcpy(dst, src, len);
	dst[len] = '\0';
}

/* Parse the attributes, leaving the body at the start of the document */
static int parse_request(struct ipp_conn *c, struct request *req)
{
	uint8_t head[8];
	uint8_t group = 0;
	/* Bounds the work a client can cause before the document starts */
	int budget = 512;

	memset(req, 0, sizeof(*req));
	req->last_document = true;

	if (body_exact(c, head, sizeof(head)) != 0) {
		return -1;
	}

	req->op = be(head + 2, 2);
	req->id = be(head + 4, 4);

	while (budget-- > 0) {
		uint8_t tag, len[2], value[128];
		char name[32] = "";
		size_t name_len, value_len;

		if (body_exact(c, &tag, 1) != 0) {
			return -1;
		}

		if (tag == TAG_END) {
			return 0;
		}

		if (tag < 0x10) {
			group = tag;
			continue;
		}

		if (body_exact(c, len, 2) != 0) {
			return -1;
		}

		name_len = be(len, 2);
		if (name_len < sizeof(name)) {
			if (body_exact(c, name, name_len) != 0) {
				return -1;
			}

			name[name_len] = '\0';
		} else if (body_exact(c, NULL, name_len) != 0) {
			return -1;
		}

		if (body_exact(c, len, 2) != 0) {
			return -1;
		}

		value_len = be(len, 2);
		if (value_len > sizeof(value)) {
			/* Keep the tail, a job-uri ends with the job id */
			if (body_exact(c, NULL, value_len - sizeof(value)) != 0) {
				return -1;
			}

			value_len = sizeof(value);
		}

		if (body_exact(c, value, value_len) != 0) {
			return -1;
		}

		if (group != TAG_OPERATION) {
			continue;
		}

		if (strcmp(name, "job-id") == 0 && value_len == 4) {
			req->job_id = be(value, 4);
		} else if (strcmp(name, "job-uri") == 0) {
			size_t i = value_len;
			char digits[12];

			while (i > 0 && isdigit(value[i - 1])) {
				i--;
			}

			copy_string(digits, sizeof(digits), value + i, value_len - i);
			req->job_id = atoi(digits);
		} else if (strcmp(name, "last-document") == 0 && value_len == 1) {
			req->last_document = value[0] != 0;
		} else if (strcmp(name, "which-jobs") == 0) {
			req->which_completed = value_len == 9 && memcmp(value, "completed", 9) == 0;
		} else if (strcmp(name, "compression") == 0) {
			copy_string(req->compression, sizeof(req->compression), value, value_len);
		} else if (strcmp(name, "document-format") == 0) {
			copy_string(req->format, sizeof(req->format), value, value_len);
		}
	}

	return -1;
}

/* ---- IPP response ---- */

static void put(struct ipp_conn *c, const void *data, size_t len)
{
	if (len > sizeof(c->out) - c->out_len) {
		c->overflow = true;
		return;
	}

	memcpy(c->out + c->out_len, data, len);
	c->out_len += len;
}

static void put_be(struct ipp_conn *c, uint32_t v, size_t n)
{
	while (n-- > 0) {
		uint8_t b = v >> (8 * n);

		put(c, &b, 1);
	}
}

/* One value, an empty name adds it to the previous attribute */
static void attr(struct ipp_conn *c, uint8_t tag, const char *name, const void *value, size_t len)
{
	put_be(c, tag, 1);
	put_be(c, strlen(name), 2);
	put(c, name, strlen(name));
	put_be(c, len, 2);
	put(c, value, len);
}

/* String attribute, "a|b|c" gives several values */
static void str(struct ipp_conn *c, uint8_t tag, const char *name, const char *values)
{
	while (true) {
		size_t len = strcspn(values, "|");

		attr(c, tag, name, values, len);
		if (values[len] == '\0') {
			return;
		}

		values += len + 1;
		name = "";
	}
}

static void num(struct ipp_conn *c, uint8_t tag, const char *name, uint32_t v)
{
	uint8_t b[4] = {v >> 24, v >> 16, v >> 8, v};

	attr(c, tag, name, b, tag == TAG_BOOLEAN ? 1 : 4);
	if (tag == TAG_BOOLEAN) {
		c->out[c->out_len - 1] = v != 0;
	}
}

static void resolution(struct ipp_conn *c, const char *name)
{
	/* 600 x 600 dots per inch */
	static const uint8_t v[9] = {0, 0, 2, 88, 0, 0, 2, 88, 3};

	attr(c, TAG_RESOLUTION, name, v, sizeof(v));
}

static void begin_collection(struct ipp_conn *c, const char *name)
{
	attr(c, TAG_BEGIN_COLLECTION, name, "", 0);
}

static void end_collection(struct ipp_conn *c)
{
	attr(c, TAG_END_COLLECTION, "", "", 0);
}

static void member(struct ipp_conn *c, const char *name)
{
	attr(c, TAG_MEMBER_NAME, "", name, strlen(name));
}

static void media_size(struct ipp_conn *c, const char *name)
{
	begin_collection(c, name);
	member(c, "x-dimension");
	num(c, TAG_INTEGER, "", A4_X);
	member(c, "y-dimension");
	num(c, TAG_INTEGER, "", A4_Y);
	end_collection(c);
}

static void media_col(struct ipp_conn *c, const char *name)
{
	static const char *const margins[] = {
		"media-top-margin", "media-bottom-margin",
		"media-left-margin", "media-right-margin",
	};

	begin_collection(c, name);
	member(c, "media-size");
	media_size(c, "");
	for (size_t i = 0; i < 4; i++) {
		member(c, margins[i]);
		num(c, TAG_INTEGER, "", MARGIN);
	}
	end_collection(c);
}

static void printer_attributes(struct ipp_conn *c)
{
	char uri[96];
	int processing = 0;
	bool present = c->ops->printer_present();

	c->ops->lock();
	for (size_t i = 0; i < 8; i++) {
		processing += jobs[i].state == JOB_PROCESSING;
	}
	c->ops->unlock();

	snprintf(uri, sizeof(uri), "ipp://%s/ipp/print", c->host);

	put_be(c, TAG_PRINTER, 1);
	str(c, TAG_CHARSET, "charset-configured", "utf-8");
	str(c, TAG_CHARSET, "charset-supported", "utf-8");
	str(c, TAG_LANGUAGE, "natural-language-configured", "en");
	str(c, TAG_LANGUAGE, "generated-natural-language-supported", "en");
	str(c, TAG_KEYWORD, "ipp-versions-supported", "1.1|2.0");
	str(c, TAG_KEYWORD, "ipp-features-supported", "airprint-1.4");
	num(c, TAG_ENUM, "operations-supported", OP_PRINT_JOB);
	num(c, TAG_ENUM, "", OP_VALIDATE_JOB);
	num(c, TAG_ENUM, "", OP_CREATE_JOB);
	num(c, TAG_ENUM, "", OP_SEND_DOCUMENT);
	num(c, TAG_ENUM, "", OP_CANCEL_JOB);
	num(c, TAG_ENUM, "", OP_GET_JOB_ATTRS);
	num(c, TAG_ENUM, "", OP_GET_JOBS);
	num(c, TAG_ENUM, "", OP_GET_PRINTER_ATTRS);
	num(c, TAG_ENUM, "", OP_CLOSE_JOB);
	str(c, TAG_URI, "printer-uri-supported", uri);
	str(c, TAG_KEYWORD, "uri-security-supported", "none");
	str(c, TAG_KEYWORD, "uri-authentication-supported", "none");
	str(c, TAG_NAME, "printer-name", "M2070 GIGA");
	str(c, TAG_TEXT, "printer-info", "M2070 GIGA");
	str(c, TAG_TEXT, "printer-location", "");
	str(c, TAG_TEXT, "printer-make-and-model", "Samsung M2070");
	str(c, TAG_URI, "printer-uuid", "urn:uuid:cdf692a1-3bce-4143-822f-5ae2a9050106");
	str(c, TAG_URI, "printer-more-info", uri);
	num(c, TAG_ENUM, "printer-state", !present ? 5 : processing ? 4 : 3);
	str(c, TAG_KEYWORD, "printer-state-reasons", present ? "none" : "offline-report");
	num(c, TAG_BOOLEAN, "printer-is-accepting-jobs", 1);
	num(c, TAG_INTEGER, "queued-job-count", processing);
	num(c, TAG_INTEGER, "printer-up-time", c->ops->uptime() + 1);
	str(c, TAG_KEYWORD, "pdl-override-supported", "attempted");
	str(c, TAG_KEYWORD, "compression-supported", "none");
	str(c, TAG_MIME, "document-format-supported", "application/octet-stream|image/urf");
	str(c, TAG_MIME, "document-format-default", "image/urf");
	str(c, TAG_KEYWORD, "urf-supported", "V1.4|W8|RS600|CP1|IS1|MT1|OB10|PQ4");
	str(c, TAG_SCHEME, "reference-uri-schemes-supported", "http");
	num(c, TAG_BOOLEAN, "color-supported", 0);
	str(c, TAG_KEYWORD, "print-color-mode-supported", "monochrome");
	str(c, TAG_KEYWORD, "print-color-mode-default", "monochrome");
	str(c, TAG_KEYWORD, "sides-supported", "one-sided");
	str(c, TAG_KEYWORD, "sides-default", "one-sided");
	num(c, TAG_ENUM, "print-quality-supported", 4);
	num(c, TAG_ENUM, "print-quality-default", 4);
	num(c, TAG_ENUM, "orientation-requested-supported", 3);
	num(c, TAG_ENUM, "orientation-requested-default", 3);
	num(c, TAG_ENUM, "finishings-supported", 3);
	num(c, TAG_ENUM, "finishings-default", 3);
	str(c, TAG_KEYWORD, "output-bin-supported", "face-down");
	str(c, TAG_KEYWORD, "output-bin-default", "face-down");
	attr(c, TAG_RANGE, "copies-supported", "\0\0\0\1\0\0\0\1", 8);
	num(c, TAG_INTEGER, "copies-default", 1);
	num(c, TAG_BOOLEAN, "multiple-document-jobs-supported", 0);
	num(c, TAG_INTEGER, "multiple-operation-time-out", 60);
	resolution(c, "printer-resolution-supported");
	resolution(c, "printer-resolution-default");
	str(c, TAG_KEYWORD, "media-supported", "iso_a4_210x297mm");
	str(c, TAG_KEYWORD, "media-default", "iso_a4_210x297mm");
	str(c, TAG_KEYWORD, "media-ready", "iso_a4_210x297mm");
	str(c, TAG_KEYWORD, "media-source-supported", "auto");
	str(c, TAG_KEYWORD, "media-type-supported", "stationery");
	num(c, TAG_INTEGER, "media-top-margin-supported", MARGIN);
	num(c, TAG_INTEGER, "media-bottom-margin-supported", MARGIN);
	num(c, TAG_INTEGER, "media-left-margin-supported", MARGIN);
	num(c, TAG_INTEGER, "media-right-margin-supported", MARGIN);
	str(c, TAG_KEYWORD, "media-col-supported",
	    "media-size|media-top-margin|media-bottom-margin|media-left-margin|"
	    "media-right-margin|media-source|media-type");
	media_size(c, "media-size-supported");
	media_col(c, "media-col-default");
	media_col(c, "media-col-ready");
	media_col(c, "media-col-database");
	str(c, TAG_KEYWORD, "job-creation-attributes-supported",
	    "copies|media|media-col|orientation-requested|print-color-mode|print-quality|"
	    "printer-resolution|sides");
	str(c, TAG_KEYWORD, "which-jobs-supported", "completed|not-completed");
}

static void job_attributes(struct ipp_conn *c, const struct job *job)
{
	char uri[96];

	snprintf(uri, sizeof(uri), "ipp://%s/ipp/print/%d", c->host, job->id);
	put_be(c, TAG_JOB, 1);
	num(c, TAG_INTEGER, "job-id", job->id);
	str(c, TAG_URI, "job-uri", uri);
	num(c, TAG_ENUM, "job-state", job->state);
	str(c, TAG_KEYWORD, "job-state-reasons",
	    job->state == JOB_PENDING_HELD ? "job-incoming" :
	    job->state == JOB_PROCESSING ? "job-printing" :
	    job->state == JOB_CANCELED ? "job-canceled-by-user" :
	    job->state == JOB_ABORTED ? "aborted-by-system" : "job-completed-successfully");
}

/* ---- Jobs, all callers hold the lock ---- */

static struct job *find_job(int id)
{
	for (size_t i = 0; i < 8; i++) {
		if (id > 0 && jobs[i].id == id) {
			return &jobs[i];
		}
	}

	return NULL;
}

/* Take the slot of the oldest job that is not printing */
static struct job *new_job(void)
{
	struct job *job = NULL;

	for (size_t i = 0; i < 8; i++) {
		if (jobs[i].state != JOB_PROCESSING &&
		    (job == NULL || jobs[i].id < job->id)) {
			job = &jobs[i];
		}
	}

	if (job != NULL) {
		job->id = ++last_job_id;
		job->state = JOB_PENDING_HELD;
		job->cancel = false;
	}

	return job;
}

static bool format_ok(const char *format)
{
	return format[0] == '\0' || strcmp(format, "image/urf") == 0 ||
	       strcmp(format, "application/octet-stream") == 0;
}

static bool compression_ok(const char *compression)
{
	return compression[0] == '\0' || strcmp(compression, "none") == 0;
}

/* Stream the document to the printer */
static uint16_t print_document(struct ipp_conn *c, struct job *job)
{
	uint16_t status = ST_OK;
	bool started = false;

	while (status == ST_OK) {
		size_t len = 0;
		bool cancel;
		int n = 1;

		while (len < sizeof(c->chunk) && n > 0) {
			n = body_some(c, c->chunk + len, sizeof(c->chunk) - len);
			len += n > 0 ? n : 0;
		}

		c->ops->lock();
		cancel = job->cancel;
		c->ops->unlock();

		if (n < 0 || cancel) {
			status = ST_NOT_POSSIBLE;
			break;
		}

		if (len == 0) {
			break;
		}

		if (!started) {
			/* Anything else would come out as pages of garbage */
			if (len < 8 || memcmp(c->chunk, "UNIRAST", 8) != 0) {
				status = ST_FORMAT;
				break;
			}

			if (!c->ops->printer_present()) {
				status = ST_DEVICE;
				break;
			}

			if (c->ops->job_begin() != 0) {
				status = ST_BUSY;
				break;
			}

			started = true;
		}

		if (c->ops->job_write(c->chunk, len) != 0) {
			status = ST_DEVICE;
		}
	}

	if (started) {
		c->ops->job_end(status == ST_OK);
	}

	return status;
}

/* Send-Document and Print-Job */
static uint16_t receive_job(struct ipp_conn *c, const struct request *req, struct job *snapshot)
{
	struct job *job;
	uint16_t status;

	if (!compression_ok(req->compression)) {
		return ST_COMPRESSION;
	}

	if (!format_ok(req->format)) {
		return ST_FORMAT;
	}

	c->ops->lock();
	job = req->op == OP_PRINT_JOB ? new_job() : find_job(req->job_id);
	if (job == NULL) {
		status = req->op == OP_PRINT_JOB ? ST_BUSY : ST_NOT_FOUND;
	} else if (job->state != JOB_PENDING_HELD) {
		status = ST_NOT_POSSIBLE;
	} else {
		job->state = JOB_PROCESSING;
		status = ST_OK;
	}
	c->ops->unlock();

	if (status != ST_OK) {
		return status;
	}

	/* A processing job keeps its slot, so job stays valid without the lock */
	status = print_document(c, job);

	c->ops->lock();
	job->state = status == ST_OK ? JOB_COMPLETED : job->cancel ? JOB_CANCELED : JOB_ABORTED;
	*snapshot = *job;
	c->ops->unlock();

	return status;
}

static void handle_request(struct ipp_conn *c, const struct request *req)
{
	struct job snapshot = {0};
	uint16_t status = ST_OK;
	struct job *job;

	switch (req->op) {
	case OP_PRINT_JOB:
	case OP_SEND_DOCUMENT:
		status = receive_job(c, req, &snapshot);
		break;
	case OP_VALIDATE_JOB:
		status = !format_ok(req->format) ? ST_FORMAT :
			 !compression_ok(req->compression) ? ST_COMPRESSION : ST_OK;
		break;
	case OP_CREATE_JOB:
	case OP_CANCEL_JOB:
	case OP_CLOSE_JOB:
	case OP_GET_JOB_ATTRS:
		c->ops->lock();
		job = req->op == OP_CREATE_JOB ? new_job() : find_job(req->job_id);
		if (job == NULL) {
			status = req->op == OP_CREATE_JOB ? ST_BUSY : ST_NOT_FOUND;
		} else {
			if (req->op == OP_CANCEL_JOB) {
				if (job->state == JOB_PENDING_HELD) {
					job->state = JOB_CANCELED;
				} else if (job->state == JOB_PROCESSING) {
					job->cancel = true;
				} else {
					status = ST_NOT_POSSIBLE;
				}
			} else if (req->op == OP_CLOSE_JOB && job->state == JOB_PENDING_HELD) {
				job->state = JOB_COMPLETED;
			}

			snapshot = *job;
		}
		c->ops->unlock();
		break;
	case OP_GET_JOBS:
	case OP_GET_PRINTER_ATTRS:
		break;
	default:
		status = ST_OPERATION;
		break;
	}

	c->out_len = 0;
	c->overflow = false;
	put_be(c, 0x0200, 2);
	put_be(c, status, 2);
	put_be(c, req->id, 4);
	put_be(c, TAG_OPERATION, 1);
	str(c, TAG_CHARSET, "attributes-charset", "utf-8");
	str(c, TAG_LANGUAGE, "attributes-natural-language", "en");

	if (req->op == OP_GET_PRINTER_ATTRS) {
		printer_attributes(c);
	} else if (req->op == OP_GET_JOBS) {
		struct job copy[8];

		c->ops->lock();
		memcpy(copy, jobs, sizeof(copy));
		c->ops->unlock();

		for (size_t i = 0; i < 8; i++) {
			if (copy[i].id != 0 &&
			    (copy[i].state >= JOB_CANCELED) == req->which_completed) {
				job_attributes(c, &copy[i]);
			}
		}
	} else if (snapshot.id != 0) {
		job_attributes(c, &snapshot);
	}

	put_be(c, TAG_END, 1);
}

static int send_http(struct ipp_conn *c, const char *status, const char *type, const void *body,
		     size_t len, const char *location)
{
	char head[256];
	int n = snprintf(head, sizeof(head),
			 "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n",
			 status, type, len);

	if (location != NULL && location[0] != '\0') {
		n += snprintf(head + n, sizeof(head) - n, "Location: http://%s%s\r\n", c->host,
			      location);
	}

	n += snprintf(head + n, sizeof(head) - n, "\r\n");

	if (c->ops->send(c->conn, head, n) != 0) {
		return -1;
	}

	return len > 0 ? c->ops->send(c->conn, body, len) : 0;
}

static int serve_escl(struct ipp_conn *c, const char *method, const char *path)
{
	struct escl_response res;
	size_t len = 0;
	int n = 1;
	int ret;

	/* Scan settings are small, longer requests are refused */
	while (n > 0 && len < sizeof(c->chunk) - 1) {
		n = body_some(c, c->chunk + len, sizeof(c->chunk) - 1 - len);
		len += n > 0 ? n : 0;
	}

	if (n != 0) {
		return -1;
	}

	c->chunk[len] = '\0';
	escl_handle(c->ops->escl, method, path, (const char *)c->chunk, (char *)c->out,
		    sizeof(c->out), &res);
	ret = send_http(c, res.status, res.type, res.body, res.len, res.location);
	if (res.release != NULL) {
		res.release();
	}

	return ret;
}

/* One request and its response, non zero ends the connection */
static int serve_one(struct ipp_conn *c)
{
	static const char cont[] = "HTTP/1.1 100 Continue\r\n\r\n";
	struct request req;
	char line[512];
	bool expect = false;
	bool post;
	bool get;
	char method[8] = "";
	char path[64] = "";
	int n;

	if (rx_line(c, line, sizeof(line)) <= 0) {
		return -1;
	}

	post = strncmp(line, "POST ", 5) == 0;
	get = strncmp(line, "GET / ", 6) == 0;
	/* Too long a method or path stays unknown */
	if (strcspn(line, " ") < sizeof(method)) {
		const char *p = line + strcspn(line, " ");

		memcpy(method, line, p - line);
		p += strspn(p, " ");
		if (strcspn(p, " ") < sizeof(path)) {
			memcpy(path, p, strcspn(p, " "));
		}
	}
	c->chunked = false;
	c->body_done = false;
	c->left = 0;
	strcpy(c->host, "m2070.local:631");

	while ((n = rx_line(c, line, sizeof(line))) != 0) {
		char *value = n > 0 ? strchr(line, ':') : NULL;

		if (n < 0) {
			return -1;
		}

		if (value == NULL) {
			continue;
		}

		*value++ = '\0';
		value += strspn(value, " \t");

		if (strcasecmp(line, "Content-Length") == 0) {
			c->left = strtoull(value, NULL, 10);
		} else if (strcasecmp(line, "Transfer-Encoding") == 0) {
			c->chunked = strcasecmp(value, "chunked") == 0;
		} else if (strcasecmp(line, "Expect") == 0) {
			expect = strcasecmp(value, "100-continue") == 0;
		} else if (strcasecmp(line, "Host") == 0) {
			size_t len = strlen(value);

			/* Echoed in URIs, accept host name characters only */
			if (len < sizeof(c->host) &&
			    strspn(value, "abcdefghijklmnopqrstuvwxyz"
				   "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:[]") == len) {
				strcpy(c->host, value);
			}
		}
	}

	if (c->chunked) {
		c->left = 0;
	}

	if (c->ops->escl != NULL && strncmp(path, "/eSCL/", 6) == 0) {
		if (expect && c->ops->send(c->conn, cont, sizeof(cont) - 1) != 0) {
			return -1;
		}

		return serve_escl(c, method, path);
	}

	if (get) {
		size_t len = c->ops->status((char *)c->out, sizeof(c->out));

		(void)send_http(c, "200 OK", "text/plain", c->out, len, NULL);
		return -1;
	}

	if (!post) {
		(void)send_http(c, "404 Not Found", "text/plain", NULL, 0, NULL);
		return -1;
	}

	if (expect && c->ops->send(c->conn, cont, sizeof(cont) - 1) != 0) {
		return -1;
	}

	if (parse_request(c, &req) != 0) {
		(void)send_http(c, "400 Bad Request", "text/plain", NULL, 0, NULL);
		return -1;
	}

	handle_request(c, &req);

	/* The client reads the response after it has sent the whole body */
	do {
		n = body_some(c, c->chunk, sizeof(c->chunk));
	} while (n > 0);

	if (n < 0 || c->overflow) {
		return -1;
	}

	return send_http(c, "200 OK", "application/ipp", c->out, c->out_len, NULL);
}

void ipp_serve(struct ipp_conn *c, const struct ipp_ops *ops, void *conn)
{
	c->ops = ops;
	c->conn = conn;
	c->rx_pos = 0;
	c->rx_len = 0;

	while (serve_one(c) == 0) {
	}
}
