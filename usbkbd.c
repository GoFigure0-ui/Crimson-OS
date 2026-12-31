/* usbkbd.c — USB keyboards.

   In boot protocol a keyboard sends an 8-byte report whenever a key goes
   down or up:
     byte 0     modifier keys, one bit each (bit 1 = left Shift, bit 5 = right Shift, ...)
     byte 1     unused
     bytes 2-7  up to six keys currently held, as "usage" codes (4 = A, 5 = B, ...)
   A key is pressed when it appears in a report and wasn't in the one before.

   Unlike PS/2 keyboards, USB keyboards don't repeat a held key on their own,
   so we do: after half a second, the key repeats 30 times a second until
   it's released, like a PC keyboard.

   Reports are collected by usbkbd_poll(), which the timer calls 100 times a
   second. Each key goes into the same buffer as PS/2 keys (kbd_push). */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "usbkbd.h"
#include "usb.h"
#include "keyboard.h"
#include "timer.h"
#include "string.h"
#include "thread.h"
#include "hotkeys.h"
#include "entropy.h"

#define MAX_KEYBOARDS 2
#define REPEAT_DELAY  (TIMER_HZ / 2)    /* 500 ms before a held key repeats */
#define REPEAT_EVERY  (TIMER_HZ / 30)   /* then about 30 times a second */

#define REQ_SET_IDLE     0x0A
#define REQ_SET_PROTOCOL 0x0B
#define RT_OUT_CLASS_IFACE 0x21

#define MOD_SHIFT 0x22                  /* left or right Shift */
#define MOD_CTRL  0x11                  /* left or right Ctrl */

/* Usage codes we treat specially */
#define U_ENTER     0x28
#define U_BACKSPACE 0x2A
#define U_HOME      0x4A
#define U_PAGE_UP   0x4B
#define U_DELETE    0x4C
#define U_END       0x4D
#define U_PAGE_DOWN 0x4E
#define U_RIGHT     0x4F
#define U_LEFT      0x50
#define U_DOWN      0x51
#define U_UP        0x52
#define U_KP_ENTER  0x58

struct keyboard {
    struct usb_device *dev;
    int pipe;
    uint8_t prev[8];        /* the previous report */
    uint8_t held;           /* the key that will repeat, 0 if none */
    uint8_t mods;
    uint32_t repeat_at;     /* tick when it next repeats */
};

static struct keyboard keyboards[MAX_KEYBOARDS];

int usbkbd_mods(void) {                 /* (Ed9 V10) 1 Shift, 2 Ctrl, 4 Alt */
    int m = 0;
    for (int i = 0; i < MAX_KEYBOARDS; i++) {
        if (!keyboards[i].dev) continue;
        if (keyboards[i].mods & MOD_SHIFT) m |= 1;
        if (keyboards[i].mods & MOD_CTRL) m |= 2;
        if (keyboards[i].mods & 0x44) m |= 4;            /* left or right Alt */
    }
    return m;
}
bool usbkbd_ctrl_held(void) {
    for (int i = 0; i < MAX_KEYBOARDS; i++) if (keyboards[i].dev && (keyboards[i].mods & MOD_CTRL)) return true;
    return false;
}
static bool polling = false;

/* Usage codes 0x1E-0x38 (top row and punctuation), US layout */
static const char row_plain[] = "1234567890\n\x1b\b\t -=[]\\\0;'`,./";
static const char row_shift[] = "!@#$%^&*()\n\x1b\b\t _+{}|\0:\"~<>?";
/* Keypad 0x54-0x63 */
static const char keypad[] = "/*-+\n1234567890.";

static char usage_to_char(uint8_t u, bool shift) {
    if (u >= 0x04 && u <= 0x1D) return (char)((shift ? 'A' : 'a') + (u - 0x04));
    if (u >= 0x1E && u <= 0x38) return (shift ? row_shift : row_plain)[u - 0x1E];
    if (u >= 0x54 && u <= 0x63) return keypad[u - 0x54];
    return 0;   /* F-keys and the like: ignored, like the PS/2 driver */
}

static void press(uint8_t usage, uint8_t mods) {
    bool shift = mods & MOD_SHIFT;
    switch (usage) {
        case U_PAGE_UP:   kbd_push(KEY_PAGE_UP);   return;
        case U_PAGE_DOWN: kbd_push(KEY_PAGE_DOWN); return;
        case U_UP:        kbd_push(shift ? KEY_LINE_UP : KEY_UP);     return;
        case U_DOWN:      kbd_push(shift ? KEY_LINE_DOWN : KEY_DOWN); return;
        case U_LEFT:      kbd_push(KEY_LEFT);   return;
        case U_RIGHT:     kbd_push(KEY_RIGHT);  return;
        case U_HOME:      kbd_push(KEY_HOME);   return;
        case U_END:       kbd_push(KEY_END);    return;
        case U_DELETE:    kbd_push(KEY_DELETE); return;
        default: break;
    }
    char c = usage_to_char(usage, shift);
    if ((mods & MOD_CTRL) && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) c = KEY_CTRL(c);
    if (c) kbd_push(c);
}

static bool in_report(const uint8_t *r, uint8_t usage) {
    for (int i = 2; i < 8; i++) if (r[i] == usage) return true;
    return false;
}

/* (Ed11 V2) The shortcuts see each key first. */
#define MOD_ALT  0x44
#define MOD_GUI  0x88                   /* the Windows key, or a Mac's Cmd */
static bool shortcut(uint8_t usage, bool down, uint8_t mods) {
    enum hotkey h = usage == 0x2B ? HK_TAB : usage == 0x2C ? HK_SPACE : usage == U_ENTER || usage == U_KP_ENTER ? HK_ENTER
                  : usage == 0x3D ? HK_F4 : usage == 0x42 ? HK_F9 : usage == 0x43 ? HK_F10
                  : usage == U_UP ? HK_UP : usage == U_DOWN ? HK_DOWN : usage == U_LEFT ? HK_LEFT : usage == U_RIGHT ? HK_RIGHT : HK_OTHER;
    return hotkey_key(h, down, mods & MOD_ALT, mods & MOD_SHIFT);
}

static void handle_report(struct keyboard *k, const uint8_t *r) {
    if (r[2] == 0x01) return;   /* "too many keys at once": ignore this report */
    if ((r[0] ^ k->mods) & MOD_GUI) hotkey_key(HK_WINDOWS, r[0] & MOD_GUI, false, false);
    if ((k->mods & MOD_ALT) && !(r[0] & MOD_ALT)) hotkey_key(HK_NONE, false, false, false);   /* Alt was let go */
    k->mods = r[0];
    for (int i = 2; i < 8; i++)
        if (k->prev[i] >= 0x04 && !in_report(r, k->prev[i])) shortcut(k->prev[i], false, r[0]);
    for (int i = 2; i < 8; i++) {
        uint8_t u = r[i];
        if (u >= 0x04 && !in_report(k->prev, u)) {
            entropy_key(u);
            if (shortcut(u, true, r[0])) { k->held = 0; continue; }
            press(u, r[0]);
            k->held = u;
            k->repeat_at = timer_ticks() + REPEAT_DELAY;
        }
    }
    if (k->held && !in_report(r, k->held)) k->held = 0;   /* released */
    memcpy(k->prev, r, 8);
}

/* Runs 100 times a second, from the timer interrupt. */
static void usbkbd_poll(void) {
    for (size_t i = 0; i < MAX_KEYBOARDS; i++) {
        struct keyboard *k = &keyboards[i];
        if (!k->dev) continue;
        uint8_t report[8];
        if (k->dev->hc->int_poll(k->dev->hc, k->pipe, report)) handle_report(k, report);
        if (k->held && (int32_t)(timer_ticks() - k->repeat_at) >= 0) {
            press(k->held, k->mods);
            k->repeat_at = timer_ticks() + REPEAT_EVERY;
        }
    }
}

bool usbkbd_probe(struct usb_device *dev, const uint8_t *cfg, size_t len) {
    struct keyboard *k = NULL;
    for (int i = 0; i < MAX_KEYBOARDS && !k; i++) if (!keyboards[i].dev) k = &keyboards[i];
    if (!k) return false;

    /* Look for a boot keyboard interface (class 3 = HID, subclass 1 = boot,
       protocol 1 = keyboard) and its interrupt IN endpoint. */
    bool in_keyboard = false;
    uint8_t iface = 0;
    for (size_t i = 0; i + 2 <= len && cfg[i] >= 2; i += cfg[i]) {
        uint8_t type = cfg[i + 1];
        if (type == 4 && i + 9 <= len) {               /* interface */
            in_keyboard = cfg[i + 5] == 3 && cfg[i + 6] == 1 && cfg[i + 7] == 1;
            iface = cfg[i + 2];
        } else if (type == 5 && in_keyboard && i + 7 <= len) {   /* endpoint */
            uint8_t ep = cfg[i + 2], attr = cfg[i + 3];
            if (!(ep & 0x80) || (attr & 0x3) != 3) continue;     /* want IN + interrupt */
            uint16_t max_packet = (uint16_t)(cfg[i + 4] | (cfg[i + 5] << 8));

            /* Boot protocol: the simple fixed 8-byte reports above. Idle 0:
               only send a report when something changes (some keyboards
               refuse this, which is fine). */
            usb_control(dev, RT_OUT_CLASS_IFACE, REQ_SET_PROTOCOL, 0, iface, 0, NULL);
            usb_control(dev, RT_OUT_CLASS_IFACE, REQ_SET_IDLE, 0, iface, 0, NULL);

            int pipe = dev->hc->int_start(dev->hc, dev, ep & 0x0F, max_packet, 8);
            if (pipe < 0) return false;

            memset(k, 0, sizeof(*k));
            k->pipe = pipe;
            __asm__ volatile ("" ::: "memory");
            k->dev = dev;                     /* only now can the poller see it */
            dev->in_use = true;
            if (!polling) polling = timer_on_tick(usbkbd_poll);
            return true;
        }
    }
    return false;
}

size_t usbkbd_count(void) {
    size_t n = 0;
    for (int i = 0; i < MAX_KEYBOARDS; i++) if (keyboards[i].dev) n++;
    return n;
}

/* (Ed11 V2) It was pulled out: whatever was held is let go. */
void usbkbd_remove(const struct usb_device *dev) {
    for (int i = 0; i < MAX_KEYBOARDS; i++) {
        struct keyboard *k = &keyboards[i];
        if (k->dev != dev) continue;
        uint64_t f = irq_save();
        static const uint8_t none[8];
        handle_report(k, none);
        k->dev = NULL;
        irq_restore(f);
        dev->hc->int_stop(dev->hc, k->pipe);
    }
}
