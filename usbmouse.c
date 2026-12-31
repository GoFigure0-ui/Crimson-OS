/* usbmouse.c — USB mice and tablets.

   A USB pointing device sends "reports", but unlike a boot-protocol
   keyboard, their layout isn't fixed: the device describes it in its
   "report descriptor", a little program of items such as
       Usage Page (Buttons), Usage Min 1, Usage Max 3, Report Size 1,
       Report Count 3, Input (Data, Variable, Absolute)
   meaning "the next 3 bits are buttons 1-3". We run through it once and
   note where four things are: the buttons, X, Y and the wheel, and
   whether X and Y are relative (a mouse: "moved by") or absolute (a
   tablet: "is at", out of a maximum). UTM's pointer is a tablet, which is
   why the pointer follows your Mac's mouse without being "captured".

   Reports are collected 100 times a second from the timer, like the
   USB keyboard's. */

#include <stdint.h>
#include <stdbool.h>
#include "usbmouse.h"
#include "mouse.h"
#include "timer.h"
#include "string.h"
#include "thread.h"
#include "entropy.h"

#define MAX_MICE 2
#define REQ_GET_DESCRIPTOR 0x06
#define REQ_SET_IDLE       0x0A
#define REQ_SET_PROTOCOL   0x0B
#define RT_IN_STD_IFACE    0x81
#define RT_OUT_CLASS_IFACE 0x21
#define DESC_HID           0x21
#define DESC_REPORT        0x22

struct field {               /* where a value is in the report, in bits */
    bool     found;
    uint16_t offset, size;
    bool     is_signed, relative;
    int32_t  max;            /* logical maximum (for absolute X/Y) */
};

struct mouse {
    struct usb_device *dev;
    int     pipe;
    int     report_id;       /* -1 if reports don't start with an ID byte */
    struct field buttons;    /* first button bit; size = how many buttons */
    struct field x, y, wheel;
    uint8_t len;             /* bytes per report packet */
};

static struct mouse mice[MAX_MICE];
static bool polling = false;

/* ---------- Reading the report descriptor ---------- */
static uint32_t item_value(const uint8_t *p, int size) {
    uint32_t v = 0;
    for (int i = 0; i < size; i++) v |= (uint32_t)p[i] << (8 * i);
    return v;
}
static int32_t item_signed(const uint8_t *p, int size) {
    uint32_t v = item_value(p, size);
    if (size == 1) return (int8_t)v;
    if (size == 2) return (int16_t)v;
    return (int32_t)v;
}

/* Fills in m's fields; false if there's no X and Y in it. */
static bool parse(struct mouse *m, const uint8_t *d, size_t len) {
    uint16_t usage_page = 0, report_size = 0, report_count = 0;
    int32_t  logical_min = 0, logical_max = 0;
    uint16_t usages[16]; int n_usages = 0;
    uint16_t usage_min = 0, usage_max = 0; bool have_range = false;
    uint16_t bit = 0;                  /* position in the current report */
    int      report_id = -1, chosen_id = -1;

    for (size_t i = 0; i < len; ) {
        uint8_t prefix = d[i];
        if (prefix == 0xFE) {          /* "long item": skip it */
            if (i + 2 >= len) break;
            i += 3 + d[i + 1];
            continue;
        }
        int size = (prefix & 3) == 3 ? 4 : (prefix & 3);
        if (i + 1 + (size_t)size > len) break;
        const uint8_t *v = d + i + 1;
        uint8_t tag = prefix & 0xFC;
        switch (tag) {
            case 0x04: usage_page   = (uint16_t)item_value(v, size); break;
            case 0x14: logical_min  = item_signed(v, size); break;
            case 0x24: logical_max  = item_signed(v, size); break;
            case 0x74: report_size  = (uint16_t)item_value(v, size); break;
            case 0x94: report_count = (uint16_t)item_value(v, size); break;
            case 0x84:                 /* Report ID: a new report starts after its ID byte */
                report_id = (int)item_value(v, size);
                bit = 8;
                break;
            case 0x08:                 /* Usage */
                if (n_usages < 16) usages[n_usages++] = (uint16_t)item_value(v, size);
                break;
            case 0x18: usage_min = (uint16_t)item_value(v, size); have_range = true; break;
            case 0x28: usage_max = (uint16_t)item_value(v, size); break;
            case 0x80: {               /* Input: report_count fields of report_size bits */
                uint32_t flags = item_value(v, size);
                bool constant = flags & 1, variable = flags & 2, relative = flags & 4;
                for (uint16_t k = 0; k < report_count && !constant && variable; k++) {
                    uint16_t usage = k < n_usages ? usages[k]
                                   : have_range ? (uint16_t)(usage_min + k <= usage_max ? usage_min + k : usage_max)
                                   : n_usages ? usages[n_usages - 1] : 0;
                    struct field *f = NULL;
                    if (usage_page == 0x09 && usage >= 1 && usage <= 3) {
                        if (!m->buttons.found) { m->buttons.found = true; m->buttons.offset = (uint16_t)(bit + k * report_size); m->buttons.size = 0; }
                        m->buttons.size++;
                        continue;
                    }
                    if (usage_page == 0x01 && usage == 0x30) f = &m->x;
                    if (usage_page == 0x01 && usage == 0x31) f = &m->y;
                    if (usage_page == 0x01 && usage == 0x38) f = &m->wheel;
                    if (!f || f->found) continue;
                    if (chosen_id == -1) chosen_id = report_id;
                    else if (chosen_id != report_id) continue;   /* only one report kind */
                    f->found = true;
                    f->offset = (uint16_t)(bit + k * report_size);
                    f->size = report_size;
                    f->is_signed = logical_min < 0;
                    f->relative = relative;
                    f->max = logical_max;
                }
                bit = (uint16_t)(bit + report_size * report_count);
                n_usages = 0; have_range = false;
                break;
            }
            case 0x90: case 0xB0: case 0xA0: case 0xC0:   /* Output, Feature, Collection, End */
                n_usages = 0; have_range = false;
                break;
            default: break;
        }
        i += 1 + (size_t)size;
    }
    m->report_id = chosen_id;
    /* (Ed11 V2) A report is at most 64 bytes: a field said to be past that isn't read. */
    if (m->buttons.found && m->buttons.offset + m->buttons.size > 512) m->buttons.size = 0;
    if (m->wheel.found && (m->wheel.size > 32 || m->wheel.offset + m->wheel.size > 512)) m->wheel.found = false;
    return m->x.found && m->y.found && m->x.size <= 32 && m->y.size <= 32 && m->x.offset + m->x.size <= 512 && m->y.offset + m->y.size <= 512;
}

/* ---------- Reading reports ---------- */
static int32_t get(const uint8_t *r, const struct field *f) {
    if (!f->found || f->size == 0) return 0;
    uint32_t v = 0;
    for (uint16_t i = 0; i < f->size; i++) {
        uint16_t b = (uint16_t)(f->offset + i);
        if (r[b / 8] & (1u << (b % 8))) v |= 1u << i;
    }
    if (f->is_signed && f->size < 32 && (v & (1u << (f->size - 1)))) v |= ~0u << f->size;
    return (int32_t)v;
}

static void handle_report(struct mouse *m, const uint8_t *r) {
    if (m->report_id >= 0 && r[0] != m->report_id) return;    /* a report about something else */
    uint8_t buttons = 0;
    for (uint16_t i = 0; i < m->buttons.size && i < 3; i++) {
        uint16_t b = (uint16_t)(m->buttons.offset + i);
        if (r[b / 8] & (1u << (b % 8))) buttons |= (uint8_t)(1 << i);
    }
    int wheel = -get(r, &m->wheel);              /* HID: positive = away from you = up */
    if (m->x.relative) {
        entropy_mouse(get(r, &m->x), get(r, &m->y));
        mouse_moved(get(r, &m->x), get(r, &m->y), buttons, wheel);
    } else {
        int32_t x = get(r, &m->x), y = get(r, &m->y);
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        static int32_t lx, ly;                   /* (in screen-sized steps, as a mouse's) */
        int32_t sx = m->x.max > 0 ? (int32_t)((int64_t)x * 1280 / m->x.max) : 0, sy = m->y.max > 0 ? (int32_t)((int64_t)y * 720 / m->y.max) : 0;
        entropy_mouse(sx - lx, sy - ly);
        lx = sx; ly = sy;
        mouse_moved_to((uint32_t)x, (uint32_t)m->x.max, (uint32_t)y, (uint32_t)m->y.max, buttons, wheel);
    }
}

static void usbmouse_poll(void) {
    for (size_t i = 0; i < MAX_MICE; i++) {
        struct mouse *m = &mice[i];
        if (!m->dev) continue;
        uint8_t report[64];
        memset(report, 0, sizeof report);
        if (m->dev->hc->int_poll(m->dev->hc, m->pipe, report)) handle_report(m, report);
    }
}

/* ---------- Taking the device ---------- */
bool usbmouse_probe(struct usb_device *dev, const uint8_t *cfg, size_t len) {
    struct mouse *slot = NULL;
    for (int i = 0; i < MAX_MICE && !slot; i++) if (!mice[i].dev) slot = &mice[i];
    if (!slot) return false;

    /* Find a HID interface (class 3) that isn't a keyboard, its HID
       descriptor (which says how long the report descriptor is) and its
       interrupt IN endpoint. */
    bool in_hid = false;
    uint8_t iface = 0, protocol = 0;
    uint16_t report_len = 0;
    for (size_t i = 0; i + 2 <= len && cfg[i] >= 2; i += cfg[i]) {
        uint8_t type = cfg[i + 1];
        if (type == 4 && i + 9 <= len) {                         /* interface */
            in_hid = cfg[i + 5] == 3 && !(cfg[i + 6] == 1 && cfg[i + 7] == 1);
            iface = cfg[i + 2];
            protocol = cfg[i + 7];
            report_len = 0;
        } else if (type == DESC_HID && in_hid && i + 9 <= len) {
            if (cfg[i + 6] == DESC_REPORT) report_len = (uint16_t)(cfg[i + 7] | (cfg[i + 8] << 8));
        } else if (type == 5 && in_hid && i + 7 <= len) {        /* endpoint */
            uint8_t ep = cfg[i + 2], attr = cfg[i + 3];
            if (!(ep & 0x80) || (attr & 0x3) != 3) continue;
            uint16_t max_packet = (uint16_t)(cfg[i + 4] | (cfg[i + 5] << 8));

            struct mouse m;
            memset(&m, 0, sizeof m);
            uint8_t desc[512];
            if (report_len > sizeof desc) report_len = sizeof desc;
            int got = report_len ? usb_control(dev, RT_IN_STD_IFACE, REQ_GET_DESCRIPTOR,
                                               DESC_REPORT << 8, iface, report_len, desc) : -1;
            bool parsed = got > 0 && parse(&m, desc, (size_t)got);
            if (parsed) {
                usb_control(dev, RT_OUT_CLASS_IFACE, REQ_SET_PROTOCOL, 1, iface, 0, NULL);  /* report protocol */
            } else if (protocol == 2) {
                /* A boot mouse we couldn't read: use the fixed boot layout,
                   buttons in byte 0, then x and y, signed. */
                usb_control(dev, RT_OUT_CLASS_IFACE, REQ_SET_PROTOCOL, 0, iface, 0, NULL);
                memset(&m, 0, sizeof m);
                m.report_id = -1;
                m.buttons = (struct field){ true, 0, 3, false, false, 0 };
                m.x = (struct field){ true, 8, 8, true, true, 0 };
                m.y = (struct field){ true, 16, 8, true, true, 0 };
            } else {
                continue;              /* some other HID device */
            }
            usb_control(dev, RT_OUT_CLASS_IFACE, REQ_SET_IDLE, 0, iface, 0, NULL);

            int pipe = dev->hc->int_start(dev->hc, dev, ep & 0x0F, max_packet, max_packet);
            if (pipe < 0) return false;
            m.pipe = pipe;
            *slot = m;
            __asm__ volatile ("" ::: "memory");
            slot->dev = dev;           /* only now can the poller see it */
            dev->in_use = true;
            dev->kind = m.x.relative ? "mouse" : "tablet";
            mouse_register(m.x.relative ? (m.wheel.found ? "USB mouse with wheel" : "USB mouse")
                                        : "USB tablet");
            if (!polling) polling = timer_on_tick(usbmouse_poll);
            return true;
        }
    }
    return false;
}

/* (Ed11 V2) It was pulled out: its buttons are let go. */
void usbmouse_remove(const struct usb_device *dev) {
    for (int i = 0; i < MAX_MICE; i++) {
        struct mouse *m = &mice[i];
        if (m->dev != dev) continue;
        uint64_t f = irq_save();
        m->dev = NULL;
        mouse_moved(0, 0, 0, 0);
        irq_restore(f);
        dev->hc->int_stop(dev->hc, m->pipe);
    }
}
