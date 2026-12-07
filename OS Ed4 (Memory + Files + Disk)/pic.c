/* pic.c — there are two PICs chained together: the master handles IRQ 0-7
   and the slave handles IRQ 8-15, signaling the master through IRQ 2. */

#include "pic.h"
#include "io.h"

#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1
#define PIC_EOI   0x20

void pic_remap(void) {
    outb(PIC1_CMD, 0x11);  io_wait();  /* start initialization sequence */
    outb(PIC2_CMD, 0x11);  io_wait();
    outb(PIC1_DATA, 0x20); io_wait();  /* master: IRQ 0-7  -> interrupts 32-39 */
    outb(PIC2_DATA, 0x28); io_wait();  /* slave:  IRQ 8-15 -> interrupts 40-47 */
    outb(PIC1_DATA, 0x04); io_wait();  /* tell master a slave is on IRQ 2 */
    outb(PIC2_DATA, 0x02); io_wait();  /* tell slave its cascade identity */
    outb(PIC1_DATA, 0x01); io_wait();  /* 8086 mode */
    outb(PIC2_DATA, 0x01); io_wait();

    /* Mask everything except the cascade line; drivers unmask what they handle. */
    outb(PIC1_DATA, 0xFB);  /* 1111 1011: only IRQ 2 open */
    outb(PIC2_DATA, 0xFF);
}

void pic_unmask(uint8_t irq) {
    uint16_t port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    uint8_t bit = (uint8_t)(1 << (irq % 8));
    outb(port, inb(port) & (uint8_t)~bit);
}

void pic_send_eoi(uint8_t irq) {
    if (irq >= 8) outb(PIC2_CMD, PIC_EOI);  /* slave needs one too */
    outb(PIC1_CMD, PIC_EOI);
}
