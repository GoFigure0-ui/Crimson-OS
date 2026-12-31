/* uhci.h — driver for UHCI USB controllers (USB 1.1, Intel's design).
   This is the controller QEMU and UTM attach their virtual USB keyboard to. */
#ifndef UHCI_H
#define UHCI_H

/* Finds every UHCI controller on the PCI bus, resets it, starts it, and
   registers it with the USB core. Returns how many were started. */
int uhci_init_all(void);

void uhci_take_from_bios(void);      /* (Ed11 V2) first of all (usb_take_from_bios) */

#endif
