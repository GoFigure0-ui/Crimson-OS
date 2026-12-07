/* pcicmds.c — the 'pci' command: lists the devices found on the PCI bus.
   Each device takes two lines:
     00:01.2  8086:7020  USB controller (UHCI, USB 1.1)
              Intel  IRQ 11  io:0xC040
   The first line is where it is (bus:slot.function), its vendor:device
   IDs and what kind of device it is. The second is the maker, the IRQ it
   was given, and where its registers are: "io" for I/O ports, "mem" for
   memory addresses. */

#include <stdint.h>
#include <stddef.h>
#include "pcicmds.h"
#include "pci.h"
#include "console.h"

static void print_hex_digits(uint32_t n, int digits) {
    const char *hex = "0123456789ABCDEF";
    for (int shift = (digits - 1) * 4; shift >= 0; shift -= 4)
        kputc(hex[(n >> shift) & 0xF]);
}

static void print_bars(const struct pci_device *d) {
    for (int i = 0; i < 6; i++) {
        uint32_t bar = d->bar[i];
        if (pci_bar_address(bar) == 0) continue;   /* unused */
        if (pci_bar_is_io(bar)) {
            kprint("  io:0x");
            print_hex_digits(pci_bar_address(bar), 4);
            continue;
        }
        /* Memory BARs of type 2 are 64-bit: the next BAR holds the top half. */
        bool is64 = ((bar >> 1) & 0x3) == 0x2 && i < 5;
        uint32_t high = is64 ? d->bar[i + 1] : 0;
        kprint("  mem:");
        if (high) kprint_hex64(((uint64_t)high << 32) | pci_bar_address(bar));
        else      kprint_hex(pci_bar_address(bar));
        if (is64) i++;                             /* skip the top half */
    }
}

void cmd_pci_list(const char *args) {
    (void)args;
    size_t n = pci_device_count();
    if (n == 0) {
        kprint("No PCI devices found (this machine may not have a PCI bus).\n");
        return;
    }
    for (size_t i = 0; i < n; i++) {
        const struct pci_device *d = pci_device_at(i);
        kprint("  ");
        print_hex_digits(d->bus, 2);  kputc(':');
        print_hex_digits(d->slot, 2); kputc('.');
        print_hex_digits(d->func, 1);
        kprint("  ");
        print_hex_digits(d->vendor_id, 4); kputc(':');
        print_hex_digits(d->device_id, 4);
        kprint("  ");
        kprint(pci_class_name(d));
        kputc('\n');

        kprint("           ");
        const char *vendor = pci_vendor_name(d->vendor_id);
        kprint(vendor[0] ? vendor : "unknown maker");
        if (d->irq_line != 0 && d->irq_line != 0xFF) { kprint("  IRQ "); kprint_dec(d->irq_line); }
        print_bars(d);
        kputc('\n');
    }
    kprint_dec((uint32_t)n);
    kprint(n == 1 ? " PCI device found.\n" : " PCI devices found.\n");
}
