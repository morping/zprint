/*
 * Wi-Fi print server: URF and PJL jobs received on TCP port 9100 go to the
 * USB printer. There is no authentication, use it on a trusted network.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/net/socket.h>
#include <zephyr/net/wifi_mgmt.h>

#include "airprint.h"
#include "job.h"
#include "printer.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

#define PRINT_PORT 9100

static atomic_t wifi_up;

static void wifi_event(struct net_mgmt_event_callback *cb, uint64_t event, struct net_if *iface)
{
	if (event == NET_EVENT_WIFI_CONNECT_RESULT) {
		const struct wifi_status *status = cb->info;

		atomic_set(&wifi_up, status->status == 0);
		LOG_INF("Wi-Fi connect result %d", status->status);
	} else {
		atomic_clear(&wifi_up);
		LOG_WRN("Wi-Fi disconnected");
	}
}

static void ipv4_event(struct net_mgmt_event_callback *cb, uint64_t event, struct net_if *iface)
{
	char addr[NET_IPV4_ADDR_LEN];
	const struct net_if_dhcpv4 *dhcp = cb->info;

	LOG_INF("IP address %s, print port %d",
		net_addr_ntop(NET_AF_INET, &dhcp->requested_ip, addr, sizeof(addr)), PRINT_PORT);
}

/* Connects, and connects again whenever the link is lost */
static void wifi_thread(void *p1, void *p2, void *p3)
{
	static struct net_mgmt_event_callback wifi_cb, ipv4_cb;
	struct net_if *iface = net_if_get_wifi_sta();
	struct wifi_connect_req_params params = {
		.ssid = CONFIG_WIFI_SSID,
		.ssid_length = sizeof(CONFIG_WIFI_SSID) - 1,
		.psk = CONFIG_WIFI_PSK,
		.psk_length = sizeof(CONFIG_WIFI_PSK) - 1,
		.security = WIFI_SECURITY_TYPE_PSK,
		.channel = WIFI_CHANNEL_ANY,
		.band = WIFI_FREQ_BAND_2_4_GHZ,
		.mfp = WIFI_MFP_OPTIONAL,
	};

	if (iface == NULL || sizeof(CONFIG_WIFI_SSID) == 1) {
		LOG_ERR("No Wi-Fi interface, or CONFIG_WIFI_SSID is empty (private.conf)");
		return;
	}

	net_mgmt_init_event_callback(&wifi_cb, wifi_event,
				     NET_EVENT_WIFI_CONNECT_RESULT |
				     NET_EVENT_WIFI_DISCONNECT_RESULT);
	net_mgmt_add_event_callback(&wifi_cb);
	net_mgmt_init_event_callback(&ipv4_cb, ipv4_event, NET_EVENT_IPV4_DHCP_BOUND);
	net_mgmt_add_event_callback(&ipv4_cb);
	net_dhcpv4_start(iface);

	/* The driver needs a moment after boot before it accepts requests */
	k_sleep(K_SECONDS(2));

	while (true) {
		if (!atomic_get(&wifi_up)) {
			int ret = net_mgmt(NET_REQUEST_WIFI_CONNECT, iface, &params,
					   sizeof(params));

			if (ret != 0 && ret != -EALREADY) {
				LOG_WRN("Wi-Fi connect request failed %d", ret);
			}
		}

		k_sleep(K_SECONDS(15));
	}
}

K_THREAD_DEFINE(wifi_tid, 4096, wifi_thread, NULL, NULL, NULL, 7, 0, 0);

/* Copy one TCP connection to the printer */
static void print_job(int client)
{
	static uint8_t chunk[PRINTER_CHUNK_SIZE];
	/* A silent client must not block the printer forever */
	struct zsock_timeval timeout = {.tv_sec = 60};
	int64_t start = k_uptime_get();
	size_t total = 0;
	bool started = false;
	bool ok = false;
	int ret;

	(void)zsock_setsockopt(client, ZSOCK_SOL_SOCKET, ZSOCK_SO_RCVTIMEO, &timeout,
			       sizeof(timeout));

	while (true) {
		size_t have = 0;
		ssize_t len;

		/* The type of a job shows in its first bytes, collect enough of them */
		do {
			len = zsock_recv(client, chunk + have, sizeof(chunk) - have, 0);
			have += len > 0 ? len : 0;
		} while (len > 0 && total == 0 && have < 16);

		if (have > 0) {
			if (!started) {
				if (job_begin("port 9100", k_uptime_seconds()) != 0) {
					LOG_WRN("Job refused, printer busy");
					return;
				}

				started = true;
			}

			ret = job_write(chunk, have);
			if (ret != 0) {
				LOG_ERR("Job write failed %d after %zu bytes", ret, total);
				break;
			}

			total += have;
		}

		if (len <= 0) {
			ok = len == 0;
			break;
		}
	}

	/* A connection without data is not a job */
	if (started) {
		job_end(ok, k_uptime_seconds());
		LOG_INF("Job ended, %s: %zu bytes in %lld ms", ok ? "ok" : "incomplete", total,
			k_uptime_get() - start);
	}
}

#ifdef CONFIG_APP_DEBUG_NO_SLEEP
/*
 * Debug builds (debug.conf) never sleep: J-Link cannot attach to a sleeping
 * STM32H747 without resetting it.
 */
bool z_arm_on_enter_cpu_idle(void)
{
	return false;
}
#endif

int main(void)
{
	struct net_sockaddr_in addr = {
		.sin_family = NET_AF_INET,
		.sin_port = net_htons(PRINT_PORT),
	};
	int server;
	int ret;

	ret = printer_init();
	if (ret != 0) {
		LOG_ERR("USB host failed %d", ret);
		return ret;
	}

	ret = airprint_start();
	if (ret != 0) {
		LOG_ERR("AirPrint failed %d", ret);
		return ret;
	}

	server = zsock_socket(NET_AF_INET, NET_SOCK_STREAM, NET_IPPROTO_TCP);
	if (server < 0 ||
	    zsock_bind(server, (struct net_sockaddr *)&addr, sizeof(addr)) < 0 ||
	    zsock_listen(server, 1) < 0) {
		LOG_ERR("Cannot listen on port %d: %d", PRINT_PORT, errno);
		return -errno;
	}

	/* One job at a time, further clients wait in the backlog */
	while (true) {
		int client = zsock_accept(server, NULL, NULL);

		if (client < 0) {
			LOG_ERR("Accept failed %d", errno);
			k_sleep(K_SECONDS(1));
			continue;
		}

		if (printer_present()) {
			print_job(client);
		} else {
			LOG_WRN("Job refused, no printer");
		}

		(void)zsock_close(client);
	}

	return 0;
}
