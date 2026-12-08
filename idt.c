/* idt.c — tells the CPU which handler to run for each interrupt number.
   0-31 are CPU exceptions; 32-47 are hardware IRQs after the PIC remap.
   In 64-bit mode each entry is 16 bytes, since handler addresses are 64-bit. */

#include <stdint.h>
#include "idt.h"
#include "gdt.h"

struct idt_entry {
    uint16_t base_low;     /* handler address, bits 0-15 */
    uint16_t selector;     /* code segment to run the handler in */
    uint8_t  ist;          /* alternate stack number; 0 = use the current stack */
    uint8_t  flags;        /* present, ring 0, interrupt gate */
    uint16_t base_mid;     /* handler address, bits 16-31 */
    uint32_t base_high;    /* handler address, bits 32-63 */
    uint32_t reserved;
} __attribute__((packed));

struct idt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

static struct idt_entry idt[256];
static struct idt_ptr idtp;

extern void idt_load(uint64_t idt_ptr_address);  /* in interrupts.s */
extern uint64_t isr_stub_table[49];              /* in interrupts.s */
extern void isr_syscall(void);                    /* int 0x80, also in interrupts.s */

static void idt_set_gate(uint8_t n, uint64_t handler) {
    idt[n].base_low  = handler & 0xFFFF;
    idt[n].base_mid  = (handler >> 16) & 0xFFFF;
    idt[n].base_high = (uint32_t)(handler >> 32);
    idt[n].selector  = GDT_KERNEL_CODE;
    idt[n].ist       = 0;
    idt[n].flags     = 0x8E;  /* present | ring 0 | 64-bit interrupt gate */
    idt[n].reserved  = 0;
}

void idt_init(void) {
    idtp.limit = sizeof(idt) - 1;
    idtp.base  = (uint64_t)(uintptr_t)&idt;

    /* Unused entries stay zeroed (not present). */
    for (int i = 0; i < 49; i++)          /* 0-47, and 48 for thread switches */
        idt_set_gate((uint8_t)i, isr_stub_table[i]);

    /* System calls: programs ask MyOS for things with "int $0x80". Ring 3
       may use this gate (and only this one), and it's a "trap gate", which
       leaves interrupts on, so a long system call doesn't stop the clock. */
    idt_set_gate(SYSCALL_VECTOR, (uint64_t)(uintptr_t)isr_syscall);
    idt[SYSCALL_VECTOR].flags = 0xEF;   /* present | ring 3 | 64-bit trap gate */

    idt_load((uint64_t)(uintptr_t)&idtp);
}
