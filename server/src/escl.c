/*
 * AirScan (eSCL) for a flatbed scanner delivering color JPEG. One job at a time.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "escl.h"

/* The flatbed in 1/300 inch, the unit of eSCL regions */
#define MAX_WIDTH	2550
#define MAX_HEIGHT	3508
#define MIN_SIZE	16

#define NAMESPACES								\
	"xmlns:scan=\"http://schemas.hp.com/imaging/escl/2011/05/03\" "	\
	"xmlns:pwg=\"http://www.pwg.org/schemas/2010/12/sm\""

enum job_state {
	JOB_NONE,
	JOB_PENDING,
	JOB_PROCESSING,
	JOB_COMPLETED,
	JOB_CANCELED,
	JOB_ABORTED,
};

static const char *const state_names[] = {
	"", "Pending", "Processing", "Completed", "Canceled", "Aborted",
};

static struct {
	unsigned int id;
	enum job_state state;
	/* Canceled while processing, the scan still has to end */
	bool cancel;
	struct escl_window window;
} job;

static const char capabilities[] =
	"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
	"<scan:ScannerCapabilities " NAMESPACES ">"
	"<pwg:Version>2.0</pwg:Version>"
	"<pwg:MakeAndModel>Samsung M2070</pwg:MakeAndModel>"
	"<scan:UUID>3ed3f6a3-343f-4b93-ba26-7e27fef6e578</scan:UUID>"
	"<scan:Platen><scan:PlatenInputCaps>"
	"<scan:MinWidth>16</scan:MinWidth><scan:MaxWidth>2550</scan:MaxWidth>"
	"<scan:MinHeight>16</scan:MinHeight><scan:MaxHeight>3508</scan:MaxHeight>"
	"<scan:MaxScanRegions>1</scan:MaxScanRegions>"
	"<scan:SettingProfiles><scan:SettingProfile>"
	"<scan:ColorModes><scan:ColorMode>RGB24</scan:ColorMode></scan:ColorModes>"
	"<scan:DocumentFormats>"
	"<pwg:DocumentFormat>image/jpeg</pwg:DocumentFormat>"
	"<scan:DocumentFormatExt>image/jpeg</scan:DocumentFormatExt>"
	"</scan:DocumentFormats>"
	"<scan:SupportedResolutions><scan:DiscreteResolutions>"
	"<scan:DiscreteResolution><scan:XResolution>150</scan:XResolution>"
	"<scan:YResolution>150</scan:YResolution></scan:DiscreteResolution>"
	"<scan:DiscreteResolution><scan:XResolution>300</scan:XResolution>"
	"<scan:YResolution>300</scan:YResolution></scan:DiscreteResolution>"
	"</scan:DiscreteResolutions></scan:SupportedResolutions>"
	"</scan:SettingProfile></scan:SettingProfiles>"
	"<scan:SupportedIntents>"
	"<scan:Intent>Document</scan:Intent><scan:Intent>Photo</scan:Intent>"
	"<scan:Intent>Preview</scan:Intent><scan:Intent>TextAndGraphic</scan:Intent>"
	"</scan:SupportedIntents>"
	"</scan:PlatenInputCaps></scan:Platen>"
	"</scan:ScannerCapabilities>";

/* Text of the first element with this name in any namespace, NULL if absent */
static const char *element(const char *xml, const char *name)
{
	size_t len = strlen(name);

	for (const char *p = strstr(xml, name); p != NULL; p = strstr(p + 1, name)) {
		/* "<name>" or "<prefix:name>", not a closing tag or a longer name */
		if (p > xml && (p[-1] == '<' || p[-1] == ':') && p[len] == '>') {
			return p + len + 1;
		}
	}

	return NULL;
}

static uint32_t number(const char *xml, const char *name, uint32_t fallback)
{
	const char *text = element(xml, name);

	return text != NULL ? strtoul(text, NULL, 10) : fallback;
}

static bool is_absent_or(const char *xml, const char *name, const char *value)
{
	const char *text = element(xml, name);

	return text == NULL ||
	       (strncmp(text, value, strlen(value)) == 0 && text[strlen(value)] == '<');
}

/* Read ScanSettings, false if it asks for something unsupported */
static bool parse_settings(const char *xml, struct escl_window *w)
{
	uint32_t x = number(xml, "XOffset", 0);
	uint32_t y = number(xml, "YOffset", 0);
	uint32_t width = number(xml, "Width", MAX_WIDTH);
	uint32_t height = number(xml, "Height", MAX_HEIGHT);
	uint32_t dpi = number(xml, "XResolution", 300);

	if (element(xml, "ScanSettings") == NULL && strstr(xml, "ScanSettings ") == NULL) {
		return false;
	}

	if ((dpi != 150 && dpi != 300) || number(xml, "YResolution", dpi) != dpi ||
	    !is_absent_or(xml, "ColorMode", "RGB24") ||
	    !is_absent_or(xml, "DocumentFormat", "image/jpeg") ||
	    !is_absent_or(xml, "DocumentFormatExt", "image/jpeg")) {
		return false;
	}

	/* Keep the area on the glass */
	if (width < MIN_SIZE || height < MIN_SIZE || x > MAX_WIDTH - MIN_SIZE ||
	    y > MAX_HEIGHT - MIN_SIZE) {
		return false;
	}

	width = width < MAX_WIDTH - x ? width : MAX_WIDTH - x;
	height = height < MAX_HEIGHT - y ? height : MAX_HEIGHT - y;

	*w = (struct escl_window){
		.dpi = dpi,
		.x = x * 4,
		.y = y * 4,
		.width = width * 4,
		.height = height * 4,
	};

	return true;
}

static void reply_text(struct escl_response *res, const char *text, size_t len)
{
	res->status = "200 OK";
	res->type = "text/xml";
	res->body = text;
	res->len = len;
}

static void status_document(const struct escl_ops *ops, char *text, size_t size,
			    struct escl_response *res)
{
	bool present = ops->present();
	unsigned int id;
	enum job_state state;
	char jobs[320] = "";
	size_t len;

	ops->lock();
	id = job.id;
	state = job.state;
	ops->unlock();

	if (state != JOB_NONE) {
		snprintf(jobs, sizeof(jobs),
			 "<scan:Jobs><scan:JobInfo>"
			 "<pwg:JobUri>/eSCL/ScanJobs/%u</pwg:JobUri>"
			 "<scan:Age>0</scan:Age>"
			 "<pwg:ImagesCompleted>%u</pwg:ImagesCompleted>"
			 "<pwg:JobState>%s</pwg:JobState>"
			 "</scan:JobInfo></scan:Jobs>",
			 id, state == JOB_COMPLETED, state_names[state]);
	}

	len = snprintf(text, size,
		       "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		       "<scan:ScannerStatus " NAMESPACES ">"
		       "<pwg:Version>2.0</pwg:Version>"
		       "<pwg:State>%s</pwg:State>%s"
		       "</scan:ScannerStatus>",
		       !present ? "Down" : state == JOB_PROCESSING ? "Processing" : "Idle", jobs);

	reply_text(res, text, len < size ? len : size - 1);
}

/* The scan runs while the client waits for the image */
static void next_document(const struct escl_ops *ops, unsigned int id, struct escl_response *res)
{
	struct escl_window window;
	const uint8_t *jpeg;
	size_t len;
	bool run, canceled;
	int ret;

	ops->lock();
	run = id == job.id && job.state == JOB_PENDING;
	if (run) {
		job.state = JOB_PROCESSING;
		window = job.window;
	}
	ops->unlock();

	/* Also tells the client that there are no further pages */
	if (!run) {
		res->status = "404 Not Found";
		return;
	}

	ret = ops->scan(&window, &jpeg, &len);

	ops->lock();
	/* A new job cannot replace this one while it is processing */
	canceled = job.cancel;
	job.state = canceled ? JOB_CANCELED : ret == 0 ? JOB_COMPLETED : JOB_ABORTED;
	ops->unlock();

	if (ret != 0) {
		res->status = "503 Service Unavailable";
	} else if (canceled) {
		ops->release();
		res->status = "404 Not Found";
	} else {
		res->status = "200 OK";
		res->type = "image/jpeg";
		res->body = jpeg;
		res->len = len;
		res->release = ops->release;
	}
}

static void create_job(const struct escl_ops *ops, const char *body, struct escl_response *res)
{
	struct escl_window window;
	unsigned int id = 0;

	if (!parse_settings(body, &window)) {
		res->status = "409 Conflict";
		return;
	}

	ops->lock();
	/* A job that was never fetched is replaced */
	if (job.state != JOB_PROCESSING) {
		id = ++job.id;
		job.state = JOB_PENDING;
		job.cancel = false;
		job.window = window;
	}
	ops->unlock();

	if (id == 0 || !ops->present()) {
		res->status = "503 Service Unavailable";
		return;
	}

	res->status = "201 Created";
	snprintf(res->location, sizeof(res->location), "/eSCL/ScanJobs/%u", id);
}

void escl_handle(const struct escl_ops *ops, const char *method, const char *path,
		 const char *body, char *text, size_t size, struct escl_response *res)
{
	static const char jobs[] = "/eSCL/ScanJobs/";
	bool get = strcmp(method, "GET") == 0;

	*res = (struct escl_response){.status = "404 Not Found", .type = "text/plain"};

	if (get && strcmp(path, "/eSCL/ScannerCapabilities") == 0) {
		reply_text(res, capabilities, sizeof(capabilities) - 1);
	} else if (get && strcmp(path, "/eSCL/ScannerStatus") == 0) {
		status_document(ops, text, size, res);
	} else if (strcmp(method, "POST") == 0 && strcmp(path, "/eSCL/ScanJobs") == 0) {
		create_job(ops, body, res);
	} else if (strncmp(path, jobs, sizeof(jobs) - 1) == 0) {
		char *rest;
		unsigned int id = strtoul(path + sizeof(jobs) - 1, &rest, 10);

		if (get && strcmp(rest, "/NextDocument") == 0) {
			next_document(ops, id, res);
		} else if (strcmp(method, "DELETE") == 0 && *rest == '\0') {
			ops->lock();
			if (id == job.id && job.state != JOB_NONE) {
				if (job.state == JOB_PENDING) {
					job.state = JOB_CANCELED;
				} else if (job.state == JOB_PROCESSING) {
					job.cancel = true;
				}

				res->status = "200 OK";
			}
			ops->unlock();
		}
	}
}
