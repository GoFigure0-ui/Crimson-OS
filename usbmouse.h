/* usbmouse.h — USB mice and tablets (UTM's pointer is a USB tablet). */
#ifndef USBMOUSE_H
#define USBMOUSE_H

#include <stddef.h>
#include <stdbool.h>
#include "usb.h"

/* Called by the USB core for each configured device; takes it if it's a
   pointing device. cfg is its configuration descriptor. */
bool usbmouse_probe(struct usb_device *dev, const uint8_t *cfg, size_t len);
void usbmouse_remove(const struct usb_device *dev);   /* (Ed11 V2) it was pulled out */

#endif
