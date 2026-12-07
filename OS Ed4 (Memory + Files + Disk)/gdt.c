/* gdt.c — a "flat" memory model: code and data segments that both cover
   all 4 GiB, so segmentation effectively gets out of the way. */

#include <stdint.h>
#include "gdt.h"

struct gdt_entry {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;       /* present, privilege level, code/data, permissions */
    uint8_t  granularity;  /* 4 KiB units, 32-bit mode, top 4 bits of limit */
    uint8_t  base_high;
} __attribute__((packed));

struct gdt_ptr {
    uint16_t limit;        /* size of the table in bytes, minus 1 */
    uint32_t base;         /* address of the table */
} __attribute__((packed));

static struct gdt_entry gdt[3];
static struct gdt_ptr gdtp;

extern void gdt_flush(uint32_t gdt_ptr_address);  /* in interrupts.s */

static void gdt_set_entry(int i, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran) {
    gdt[i].base_low    = base & 0xFFFF;
    gdt[i].base_mid    = (base >> 16) & 0xFF;
    gdt[i].base_high   = (base >> 24) & 0xFF;
    gdt[i].limit_low   = limit & 0xFFFF;
    gdt[i].granularity = (uint8_t)(((limit >> 16) & 0x0F) | (gran & 0xF0));
    gdt[i].access      = access;
}

void gdt_init(void) {
    gdtp.limit = sizeof(gdt) - 1;
    gdtp.base  = (uint32_t)&gdt;

    gdt_set_entry(0, 0, 0, 0, 0);                 /* null entry (required by the CPU) */
    gdt_set_entry(1, 0, 0xFFFFFFFF, 0x9A, 0xCF);  /* kernel code: ring 0, executable, readable */
    gdt_set_entry(2, 0, 0xFFFFFFFF, 0x92, 0xCF);  /* kernel data: ring 0, writable */

    gdt_flush((uint32_t)&gdtp);
}
