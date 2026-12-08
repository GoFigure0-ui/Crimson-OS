/* gdt.c — the Global Descriptor Table. In 64-bit mode segmentation is
   mostly switched off by the CPU itself: base and limit are ignored for
   code and data. The table still has to exist, and the code segment must
   have its "L" (long mode) bit set, or the CPU drops back to 32-bit code. */

#include <stdint.h>
#include "gdt.h"

struct gdt_entry {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;       /* present, privilege level, code/data, permissions */
    uint8_t  granularity;  /* flags (4 KiB units, long mode) + top 4 bits of limit */
    uint8_t  base_high;
} __attribute__((packed));

struct gdt_ptr {
    uint16_t limit;        /* size of the table in bytes, minus 1 */
    uint64_t base;         /* address of the table (64-bit in long mode) */
} __attribute__((packed));

/* The TSS ("task state segment"): in 64-bit mode its only job here is to
   tell the CPU which stack to switch to when an interrupt arrives while a
   program is running (rsp0). A program's own stack can't be trusted. */
struct tss {
    uint32_t reserved0;
    uint64_t rsp0, rsp1, rsp2;
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} __attribute__((packed));

static struct tss tss;

/* 0 null, 1 kernel code, 2 kernel data, 3 user code, 4 user data, 5-6 the
   TSS (a system descriptor takes two entries in 64-bit mode). */
static struct gdt_entry gdt[7];
static struct gdt_ptr gdtp;

extern void gdt_flush(uint64_t gdt_ptr_address);  /* in interrupts.s */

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
    gdtp.base  = (uint64_t)(uintptr_t)&gdt;

    gdt_set_entry(0, 0, 0, 0, 0);                 /* null entry (required by the CPU) */
    gdt_set_entry(1, 0, 0xFFFFFFFF, 0x9A, 0xA0);  /* kernel code: ring 0, executable, 64-bit (L bit) */
    gdt_set_entry(2, 0, 0xFFFFFFFF, 0x92, 0xC0);  /* kernel data: ring 0, writable */
    gdt_set_entry(3, 0, 0xFFFFFFFF, 0xFA, 0xA0);  /* user code: ring 3, executable, 64-bit */
    gdt_set_entry(4, 0, 0xFFFFFFFF, 0xF2, 0xC0);  /* user data: ring 3, writable */

    /* The TSS: present, ring 0, type 9 ("available 64-bit TSS"). The
       second entry holds the top 32 bits of its address. */
    uint64_t base = (uint64_t)(uintptr_t)&tss;
    tss.iomap_base = sizeof tss;                   /* no I/O permission map */
    gdt_set_entry(5, (uint32_t)base, sizeof tss - 1, 0x89, 0x00);
    gdt[5].base_high = (base >> 24) & 0xFF;
    uint32_t *upper = (uint32_t *)&gdt[6];
    upper[0] = (uint32_t)(base >> 32);
    upper[1] = 0;

    gdt_flush((uint64_t)(uintptr_t)&gdtp);
    __asm__ volatile ("ltr %w0" :: "r"(GDT_TSS));
}

void gdt_set_kernel_stack(uint64_t rsp0) { tss.rsp0 = rsp0; }
