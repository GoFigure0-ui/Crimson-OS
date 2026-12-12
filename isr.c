/* isr.c — every interrupt lands in isr_handler(). Exceptions print a
   crash report and halt; hardware IRQs go to whichever driver registered. */

#include "hardening.h"
#include "isr.h"
#include "pic.h"
#include "console.h"
#include "thread.h"
#include "process.h"
#include "idt.h"

static irq_handler_t irq_handlers[16];

static const char *exception_names[32] = {
    "Divide by zero", "Debug", "Non-maskable interrupt", "Breakpoint",
    "Overflow", "Bound range exceeded", "Invalid opcode", "Device not available",
    "Double fault", "Coprocessor segment overrun", "Invalid TSS", "Segment not present",
    "Stack-segment fault", "General protection fault", "Page fault", "Reserved",
    "x87 floating-point error", "Alignment check", "Machine check", "SIMD floating-point error",
    "Virtualization exception", "Control protection exception", "Reserved", "Reserved",
    "Reserved", "Reserved", "Reserved", "Reserved",
    "Hypervisor injection exception", "VMM communication exception", "Security exception", "Reserved"
};

void irq_install_handler(uint8_t irq, irq_handler_t handler) {
    irq_handlers[irq] = handler;
    pic_unmask(irq);
}

struct registers *isr_handler(struct registers *r) {
    /* (Ed7 V10) A program can set RFLAGS.AC itself, and coming into the
       kernel doesn't clear it: close the door to user memory first. */
    user_access_close();
    /* Something a program did (its code runs in ring 3): stop just it. */
    if (r->int_no == 14 && (r->cs & 3) == 3 && process_grow_stack(r)) return r;   /* (Ed9 V7) */
    if (r->int_no < 32 && (r->cs & 3) == 3 && process_win_exception(r)) return r;   /* (Ed9 V9) */
    if (r->int_no < 32 && (r->cs & 3) == 3) process_fault(r);
    if (r->int_no == SYSCALL_VECTOR) {
        user_access_open();       /* the kernel may touch the program's memory now (SMAP)... */
        syscall_handler(r);
        user_access_close();      /* ...and only now */
        /* (Ed9 V8) System calls come through a trap gate, so interrupts are
           on here; the scheduler must not be interrupted halfway (a timer
           tick inside it could leave a thread marked running that never
           runs again). iretq puts them back as the program had them. */
        __asm__ volatile ("cli");
        return thread_schedule(r, false);
    }

    if (r->int_no == 14 && (r->cs & 3) == 0 && process_kernel_fault(r)) return r;   /* (Ed9 V8) */
    if (r->int_no < 32) {
        console_set_color(0x4F);  /* white on red */
        kprint("\n*** KERNEL PANIC: ");
        kprint(exception_names[r->int_no]);
        kprint(" ***\n");
        kprint("interrupt="); kprint_dec(r->int_no);
        kprint("  error=");   kprint_hex((uint32_t)r->err_code);
        kprint("  rip=");     kprint_hex64(r->rip);
        kprint("\n");
        if (r->int_no == 14) {  /* page fault: CR2 holds the address that was touched */
            uint64_t cr2;
            __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
            kprint("faulting address="); kprint_hex64(cr2); kprint("\n");
        }
        console_panic_flush();    /* graphics mode: get it on screen */
        for (;;) __asm__ volatile ("cli; hlt");
    }

    if (r->int_no == THREAD_YIELD_VECTOR) return thread_schedule(r, false);

    uint8_t irq = (uint8_t)(r->int_no - 32);
    if (irq_handlers[irq]) irq_handlers[irq](r);
    pic_send_eoi(irq);                 /* before switching, or IRQs stay blocked */
    return thread_schedule(r, irq == 0);
}
