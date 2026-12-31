/* usb.c — the USB core: setting up ("enumerating") every device it finds.

   A freshly plugged-in device answers at address 0 and only through its
   endpoint 0 (the control endpoint). For each device, one at a time:
     1. reset its port, which also tells us its speed,
     2. read the first 8 bytes of its device descriptor to learn the largest
        packet endpoint 0 takes,
     3. give it its own address (SET_ADDRESS),
     4. read its full device descriptor (maker, product, class),
     5. read its configuration descriptor, which lists its interfaces (the
        functions it offers, like "boot keyboard") and their endpoints,
     6. switch it on with SET_CONFIGURATION,
     7. if it's a hub, power up its ports and do all of this again for
        each device plugged into it; otherwise offer it to the drivers.

   (Ed11 V2) Devices are found at boot, and after that a thread looks twice a
   second whether something was plugged in or pulled out. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "usb.h"
#include "uhci.h"
#include "ehci.h"
#include "usbkbd.h"
#include "usbmouse.h"
#include "timer.h"
#include "string.h"
#include "console.h"
#include "thread.h"
#include "ui.h"

/* Standard requests and descriptor types */
#define REQ_GET_STATUS        0x00
#define REQ_CLEAR_FEATURE     0x01
#define REQ_SET_FEATURE       0x03
#define REQ_SET_ADDRESS       0x05
#define REQ_GET_DESCRIPTOR    0x06
#define REQ_SET_CONFIGURATION 0x09

#define DESC_DEVICE    1
#define DESC_CONFIG    2
#define DESC_STRING    3
#define DESC_INTERFACE 4
#define DESC_HUB       0x29

/* Request types: direction | kind | recipient */
#define RT_IN_STD_DEVICE  0x80
#define RT_OUT_STD_DEVICE 0x00
#define RT_IN_CLASS_DEV   0xA0   /* hub: get hub descriptor */
#define RT_IN_CLASS_OTHER 0xA3   /* hub: get port status */
#define RT_OUT_CLASS_OTHER 0x23  /* hub: set/clear port feature */

/* Hub port features and status bits */
#define HUB_PORT_ENABLE       1
#define HUB_PORT_RESET        4
#define HUB_PORT_POWER        8
#define HUB_C_PORT_CONNECTION 16
#define HUB_C_PORT_RESET      20
#define HUB_ST_CONNECTED  0x0001
#define HUB_ST_ENABLED    0x0002
#define HUB_ST_LOW_SPEED  0x0200
#define HUB_ST_HIGH_SPEED 0x0400
#define HUB_CH_RESET      0x0010
#define HUB_CH_CONNECTION 0x0001

static struct usb_hc *hcs[USB_MAX_HCS];
static size_t hc_count = 0;
static struct usb_device devices[USB_MAX_DEVICES];

void usb_register_hc(struct usb_hc *hc) {
    if (hc_count < USB_MAX_HCS) hcs[hc_count++] = hc;
}

size_t usb_hc_count(void) { return hc_count; }
const struct usb_hc *usb_hc_at(size_t i) { return i < hc_count ? hcs[i] : NULL; }
const struct usb_device *usb_device_at(size_t i) { return i < USB_MAX_DEVICES && devices[i].here ? &devices[i] : NULL; }

int usb_control(const struct usb_device *dev, uint8_t type, uint8_t request,
                uint16_t value, uint16_t index, uint16_t length, void *data) {
    struct usb_setup s = { type, request, value, index, length };
    return dev->hc->control(dev->hc, dev, &s, data);
}

static int get_descriptor(const struct usb_device *dev, uint8_t type, uint8_t index,
                          uint16_t language, void *buf, uint16_t length) {
    return usb_control(dev, RT_IN_STD_DEVICE, REQ_GET_DESCRIPTOR,
                       (uint16_t)((type << 8) | index), language, length, buf);
}

/* Devices name themselves in UTF-16; we keep the plain ASCII part. */
static void read_product_name(struct usb_device *d, uint8_t index) {
    const char *none = "(no name)";
    memcpy(d->product, none, strlen(none) + 1);
    if (index == 0) return;
    uint8_t buf[82];
    if (get_descriptor(d, DESC_STRING, index, 0x0409, buf, 2) < 2) return;  /* 0x0409 = US English */
    uint8_t len = buf[0];
    if (len > sizeof(buf)) len = sizeof(buf);
    int got = get_descriptor(d, DESC_STRING, index, 0x0409, buf, len);
    if (got < 4) return;
    size_t n = 0;
    for (int i = 2; i + 1 < got && n < sizeof(d->product) - 1; i += 2)
        d->product[n++] = (buf[i + 1] == 0 && buf[i] >= ' ' && buf[i] <= '~') ? (char)buf[i] : '?';
    d->product[n] = '\0';
}

/* A short label for the 'usb' command, from the classes in the descriptors. */
static const char *describe(const struct usb_device *d, const uint8_t *cfg, size_t len) {
    if (d->device_class == 9) return "hub";
    for (size_t i = 0; i + 9 <= len && cfg[i] >= 2; i += cfg[i]) {
        if (cfg[i + 1] != DESC_INTERFACE) continue;
        uint8_t cls = cfg[i + 5], sub = cfg[i + 6], proto = cfg[i + 7];
        if (cls == 3 && sub == 1 && proto == 1) return "keyboard";
        if (cls == 3 && sub == 1 && proto == 2) return "mouse";
        if (cls == 3) return "HID device";
        if (cls == 8) return "storage";
        if (cls == 9) return "hub";
        if (cls == 1) return "audio";
        if (cls == 2 || cls == 10) return "communication";
        if (cls == 0xE0) return "wireless";
    }
    return "device";
}

static bool hub_init(struct usb_device *hub);

/* False if it didn't come up: the caller then switches its port off, or it would go on
   answering at address 0, where the next device is spoken to as well. */
static bool enumerate(struct usb_hc *hc, enum usb_speed speed,
                      const struct usb_device *parent, uint8_t port) {
    struct usb_device *d = NULL;
    for (int i = 0; i < USB_MAX_DEVICES && !d; i++) if (!devices[i].here) d = &devices[i];
    if (!d) return false;
    memset(d, 0, sizeof(*d));
    d->hc = hc;
    d->speed = speed;
    d->max_packet0 = 8;          /* every device accepts 8 until we know better */
    d->address = 0;
    d->kind = "device";
    if (parent) {
        if (parent->depth >= USB_MAX_DEPTH) return false;
        memcpy(d->path, parent->path, parent->depth);
        d->depth = (uint8_t)(parent->depth + 1);
    } else {
        d->depth = 1;
    }
    d->path[d->depth - 1] = port;

    uint8_t desc[18];
    if (get_descriptor(d, DESC_DEVICE, 0, 0, desc, 8) < 8) return false;
    d->max_packet0 = desc[7] ? desc[7] : 8;

    uint8_t address = 1;         /* the first one that's free on this controller */
    for (int i = 0; i < USB_MAX_DEVICES; i++)
        if (devices[i].here && devices[i].hc == hc && devices[i].address == address) { address++; i = -1; }
    if (usb_control(d, RT_OUT_STD_DEVICE, REQ_SET_ADDRESS, address, 0, 0, NULL) < 0) return false;
    timer_sleep_ms(20);          /* the device gets 2 ms to switch; be generous (a tick may be nearly over) */
    d->address = address;

    if (get_descriptor(d, DESC_DEVICE, 0, 0, desc, 18) < 18) return false;
    d->vendor_id    = (uint16_t)(desc[8] | (desc[9] << 8));
    d->product_id   = (uint16_t)(desc[10] | (desc[11] << 8));
    d->device_class = desc[4];
    read_product_name(d, desc[15]);
    d->kind = "device";

    /* The configuration descriptor: first its 9-byte header, which holds
       the total length, then all of it. */
    uint8_t cfg[256];
    if (get_descriptor(d, DESC_CONFIG, 0, 0, cfg, 9) < 9) return false;
    uint16_t total = (uint16_t)(cfg[2] | (cfg[3] << 8));
    if (total > sizeof(cfg)) total = sizeof(cfg);
    int got = get_descriptor(d, DESC_CONFIG, 0, 0, cfg, total);
    if (got < 9) return false;
    if (usb_control(d, RT_OUT_STD_DEVICE, REQ_SET_CONFIGURATION, cfg[5], 0, 0, NULL) < 0) return false;
    d->here = true;              /* it works: keep it in the table */

    d->kind = describe(d, cfg, (size_t)got);
    for (int i = 0; i + 9 <= got && cfg[i] >= 2; i += cfg[i])
        if (cfg[i + 1] == DESC_INTERFACE && d->nparts < 4) memcpy(d->parts[d->nparts++], &cfg[i + 5], 3);
    if (d->device_class == 9) {
        if (!hub_init(d)) { d->here = false; return false; }
    } else {
        /* (Ed11 V2) Both: a keyboard with a mouse plugged into it, or a receiver for
           a wireless pair, is one device that's a keyboard and a mouse. */
        bool keyboard = usbkbd_probe(d, cfg, (size_t)got), mouse = usbmouse_probe(d, cfg, (size_t)got);
        if (keyboard && mouse) d->kind = "keyboard + mouse";
    }
    return true;
}

/* (Ed11 V2) A device was pulled out: it goes, with everything plugged into it. */
static void forget(struct usb_hc *hc, const uint8_t *path, int depth) {
    for (int i = 0; i < USB_MAX_DEVICES; i++) {
        struct usb_device *d = &devices[i];
        if (!d->here || d->hc != hc || d->depth < depth || memcmp(d->path, path, (size_t)depth) != 0) continue;
        usbkbd_remove(d);
        usbmouse_remove(d);
        d->here = false;
    }
}
static bool known(const struct usb_hc *hc, const uint8_t *path, int depth) {
    for (int i = 0; i < USB_MAX_DEVICES; i++)
        if (devices[i].here && devices[i].hc == hc && devices[i].depth == depth && memcmp(devices[i].path, path, (size_t)depth) == 0) return true;
    return false;
}

/* ---------- Hubs ---------- */
static bool hub_answered;                      /* the last hub_port_status() got an answer */
static uint16_t hub_port_status(struct usb_device *hub, uint8_t port, uint16_t *change) {
    uint8_t st[4] = { 0, 0, 0, 0 };
    hub_answered = usb_control(hub, RT_IN_CLASS_OTHER, REQ_GET_STATUS, 0, port, 4, st) >= 4;
    if (!hub_answered) { *change = 0; return 0; }
    *change = (uint16_t)(st[2] | (st[3] << 8));
    return (uint16_t)(st[0] | (st[1] << 8));
}

/* (Ed11 V2) At the start, USB gets 15 seconds; what's left is found later (usb_watch). */
static bool starting;
static uint32_t started_at;
static bool out_of_time(void) { return starting && timer_ticks() - started_at > 15 * TIMER_HZ; }

/* Something is plugged into hub port p: reset it, and find out what. */
static void hub_port_up(struct usb_device *hub, uint8_t p) {
    uint16_t change, status;
    usb_control(hub, RT_OUT_CLASS_OTHER, REQ_SET_FEATURE, HUB_PORT_RESET, p, 0, NULL);
    for (int i = 0; i < 50; i++) {             /* up to 500 ms for the reset to finish */
        timer_sleep_ms(10);
        hub_port_status(hub, p, &change);
        if ((change & HUB_CH_RESET) || !hub_answered) break;
    }
    usb_control(hub, RT_OUT_CLASS_OTHER, REQ_CLEAR_FEATURE, HUB_C_PORT_RESET, p, 0, NULL);
    usb_control(hub, RT_OUT_CLASS_OTHER, REQ_CLEAR_FEATURE, HUB_C_PORT_CONNECTION, p, 0, NULL);
    timer_sleep_ms(20);                        /* "reset recovery" */

    status = hub_port_status(hub, p, &change);
    if (!(status & HUB_ST_ENABLED)) return;
    enum usb_speed speed = (status & HUB_ST_LOW_SPEED)  ? USB_LOW
                         : (status & HUB_ST_HIGH_SPEED) ? USB_HIGH : USB_FULL;
    if (!enumerate(hub->hc, speed, hub, p)) usb_control(hub, RT_OUT_CLASS_OTHER, REQ_CLEAR_FEATURE, HUB_PORT_ENABLE, p, 0, NULL);
}

static bool hub_init(struct usb_device *hub) {
    uint8_t hd[16];
    if (usb_control(hub, RT_IN_CLASS_DEV, REQ_GET_DESCRIPTOR, DESC_HUB << 8, 0, 2, hd) < 2) return false;
    uint8_t len = hd[0] < sizeof(hd) ? hd[0] : sizeof(hd);
    if (len < 7 || usb_control(hub, RT_IN_CLASS_DEV, REQ_GET_DESCRIPTOR, DESC_HUB << 8, 0, len, hd) < 7) return false;
    uint8_t ports = hd[2] < USB_HUB_PORTS ? hd[2] : USB_HUB_PORTS;
    uint32_t power_ms = (uint32_t)hd[5] * 2;   /* how long ports take to power up */

    for (uint8_t p = 1; p <= ports; p++)
        if (usb_control(hub, RT_OUT_CLASS_OTHER, REQ_SET_FEATURE, HUB_PORT_POWER, p, 0, NULL) < 0 && out_of_time()) return false;
    timer_sleep_ms(power_ms + 100);            /* plus time for devices to say hello */

    for (uint8_t p = 1; p <= ports; p++) {
        uint16_t change, status = hub_port_status(hub, p, &change);
        if (!hub_answered) return false;                 /* (Ed11 V2) it has stopped: no use asking for the others */
        if (out_of_time()) break;
        if (status & HUB_ST_CONNECTED) { hub->tries[p - 1] = 1; hub_port_up(hub, p); }
    }
    hub->hub_ports = ports;
    hub->in_use = true;
    return true;
}

/* ---------- Plugging in and pulling out (Ed11 V2) ----------
   One look at a port: what's there, compared with what we know. A device that doesn't
   come up is tried three times; after that, only when it's plugged in again. */
#define TRIES 3
static bool port_news(struct usb_hc *hc, const uint8_t *path, int depth, bool connected, bool enabled, bool changed, uint8_t *tries) {
    bool have = known(hc, path, depth);
    if (have && !enabled) changed = true;      /* (switched off by an error on the wire: start again with it) */
    if (have && (changed || !connected)) { forget(hc, path, depth); have = false; }
    if (changed || !connected) *tries = 0;
    if (!connected || have || *tries >= TRIES) return false;
    ++*tries;
    return true;                               /* new: the caller brings it up */
}

static void watch_hub(struct usb_device *hub) {
    uint8_t path[USB_MAX_DEPTH];
    if (hub->depth >= USB_MAX_DEPTH) return;
    memcpy(path, hub->path, hub->depth);
    for (uint8_t p = 1; p <= hub->hub_ports && hub->here; p++) {
        uint16_t change, status = hub_port_status(hub, p, &change);
        if (!hub_answered) return;             /* (it's being pulled out: its own port will tell) */
        path[hub->depth] = p;
        if (change & HUB_CH_CONNECTION) usb_control(hub, RT_OUT_CLASS_OTHER, REQ_CLEAR_FEATURE, HUB_C_PORT_CONNECTION, p, 0, NULL);
        if (!port_news(hub->hc, path, hub->depth + 1, status & HUB_ST_CONNECTED, status & HUB_ST_ENABLED, change & HUB_CH_CONNECTION, &hub->tries[p - 1])) continue;
        timer_sleep_ms(150);                   /* until the plug sits still */
        hub_port_up(hub, p);
    }
}

static void watch_thread(void *arg) {
    (void)arg;
    thread_protect();
    for (int round = 0; ; round++) {
        timer_sleep_ms(500);
        ehci_hand_over_again();
        for (size_t h = 0; h < hc_count; h++) {
            struct usb_hc *hc = hcs[h];
            for (int p = 0; p < hc->root_ports; p++) {
                uint8_t path = (uint8_t)(p + 1);
                bool changed, enabled, connected = hc->port_connected(hc, p, &enabled, &changed);
                if (!port_news(hc, &path, 1, connected, enabled, changed, &hc->tries[p])) continue;
                timer_sleep_ms(150);
                enum usb_speed speed;
                if (hc->port_reset(hc, p, &speed) && !enumerate(hc, speed, NULL, path)) hc->port_off(hc, p);
            }
        }
        if (round % 2 == 0)                    /* hubs have to be asked port by port: once a second */
            for (int i = 0; i < USB_MAX_DEVICES; i++) if (devices[i].here && devices[i].hub_ports) watch_hub(&devices[i]);
    }
}

void usb_watch(void) {
    if (hc_count) thread_create("usb", watch_thread, NULL);
}

/* ---------- Start-up ---------- */
/* The order matters: first the USB 1.1 controllers, then the USB 2.0 one (see uhci.c). */
void usb_take_from_bios(void) {
    uhci_take_from_bios();
    ehci_hand_over_to_companions();   /* USB 2.0 ports -> USB 1.1 controllers */
}

/* On the boot screen: "USB 3.2" is controller 3, port 2. */
static void show_port(size_t h, int p) {
    static char text[2][8];
    static int k;
    char *t = text[k ^= 1];
    memcpy(t, "USB 0.0", 8);
    t[4] = (char)('1' + h % 9); t[6] = (char)('1' + p % 9);
    ui_boot_step(t);
}

void usb_init(void) {
    started_at = timer_ticks();
    starting = true;
    uhci_init_all();
    for (size_t h = 0; h < hc_count; h++) {
        struct usb_hc *hc = hcs[h];
        for (int p = 0; p < hc->root_ports; p++) {
            if (out_of_time()) continue;
            show_port(h, p);
            enum usb_speed speed;
            hc->tries[p] = 1;
            if (hc->port_reset(hc, p, &speed) && !enumerate(hc, speed, NULL, (uint8_t)(p + 1))) hc->port_off(hc, p);
        }
    }
    starting = false;
}
