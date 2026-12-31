/* hotkeys.c — (Ed11 V2) using the desktop without a mouse; see hotkeys.h.

   The keyboard drivers show us every key first. Alt+arrows is a mouse to the rest of
   Crimson OS: the pointer moves with the timer while an arrow is held. */
#include "hotkeys.h"
#include "mouse.h"
#include "timer.h"
#include "wm.h"
#include "memmap.h"
#include "console.h"

static volatile bool arrow[4];           /* held: up, down, left, right */
static volatile bool button;             /* Alt+Enter is held */
static volatile uint32_t since;          /* ticks the pointer has been moving */
static bool ticking, windows_alone;
static volatile enum hotkey once;        /* held since it did its work: a PS/2 keyboard repeats keys by itself, and Alt+F4 mustn't */

static void tick(void) {
    int dx = arrow[3] - arrow[2], dy = arrow[1] - arrow[0];
    if (!dx && !dy) { since = 0; return; }
    since++;
    int v = since < 12 ? (since % 3 == 1) : since < 60 ? 1 + (int)(since - 12) / 8 : 8;   /* a tap: a pixel; held: up to 800 a second */
    if (v) mouse_keys(dx * v, dy * v, button ? MOUSE_LEFT : 0);
}

static void let_go(void) {
    for (int i = 0; i < 4; i++) arrow[i] = false;
    if (button) { button = false; mouse_keys(0, 0, 0); }
}

bool hotkey_key(enum hotkey k, bool down, bool alt, bool shift) {
    if (!wm_running()) return false;
    if (k == HK_WINDOWS) {                /* by itself, pressed and let go */
        if (down) windows_alone = true;
        else if (windows_alone && memmap_from_usb()) wm_hotkey(WM_MENU);   /* (in a window on a Mac, Cmd is this key) */
        return true;
    }
    if (down) windows_alone = false;
    if (!alt) { let_go(); once = HK_NONE; }
    bool is_arrow = k >= HK_UP && k <= HK_RIGHT;
    if (!down) {
        if (k == once) once = HK_NONE;
        if (is_arrow) arrow[k - HK_UP] = false;
        if (k == HK_ENTER && button) { button = false; mouse_keys(0, 0, 0); }
        return false;
    }
    if (!alt) return false;
    if (is_arrow || k == HK_ENTER) {
        mouse_register("the keyboard (Alt+arrows, Alt+Enter)");
        if (!ticking) ticking = timer_on_tick(tick);
        if (is_arrow) arrow[k - HK_UP] = true;
        else if (!button) { button = true; mouse_keys(0, 0, MOUSE_LEFT); }
        return true;
    }
    if (k == once) return true;
    if (k == HK_SPACE || k == HK_F4 || k == HK_F9 || k == HK_F10) once = k;
    switch (k) {
        case HK_TAB:   wm_hotkey(shift ? WM_BEFORE : WM_NEXT); return true;
        case HK_SPACE: wm_hotkey(WM_MENU);     return true;
        case HK_F4:    wm_hotkey(WM_CLOSE);    return true;
        case HK_F9:    wm_hotkey(WM_MINIMIZE); return true;
        case HK_F10:   wm_hotkey(WM_MAXIMIZE); return true;
        default:       return false;
    }
}

void cmd_keys(const char *args) {
    (void)args;
    kprint("Without a mouse:\n"
           "  Alt+Tab         the next window (Alt+Shift+Tab: the one before)\n"
           "  Alt+Space       the Crimson OS menu: arrows choose, Enter starts, Esc closes\n");
    if (memmap_from_usb()) kprint("  Windows key     the same menu\n");
    kprint("  Alt+arrows      move the pointer\n"
           "  Alt+Enter       click; hold it and use the arrows to drag\n"
           "  Alt+F4          close the window\n"
           "  Alt+F9, Alt+F10 minimize it, maximize it\n");
}
