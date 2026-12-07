/* idt.c — tells the CPU which handler to run for each interrupt number.
   0-31 are CPU exceptions; 32-47 are hardware IRQs after the PIC remap. */

#include <stdint.h>
#include "idt.h"
#include "gdt.h"

struct idt_entry {
    uint16_t base_low;     /* handler address, low 16 bits */
    uint16_t selector;     /* code segment to run the handler in */
    uint8_t  zero;
    uint8_t  flags;        /* present, ring 0, 32-bit interrupt gate */
    uint16_t base_high;    /* handler address, high 16 bits */
} __attribute__((packed));

struct idt_ptr {
    uint16_t limit;
    uint32_t base;
} __attribute__((packed));

static struct idt_entry idt[256];
static struct idt_ptr idtp;

extern void idt_load(uint32_t idt_ptr_address);  /* in interrupts.s */
extern uint32_t isr_stub_table[48];              /* in interrupts.s */

static void idt_set_gate(uint8_t n, uint32_t handler) {
    idt[n].base_low  = handler & 0xFFFF;
    idt[n].base_high = (handler >> 16) & 0xFFFF;
    idt[n].selector  = GDT_KERNEL_CODE;
    idt[n].zero      = 0;
    idt[n].flags     = 0x8E;  /* present | ring 0 | 32-bit interrupt gate */
}

void idt_init(void) {
    idtp.limit = sizeof(idt) - 1;
    idtp.base  = (uint32_t)&idt;

    /* Unused entries stay zeroed (not present). */
    for (int i = 0; i < 48; i++)
        idt_set_gate((uint8_t)i, isr_stub_table[i]);

    idt_load((uint32_t)&idtp);
}
