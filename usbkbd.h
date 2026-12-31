/* usbkbd.h — driver for USB keyboards, using the simple "boot protocol"
   every USB keyboard supports (it's what PC BIOSes use). */
#ifndef USBKBD_H
#define USBKBD_H

#include <stddef.h>
#include <stdbool.h>
#include "usb.h"

/* Called by the USB core for each configured device; takes it if it's a
   keyboard. cfg is its configuration descriptor. */
bool usbkbd_probe(struct usb_device *dev, const uint8_t *cfg, size_t len);

void usbkbd_remove(const struct usb_device *dev);   /* (Ed11 V2) it was pulled out (nothing happens if it wasn't a keyboard) */

size_t usbkbd_count(void);   /* keyboards in use */

#endif
