/* usbcmds.c — the 'usb' command: lists USB controllers and the devices
   found on them at boot, e.g.

     UHCI controller (USB 1.1), I/O 0xC140, 2 ports
       port 1     12 Mb/s  0627:0001  QEMU USB Tablet       HID device
       port 2     12 Mb/s  0409:55AA  QEMU USB Hub          hub, 8 ports
       port 2.2   12 Mb/s  0627:0001  QEMU USB Keyboard     keyboard (in use)

   "port 2.2" means: port 2 of the controller, then port 2 of the hub there.
   Controllers MyOS has no driver for yet are listed too. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "usbcmds.h"
#include "usb.h"
#include "pci.h"
#include "ehci.h"
#include "console.h"
#include "string.h"

static void print_hex4(uint16_t n) {
    const char *hex = "0123456789ABCDEF";
    for (int s = 12; s >= 0; s -= 4) kputc(hex[(n >> s) & 0xF]);
}

static void pad(size_t used, size_t width) {
    for (size_t i = used; i < width; i++) kputc(' ');
}

static void print_device(const struct usb_device *d) {
    /* "port 2.2" padded to a fixed width */
    kprint("    port ");
    size_t used = 0;
    for (int i = 0; i < d->depth; i++) {
        if (i) { kputc('.'); used++; }
        kprint_dec(d->path[i]);
        used += d->path[i] >= 10 ? 2 : 1;
    }
    pad(used, 6);

    const char *speed = d->speed == USB_LOW ? "1.5 Mb/s" : d->speed == USB_HIGH ? "480 Mb/s" : "12 Mb/s";
    kprint(speed);
    pad(strlen(speed), 10);

    print_hex4(d->vendor_id); kputc(':'); print_hex4(d->product_id);
    kprint("  ");

    /* Name, cut to 20 characters to keep each device on one line */
    size_t n = strlen(d->product);
    for (size_t i = 0; i < n && i < 20; i++) kputc(d->product[i]);
    pad(n < 20 ? n : 20, 22);

    kprint(d->kind);
    if (d->hub_ports) { kprint(", "); kprint_dec(d->hub_ports); kprint(" ports"); }
    else if (d->in_use) kprint(" (in use)");
    if (d->nparts > 1) {                       /* (Ed11 V2) what it says it is: 3.1.1 a keyboard, 3.1.2 a mouse */
        kprint(" ");
        for (int i = 0; i < d->nparts; i++) {
            kputc(i ? '+' : '[');
            for (int k = 0; k < 3; k++) { if (k) kputc('.'); kprint_dec(d->parts[i][k]); }
        }
        kputc(']');
    }
    kputc('\n');
}

void cmd_usb_list(const char *args) {
    (void)args;
    bool any = false;

    for (size_t h = 0; h < usb_hc_count(); h++) {
        const struct usb_hc *hc = usb_hc_at(h);
        any = true;
        kprint("  "); kprint(hc->name);
        kprint(" controller (USB 1.1), I/O "); kprint_hex(hc->io_base);
        kprint(", "); kprint_dec((uint32_t)hc->root_ports); kprint(" ports\n");
        bool none = true;
        for (size_t i = 0; i < USB_MAX_DEVICES; i++) {
            const struct usb_device *d = usb_device_at(i);
            if (!d || d->hc != hc) continue;
            print_device(d);
            none = false;
        }
        if (none) kprint("    (nothing plugged in)\n");
    }

    /* USB controllers on the PCI bus that MyOS can't drive yet. */
    for (size_t i = 0; i < pci_device_count(); i++) {
        const struct pci_device *d = pci_device_at(i);
        if (d->class_code != 0x0C || d->subclass != 0x03 || d->prog_if == 0x00) continue;
        any = true;
        kprint("  "); kprint(pci_class_name(d));
        if (d->prog_if == 0x20 && ehci_without_companions() == 0)
            kprint(": no driver; its ports are handed to the USB 1.1 controllers\n");
        else
            kprint(": no driver yet\n");
    }

    if (!any) kprint("No USB controllers found.\n");
}
