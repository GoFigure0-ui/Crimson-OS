/* mouse.h — the mouse pointer's position and buttons, whichever kind of
   mouse moves it: a PS/2 mouse (ps2mouse.c), or a USB mouse or "tablet"
   (usbmouse.c; UTM's pointer is a USB tablet). */
#ifndef MOUSE_H
#define MOUSE_H

#include <stdint.h>
#include <stdbool.h>

#define MOUSE_LEFT   0x01
#define MOUSE_RIGHT  0x02
#define MOUSE_MIDDLE 0x04

/* For the drivers (safe from an interrupt handler). `kind` names the mouse,
   e.g. "PS/2 mouse with wheel". */
void mouse_register(const char *kind);
/* A relative mouse: moved by dx, dy (y grows downwards). */
void mouse_moved(int dx, int dy, uint8_t buttons, int wheel);
/* (Ed11 V2) The keyboard as a mouse (hotkeys.c); its button is its own. */
void mouse_keys(int dx, int dy, uint8_t buttons);
/* An absolute one (a tablet): x out of 0..max_x, y out of 0..max_y. */
void mouse_moved_to(uint32_t x, uint32_t max_x, uint32_t y, uint32_t max_y, uint8_t buttons, int wheel);

/* For everyone else */
bool        mouse_present(void);
const char *mouse_kind(void);      /* "" if none, else e.g. "USB tablet" (several: the first) */
void        mouse_get(int *x, int *y, uint8_t *buttons);
uint32_t    mouse_changes(void);   /* goes up by one each time it moves or a button changes */
uint32_t    mouse_clicks(void);    /* left-button presses since boot */

/* For the desktop: button presses and wheel turns, in order, so quick
   clicks aren't missed. Once a listener is set, the wheel no longer types
   scroll keys; listener() is called (from interrupts) on any change. */
struct mouse_event { int x, y; uint8_t buttons; int wheel; };
void mouse_set_listener(void (*listener)(void));
bool mouse_next_event(struct mouse_event *e);

#endif
