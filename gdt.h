/* gdt.h — Global Descriptor Table. */
#ifndef GDT_H
#define GDT_H

#define GDT_KERNEL_CODE 0x08   /* byte offset of entry 1 */
#define GDT_KERNEL_DATA 0x10   /* byte offset of entry 2 */

void gdt_init(void);

#endif
