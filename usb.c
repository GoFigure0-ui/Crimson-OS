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

   Devices are found once, at boot. Plugging things in later isn't noticed. */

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
#define HUB_PORT_RESET        4
#define HUB_PORT_POWER        8
#define HUB_C_PORT_CONNECTION 16
#define HUB_C_PORT_RESET      20
#define HUB_ST_CONNECTED  0x0001
#define HUB_ST_ENABLED    0x0002
#define HUB_ST_LOW_SPEED  0x0200
#define HUB_ST_HIGH_SPEED 0x0400
#define HUB_CH_RESET      0x0010

static struct usb_hc *hcs[USB_MAX_HCS];
static size_t hc_count = 0;
static struct usb_device devices[USB_MAX_DEVICES];
static size_t device_count = 0;

void usb_register_hc(struct usb_hc *hc) {
    if (hc_count < USB_MAX_HCS) hcs[hc_count++] = hc;
}

size_t usb_hc_count(void) { return hc_count; }
const struct usb_hc *usb_hc_at(size_t i) { return i < hc_count ? hcs[i] : NULL; }
size_t usb_device_count(void) { return device_count; }
const struct usb_device *usb_device_at(size_t i) { return i < device_count ? &devices[i] : NULL; }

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

static void hub_init(struct usb_device *hub);

static void enumerate(struct usb_hc *hc, enum usb_speed speed,
                      const struct usb_device *parent, uint8_t port) {
    if (device_count >= USB_MAX_DEVICES) return;
    struct usb_device *d = &devices[device_count];
    memset(d, 0, sizeof(*d));
    d->hc = hc;
    d->speed = speed;
    d->max_packet0 = 8;          /* every device accepts 8 until we know better */
    d->address = 0;
    d->kind = "device";
    if (parent) {
        if (parent->depth >= USB_MAX_DEPTH) return;
        memcpy(d->path, parent->path, parent->depth);
        d->depth = (uint8_t)(parent->depth + 1);
    } else {
        d->depth = 1;
    }
    d->path[d->depth - 1] = port;

    uint8_t desc[18];
    if (get_descriptor(d, DESC_DEVICE, 0, 0, desc, 8) < 8) return;
    d->max_packet0 = desc[7] ? desc[7] : 8;

    if (hc->next_address > 127) return;
    uint8_t address = hc->next_address++;
    if (usb_control(d, RT_OUT_STD_DEVICE, REQ_SET_ADDRESS, address, 0, 0, NULL) < 0) return;
    timer_sleep_ms(10);          /* the device gets 2 ms to switch; be generous */
    d->address = address;

    if (get_descriptor(d, DESC_DEVICE, 0, 0, desc, 18) < 18) return;
    d->vendor_id    = (uint16_t)(desc[8] | (desc[9] << 8));
    d->product_id   = (uint16_t)(desc[10] | (desc[11] << 8));
    d->device_class = desc[4];
    device_count++;              /* it's real: keep it in the table */
    read_product_name(d, desc[15]);

    /* The configuration descriptor: first its 9-byte header, which holds
       the total length, then all of it. */
    uint8_t cfg[256];
    if (get_descriptor(d, DESC_CONFIG, 0, 0, cfg, 9) < 9) return;
    uint16_t total = (uint16_t)(cfg[2] | (cfg[3] << 8));
    if (total > sizeof(cfg)) total = sizeof(cfg);
    int got = get_descriptor(d, DESC_CONFIG, 0, 0, cfg, total);
    if (got < 9) return;
    if (usb_control(d, RT_OUT_STD_DEVICE, REQ_SET_CONFIGURATION, cfg[5], 0, 0, NULL) < 0) return;

    d->kind = describe(d, cfg, (size_t)got);
    if (d->device_class == 9) hub_init(d);
    else if (!usbkbd_probe(d, cfg, (size_t)got)) usbmouse_probe(d, cfg, (size_t)got);
}

/* ---------- Hubs ---------- */
static uint16_t hub_port_status(struct usb_device *hub, uint8_t port, uint16_t *change) {
    uint8_t st[4] = { 0, 0, 0, 0 };
    if (usb_control(hub, RT_IN_CLASS_OTHER, REQ_GET_STATUS, 0, port, 4, st) < 4) { *change = 0; return 0; }
    *change = (uint16_t)(st[2] | (st[3] << 8));
    return (uint16_t)(st[0] | (st[1] << 8));
}

static void hub_init(struct usb_device *hub) {
    uint8_t hd[16];
    if (usb_control(hub, RT_IN_CLASS_DEV, REQ_GET_DESCRIPTOR, DESC_HUB << 8, 0, 2, hd) < 2) return;
    uint8_t len = hd[0] < sizeof(hd) ? hd[0] : sizeof(hd);
    if (len < 7 || usb_control(hub, RT_IN_CLASS_DEV, REQ_GET_DESCRIPTOR, DESC_HUB << 8, 0, len, hd) < 7) return;
    uint8_t ports = hd[2];
    uint32_t power_ms = (uint32_t)hd[5] * 2;   /* how long ports take to power up */
    hub->hub_ports = ports;
    hub->in_use = true;

    for (uint8_t p = 1; p <= ports; p++)
        usb_control(hub, RT_OUT_CLASS_OTHER, REQ_SET_FEATURE, HUB_PORT_POWER, p, 0, NULL);
    timer_sleep_ms(power_ms + 100);            /* plus time for devices to say hello */

    for (uint8_t p = 1; p <= ports; p++) {
        uint16_t change;
        uint16_t status = hub_port_status(hub, p, &change);
        if (!(status & HUB_ST_CONNECTED)) continue;

        usb_control(hub, RT_OUT_CLASS_OTHER, REQ_SET_FEATURE, HUB_PORT_RESET, p, 0, NULL);
        for (int i = 0; i < 50; i++) {         /* up to 500 ms for the reset to finish */
            timer_sleep_ms(10);
            status = hub_port_status(hub, p, &change);
            if (change & HUB_CH_RESET) break;
        }
        usb_control(hub, RT_OUT_CLASS_OTHER, REQ_CLEAR_FEATURE, HUB_C_PORT_RESET, p, 0, NULL);
        usb_control(hub, RT_OUT_CLASS_OTHER, REQ_CLEAR_FEATURE, HUB_C_PORT_CONNECTION, p, 0, NULL);
        timer_sleep_ms(10);                    /* "reset recovery" */

        status = hub_port_status(hub, p, &change);
        if (!(status & HUB_ST_ENABLED)) continue;
        enum usb_speed speed = (status & HUB_ST_LOW_SPEED)  ? USB_LOW
                             : (status & HUB_ST_HIGH_SPEED) ? USB_HIGH : USB_FULL;
        enumerate(hub->hc, speed, hub, p);
    }
}

/* ---------- Start-up ---------- */
void usb_init(void) {
    ehci_hand_over_to_companions();   /* USB 2.0 ports -> USB 1.1 controllers */
    uhci_init_all();
    for (size_t h = 0; h < hc_count; h++) {
        struct usb_hc *hc = hcs[h];
        for (int p = 0; p < hc->root_ports; p++) {
            enum usb_speed speed;
            if (hc->port_reset(hc, p, &speed)) enumerate(hc, speed, NULL, (uint8_t)(p + 1));
        }
    }
}
