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

/* Codes for the scroll keys. They travel through the same buffer as typed
   characters but are handled inside kbd_getchar, never returned. */
#define KEY_PAGE_UP   ((char)0x11)
#define KEY_PAGE_DOWN ((char)0x12)
#define KEY_LINE_UP   ((char)0x13)
#define KEY_LINE_DOWN ((char)0x14)

/* The Up and Down arrows (without Shift). kbd_getchar does return these:
   the shell uses them to step through command history. */
#define KEY_UP        ((char)0x15)
#define KEY_DOWN      ((char)0x16)

/* Line editing keys, also returned by kbd_getchar. (0x1B is left alone: it's
   Esc.) Tab arrives as an ordinary '\t'. */
#define KEY_LEFT      ((char)0x17)
#define KEY_RIGHT     ((char)0x18)
#define KEY_HOME      ((char)0x19)
#define KEY_END       ((char)0x1A)
#define KEY_DELETE    ((char)0x1C)

#endif
