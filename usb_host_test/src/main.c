/*
 * USB host bring-up: report what is plugged in and print a large test page on a
 * printer each time the user button is pressed.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/input/input.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/usb/usbh.h>

#include "usbh_class.h"
#include "usbh_desc.h"
#include "usbh_device.h"
#include "urf_gen.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

#define USB_BCC_PRINTER_CLASS 7

USBH_CONTROLLER_DEFINE(uhs_ctx, DEVICE_DT_GET(DT_NODELABEL(zephyr_uhc0)));

/* A multiple of the bulk packet size, so only the last chunk ends short */
#define CHUNK_SIZE 16384

static K_SEM_DEFINE(button, 0, 1);
static K_SEM_DEFINE(xfer_done, 0, 1);
static struct usb_device *printer;
static uint8_t printer_ep;

/* Return the bulk OUT endpoint of an interface, 0 if it has none */
static uint8_t find_bulk_out(const struct usb_if_descriptor *const if_desc)
{
	const struct usb_desc_header *desc = (const void *)if_desc;

	while ((desc = usbh_desc_get_next(desc)) != NULL &&
	       desc->bDescriptorType != USB_DESC_INTERFACE) {
		const struct usb_ep_descriptor *ep = (const void *)desc;

		if (desc->bDescriptorType == USB_DESC_ENDPOINT &&
		    USB_EP_DIR_IS_OUT(ep->bEndpointAddress) &&
		    (ep->bmAttributes & USB_EP_TRANSFER_TYPE_MASK) == USB_EP_TYPE_BULK) {
			return ep->bEndpointAddress;
		}
	}

	return 0;
}

/* Reports every interface and claims only a printer */
static int report_probe(struct usbh_class_data *const c_data, struct usb_device *const udev,
			const uint8_t iface)
{
	const struct usb_if_descriptor *desc;

	if (iface == USBH_CLASS_IFNUM_DEVICE) {
		LOG_INF("Device %04x:%04x, speed %u",
			sys_le16_to_cpu(udev->dev_desc.idVendor),
			sys_le16_to_cpu(udev->dev_desc.idProduct), udev->speed);
		return -ENOTSUP;
	}

	desc = usbh_desc_get_iface(udev, iface);
	if (desc == NULL) {
		return -ENOTSUP;
	}

	LOG_INF("Interface %u: class %u subclass %u protocol %u, %u endpoints", iface,
		desc->bInterfaceClass, desc->bInterfaceSubClass, desc->bInterfaceProtocol,
		desc->bNumEndpoints);

	if (desc->bInterfaceClass == USB_BCC_PRINTER_CLASS) {
		printer_ep = find_bulk_out(desc);
		if (printer_ep == 0) {
			return -ENOTSUP;
		}

		LOG_INF("PRINTER found on interface %u, bulk OUT 0x%02x", iface, printer_ep);
		printer = udev;

		return 0;
	}

	return -ENOTSUP;
}

static int report_init(struct usbh_class_data *const c_data)
{
	return 0;
}

static int report_removed(struct usbh_class_data *const c_data)
{
	printer = NULL;
	LOG_INF("Printer removed");

	return 0;
}

static struct usbh_class_api report_api = {
	.init = report_init,
	.probe = report_probe,
	.removed = report_removed,
};

USBH_DEFINE_CLASS(report_class, &report_api, NULL, NULL);

static int xfer_cb(struct usb_device *const udev, struct uhc_transfer *const xfer)
{
	k_sem_give(&xfer_done);

	return 0;
}

static void button_cb(struct input_event *evt, void *user_data)
{
	if (evt->code == INPUT_KEY_0 && evt->value) {
		k_sem_give(&button);
	}
}

INPUT_CALLBACK_DEFINE(NULL, button_cb, NULL);

/*
 * shortcut: an unplug between the printer check and the transfer is not locked
 * out, hold the device mutex or use a reference for real print jobs.
 */
static int send_chunk(struct urf_stream *const stream, size_t *const sent)
{
	struct usb_device *const udev = printer;
	struct uhc_transfer *xfer;
	struct net_buf *buf;
	int ret = -ENOMEM;
	size_t len;

	if (udev == NULL) {
		return -ENODEV;
	}

	xfer = usbh_xfer_alloc(udev, printer_ep, xfer_cb, NULL);
	if (xfer == NULL) {
		return ret;
	}

	buf = usbh_xfer_buf_alloc(udev, CHUNK_SIZE);
	if (buf == NULL) {
		goto free_xfer;
	}

	len = urf_read(stream, net_buf_tail(buf), CHUNK_SIZE);
	if (len == 0) {
		ret = 0;
		goto free_buf;
	}

	net_buf_add(buf, len);
	ret = usbh_xfer_buf_add(udev, xfer, buf);
	if (ret != 0) {
		goto free_buf;
	}

	ret = usbh_xfer_enqueue(udev, xfer);
	if (ret != 0) {
		goto free_buf;
	}

	/* The printer holds off the transfer while it is busy printing */
	if (k_sem_take(&xfer_done, K_SECONDS(60)) != 0) {
		(void)uhc_ep_dequeue(uhs_ctx.dev, xfer);
		if (k_sem_take(&xfer_done, K_SECONDS(1)) != 0) {
			/* The driver may still own the buffer, leak it */
			return -ETIMEDOUT;
		}
		ret = -ETIMEDOUT;
	} else {
		ret = xfer->err;
		if (ret == 0) {
			*sent += len;
			ret = len == CHUNK_SIZE ? 1 : 0;
		}
	}

free_buf:
	uhc_xfer_buf_free(uhs_ctx.dev, buf);
free_xfer:
	(void)uhc_xfer_free(uhs_ctx.dev, xfer);

	return ret;
}

static void print_test_page(void)
{
	static struct urf_stream stream;
	int64_t start = k_uptime_get();
	size_t sent = 0;
	uint32_t ms;
	int ret;

	memset(&stream, 0, sizeof(stream));

	do {
		ret = send_chunk(&stream, &sent);
	} while (ret > 0);

	ms = k_uptime_get() - start;
	ms = MAX(ms, 1U);

	if (ret != 0) {
		LOG_ERR("Test page failed %d after %zu bytes, %u ms", ret, sent, ms);
	} else {
		LOG_INF("Test page sent: %zu bytes in %u ms, %u kB/s", sent, ms,
			(uint32_t)(sent / ms));
	}
}

/*
 * shortcut: keeps the CPU out of WFI, J-Link cannot attach to a sleeping H747
 * without resetting it. Remove once debugging over SWD is no longer needed.
 */
static void no_sleep(void *p1, void *p2, void *p3)
{
	while (true) {
		k_yield();
	}
}

K_THREAD_DEFINE(no_sleep_thread, 512, no_sleep, NULL, NULL, NULL,
		K_LOWEST_APPLICATION_THREAD_PRIO, 0, 0);

int main(void)
{
	int ret;

	ret = usbh_init(&uhs_ctx);
	if (ret != 0) {
		LOG_ERR("usbh_init failed %d", ret);
		return ret;
	}

	ret = usbh_enable(&uhs_ctx);
	if (ret != 0) {
		LOG_ERR("usbh_enable failed %d", ret);
		return ret;
	}

	LOG_INF("USB host enabled, plug the printer into the USB-A port");

	while (true) {
		k_sem_take(&button, K_FOREVER);

		if (printer == NULL) {
			LOG_WRN("No printer connected");
		} else {
			LOG_INF("Printing the test page");
			print_test_page();
		}

		/* Presses made while printing do not queue another page */
		k_sem_reset(&button);
	}

	return 0;
}
