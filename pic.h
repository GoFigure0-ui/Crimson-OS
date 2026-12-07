/* pic.h — the 8259 Programmable Interrupt Controller. */
#ifndef PIC_H
#define PIC_H

#include <stdint.h>

void pic_remap(void);            /* IRQ 0-15 -> interrupts 32-47, all masked */
void pic_unmask(uint8_t irq);    /* allow one IRQ through */
void pic_send_eoi(uint8_t irq);  /* "end of interrupt": ready for the next one */

#endif
