/*
 * AirPrint and AirScan: DNS-SD announcements and the server on port 631. There is no
 * authentication, use it on a trusted network.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/dns_sd.h>
#include <zephyr/net/socket.h>

#include "airprint.h"
#include "escl.h"
#include "ipp.h"
#include "job.h"
#include "printer.h"
#include "scan_image.h"
#include "scanner.h"

LOG_MODULE_REGISTER(airprint, LOG_LEVEL_INF);

BUILD_ASSERT(IPP_CHUNK_SIZE <= PRINTER_CHUNK_SIZE);

#define IPP_PORT 631
/* Phones keep several connections open and poll while a job is sent */
#define WORKERS 4

/* Each entry: length byte, then "key=value" */
static const char txt[] =
	"\x09" "txtvers=1"
	"\x08" "qtotal=1"
	"\x0c" "rp=ipp/print"
	"\x10" "ty=Samsung M2070"
	"\x17" "product=(Samsung M2070)"
	"\x05" "note="
	"\x0d" "pdl=image/urf"
	"\x26" "URF=V1.4,W8,RS600,CP1,IS1,MT1,OB10,PQ4"
	"\x07" "Color=F"
	"\x08" "Duplex=F"
	"\x08" "Copies=F"
	"\x29" "UUID=cdf692a1-3bce-4143-822f-5ae2a9050106"
	"\x0b" "priority=50";

/*
 * iPhones only list printers that answer to the "_universal" subtype. Zephyr
 * names the SRV target host after the instance, so it has to be the hostname.
 */
DNS_SD_REGISTER_TCP_SERVICE_SUBTYPE(airprint_service, CONFIG_NET_HOSTNAME, "_ipp", "_universal",
				    "local", txt, IPP_PORT);

static const char scan_txt[] =
	"\x09" "txtvers=1"
	"\x10" "ty=Samsung M2070"
	"\x07" "rs=eSCL"
	"\x0e" "pdl=image/jpeg"
	"\x08" "vers=2.0"
	"\x29" "UUID=3ed3f6a3-343f-4b93-ba26-7e27fef6e578"
	"\x08" "cs=color"
	"\x09" "is=platen"
	"\x08" "duplex=F"
	"\x05" "note=";

/* AirScan, on the same server */
DNS_SD_REGISTER_TCP_SERVICE(airscan_service, CONFIG_NET_HOSTNAME, "_uscan", "local", scan_txt,
			    IPP_PORT);

K_MSGQ_DEFINE(clients, sizeof(int), WORKERS, 4);
static K_MUTEX_DEFINE(jobs_lock);
static K_MUTEX_DEFINE(scan_lock);

static int ops_recv(void *conn, void *buf, size_t len)
{
	return zsock_recv(*(int *)conn, buf, len, 0);
}

static int ops_send(void *conn, const void *buf, size_t len)
{
	const uint8_t *p = buf;

	while (len > 0) {
		ssize_t n = zsock_send(*(int *)conn, p, len, 0);

		if (n <= 0) {
			return -1;
		}

		p += n;
		len -= n;
	}

	return 0;
}

static int ops_job_begin(void)
{
	return job_begin("AirPrint", k_uptime_seconds());
}

static void ops_job_end(bool ok)
{
	job_end(ok, k_uptime_seconds());
	LOG_INF("AirPrint job ended, %s", ok ? "ok" : "incomplete");
}

static size_t ops_status(char *text, size_t size)
{
	size_t len = job_history(text, size, k_uptime_seconds());

	return len + scanner_describe(text + len, size - len);
}

static uint32_t ops_uptime(void)
{
	return k_uptime_seconds();
}

static void ops_lock(void)
{
	k_mutex_lock(&jobs_lock, K_FOREVER);
}

static void ops_unlock(void)
{
	k_mutex_unlock(&jobs_lock);
}

static void ops_scan_lock(void)
{
	k_mutex_lock(&scan_lock, K_FOREVER);
}

static void ops_scan_unlock(void)
{
	k_mutex_unlock(&scan_lock);
}

static const struct escl_ops scan_ops = {
	.present = scanner_present,
	.scan = scan_image,
	.release = scan_image_release,
	.lock = ops_scan_lock,
	.unlock = ops_scan_unlock,
};

static const struct ipp_ops ops = {
	.escl = &scan_ops,
	.recv = ops_recv,
	.send = ops_send,
	.printer_present = printer_present,
	.job_begin = ops_job_begin,
	.job_write = job_write,
	.job_end = ops_job_end,
	.status = ops_status,
	.uptime = ops_uptime,
	.lock = ops_lock,
	.unlock = ops_unlock,
};

static void worker(void *p1, void *p2, void *p3)
{
	struct ipp_conn *c = p1;
	int client;

	while (true) {
		/*
		 * Idle and silent clients are dropped, so they cannot hog a worker.
		 * Long enough for a sender that pauses between pages.
		 */
		struct zsock_timeval timeout = {.tv_sec = 60};

		k_msgq_get(&clients, &client, K_FOREVER);
		(void)zsock_setsockopt(client, ZSOCK_SOL_SOCKET, ZSOCK_SO_RCVTIMEO, &timeout,
				       sizeof(timeout));
		ipp_serve(c, &ops, &client);
		(void)zsock_close(client);
	}
}

static void acceptor(void *p1, void *p2, void *p3)
{
	int server = POINTER_TO_INT(p1);

	while (true) {
		int client = zsock_accept(server, NULL, NULL);

		if (client < 0) {
			LOG_ERR("Accept failed %d", errno);
			k_sleep(K_SECONDS(1));
			continue;
		}

		k_msgq_put(&clients, &client, K_FOREVER);
	}
}

static K_THREAD_STACK_ARRAY_DEFINE(worker_stacks, WORKERS, 4096);
static K_THREAD_STACK_DEFINE(acceptor_stack, 2048);
static struct k_thread worker_threads[WORKERS];
static struct k_thread acceptor_thread;
static struct ipp_conn conns[WORKERS];

int airprint_start(void)
{
	struct net_sockaddr_in addr = {
		.sin_family = NET_AF_INET,
		.sin_port = net_htons(IPP_PORT),
	};
	int server = zsock_socket(NET_AF_INET, NET_SOCK_STREAM, NET_IPPROTO_TCP);

	if (server < 0 ||
	    zsock_bind(server, (struct net_sockaddr *)&addr, sizeof(addr)) < 0 ||
	    zsock_listen(server, WORKERS) < 0) {
		return -errno;
	}

	for (int i = 0; i < WORKERS; i++) {
		k_thread_create(&worker_threads[i], worker_stacks[i],
				K_THREAD_STACK_SIZEOF(worker_stacks[i]), worker, &conns[i], NULL,
				NULL, 7, 0, K_NO_WAIT);
	}

	k_thread_create(&acceptor_thread, acceptor_stack, K_THREAD_STACK_SIZEOF(acceptor_stack),
			acceptor, INT_TO_POINTER(server), NULL, NULL, 7, 0, K_NO_WAIT);

	return 0;
}
