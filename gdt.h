/* gdt.h — Global Descriptor Table. */
#ifndef GDT_H
#define GDT_H

#define GDT_KERNEL_CODE 0x08   /* byte offset of entry 1 */
#define GDT_KERNEL_DATA 0x10   /* byte offset of entry 2 */
#define GDT_USER_CODE   0x1B   /* entry 3, with privilege level 3 in the low bits */
#define GDT_USER_DATA   0x23   /* entry 4, likewise */
#define GDT_TSS         0x28   /* entry 5 */

#include <stdint.h>

void gdt_init(void);

/* The stack the CPU switches to when an interrupt or system call arrives
   while a program (ring 3) is running: the running thread's own. */
void gdt_set_kernel_stack(uint64_t rsp0);

#endif
