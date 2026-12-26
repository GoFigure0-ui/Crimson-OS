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

static uint16_t eeprom(uint8_t addr) {
    wr(EERD, (uint32_t)addr << 8 | 1);
    for (int i = 0; i < 100000; i++) {
        uint32_t v = rd(EERD);
        if (v & (1u << 4)) return (uint16_t)(v >> 16);
    }
    return 0;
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
        if (c->vendor_id == 0x8086 && (c->device_id == 0x100E || c->device_id == 0x100F || c->device_id == 0x1004)) { d = c; break; }
    }
    if (!d || pci_bar_is_io(d->bar[0]) || !pci_bar_address(d->bar[0])) return false;
    /* Let it reach memory (bus mastering) and answer at its address. */
    uint32_t cmd = pci_config_read32(d->bus, d->slot, d->func, 0x04);
    pci_config_write32(d->bus, d->slot, d->func, 0x04, cmd | 0x6);
    regs = (volatile uint8_t *)(uintptr_t)pci_bar_address(d->bar[0]);

    wr(IMC, 0xFFFFFFFF);                           /* no interrupts: we look ourselves */
    wr(CTRL, rd(CTRL) | CTRL_RST);
    timer_sleep_ms(20);
    wr(IMC, 0xFFFFFFFF);
    (void)rd(ICR);
    wr(CTRL, (rd(CTRL) | CTRL_SLU | CTRL_ASDE) & ~(1u << 3) & ~(1u << 31));   /* link up; no reset of the link, no PHY reset */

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
