/* interrupts.s — low-level pieces that can't be written in C:
   loading the GDT and IDT, and the entry stubs for all 49 interrupts.
   This is 64-bit code: arguments arrive in registers (rdi first), and
   there is no "pusha", so registers are saved one by one. */

.section .text
.code64

/* void gdt_flush(uint64_t gdt_ptr_address) */
.global gdt_flush
gdt_flush:
    lgdt (%rdi)
    mov $0x10, %ax         /* kernel data segment (GDT entry 2) */
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    /* (Ed9 V2) FS and GS hold the null selector: their base comes from a
       register (MSR) instead, which a Windows program's thread uses to find
       its thread information block (gs:). The kernel never uses them. */
    xor %eax, %eax
    mov %ax, %fs
    mov %ax, %gs
    /* There's no far jump to an immediate address in 64-bit mode, so CS is
       reloaded by "returning" to the next line with selector 0x08. */
    pushq $0x08
    lea 1f(%rip), %rax
    pushq %rax
    lretq
1:  ret

/* void idt_load(uint64_t idt_ptr_address) */
.global idt_load
idt_load:
    lidt (%rdi)
    ret

/* Some exceptions push an error code and some don't. Stubs for the ones
   that don't push a dummy 0, so the stack always looks the same. */
.macro ISR_NOERR num
isr\num:
    pushq $0
    pushq $\num
    jmp isr_common
.endm

.macro ISR_ERR num
isr\num:
    pushq $\num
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
ISR_NOERR 48             /* not hardware: threads ask to switch with "int $48" */

/* System calls from programs: "int $0x80" (see process.c). */
.global isr_syscall
isr_syscall:
    pushq $0
    pushq $0x80
    jmp isr_common

/* void enter_user(uint64_t rip, uint64_t rsp, uint64_t argc, uint64_t argv)
   Starts running a program in ring 3: builds the frame an interrupt from
   ring 3 would have left (ss, rsp, rflags, cs, rip) and "returns" into it.
   The program starts with argc in rdi and argv in rsi, as C expects, and
   every other register cleared, so nothing of the kernel's leaks out. */
.global enter_user
enter_user:
    mov %rdi, %rax           /* rip */
    mov %rsi, %r8            /* rsp */
    mov %rdx, %rdi           /* argc */
    mov %rcx, %rsi           /* argv */
    pushq $0x23              /* ss: user data, ring 3 */
    pushq %r8                /* rsp */
    pushq $0x202             /* rflags: interrupts on */
    pushq $0x1B              /* cs: user code, ring 3 */
    pushq %rax               /* rip */
    xor %eax, %eax
    xor %ebx, %ebx
    xor %ecx, %ecx
    xor %edx, %edx
    xor %ebp, %ebp
    xor %r8d, %r8d
    xor %r9d, %r9d
    xor %r10d, %r10d
    xor %r11d, %r11d
    xor %r12d, %r12d
    xor %r13d, %r13d
    xor %r14d, %r14d
    xor %r15d, %r15d
    iretq

/* void enter_user_thread(uint64_t rip, uint64_t rsp, uint64_t arg)
   (Ed9 V8) Starts another thread of a program in ring 3, like enter_user,
   with its one argument in both rdi (C on Crimson) and rcx (Windows). */
.global enter_user_thread
enter_user_thread:
    mov %rdi, %rax           /* rip */
    mov %rsi, %r8            /* rsp */
    mov %rdx, %rdi           /* arg */
    pushq $0x23
    pushq %r8
    pushq $0x202
    pushq $0x1B
    pushq %rax
    mov %rdi, %rcx
    xor %eax, %eax
    xor %ebx, %ebx
    xor %edx, %edx
    xor %esi, %esi
    xor %ebp, %ebp
    xor %r8d, %r8d
    xor %r9d, %r9d
    xor %r10d, %r10d
    xor %r11d, %r11d
    xor %r12d, %r12d
    xor %r13d, %r13d
    xor %r14d, %r14d
    xor %r15d, %r15d
    iretq

/* Saves the interrupted code's state, calls isr_handler(struct registers *)
   in isr.c, then restores everything from the registers it returns and
   goes back to where that code left off.
   The CPU aligned the stack to 16 bytes before pushing its 5 values; with
   the 2 pushed by the stub and the 15 below that's 22 x 8 bytes, so the
   stack is still 16-byte aligned at the call, as C code requires. */
isr_common:
    push %rax
    push %rcx
    push %rdx
    push %rbx
    push %rbp
    push %rsi
    push %rdi
    push %r8
    push %r9
    push %r10
    push %r11
    push %r12
    push %r13
    push %r14
    push %r15
    cld                    /* C code expects the direction flag cleared */
    mov %rsp, %rdi         /* argument: pointer to the saved registers */
    call isr_handler
    /* isr_handler returns the saved registers to continue with: usually
       these, but another thread's when the scheduler switches threads. */
    mov %rax, %rsp
    pop %r15
    pop %r14
    pop %r13
    pop %r12
    pop %r11
    pop %r10
    pop %r9
    pop %r8
    pop %rdi
    pop %rsi
    pop %rbp
    pop %rbx
    pop %rdx
    pop %rcx
    pop %rax
    add $16, %rsp          /* drop interrupt number and error code */
    iretq

/* Table of stub addresses, used by idt.c to fill the IDT. */
.section .data
.global isr_stub_table
isr_stub_table:
    .quad isr0
    .quad isr1
    .quad isr2
    .quad isr3
    .quad isr4
    .quad isr5
    .quad isr6
    .quad isr7
    .quad isr8
    .quad isr9
    .quad isr10
    .quad isr11
    .quad isr12
    .quad isr13
    .quad isr14
    .quad isr15
    .quad isr16
    .quad isr17
    .quad isr18
    .quad isr19
    .quad isr20
    .quad isr21
    .quad isr22
    .quad isr23
    .quad isr24
    .quad isr25
    .quad isr26
    .quad isr27
    .quad isr28
    .quad isr29
    .quad isr30
    .quad isr31
    .quad isr32
    .quad isr33
    .quad isr34
    .quad isr35
    .quad isr36
    .quad isr37
    .quad isr38
    .quad isr39
    .quad isr40
    .quad isr41
    .quad isr42
    .quad isr43
    .quad isr44
    .quad isr45
    .quad isr46
    .quad isr47
    .quad isr48
