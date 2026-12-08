/* idt.h — Interrupt Descriptor Table. */
#ifndef IDT_H
#define IDT_H

#define SYSCALL_VECTOR 0x80     /* programs' "int $0x80" */

void idt_init(void);

#endif
