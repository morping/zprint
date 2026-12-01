/*
 * Blocking bulk transfers on the USB host.
 *
 * Copyright (c) 2026 Mario Paja
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef USB_BULK_H_
#define USB_BULK_H_

#include <zephyr/usb/usbh.h>

/* Return the first bulk endpoint of an interface in one direction, 0 if none */
uint8_t usb_bulk_find(const struct usb_device *udev, uint8_t iface, bool in);

/*
 * Move up to len bytes, in the direction of the endpoint. For IN endpoints len
 * has to be a multiple of the packet size. Returns the number of bytes moved or
 * a negative errno. One transfer at a time per semaphore, which starts empty.
 */
int usb_bulk(struct usb_device *udev, uint8_t ep, void *data, size_t len, struct k_sem *done,
	     k_timeout_t timeout);

#endif /* USB_BULK_H_ */
