/* boot.s — Multiboot header and entry point.
   GRUB finds the header, loads the kernel, and jumps to _start
   in 32-bit protected mode. */

.set ALIGN,    1<<0              /* align modules on page boundaries */
.set MEMINFO,  1<<1              /* ask GRUB for a memory map */
.set FLAGS,    ALIGN | MEMINFO
.set MAGIC,    0x1BADB002        /* Multiboot 1 magic number */
.set CHECKSUM, -(MAGIC + FLAGS)  /* magic + flags + checksum must equal 0 */

.section .multiboot
.align 4
.long MAGIC
.long FLAGS
.long CHECKSUM

/* 16 KiB stack. There is no stack until we set one up ourselves. */
.section .bss
.align 16
stack_bottom:
.skip 16384
stack_top:

.section .text
.global _start
.type _start, @function
_start:
    mov $stack_top, %esp   /* point the stack pointer at our stack */

    /* GRUB leaves a magic number in eax and the address of its Multiboot
       information (including the memory map) in ebx. Push them as the two
       arguments to kernel_main(magic, info_addr). C arguments are pushed
       last-to-first, so ebx goes first. */
    push %ebx
    push %eax
    call kernel_main       /* jump into C */

    cli                    /* if kernel_main returns, halt forever */
1:  hlt
    jmp 1b

.size _start, . - _start
