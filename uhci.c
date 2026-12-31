/* uhci.c — driver for UHCI USB controllers.

   A UHCI controller runs on its own once started: every millisecond (one
   "frame") it looks up an entry in the frame list, a 4 KiB table in memory,
   and works through whatever transfers that entry points to, reading and
   writing our memory directly. We only describe the work and check on it:

     Transfer Descriptor (TD): one packet to send or receive, with a status
       word the controller updates (Active while pending, then the result).
     Queue Head (QH): a list of TDs to do in order. The controller works on
       the first TD; when it completes, the QH moves on to the next one.

   Our schedule, the same for every frame:

     frame list --> int QH 0 --> int QH 1 --> int QH 2 --> int QH 3 --> control QH
                    (one per interrupt pipe, e.g. a keyboard)            (setup etc.)

   Control transfers (talking to a device: asking for its descriptors,
   giving it an address...) are done one at a time, waiting until they
   finish. Interrupt pipes (a keyboard reporting key presses) have a TD
   that stays queued; the device answers "nothing new" (NAK) until there is
   something, and int_poll() collects the result and queues the TD again.

   Addresses given to the controller are physical; MyOS identity-maps
   memory, so a pointer's value is its physical address. All structures
   come from the page allocator, so they're below 4 GiB as UHCI requires. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "uhci.h"
#include "usb.h"
#include "pci.h"
#include "pmm.h"
#include "io.h"
#include "timer.h"
#include "string.h"
#include "console.h"

/* Registers, as offsets from the I/O base in BAR 4 */
#define REG_CMD     0x00
#define REG_STS     0x02
#define REG_INTR    0x04
#define REG_FRNUM   0x06
#define REG_FRBASE  0x08
#define REG_SOF     0x0C
#define REG_PORT    0x10    /* port 1; port 2 is at 0x12 */

#define CMD_RUN      0x0001
#define CMD_HCRESET  0x0002
#define CMD_GRESET   0x0004
#define CMD_CF       0x0040 /* "configured" flag, for the BIOS's benefit */
#define CMD_MAXP64   0x0080
#define STS_HALTED   0x0020

#define PORT_CONNECTED   0x0001
#define PORT_CONN_CHANGE 0x0002  /* write 1 to clear */
#define PORT_ENABLED     0x0004
#define PORT_EN_CHANGE   0x0008  /* write 1 to clear */
#define PORT_LOW_SPEED   0x0100
#define PORT_RESET       0x0200

/* TD status word */
#define TD_BITSTUFF  (1u << 17)
#define TD_CRC_TIMEOUT (1u << 18)
#define TD_NAK       (1u << 19)
#define TD_BABBLE    (1u << 20)
#define TD_BUFFER    (1u << 21)
#define TD_STALLED   (1u << 22)
#define TD_ACTIVE    (1u << 23)
#define TD_IOC       (1u << 24)
#define TD_LOW_SPEED (1u << 26)
#define TD_3_ERRORS  (3u << 27)  /* retry up to 3 times before giving up */
#define TD_SPD       (1u << 29)  /* stop the queue on a short packet */
#define TD_ERRORS    (TD_BITSTUFF | TD_CRC_TIMEOUT | TD_BABBLE | TD_BUFFER | TD_STALLED)

/* Link pointer bits */
#define LINK_TERMINATE 0x1
#define LINK_QH        0x2
#define LINK_DEPTH     0x4       /* go to the next TD in this queue right away */

#define PID_SETUP 0x2D
#define PID_IN    0x69
#define PID_OUT   0xE1

#define UHCI_MAX   4
#define CTRL_TDS   128           /* all of CTRL_BUF in 8-byte packets, plus setup and status (it was 40: 304 bytes) */
#define CTRL_BUF   1024
#define INT_PIPES  4
#define INT_BUF    64

/* The controller only reads the first 16 bytes; it needs 16-byte alignment. */
struct td {
    volatile uint32_t link, status, token, buffer;
    uint32_t unused[4];
} __attribute__((aligned(16)));

struct qh {
    volatile uint32_t head, element;
    uint32_t unused[2];
} __attribute__((aligned(16)));

struct uhci {
    struct usb_hc hc;
    uint16_t io;
    uint32_t *frame_list;            /* 1024 entries, 4 KiB aligned */
    struct qh *int_qh;               /* [INT_PIPES] */
    struct qh *ctrl_qh;
    struct td *ctrl_td;              /* [CTRL_TDS] */
    struct td *int_td;               /* [INT_PIPES] */
    uint8_t *int_buf;                /* [INT_PIPES][INT_BUF] */
    uint8_t *ctrl_buf;               /* setup packet at +0, data from +64 */
    volatile bool int_used[INT_PIPES];
    uint8_t  int_toggle[INT_PIPES];  /* DATA0/DATA1, alternates every packet */
    uint16_t int_len[INT_PIPES];
    uint32_t int_status[INT_PIPES];  /* status and token to re-queue each pipe's TD with */
    uint32_t int_token[INT_PIPES];
};

static struct uhci ctrls[UHCI_MAX];
static int nctrl = 0;

static uint32_t phys(const volatile void *p) { return (uint32_t)(uintptr_t)p; }
static void barrier(void) { __asm__ volatile ("" ::: "memory"); }

/* Bytes actually transferred, from a TD's status (stored as n-1, 0x7FF = 0). */
static uint32_t td_actual(uint32_t status) { return (status + 1) & 0x7FF; }
static uint32_t td_maxlen(uint32_t token)  { return ((token >> 21) + 1) & 0x7FF; }

/* ---------- Root ports ---------- */
static bool uhci_port_reset(struct usb_hc *hc, int port, enum usb_speed *speed) {
    struct uhci *u = hc->priv;
    uint16_t reg = (uint16_t)(u->io + REG_PORT + port * 2);
    if (!(inw(reg) & PORT_CONNECTED)) return false;

    outw(reg, PORT_RESET);       /* hold reset for 50 ms, as USB requires */
    timer_sleep_ms(50);
    outw(reg, 0);
    timer_sleep_ms(20);

    /* Enable the port. Writing the change bits clears them; writing
       PORT_ENABLED keeps (or turns on) the port. */
    for (int i = 0; i < 10; i++) {
        uint16_t st = inw(reg);
        if (!(st & PORT_CONNECTED)) return false;
        if (st & (PORT_CONN_CHANGE | PORT_EN_CHANGE)) {
            outw(reg, (uint16_t)((st & PORT_ENABLED) | PORT_CONN_CHANGE | PORT_EN_CHANGE));
        } else if (st & PORT_ENABLED) {
            *speed = (st & PORT_LOW_SPEED) ? USB_LOW : USB_FULL;
            return true;
        } else {
            outw(reg, PORT_ENABLED);
        }
        timer_sleep_ms(10);
    }
    return false;
}

/* (Ed11 V2) */
static void uhci_port_off(struct usb_hc *hc, int port) {
    struct uhci *u = hc->priv;
    outw((uint16_t)(u->io + REG_PORT + port * 2), 0);
}
static bool uhci_port_connected(struct usb_hc *hc, int port, bool *enabled, bool *changed) {
    struct uhci *u = hc->priv;
    uint16_t reg = (uint16_t)(u->io + REG_PORT + port * 2), st = inw(reg);
    *changed = st & PORT_CONN_CHANGE;
    *enabled = st & PORT_ENABLED;
    if (*changed) outw(reg, (uint16_t)((st & PORT_ENABLED) | PORT_CONN_CHANGE));      /* (writing it clears it) */
    return st & PORT_CONNECTED;
}

/* ---------- Control transfers ---------- */
static int uhci_control(struct usb_hc *hc, const struct usb_device *dev,
                        const struct usb_setup *setup, void *data) {
    struct uhci *u = hc->priv;
    uint16_t len = setup->length;
    if (len > CTRL_BUF - 64) return -1;
    bool in = setup->type & 0x80;
    uint8_t *setup_buf = u->ctrl_buf, *dbuf = u->ctrl_buf + 64;
    memcpy(setup_buf, setup, sizeof(*setup));
    if (!in && len && data) memcpy(dbuf, data, len);

    uint32_t base = TD_3_ERRORS | TD_ACTIVE | (dev->speed == USB_LOW ? TD_LOW_SPEED : 0);
    uint32_t addr = (uint32_t)dev->address << 8;     /* endpoint 0 */
    uint16_t mps = dev->max_packet0 ? dev->max_packet0 : 8;
    struct td *t = u->ctrl_td;
    int n = 0;

    /* Setup stage: always 8 bytes, always DATA0. */
    t[n].status = base;
    t[n].token  = (7u << 21) | addr | PID_SETUP;
    t[n].buffer = phys(setup_buf);
    n++;

    /* Data stage: one TD per packet, alternating DATA1, DATA0, ... */
    int first_data = n;
    uint32_t toggle = 1;
    for (uint32_t off = 0; off < len; off += mps) {
        if (n >= CTRL_TDS - 1) return -1;
        uint32_t chunk = (len - off < mps) ? (len - off) : mps;
        t[n].status = base | (in ? TD_SPD : 0);
        t[n].token  = ((chunk - 1) << 21) | (toggle << 19) | addr | (in ? PID_IN : PID_OUT);
        t[n].buffer = phys(dbuf + off);
        toggle ^= 1;
        n++;
    }
    int end_data = n;

    /* Status stage: a zero-length packet the other way, always DATA1. */
    t[n].status = base | TD_IOC;
    t[n].token  = (0x7FFu << 21) | (1u << 19) | addr | ((in && len) ? PID_OUT : PID_IN);
    t[n].buffer = 0;
    n++;
    struct td *status_td = &t[n - 1];

    for (int i = 0; i < n; i++)
        t[i].link = (i + 1 < n) ? (phys(&t[i + 1]) | LINK_DEPTH) : LINK_TERMINATE;
    barrier();
    u->ctrl_qh->element = phys(&t[0]);   /* the controller picks it up next frame */

    int result = -1;
    uint32_t start = timer_ticks();
    for (;;) {
        bool failed = false;
        for (int i = 0; i < n; i++) {
            uint32_t st = t[i].status;
            if (!(st & TD_ACTIVE) && (st & TD_ERRORS)) failed = true;
        }
        if (failed) break;

        /* A device may send less than we asked for (a "short packet").
           The controller then stops the queue, and we skip straight to
           the status stage. */
        for (int i = first_data; i < end_data; i++) {
            uint32_t st = t[i].status;
            if (st & TD_ACTIVE) break;
            if (td_actual(st) < td_maxlen(t[i].token)) {
                if (status_td->status & TD_ACTIVE) u->ctrl_qh->element = phys(status_td);
                break;
            }
        }

        if (!(status_td->status & TD_ACTIVE)) {
            if (status_td->status & TD_ERRORS) break;
            uint32_t got = 0;
            for (int i = first_data; i < end_data; i++) {
                if (t[i].status & TD_ACTIVE) break;
                got += td_actual(t[i].status);
            }
            if (in && data && got) memcpy(data, dbuf, got);
            result = (int)got;
            break;
        }
        if (timer_ticks() - start > TIMER_HZ / 2) break;   /* 500 ms: give up */
        __asm__ volatile ("pause");
    }
    u->ctrl_qh->element = LINK_TERMINATE;
    barrier();
    if (result < 0) timer_sleep_ms(10);      /* (Ed11 V2) the controller may be busy with it for one more frame */
    return result;
}

/* ---------- Interrupt pipes ---------- */
static int uhci_int_start(struct usb_hc *hc, const struct usb_device *dev,
                          uint8_t endpoint, uint16_t max_packet, uint16_t length) {
    struct uhci *u = hc->priv;
    int p = 0;
    while (p < INT_PIPES && u->int_used[p]) p++;
    if (p == INT_PIPES) return -1;
    if (length > INT_BUF) length = INT_BUF;
    if (length > max_packet) length = max_packet;   /* one packet per poll */
    if (length == 0) return -1;

    u->int_status[p] = TD_3_ERRORS | TD_ACTIVE | (dev->speed == USB_LOW ? TD_LOW_SPEED : 0);
    u->int_token[p]  = ((uint32_t)(length - 1) << 21) | ((uint32_t)(endpoint & 0xF) << 15)
                     | ((uint32_t)dev->address << 8) | PID_IN;
    u->int_toggle[p] = 0;
    u->int_len[p] = length;

    struct td *t = &u->int_td[p];
    t->link   = LINK_TERMINATE;
    t->buffer = phys(u->int_buf + p * INT_BUF);
    t->token  = u->int_token[p];
    t->status = u->int_status[p];
    barrier();
    u->int_qh[p].element = phys(t);
    u->int_used[p] = true;
    return p;
}

/* (Ed11 V2) Nobody polls it any more; the controller may be busy with it for one more frame. */
static void uhci_int_stop(struct usb_hc *hc, int p) {
    struct uhci *u = hc->priv;
    if (p < 0 || p >= INT_PIPES || !u->int_used[p]) return;
    u->int_qh[p].element = LINK_TERMINATE;
    u->int_td[p].status = 0;
    timer_sleep_ms(10);
    u->int_used[p] = false;
}

static bool uhci_int_poll(struct usb_hc *hc, int p, void *buf) {
    struct uhci *u = hc->priv;
    if (p < 0 || p >= INT_PIPES || !u->int_used[p]) return false;
    struct td *t = &u->int_td[p];
    uint32_t st = t->status;
    if (st & TD_ACTIVE) return false;        /* nothing new yet */

    bool ok = !(st & TD_ERRORS);
    if (ok) {
        memcpy(buf, u->int_buf + p * INT_BUF, u->int_len[p]);
        u->int_toggle[p] ^= 1;
    }
    /* Queue the TD again for the next packet. */
    t->token  = u->int_token[p] | ((uint32_t)u->int_toggle[p] << 19);
    t->status = u->int_status[p];
    barrier();
    u->int_qh[p].element = phys(t);
    return ok;
}

/* ---------- Setup ---------- */
static bool wait_cmd_clear(uint16_t io, uint16_t bit, uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
        if (!(inw((uint16_t)(io + REG_CMD)) & bit)) return true;
        timer_sleep_ms(1);
    }
    return false;
}

static bool start_controller(const struct pci_device *d) {
    uint32_t bar = d->bar[4];
    if (!pci_bar_is_io(bar) || pci_bar_address(bar) == 0) return false;
    uint16_t io = (uint16_t)pci_bar_address(bar);

    /* Let it respond to I/O ports and read/write memory by itself ("bus
       master"). The top half of this register is status: writing 0s there
       changes nothing. */
    uint32_t cmd = pci_config_read32(d->bus, d->slot, d->func, 0x04);
    pci_config_write32(d->bus, d->slot, d->func, 0x04, (cmd & 0xFFFF) | 0x0005);
    /* Take it away from the BIOS: turn off its keyboard emulation and SMIs. */
    uint32_t leg = pci_config_read32(d->bus, d->slot, d->func, 0xC0);
    pci_config_write32(d->bus, d->slot, d->func, 0xC0, (leg & 0xFFFF0000) | 0x8F00);

    /* Three pages: the frame list, the control transfers' TDs, and everything else. */
    uint32_t mem = pmm_alloc_pages(3);
    if (!mem) return false;
    uint8_t *page2 = (uint8_t *)(uintptr_t)(mem + PAGE_SIZE);
    memset(page2, 0, 2 * PAGE_SIZE);

    struct uhci *u = &ctrls[nctrl];
    memset(u, 0, sizeof(*u));
    u->io         = io;
    u->frame_list = (uint32_t *)(uintptr_t)mem;
    u->int_qh     = (struct qh *)(page2 + 0);        /* 4 x 16 bytes */
    u->ctrl_qh    = (struct qh *)(page2 + 64);
    u->ctrl_td    = (struct td *)(page2 + PAGE_SIZE); /* 128 x 32 bytes: all of the third */
    u->int_td     = (struct td *)(page2 + 1408);     /* 4 x 32 bytes */
    u->int_buf    = page2 + 1536;                    /* 4 x 64 bytes */
    u->ctrl_buf   = page2 + 2048;                    /* 1 KiB */

    /* The schedule (see the top of the file). */
    for (int i = 0; i < INT_PIPES; i++) {
        u->int_qh[i].element = LINK_TERMINATE;
        u->int_qh[i].head = (i + 1 < INT_PIPES) ? (phys(&u->int_qh[i + 1]) | LINK_QH)
                                                : (phys(u->ctrl_qh) | LINK_QH);
    }
    u->ctrl_qh->head = LINK_TERMINATE;
    u->ctrl_qh->element = LINK_TERMINATE;
    for (int i = 0; i < 1024; i++) u->frame_list[i] = phys(&u->int_qh[0]) | LINK_QH;

    /* Stop, then a global reset (which also resets the devices), then a
       controller reset. */
    outw((uint16_t)(io + REG_CMD), 0);
    for (int i = 0; i < 10 && !(inw((uint16_t)(io + REG_STS)) & STS_HALTED); i++) timer_sleep_ms(1);
    outw((uint16_t)(io + REG_CMD), CMD_GRESET);
    timer_sleep_ms(20);
    outw((uint16_t)(io + REG_CMD), 0);
    outw((uint16_t)(io + REG_CMD), CMD_HCRESET);
    if (!wait_cmd_clear(io, CMD_HCRESET, 50)) return false;

    outw((uint16_t)(io + REG_INTR), 0);              /* no interrupts: we poll */
    outw((uint16_t)(io + REG_FRNUM), 0);
    outl((uint16_t)(io + REG_FRBASE), phys(u->frame_list));
    outb((uint16_t)(io + REG_SOF), 0x40);            /* standard 1 ms frames */
    outw((uint16_t)(io + REG_STS), 0xFFFF);          /* clear any old status */
    outw((uint16_t)(io + REG_CMD), CMD_RUN | CMD_CF | CMD_MAXP64);
    timer_sleep_ms(2);
    if (inw((uint16_t)(io + REG_STS)) & STS_HALTED) return false;

    u->hc.name         = "UHCI";
    u->hc.io_base      = io;
    u->hc.root_ports   = 2;
    u->hc.priv         = u;
    u->hc.port_reset   = uhci_port_reset;
    u->hc.port_connected = uhci_port_connected;
    u->hc.port_off     = uhci_port_off;
    u->hc.int_stop     = uhci_int_stop;
    u->hc.control      = uhci_control;
    u->hc.int_start    = uhci_int_start;
    u->hc.int_poll     = uhci_int_poll;
    nctrl++;
    usb_register_hc(&u->hc);
    return true;
}

/* (Ed11 V2) Before anything else touches USB, or the keyboard ports: the BIOS lets go of every UHCI
   controller. Until then it plays a PS/2 keyboard and mouse with the USB ones, behind our back
   (from "SMIs"), and it can freeze the whole PC if the EHCI controller is taken from it first. */
void uhci_take_from_bios(void) {
    for (size_t i = 0; i < pci_device_count(); i++) {
        const struct pci_device *d = pci_device_at(i);
        if (d->class_code != 0x0C || d->subclass != 0x03 || d->prog_if != 0x00) continue;
        uint32_t leg = pci_config_read32(d->bus, d->slot, d->func, 0xC0);
        pci_config_write32(d->bus, d->slot, d->func, 0xC0, (leg & 0xFFFF0000) | 0x8F00);   /* no emulation, no SMIs */
        if (!pci_bar_is_io(d->bar[4]) || pci_bar_address(d->bar[4]) == 0) continue;
        uint16_t io = (uint16_t)pci_bar_address(d->bar[4]);
        uint32_t cmd = pci_config_read32(d->bus, d->slot, d->func, 0x04);
        pci_config_write32(d->bus, d->slot, d->func, 0x04, (cmd & 0xFFFF) | 0x0001);
        outw((uint16_t)(io + REG_INTR), 0);
        outw((uint16_t)(io + REG_CMD), 0);                                                 /* stopped */
        for (int k = 0; k < 10 && !(inw((uint16_t)(io + REG_STS)) & STS_HALTED); k++) timer_sleep_ms(1);
        outw((uint16_t)(io + REG_CMD), CMD_HCRESET);
        wait_cmd_clear(io, CMD_HCRESET, 50);
        cmd = pci_config_read32(d->bus, d->slot, d->func, 0x04);
        pci_config_write32(d->bus, d->slot, d->func, 0x04, cmd & 0xFFFF & ~4u);            /* and out of memory until we start it */
    }
}

int uhci_init_all(void) {
    int started = 0;
    for (size_t i = 0; i < pci_device_count() && nctrl < UHCI_MAX; i++) {
        const struct pci_device *d = pci_device_at(i);
        if (d->class_code != 0x0C || d->subclass != 0x03 || d->prog_if != 0x00) continue;
        if (start_controller(d)) started++;
        else {
            console_set_color(0x0E);
            kprint("USB: a UHCI controller didn't start.\n");
            console_set_color(0x0F);
        }
    }
    return started;
}
