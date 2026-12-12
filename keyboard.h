/* keyboard.h — input: the interrupt-driven PS/2 keyboard, plus typing over
   the serial port. Both feed one buffer that kbd_getchar() reads. */
#ifndef KEYBOARD_H
#define KEYBOARD_H

#include <stdbool.h>

bool keyboard_init(void);      /* false if there's no PS/2 keyboard controller */
bool serial_input_init(void);  /* false if there's no serial port */
char kbd_getchar(void);        /* sleeps until a key is typed, then returns it */

/* For other input drivers (like the USB keyboard): add a key to the buffer.
   Safe to call from an interrupt handler. */
void kbd_push(char c);

/* Special keys travel through the same buffer as typed characters, as
   codes from 0x80 up (no typed character uses those), so they never clash
   with the Ctrl+letter codes 1-26 (Ctrl+A = 1 ... Ctrl+Z = 26).
   Esc arrives as 0x1B, Tab as '\t', Enter as '\n', Backspace as '\b'. */
#define KEY_ESC       ((char)0x1B)
#define KEY_CTRL(c)   ((char)((c) & 0x1F))     /* e.g. KEY_CTRL('s') */

/* Scroll keys: kbd_getchar handles these itself (they scroll the console)
   and never returns them; kbd_getkey does return them. */
#define KEY_PAGE_UP   ((char)0x80)
#define KEY_PAGE_DOWN ((char)0x81)
#define KEY_LINE_UP   ((char)0x82)   /* Shift+Up */
#define KEY_LINE_DOWN ((char)0x83)   /* Shift+Down */

/* Arrows and editing keys, returned by both. */
#define KEY_UP        ((char)0x84)
#define KEY_DOWN      ((char)0x85)
#define KEY_LEFT      ((char)0x86)
#define KEY_RIGHT     ((char)0x87)
#define KEY_HOME      ((char)0x88)
#define KEY_END       ((char)0x89)
#define KEY_DELETE    ((char)0x8A)

/* Not a real key: the window's close box was clicked. The shell exits,
   the editor asks whether to save. */
#define KEY_CLOSE     ((char)0x8B)

/* Not a real key either: the window changed size, so a full-screen
   program should draw itself again. Others ignore it. */
#define KEY_RESIZE    ((char)0x8C)

/* Like kbd_getchar, but returns every key, including the scroll keys
   (for full-screen programs like the editor). */
char kbd_getkey(void);
bool kbd_key_waiting(void);    /* a key is in the buffer (doesn't take it) */

/* (Ed8 V5) Ctrl is being held, on any keyboard (for Ctrl+click). */
bool kbd_ctrl_held(void);
/* (Ed9 V10) The modifier keys held now (either keyboard). */
#define KBD_SHIFT 1
#define KBD_CTRL  2
#define KBD_ALT   4
int kbd_mods(void);

#endif
