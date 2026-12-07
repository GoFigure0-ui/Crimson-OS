/* isr.h — interrupt dispatch. */
#ifndef ISR_H
#define ISR_H

#include <stdint.h>

/* The CPU state saved by isr_common in interrupts.s, lowest address first. */
struct registers {
    uint32_t gs, fs, es, ds;                          /* pushed by isr_common */
    uint32_t edi, esi, ebp, esp, ebx, edx, ecx, eax;  /* pushed by pusha */
    uint32_t int_no, err_code;                        /* pushed by each stub */
    uint32_t eip, cs, eflags;                         /* pushed by the CPU */
};

typedef void (*irq_handler_t)(struct registers *regs);

void irq_install_handler(uint8_t irq, irq_handler_t handler);

#endif
