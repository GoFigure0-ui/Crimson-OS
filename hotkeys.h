/* hotkeys.h — (Ed11 V2) using the desktop without a mouse. Everything goes with Alt:
     Alt+Tab            the next window (with Shift: the one before)
     Alt+Space          the Crimson OS menu (from a USB stick the Windows key does it too)
     Alt+F4, F9, F10    close, minimize, maximize the window
     Alt+arrows         move the pointer; it speeds up
     Alt+Enter          click; hold it and use the arrows to drag */
#ifndef HOTKEYS_H
#define HOTKEYS_H

#include <stdbool.h>

enum hotkey { HK_NONE, HK_TAB, HK_SPACE, HK_ENTER, HK_F4, HK_F9, HK_F10, HK_UP, HK_DOWN, HK_LEFT, HK_RIGHT, HK_WINDOWS, HK_OTHER };

/* From the keyboard drivers (also in an interrupt): this key went down, or up. `alt` and
   `shift`: are they held? True if it was a shortcut: then the key goes nowhere else. */
bool hotkey_key(enum hotkey k, bool down, bool alt, bool shift);

/* What the desktop is asked to do (wm.c). */
enum { WM_NEXT = 1, WM_BEFORE, WM_MENU, WM_CLOSE, WM_MINIMIZE, WM_MAXIMIZE };

void cmd_keys(const char *args);         /* the shell's `keys`: lists them */

#endif
