/* keyboard.h — interrupt-driven PS/2 keyboard. */
#ifndef KEYBOARD_H
#define KEYBOARD_H

void keyboard_init(void);
char kbd_getchar(void);  /* sleeps until a key is typed, then returns it */

#endif
