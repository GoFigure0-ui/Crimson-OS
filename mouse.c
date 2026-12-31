/* mouse.c — keeps the pointer's position, on the screen's scale (pixels
   in graphics mode, 640x400 "pixels" in text mode). Mouse drivers call in
   from interrupt handlers; the desktop reads it from the timer.

   The scroll wheel scrolls the terminal: on the desktop, the window under
   the pointer (wm.c); in text mode each notch becomes three Shift+Up or
   Shift+Down keys, which the console turns into scrolling. */

#include <stddef.h>
#include "mouse.h"
#include "gfx.h"
#include "keyboard.h"

static const char *kinds = "";
static volatile int px = -1, py = -1;
static volatile uint8_t btn = 0;
static volatile uint32_t changes = 0, clicks = 0;
static void (*listener)(void) = NULL;

#define EVENTS 64
static struct mouse_event events[EVENTS];
static volatile uint32_t ev_head = 0, ev_tail = 0;

void mouse_set_listener(void (*fn)(void)) { listener = fn; }

bool mouse_next_event(struct mouse_event *e) {
    uint64_t f;
    __asm__ volatile ("pushfq; pop %0; cli" : "=r"(f) :: "memory");
    bool got = ev_head != ev_tail;
    if (got) { *e = events[ev_tail]; ev_tail = (ev_tail + 1) % EVENTS; }
    __asm__ volatile ("push %0; popfq" :: "r"(f) : "memory", "cc");
    return got;
}

static int max_x(void) { return gfx_active() ? (int)gfx_width() - 1 : 639; }
static int max_y(void) { return gfx_active() ? (int)gfx_height() - 1 : 399; }

void mouse_register(const char *kind) {
    static bool real;                       /* (Ed11 V2) a real mouse's name replaces the keyboard's (hotkeys.c) */
    bool keys = kind[0] == 't' && kind[1] == 'h';
    if (!kinds[0] || (!real && !keys)) kinds = kind;
    if (!keys) real = true;
    if (px < 0) { px = (max_x() + 1) / 2; py = (max_y() + 1) / 2; }   /* start in the middle */
}

static void update(int x, int y, uint8_t buttons, int wheel) {
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > max_x()) x = max_x();
    if (y > max_y()) y = max_y();
    bool changed = x != px || y != py || buttons != btn;
    if ((buttons & MOUSE_LEFT) && !(btn & MOUSE_LEFT)) clicks++;
    bool button_change = buttons != btn;
    px = x; py = y; btn = buttons;
    if (changed) changes++;
    if (listener) {                       /* the desktop: queue clicks and wheel turns */
        if (button_change || wheel) {
            uint32_t next = (ev_head + 1) % EVENTS;
            if (next != ev_tail) {
                events[ev_head] = (struct mouse_event){ x, y, buttons, wheel };
                ev_head = next;
            }
        }
        if (changed || wheel) listener();
        return;
    }
    for (; wheel < 0; wheel++) for (int i = 0; i < 3; i++) kbd_push(KEY_LINE_UP);    /* wheel up */
    for (; wheel > 0; wheel--) for (int i = 0; i < 3; i++) kbd_push(KEY_LINE_DOWN);
}

/* (Ed11 V2) The buttons a real mouse holds and those the keyboard holds (hotkeys.c) add up:
   moving one doesn't let go of the other's. */
static uint8_t real_buttons, key_buttons;
void mouse_moved(int dx, int dy, uint8_t buttons, int wheel) {
    real_buttons = buttons;
    update(px + dx, py + dy, real_buttons | key_buttons, wheel);
}
void mouse_keys(int dx, int dy, uint8_t buttons) {
    key_buttons = buttons;
    update(px + dx, py + dy, real_buttons | key_buttons, 0);
}

void mouse_moved_to(uint32_t x, uint32_t mx, uint32_t y, uint32_t my, uint8_t buttons, int wheel) {
    if (mx == 0) mx = 1;
    if (my == 0) my = 1;
    if (x > mx) x = mx;
    if (y > my) y = my;
    update((int)((uint64_t)x * (uint32_t)max_x() / mx), (int)((uint64_t)y * (uint32_t)max_y() / my), buttons | key_buttons, wheel);
    real_buttons = buttons;
}

bool        mouse_present(void) { return kinds[0] != 0; }
const char *mouse_kind(void)    { return kinds; }
uint32_t    mouse_changes(void) { return changes; }
uint32_t    mouse_clicks(void)  { return clicks; }

void mouse_get(int *x, int *y, uint8_t *buttons) {
    *x = px < 0 ? 0 : px;
    *y = py < 0 ? 0 : py;
    *buttons = btn;
}
