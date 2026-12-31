/* pci.c — scans the PCI bus using "configuration mechanism #1": write the
   address of a device register to port 0xCF8, then read or write its value
   through port 0xCFC. Every PC since the mid-1990s supports this.

   Each device has 256 bytes of configuration space. The first 64 have a
   standard layout: vendor and device IDs, what kind of device it is (the
   class code), and up to six Base Address Registers saying where its own
   registers live, as either I/O ports or memory addresses.

   An address is bus (0-255) : slot (0-31) . function (0-7). Most devices
   have only function 0; "multi-function" devices, like the chipset chip
   that holds the IDE, USB and power-management parts, have several. A slot
   with no device answers with vendor ID 0xFFFF. We simply try every bus
   and slot, which takes a fraction of a second. */

#include "pci.h"
#include "io.h"

#define PCI_CONFIG_ADDRESS 0xCF8
#define PCI_CONFIG_DATA    0xCFC

/* Offsets in configuration space */
#define CFG_VENDOR_DEVICE  0x00
#define CFG_CLASS          0x08   /* revision, prog_if, subclass, class */
#define CFG_HEADER_TYPE    0x0C   /* byte 2 of this word */
#define CFG_BAR0           0x10
#define CFG_IRQ            0x3C   /* byte 0: IRQ line */

static struct pci_device devices[PCI_MAX_DEVICES];
static size_t device_count = 0;

static uint32_t config_address(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    return 0x80000000u                       /* enable bit */
         | ((uint32_t)bus << 16)
         | ((uint32_t)(slot & 0x1F) << 11)
         | ((uint32_t)(func & 0x07) << 8)
         | (offset & 0xFC);                  /* registers are read 4 bytes at a time */
}

uint32_t pci_config_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    outl(PCI_CONFIG_ADDRESS, config_address(bus, slot, func, offset));
    return inl(PCI_CONFIG_DATA);
}

void pci_config_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t value) {
    outl(PCI_CONFIG_ADDRESS, config_address(bus, slot, func, offset));
    outl(PCI_CONFIG_DATA, value);
}

static void add_device(uint8_t bus, uint8_t slot, uint8_t func) {
    if (device_count >= PCI_MAX_DEVICES) return;
    struct pci_device *d = &devices[device_count++];
    uint32_t id  = pci_config_read32(bus, slot, func, CFG_VENDOR_DEVICE);
    uint32_t cls = pci_config_read32(bus, slot, func, CFG_CLASS);
    d->bus = bus; d->slot = slot; d->func = func;
    d->vendor_id  = (uint16_t)(id & 0xFFFF);
    d->device_id  = (uint16_t)(id >> 16);
    d->class_code = (uint8_t)(cls >> 24);
    d->subclass   = (uint8_t)(cls >> 16);
    d->prog_if    = (uint8_t)(cls >> 8);
    d->irq_line   = (uint8_t)(pci_config_read32(bus, slot, func, CFG_IRQ) & 0xFF);

    /* Only ordinary devices (header type 0) have six BARs; bridges have
       two, and the rest of their space means something else. */
    uint8_t header = (uint8_t)((pci_config_read32(bus, slot, func, CFG_HEADER_TYPE) >> 16) & 0x7F);
    int nbars = header == 0 ? 6 : header == 1 ? 2 : 0;
    for (int i = 0; i < 6; i++)
        d->bar[i] = i < nbars ? pci_config_read32(bus, slot, func, (uint8_t)(CFG_BAR0 + 4 * i)) : 0;
}

static bool exists(uint8_t bus, uint8_t slot, uint8_t func) {
    return (pci_config_read32(bus, slot, func, CFG_VENDOR_DEVICE) & 0xFFFF) != 0xFFFF;
}

void pci_init(void) {
    device_count = 0;
    for (int bus = 0; bus < 256; bus++) {
        for (uint8_t slot = 0; slot < 32; slot++) {
            if (!exists((uint8_t)bus, slot, 0)) continue;
            add_device((uint8_t)bus, slot, 0);
            /* Bit 7 of the header type says whether functions 1-7 exist. */
            uint32_t ht = pci_config_read32((uint8_t)bus, slot, 0, CFG_HEADER_TYPE);
            if (!(ht & 0x00800000)) continue;
            for (uint8_t func = 1; func < 8; func++)
                if (exists((uint8_t)bus, slot, func)) add_device((uint8_t)bus, slot, func);
        }
    }
}

/* (Ed11 V2) We look at every PCI device ourselves (the network, sound, USB, disks), so none
   needs to interrupt: a real PC's BIOS may have left one that does, sharing a line with the
   keyboard's or the serial port's, and nobody would ever answer it. Bridges are left as they are. */
void pci_no_interrupts(void) {
    for (size_t i = 0; i < device_count; i++) {
        const struct pci_device *d = &devices[i];
        if (d->class_code == 0x06) continue;
        uint32_t cmd = pci_config_read32(d->bus, d->slot, d->func, 0x04);
        pci_config_write32(d->bus, d->slot, d->func, 0x04, (cmd & 0xFFFF) | 0x0400);
    }
}

/* (Ed11 V2) Before a restart: no device may go on writing to memory, where the next start would find it. */
void pci_all_quiet(void) {
    for (size_t i = 0; i < device_count; i++) {
        const struct pci_device *d = &devices[i];
        if (d->class_code == 0x06 || d->class_code == 0x03) continue;      /* (bridges, and the screen) */
        uint32_t cmd = pci_config_read32(d->bus, d->slot, d->func, 0x04);
        pci_config_write32(d->bus, d->slot, d->func, 0x04, cmd & 0xFFFF & ~4u);
    }
}

size_t pci_device_count(void) { return device_count; }

const struct pci_device *pci_device_at(size_t i) {
    return i < device_count ? &devices[i] : NULL;
}

const struct pci_device *pci_find_class(uint8_t class_code, uint8_t subclass, uint8_t prog_if) {
    for (size_t i = 0; i < device_count; i++) {
        const struct pci_device *d = &devices[i];
        if (d->class_code == class_code && d->subclass == subclass &&
            (prog_if == 0xFF || d->prog_if == prog_if))
            return d;
    }
    return NULL;
}

/* ---------- Names ---------- */
const char *pci_class_name(const struct pci_device *d) {
    switch (d->class_code) {
    case 0x01:
        switch (d->subclass) {
            case 0x01: return "IDE controller";
            case 0x06: return d->prog_if == 0x01 ? "SATA controller (AHCI)" : "SATA controller";
            case 0x08: return "NVMe controller";
            default:   return "Storage controller";
        }
    case 0x02: return d->subclass == 0x00 ? "Ethernet controller" : "Network controller";
    case 0x03: return d->subclass == 0x00 ? "VGA graphics" : "Display controller";
    case 0x04:
        switch (d->subclass) {
            case 0x01: return "Audio device";
            case 0x03: return "HD Audio device";
            default:   return "Multimedia device";
        }
    case 0x05: return "Memory controller";
    case 0x06:
        switch (d->subclass) {
            case 0x00: return "Host bridge";
            case 0x01: return "ISA bridge";
            case 0x04: return "PCI-to-PCI bridge";
            default:   return "Bridge (power management / other)";
        }
    case 0x07: return "Communication controller";
    case 0x08: return "System peripheral";
    case 0x0C:
        if (d->subclass == 0x03) {
            switch (d->prog_if) {
                case 0x00: return "USB controller (UHCI, USB 1.1)";
                case 0x10: return "USB controller (OHCI, USB 1.1)";
                case 0x20: return "USB controller (EHCI, USB 2.0)";
                case 0x30: return "USB controller (xHCI, USB 3)";
                default:   return "USB controller";
            }
        }
        if (d->subclass == 0x05) return "SMBus controller";
        return "Serial bus controller";
    case 0xFF: return "Vendor-specific device";
    default:   return "Unknown device";
    }
}

const char *pci_vendor_name(uint16_t vendor_id) {
    switch (vendor_id) {
        case 0x8086: return "Intel";
        case 0x1022: return "AMD";
        case 0x10DE: return "NVIDIA";
        case 0x1002: return "AMD/ATI";
        case 0x10EC: return "Realtek";
        case 0x1013: return "Cirrus Logic";
        case 0x1033: return "NEC";
        case 0x1234: return "QEMU/Bochs";
        case 0x1B36: return "Red Hat (QEMU)";
        case 0x1AF4: return "Red Hat (virtio)";
        case 0x15AD: return "VMware";
        case 0x80EE: return "VirtualBox";
        case 0x106B: return "Apple";
        case 0x14E4: return "Broadcom";
        case 0x168C: return "Qualcomm Atheros";
        default:     return "";
    }
}
