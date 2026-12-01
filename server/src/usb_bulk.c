/*
 * Blocking bulk transfers on the USB host.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>

#include "usbh_desc.h"
#include "usbh_device.h"
#include "usb_bulk.h"

uint8_t usb_bulk_find(const struct usb_device *udev, uint8_t iface, bool in)
{
	const struct usb_desc_header *desc = usbh_desc_get_iface(udev, iface);

	while (desc != NULL && (desc = usbh_desc_get_next(desc)) != NULL &&
	       desc->bDescriptorType != USB_DESC_INTERFACE) {
		const struct usb_ep_descriptor *ep = (const void *)desc;

		if (desc->bDescriptorType == USB_DESC_ENDPOINT &&
		    USB_EP_DIR_IS_IN(ep->bEndpointAddress) == in &&
		    (ep->bmAttributes & USB_EP_TRANSFER_TYPE_MASK) == USB_EP_TYPE_BULK) {
			return ep->bEndpointAddress;
		}
	}

	return 0;
}

static int xfer_cb(struct usb_device *const udev, struct uhc_transfer *const xfer)
{
	k_sem_give(xfer->priv);

	return 0;
}

int usb_bulk(struct usb_device *udev, uint8_t ep, void *data, size_t len, struct k_sem *done,
	     k_timeout_t timeout)
{
	const struct device *const uhc = ((struct usbh_context *)udev->ctx)->dev;
	bool in = USB_EP_DIR_IS_IN(ep);
	struct uhc_transfer *xfer;
	struct net_buf *buf;
	int ret = -ENOMEM;

	xfer = usbh_xfer_alloc(udev, ep, xfer_cb, done);
	if (xfer == NULL) {
		return ret;
	}

	buf = usbh_xfer_buf_alloc(udev, len);
	if (buf == NULL) {
		goto free_xfer;
	}

	if (!in) {
		net_buf_add_mem(buf, data, len);
	}

	ret = usbh_xfer_buf_add(udev, xfer, buf);
	if (ret != 0) {
		goto free_buf;
	}

	k_sem_reset(done);
	ret = usbh_xfer_enqueue(udev, xfer);
	if (ret != 0) {
		goto free_buf;
	}

	if (k_sem_take(done, timeout) != 0) {
		(void)uhc_ep_dequeue(uhc, xfer);
		if (k_sem_take(done, K_SECONDS(1)) != 0) {
			/* The driver may still own the buffer, leak it */
			return -ETIMEDOUT;
		}

		ret = -ETIMEDOUT;
	} else {
		ret = xfer->err;
		if (ret == 0 && in) {
			memcpy(data, buf->data, MIN(buf->len, len));
			ret = MIN(buf->len, len);
		} else if (ret == 0) {
			ret = len;
		}
	}

free_buf:
	uhc_xfer_buf_free(uhc, buf);
free_xfer:
	(void)uhc_xfer_free(uhc, xfer);

	return ret;
}
