/* isr.h — interrupt dispatch. */
#ifndef ISR_H
#define ISR_H

#include <stdint.h>

/* The CPU state saved by isr_common in interrupts.s, lowest address first. */
struct registers {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;    /* pushed by isr_common */
    uint64_t rdi, rsi, rbp, rbx, rdx, rcx, rax;
    uint64_t int_no, err_code;                        /* pushed by each stub */
    uint64_t rip, cs, rflags, rsp, ss;                /* pushed by the CPU */
};

typedef void (*irq_handler_t)(struct registers *regs);

/* Called by interrupts.s; returns the registers to continue with. */
struct registers *isr_handler(struct registers *r);

void irq_install_handler(uint8_t irq, irq_handler_t handler);

#endif
