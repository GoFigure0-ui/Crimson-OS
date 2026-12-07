/* interrupts.s — low-level pieces that can't be written in C:
   loading the GDT and IDT, and the entry stubs for all 48 interrupts. */

.section .text

/* void gdt_flush(uint32_t gdt_ptr_address) */
.global gdt_flush
gdt_flush:
    mov 4(%esp), %eax
    lgdt (%eax)
    mov $0x10, %ax         /* kernel data segment (GDT entry 2) */
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    ljmp $0x08, $1f        /* far jump reloads CS with kernel code (entry 1) */
1:  ret

/* void idt_load(uint32_t idt_ptr_address) */
.global idt_load
idt_load:
    mov 4(%esp), %eax
    lidt (%eax)
    ret

/* Some exceptions push an error code and some don't. Stubs for the ones
   that don't push a dummy 0, so the stack always looks the same. */
.macro ISR_NOERR num
isr\num:
    push $0
    push $\num
    jmp isr_common
.endm

.macro ISR_ERR num
isr\num:
    push $\num
    jmp isr_common
.endm

ISR_NOERR 0
ISR_NOERR 1
ISR_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7
ISR_ERR   8
ISR_NOERR 9
ISR_ERR   10
ISR_ERR   11
ISR_ERR   12
ISR_ERR   13
ISR_ERR   14
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR   17
ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_ERR   21
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_ERR   29
ISR_ERR   30
ISR_NOERR 31
ISR_NOERR 32
ISR_NOERR 33
ISR_NOERR 34
ISR_NOERR 35
ISR_NOERR 36
ISR_NOERR 37
ISR_NOERR 38
ISR_NOERR 39
ISR_NOERR 40
ISR_NOERR 41
ISR_NOERR 42
ISR_NOERR 43
ISR_NOERR 44
ISR_NOERR 45
ISR_NOERR 46
ISR_NOERR 47

/* Saves the interrupted code's state, calls isr_handler(struct registers *)
   in isr.c, then restores everything and returns to where it left off. */
isr_common:
    pusha                  /* eax, ecx, edx, ebx, esp, ebp, esi, edi */
    push %ds
    push %es
    push %fs
    push %gs
    mov $0x10, %ax         /* make sure we're using the kernel data segment */
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    cld                    /* C code expects the direction flag cleared */
    push %esp              /* argument: pointer to the saved registers */
    call isr_handler
    add $4, %esp
    pop %gs
    pop %fs
    pop %es
    pop %ds
    popa
    add $8, %esp           /* drop interrupt number and error code */
    iret

/* Table of stub addresses, used by idt.c to fill the IDT. */
.section .data
.global isr_stub_table
isr_stub_table:
    .long isr0
    .long isr1
    .long isr2
    .long isr3
    .long isr4
    .long isr5
    .long isr6
    .long isr7
    .long isr8
    .long isr9
    .long isr10
    .long isr11
    .long isr12
    .long isr13
    .long isr14
    .long isr15
    .long isr16
    .long isr17
    .long isr18
    .long isr19
    .long isr20
    .long isr21
    .long isr22
    .long isr23
    .long isr24
    .long isr25
    .long isr26
    .long isr27
    .long isr28
    .long isr29
    .long isr30
    .long isr31
    .long isr32
    .long isr33
    .long isr34
    .long isr35
    .long isr36
    .long isr37
    .long isr38
    .long isr39
    .long isr40
    .long isr41
    .long isr42
    .long isr43
    .long isr44
    .long isr45
    .long isr46
    .long isr47
