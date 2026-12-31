/* e1000.c — the Intel 82540EM network card (Edition 8 V1); see e1000.h.

   The card copies frames to and from memory by itself ("DMA"), using two
   rings of descriptors we give it: each says where a 2 KB buffer is. For
   receiving, the card fills buffers and marks their descriptors done; for
   sending, we fill a buffer, point a descriptor at it and move the ring's
   "tail" on, and the card sends it. The registers are memory-mapped
   (BAR 0, below 4 GiB, which the kernel maps one-to-one). Polled by
   net.c's thread, so no interrupt is needed. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "e1000.h"
#include "pci.h"
#include "pmm.h"
#include "string.h"
#include "timer.h"
#include "thread.h"

/* Registers (offsets in the BAR) */
#define CTRL   0x0000
#define STATUS 0x0008
#define EERD   0x0014
#define CTRL_EXT 0x0018
#define ICR    0x00C0
#define IMC    0x00D8
#define RCTL   0x0100
#define TCTL   0x0400
#define TIPG   0x0410
#define RDBAL  0x2800
#define RDBAH  0x2804
#define RDLEN  0x2808
#define RDH    0x2810
#define RDT    0x2818
#define TDBAL  0x3800
#define TDBAH  0x3804
#define TDLEN  0x3808
#define TDH    0x3810
#define TDT    0x3818
#define MTA    0x5200
#define RAL0   0x5400
#define RAH0   0x5404

#define CTRL_ASDE (1u << 5)
#define CTRL_SLU  (1u << 6)
#define CTRL_RST  (1u << 26)
#define RCTL_EN    (1u << 1)
#define RCTL_BAM   (1u << 15)        /* accept broadcasts (ARP, DHCP) */
#define RCTL_SECRC (1u << 26)        /* drop the CRC at the end */
#define TCTL_EN   (1u << 1)
#define TCTL_PSP  (1u << 3)
#define TX_EOP  0x01
#define TX_IFCS 0x02
#define TX_RS   0x08
#define DESC_DD 0x01                 /* "done" */

#define NDESC 256
#define BUFSZ 2048

struct rx_desc { uint64_t addr; uint16_t length, csum; uint8_t status, errors; uint16_t special; } __attribute__((packed));
struct tx_desc { uint64_t addr; uint16_t length; uint8_t cso, cmd, status, css; uint16_t special; } __attribute__((packed));

static volatile uint8_t *regs;
static struct rx_desc *rx;
static struct tx_desc *tx;
static uint8_t *rx_buf, *tx_buf;
static unsigned rx_next, tx_next;
static uint8_t mac[6];
static bool present;
static struct mutex tx_lock = MUTEX_INIT;

static uint32_t rd(uint32_t r) { return *(volatile uint32_t *)(regs + r); }
static void wr(uint32_t r, uint32_t v) { *(volatile uint32_t *)(regs + r) = v; }

static bool pcie;                    /* (Ed11 V2) an 82574L: the same card on PCI Express, but for a few details */
static uint16_t eeprom(uint8_t addr) {
    wr(EERD, (uint32_t)addr << (pcie ? 2 : 8) | 1);
    for (int i = 0; i < 100000; i++) {
        uint32_t v = rd(EERD);
        if (v & (pcie ? 1u << 1 : 1u << 4)) return (uint16_t)(v >> 16);
    }
    return 0;
}

/* ---------- The cable's side (Ed11 V2) ----------
   What talks to the cable is a chip of its own (the "PHY"), with its own small registers, read and
   written through MDIC. In QEMU it's always at work. On a real PC it has to be woken up, and told to
   agree on a speed with whatever is at the other end of the cable, which takes a few seconds. */
#define MDIC        0x0020
#define EXTCNF_CTRL 0x0F00
#define SW_OWNS     (1u << 5)         /* the PHY is ours for now, not the card's firmware's */
static bool phy_op(uint32_t op, uint8_t reg, uint16_t *value) {
    wr(MDIC, (op == 1 ? *value : 0) | (uint32_t)reg << 16 | 1u << 21 | op << 26);     /* PHY 1; 1 = write, 2 = read */
    for (int i = 0; i < 20000; i++) {
        uint32_t v = rd(MDIC);
        if (v & (1u << 28)) { if (op == 2) *value = (uint16_t)v; return !(v & (1u << 30)); }
        for (volatile int k = 0; k < 20; k++) {}
    }
    return false;
}
static uint16_t phy_read(uint8_t reg) { uint16_t v = 0; return phy_op(2, reg, &v) ? v : 0; }
static void phy_write(uint8_t reg, uint16_t v) { phy_op(1, reg, &v); }
static bool phy_take(void) {
    for (int i = 0; i < 20; i++) {
        wr(EXTCNF_CTRL, rd(EXTCNF_CTRL) | SW_OWNS);
        if (rd(EXTCNF_CTRL) & SW_OWNS) return true;
        timer_sleep_ms(10);
    }
    return false;
}
static void phy_give(void) { wr(EXTCNF_CTRL, rd(EXTCNF_CTRL) & ~SW_OWNS); }

static uint32_t asked_at;             /* when it was last told to look for the other end */
static uint16_t phy_control, phy_status, phy_id;
static void phy_start(void) {
    asked_at = timer_ticks();
    bool ours = phy_take();
    phy_write(22, 0);                                          /* its first page of registers */
    phy_id = phy_read(2);
    phy_write(16, (uint16_t)((phy_read(16) & ~0x000C) | 0x60)); /* its other power switch and the sender on; straight and crossed cables */
    phy_write(0, (uint16_t)((phy_read(0) & ~0x0C00) | 0x8000)); /* awake (not powered down or cut off), and reset */
    for (int i = 0; i < 50 && (phy_read(0) & 0x8000); i++) timer_sleep_ms(10);
    phy_write(4, 0x01E1);                                      /* we can do 10 and 100 Mb/s... */
    phy_write(9, 0x0200);                                      /* ...and 1000 */
    phy_write(0, 0x1200);                                      /* agree on one with the other end */
    if (ours) phy_give();
}
/* From the network thread, once a second: still no cable after 15 seconds? Then ask again. */
void e1000_watch_link(void) {
    if (!present || !pcie || (rd(STATUS) & 2)) { asked_at = timer_ticks(); return; }
    if (timer_ticks() - asked_at > 15 * TIMER_HZ) phy_start();
}
const char *e1000_name(void) { return pcie ? "Intel 82574L" : "Intel e1000"; }
int e1000_speed(void) { uint32_t s = rd(STATUS) >> 6 & 3; return s == 0 ? 10 : s == 1 ? 100 : 1000; }
/* For `net` when no cable is seen: what the card and the PHY say. False if there's nothing to tell. */
bool e1000_cable_report(uint32_t *status, uint16_t *id, uint16_t *control, uint16_t *stat) {
    if (!present || !pcie) return false;
    bool ours = phy_take();
    phy_control = phy_read(0);
    phy_status = phy_read(1); phy_status = phy_read(1);        /* (the first tells what was, the second what is) */
    if (ours) phy_give();
    *status = rd(STATUS); *id = phy_id; *control = phy_control; *stat = phy_status;
    return true;
}

static void *pages(size_t bytes) {
    uint32_t n = (uint32_t)((bytes + PAGE_SIZE - 1) / PAGE_SIZE);
    uint32_t p = pmm_alloc_pages(n);
    if (p) memset((void *)(uintptr_t)p, 0, (size_t)n * PAGE_SIZE);
    return (void *)(uintptr_t)p;
}

bool e1000_init(void) {
    const struct pci_device *d = NULL;
    for (size_t i = 0; i < pci_device_count(); i++) {
        const struct pci_device *c = pci_device_at(i);
        /* 82540EM (QEMU's and UTM's "e1000"), plus 82545EM and 82543GC, which work the same */
        if (c->vendor_id == 0x8086 && (c->device_id == 0x100E || c->device_id == 0x100F || c->device_id == 0x1004 ||
            c->device_id == 0x10D3)) { d = c; break; }   /* (Ed11 V2) and the 82574L, found on real PCs */
    }
    if (!d || pci_bar_is_io(d->bar[0]) || !pci_bar_address(d->bar[0])) return false;
    /* Let it reach memory (bus mastering) and answer at its address. */
    uint32_t cmd = pci_config_read32(d->bus, d->slot, d->func, 0x04);
    pci_config_write32(d->bus, d->slot, d->func, 0x04, cmd | 0x6);
    regs = (volatile uint8_t *)(uintptr_t)pci_bar_address(d->bar[0]);

    pcie = d->device_id == 0x10D3;
    if (pcie) {
        /* This one is known to stop when its link saves power (ASPM): switch that off. */
        uint8_t cap = (uint8_t)pci_config_read32(d->bus, d->slot, d->func, 0x34);
        for (int i = 0; i < 48 && cap >= 0x40; i++) {
            uint32_t v = pci_config_read32(d->bus, d->slot, d->func, cap & 0xFC);
            if ((v & 0xFF) == 0x10) {                  /* the PCI Express capability: Link Control is at +16 */
                uint32_t link = pci_config_read32(d->bus, d->slot, d->func, (uint8_t)((cap & 0xFC) + 0x10));
                pci_config_write32(d->bus, d->slot, d->func, (uint8_t)((cap & 0xFC) + 0x10), link & 0xFFFF & ~3u);
                break;
            }
            cap = (uint8_t)(v >> 8);
        }
    }
    wr(IMC, 0xFFFFFFFF);                           /* no interrupts: we look ourselves */
    wr(CTRL, rd(CTRL) | CTRL_RST);
    timer_sleep_ms(50);                            /* (a real one reads its settings meanwhile) */
    wr(IMC, 0xFFFFFFFF);
    (void)rd(ICR);
    if (pcie) wr(CTRL_EXT, rd(CTRL_EXT) | (1u << 28));     /* "a driver is here": its own firmware keeps off */
    if (pcie) {                                    /* link up, and the speed is what the PHY agrees on, not one forced here */
        wr(CTRL, (rd(CTRL) | CTRL_SLU) & ~(CTRL_ASDE | 1u << 2 | 1u << 11 | 1u << 12 | 1u << 31));
        phy_start();
    } else wr(CTRL, (rd(CTRL) | CTRL_SLU | CTRL_ASDE) & ~(1u << 3) & ~(1u << 31));   /* link up; no reset of the link, no PHY reset */

    /* Its address: the receive address register, or else the EEPROM. */
    uint32_t lo = rd(RAL0), hi = rd(RAH0);
    if (hi & (1u << 31)) {
        for (int i = 0; i < 4; i++) mac[i] = (uint8_t)(lo >> (8 * i));
        mac[4] = (uint8_t)hi; mac[5] = (uint8_t)(hi >> 8);
    } else {
        for (int i = 0; i < 3; i++) { uint16_t w = eeprom((uint8_t)i); mac[2 * i] = (uint8_t)w; mac[2 * i + 1] = (uint8_t)(w >> 8); }
        wr(RAL0, (uint32_t)mac[0] | (uint32_t)mac[1] << 8 | (uint32_t)mac[2] << 16 | (uint32_t)mac[3] << 24);
        wr(RAH0, (uint32_t)mac[4] | (uint32_t)mac[5] << 8 | (1u << 31));
    }
    for (int i = 0; i < 128; i++) wr(MTA + 4 * i, 0);

    rx = pages(NDESC * sizeof *rx);
    tx = pages(NDESC * sizeof *tx);
    rx_buf = pages(NDESC * BUFSZ);
    tx_buf = pages(NDESC * BUFSZ);
    if (!rx || !tx || !rx_buf || !tx_buf) return false;

    for (unsigned i = 0; i < NDESC; i++) rx[i].addr = (uint64_t)(uintptr_t)(rx_buf + i * BUFSZ);
    wr(RDBAL, (uint32_t)(uintptr_t)rx); wr(RDBAH, 0);
    wr(RDLEN, NDESC * sizeof *rx);
    wr(RDH, 0); wr(RDT, NDESC - 1);
    rx_next = 0;
    wr(RCTL, RCTL_EN | RCTL_BAM | RCTL_SECRC);     /* 2 KB buffers (size bits 0) */

    for (unsigned i = 0; i < NDESC; i++) { tx[i].addr = (uint64_t)(uintptr_t)(tx_buf + i * BUFSZ); tx[i].status = DESC_DD; }
    wr(TDBAL, (uint32_t)(uintptr_t)tx); wr(TDBAH, 0);
    wr(TDLEN, NDESC * sizeof *tx);
    wr(TDH, 0); wr(TDT, 0);
    tx_next = 0;
    wr(TIPG, 0x0060200A);                          /* the gaps between frames the manual asks for */
    if (pcie) wr(0x3828, rd(0x3828) | (1u << 22));   /* TXDCTL: thresholds counted in descriptors, as its manual asks */
    wr(TCTL, TCTL_EN | TCTL_PSP | (0x0Fu << 4) | (0x40u << 12));
    present = true;
    return true;
}

bool e1000_present(void) { return present; }
void e1000_mac(uint8_t out[6]) { memcpy(out, mac, 6); }
bool e1000_link_up(void) { return present && (rd(STATUS) & 2); }

bool e1000_send(const void *frame, size_t len) {
    if (!present || len > BUFSZ) return false;
    mutex_lock(&tx_lock);
    struct tx_desc *t = &tx[tx_next];
    for (int i = 0; !(t->status & DESC_DD); i++) {  /* the card still has this one: wait a little */
        if (i > 100) { mutex_unlock(&tx_lock); return false; }
        thread_sleep_ticks(1);
    }
    uint8_t *b = tx_buf + tx_next * BUFSZ;
    memcpy(b, frame, len);
    if (len < 60) { memset(b + len, 0, 60 - len); len = 60; }   /* the shortest Ethernet frame */
    t->length = (uint16_t)len;
    t->cmd = TX_EOP | TX_IFCS | TX_RS;
    t->status = 0;
    tx_next = (tx_next + 1) % NDESC;
    __asm__ volatile ("" ::: "memory");
    wr(TDT, tx_next);
    mutex_unlock(&tx_lock);
    return true;
}

size_t e1000_receive(void *buf, size_t max) {
    if (!present) return 0;
    struct rx_desc *r = &rx[rx_next];
    if (!(r->status & DESC_DD)) return 0;
    size_t n = r->length;
    if (n > max) n = max;
    bool whole = (r->status & 0x02) && !r->errors;     /* end of packet, no errors */
    if (whole) memcpy(buf, rx_buf + rx_next * BUFSZ, n);
    r->status = 0;
    unsigned done = rx_next;
    rx_next = (rx_next + 1) % NDESC;
    wr(RDT, done);                                     /* give the buffer back */
    return whole ? n : 0;
}
