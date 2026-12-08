/* ps2mouse.h — a mouse on the PS/2 controller's second ("aux") port. */
#ifndef PS2MOUSE_H
#define PS2MOUSE_H

#include <stdbool.h>

/* Call with interrupts still off, after keyboard_init(). False if there's
   no PS/2 mouse. */
bool ps2mouse_init(void);

#endif
