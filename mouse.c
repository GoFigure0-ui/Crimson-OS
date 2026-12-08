/* mouse.c — keeps the pointer's position, on the screen's scale (pixels
   in graphics mode, 640x400 "pixels" in text mode). Mouse drivers call in
   from interrupt handlers; the desktop reads it from the timer.

   The scroll wheel scrolls the terminal: each notch becomes three
   Shift+Up or Shift+Down keys, which the console turns into scrolling. */

#include "mouse.h"
#include "gfx.h"
#include "keyboard.h"

static const char *kinds = "";
static volatile int px = -1, py = -1;
static volatile uint8_t btn = 0;
static volatile uint32_t changes = 0, clicks = 0;

static int max_x(void) { return gfx_active() ? (int)gfx_width() - 1 : 639; }
static int max_y(void) { return gfx_active() ? (int)gfx_height() - 1 : 399; }

void mouse_register(const char *kind) {
    if (!kinds[0]) kinds = kind;
    if (px < 0) { px = (max_x() + 1) / 2; py = (max_y() + 1) / 2; }   /* start in the middle */
}

static void update(int x, int y, uint8_t buttons, int wheel) {
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > max_x()) x = max_x();
    if (y > max_y()) y = max_y();
    bool changed = x != px || y != py || buttons != btn;
    if ((buttons & MOUSE_LEFT) && !(btn & MOUSE_LEFT)) clicks++;
    px = x; py = y; btn = buttons;
    if (changed) changes++;
    for (; wheel < 0; wheel++) for (int i = 0; i < 3; i++) kbd_push(KEY_LINE_UP);    /* wheel up */
    for (; wheel > 0; wheel--) for (int i = 0; i < 3; i++) kbd_push(KEY_LINE_DOWN);
}

void mouse_moved(int dx, int dy, uint8_t buttons, int wheel) {
    update(px + dx, py + dy, buttons, wheel);
}

void mouse_moved_to(uint32_t x, uint32_t mx, uint32_t y, uint32_t my, uint8_t buttons, int wheel) {
    if (mx == 0) mx = 1;
    if (my == 0) my = 1;
    if (x > mx) x = mx;
    if (y > my) y = my;
    update((int)((uint64_t)x * (uint32_t)max_x() / mx), (int)((uint64_t)y * (uint32_t)max_y() / my), buttons, wheel);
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
