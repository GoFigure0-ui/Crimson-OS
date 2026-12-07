/* ehci.c — handing EHCI (USB 2.0) ports to the companion controllers.

   On many PCs every USB socket is wired to two controllers: an EHCI one for
   fast USB 2.0 devices and a UHCI (or OHCI) "companion" for USB 1.1 ones.
   A flag in the EHCI controller, CONFIGFLAG, decides who gets the ports:
   while it's 0, every port belongs to the companions. The BIOS sets it to
   1, so a keyboard that can do USB 2.0 ends up on the EHCI controller,
   where MyOS can't see it. We put it back to 0:

     1. ask the BIOS to let go of the controller ("BIOS handoff"),
     2. stop and reset the controller (a reset also clears CONFIGFLAG),
     3. power the ports and mark each one as owned by the companion.

   The devices then reconnect on the companion at USB 1.1 speed, which is
   plenty for a keyboard.

   Newer Intel chipsets have no companions (they use a built-in hub
   instead); there this can't work, and those controllers are left alone.

   EHCI registers are memory-mapped (BAR 0) rather than I/O ports. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "ehci.h"
#include "pci.h"
#include "timer.h"

/* Capability registers, from BAR 0 */
#define CAP_LENGTH    0x00   /* byte: where the operational registers start */
#define CAP_HCSPARAMS 0x04   /* ports (bits 0-3), port power control (bit 4), companions (bits 12-15) */
#define CAP_HCCPARAMS 0x08   /* bits 8-15: where the BIOS handoff register is in PCI config space */

/* Operational registers, from BAR 0 + CAP_LENGTH */
#define OP_CMD        0x00
#define OP_STS        0x04
#define OP_CONFIGFLAG 0x40
#define OP_PORTSC     0x44   /* one 32-bit register per port */

#define CMD_RUN       0x01
#define CMD_RESET     0x02
#define STS_HALTED    (1u << 12)
#define PORT_W1C      0x2A   /* change bits: writing 1 clears them */
#define PORT_POWER    (1u << 12)
#define PORT_OWNER    (1u << 13)   /* 1 = the companion owns this port */

#define LEGSUP_BIOS_OWNED (1u << 16)
#define LEGSUP_OS_OWNED   (1u << 24)

static int no_companions = 0;

static uint32_t rd(uintptr_t base, uint32_t off) { return *(volatile uint32_t *)(base + off); }
static void wr(uintptr_t base, uint32_t off, uint32_t v) { *(volatile uint32_t *)(base + off) = v; }

static bool hand_over(const struct pci_device *d) {
    uint32_t bar = d->bar[0];
    if (pci_bar_is_io(bar) || pci_bar_address(bar) == 0) return false;
    if (((bar >> 1) & 3) == 2 && d->bar[1] != 0) return false;   /* above 4 GiB: not mapped */
    uintptr_t base = pci_bar_address(bar);

    /* Respond to memory accesses, and allow it to read memory itself. */
    uint32_t cmd = pci_config_read32(d->bus, d->slot, d->func, 0x04);
    pci_config_write32(d->bus, d->slot, d->func, 0x04, (cmd & 0xFFFF) | 0x0006);

    uint32_t hcs = rd(base, CAP_HCSPARAMS);
    uint32_t ports = hcs & 0xF;
    uint32_t companions = (hcs >> 12) & 0xF;
    if (companions == 0) { no_companions++; return false; }

    /* 1. BIOS handoff, if the controller has the register for it. */
    uint8_t eecp = (uint8_t)((rd(base, CAP_HCCPARAMS) >> 8) & 0xFF);
    if (eecp >= 0x40) {
        uint32_t leg = pci_config_read32(d->bus, d->slot, d->func, eecp);
        if ((leg & 0xFF) == 1) {                          /* capability 1 = legacy support */
            pci_config_write32(d->bus, d->slot, d->func, eecp, leg | LEGSUP_OS_OWNED);
            for (int i = 0; i < 100; i++) {               /* the BIOS gets up to 1 s */
                if (!(pci_config_read32(d->bus, d->slot, d->func, eecp) & LEGSUP_BIOS_OWNED)) break;
                timer_sleep_ms(10);
            }
            pci_config_write32(d->bus, d->slot, d->func, (uint8_t)(eecp + 4), 0);   /* no SMIs */
        }
    }

    /* 2. Stop, then reset. */
    uintptr_t op = base + (rd(base, CAP_LENGTH) & 0xFF);
    wr(op, OP_CMD, rd(op, OP_CMD) & ~CMD_RUN);
    for (int i = 0; i < 20 && !(rd(op, OP_STS) & STS_HALTED); i++) timer_sleep_ms(1);
    wr(op, OP_CMD, CMD_RESET);
    for (int i = 0; i < 50 && (rd(op, OP_CMD) & CMD_RESET); i++) timer_sleep_ms(1);

    /* 3. Every port to the companions, powered on. */
    wr(op, OP_CONFIGFLAG, 0);
    for (uint32_t p = 0; p < ports; p++) {
        uint32_t off = OP_PORTSC + 4 * p;
        uint32_t v = rd(op, off) & ~(uint32_t)PORT_W1C;
        wr(op, off, v | PORT_POWER | PORT_OWNER);
    }
    return true;
}

int ehci_hand_over_to_companions(void) {
    int n = 0;
    for (size_t i = 0; i < pci_device_count(); i++) {
        const struct pci_device *d = pci_device_at(i);
        if (d->class_code == 0x0C && d->subclass == 0x03 && d->prog_if == 0x20 && hand_over(d)) n++;
    }
    if (n) timer_sleep_ms(100);   /* give devices time to reconnect on the companions */
    return n;
}

int ehci_without_companions(void) { return no_companions; }
