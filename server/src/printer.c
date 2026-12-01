/*
 * Minimal USB printer class driver: claim the printer and write to its bulk
 * OUT endpoint.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/usb/usbh.h>

#include "usbh_class.h"
#include "usbh_desc.h"
#include "usbh_device.h"
#include "printer.h"
#include "usb_bulk.h"

LOG_MODULE_REGISTER(printer, LOG_LEVEL_INF);

#define USB_BCC_PRINTER_CLASS 7

USBH_CONTROLLER_DEFINE(uhs_ctx, DEVICE_DT_GET(DT_NODELABEL(zephyr_uhc0)));

static K_SEM_DEFINE(xfer_done, 0, 1);
/* Held during a transfer, so the device is not freed while it is in use */
static K_MUTEX_DEFINE(printer_lock);
static K_SEM_DEFINE(job_lock, 1, 1);
static struct usb_device *printer;
static uint8_t printer_ep;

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
		printer_ep = usb_bulk_find(udev, iface, false);
		if (printer_ep == 0) {
			return -ENOTSUP;
		}

		LOG_INF("PRINTER found on interface %u, bulk OUT 0x%02x", iface, printer_ep);
		k_mutex_lock(&printer_lock, K_FOREVER);
		printer = udev;
		k_mutex_unlock(&printer_lock);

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
	k_mutex_lock(&printer_lock, K_FOREVER);
	printer = NULL;
	k_mutex_unlock(&printer_lock);
	LOG_INF("Printer removed");

	return 0;
}

static struct usbh_class_api report_api = {
	.init = report_init,
	.probe = report_probe,
	.removed = report_removed,
};

USBH_DEFINE_CLASS(report_class, &report_api, NULL, NULL);

static int write_locked(const void *data, size_t len)
{
	int ret;

	if (printer == NULL) {
		return -ENODEV;
	}

	/* The printer holds off the transfer while it is busy printing */
	ret = usb_bulk(printer, printer_ep, (void *)data, len, &xfer_done, K_SECONDS(60));

	return ret < 0 ? ret : 0;
}

int printer_write(const void *data, size_t len)
{
	int ret;

	__ASSERT_NO_MSG(len > 0 && len <= PRINTER_CHUNK_SIZE);

	k_mutex_lock(&printer_lock, K_FOREVER);
	ret = write_locked(data, len);
	k_mutex_unlock(&printer_lock);

	return ret;
}

int printer_job_begin(void)
{
	return k_sem_take(&job_lock, K_SECONDS(60));
}

void printer_job_end(void)
{
	k_sem_give(&job_lock);
}

bool printer_present(void)
{
	return printer != NULL;
}

int printer_init(void)
{
	int ret = usbh_init(&uhs_ctx);

	return ret != 0 ? ret : usbh_enable(&uhs_ctx);
}
