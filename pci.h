/* pci.h — finding the devices on the PCI bus (disk controllers, USB
   controllers, network cards, graphics...). Drivers look their hardware up
   here to learn where its registers are. */
#ifndef PCI_H
#define PCI_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define PCI_MAX_DEVICES 64

struct pci_device {
    uint8_t  bus, slot, func;      /* where it is: written as bus:slot.func */
    uint16_t vendor_id, device_id; /* who made it, and which product */
    uint8_t  class_code, subclass, prog_if;  /* what kind of device it is */
    uint8_t  irq_line;             /* IRQ the firmware assigned (0xFF = none) */
    uint32_t bar[6];               /* Base Address Registers: where its registers live */
};

/* Base Address Registers come in two kinds: I/O ports (bit 0 set) and memory. */
static inline bool pci_bar_is_io(uint32_t bar) { return bar & 1; }
static inline uint32_t pci_bar_address(uint32_t bar) {
    return pci_bar_is_io(bar) ? (bar & ~0x3u) : (bar & ~0xFu);
}

void   pci_init(void);                         /* scans the bus; call once at boot */
void pci_all_quiet(void);        /* (Ed11 V2) before a restart: none reads or writes memory any more */
void pci_no_interrupts(void);    /* (Ed11 V2) none of the devices may interrupt: we look at them ourselves */
size_t pci_device_count(void);
const struct pci_device *pci_device_at(size_t i);   /* NULL if out of range */
/* First device of a given kind, e.g. (0x0C, 0x03, 0x00) for a UHCI USB
   controller. Pass 0xFF as prog_if to match any. NULL if there is none. */
const struct pci_device *pci_find_class(uint8_t class_code, uint8_t subclass, uint8_t prog_if);

/* Reading and writing a device's configuration space directly. */
uint32_t pci_config_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void     pci_config_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t value);

/* Human-readable names, for the 'pci' command. Never NULL. */
const char *pci_class_name(const struct pci_device *d);
const char *pci_vendor_name(uint16_t vendor_id);

#endif
