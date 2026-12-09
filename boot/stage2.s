/* boot/stage2.s — the assembly half of stage 2 of Crimson OS's bootloader.

   Stage 1 loads stage 2 to 0x8400 and jumps to stage2_start in 16-bit real
   mode. From here the loader works in 32-bit protected mode, written in C
   (loader.c), because that can reach all of memory: the kernel goes to
   1 MiB and up. But the BIOS, which is how we read the CD and ask about
   memory, only works in real mode. So this file has three parts:
     1. stage2_start: switch to protected mode and call loader_main().
     2. bios_int(): from C, drop back to real mode, call a BIOS function
        with the given registers, and come back with its results.
     3. start_kernel(): jump into Crimson OS the way a Multiboot loader does.

   All of the loader (and its stack, just below 0x7C00) stays below 64 KB:
   real-mode code here uses segment 0, which reaches only that far.
   loader.ld checks this. */

.code16
.section .stage2, "ax"

/* ---------- 1. Into protected mode ---------- */
.global stage2_start
stage2_start:
    cli
    lgdt gdt_ptr
    mov %cr0, %eax
    or $1, %eax                  /* CR0.PE: protected mode */
    mov %eax, %cr0
    ljmpl $0x08, $pm_entry       /* reload CS with the 32-bit code segment */

.code32
pm_entry:
    mov $0x10, %ax               /* flat 32-bit data segment */
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    mov $0x7C00, %esp            /* the same stack stage 1 used */

    /* C's zero-initialised variables (.bss) aren't in loader.bin. */
    cld
    mov $__bss_start, %edi
    mov $__bss_end, %ecx
    sub %edi, %ecx
    xor %eax, %eax
    rep stosb

    call loader_main             /* doesn't return: starts Crimson OS or stops */
1:  cli
    hlt
    jmp 1b

/* ---------- 2. Calling the BIOS from protected mode ----------
   void bios_int(uint8_t n, struct bios_regs *r);
   Runs "int n" in real mode with the registers in *r (eax, ebx, ecx, edx,
   esi, edi, ebp, ds, es) and writes back what the BIOS returned, plus the
   flags (so C can check the carry flag, the BIOS's usual "failed").
   Interrupts are on only while the BIOS runs. */
.set REGS_SIZE, 36               /* sizeof(struct bios_regs) in loader.c */

.global bios_int
bios_int:
    pushal                       /* saves 8 registers: 32 bytes */
    movzbl 36(%esp), %eax        /* n */
    mov %al, int_no              /* patch it into the "int" below */
    mov 40(%esp), %esi           /* r */
    mov %esi, regs_ptr
    mov $rm_regs, %edi           /* copy *r where real mode can reach it */
    mov $REGS_SIZE, %ecx
    cld
    rep movsb
    mov %esp, saved_esp

    /* Protected mode can only be left from a 16-bit code segment. */
    ljmp $0x18, $pm16

.code16
pm16:
    mov $0x20, %ax               /* 16-bit data segments */
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    mov %cr0, %eax
    and $0xFFFFFFFE, %eax        /* protection off */
    mov %eax, %cr0
    ljmp $0, $rm_entry           /* reload CS: now a real-mode segment */

rm_entry:
    xor %ax, %ax
    mov %ax, %ds
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss                 /* SS:SP = 0:low half of ESP, below 64 KB */
    lidt rm_idt                  /* the BIOS's interrupt table at address 0 */

    mov rm_regs+30, %ax
    mov %ax, %es
    mov rm_regs+0, %eax
    mov rm_regs+4, %ebx
    mov rm_regs+8, %ecx
    mov rm_regs+12, %edx
    mov rm_regs+16, %esi
    mov rm_regs+20, %edi
    mov rm_regs+24, %ebp
    pushw rm_regs+28
    pop %ds                      /* DS last: the loads above need DS = 0 */

    sti
    .byte 0xCD                   /* "int" ... */
int_no: .byte 0                  /* ... n (patched above) */
    cli

    /* Save what the BIOS returned. DS may have changed, but CS is 0. */
    mov %eax, %cs:rm_regs+0
    mov %ebx, %cs:rm_regs+4
    mov %ecx, %cs:rm_regs+8
    mov %edx, %cs:rm_regs+12
    mov %esi, %cs:rm_regs+16
    mov %edi, %cs:rm_regs+20
    mov %ebp, %cs:rm_regs+24
    mov %ds, %ax
    mov %ax, %cs:rm_regs+28
    mov %es, %ax
    mov %ax, %cs:rm_regs+30
    pushfl
    popl %eax
    mov %eax, %cs:rm_regs+32

    /* Back to protected mode. */
    xor %ax, %ax
    mov %ax, %ds
    lgdt gdt_ptr
    mov %cr0, %eax
    or $1, %eax
    mov %eax, %cr0
    ljmpl $0x08, $pm_back

.code32
pm_back:
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    mov saved_esp, %esp
    mov $rm_regs, %esi           /* copy the results back into *r */
    mov regs_ptr, %edi
    mov $REGS_SIZE, %ecx
    cld
    rep movsb
    popal
    ret

/* ---------- 3. Starting Crimson OS ----------
   void start_kernel(uint32_t entry, uint32_t info);
   The Multiboot handover: 32-bit protected mode, flat segments, interrupts
   off, EAX = 0x2BADB002, EBX = the address of the Multiboot information. */
.global start_kernel
start_kernel:
    cli
    mov 4(%esp), %ecx
    mov 8(%esp), %ebx
    mov $0x2BADB002, %eax
    jmp *%ecx

/* ---------- Data ---------- */
.align 8
gdt:
    .quad 0                      /* null */
    .quad 0x00CF9A000000FFFF     /* 0x08: 32-bit code, base 0, 4 GiB */
    .quad 0x00CF92000000FFFF     /* 0x10: 32-bit data, base 0, 4 GiB */
    .quad 0x00009A000000FFFF     /* 0x18: 16-bit code, base 0, 64 KiB */
    .quad 0x000092000000FFFF     /* 0x20: 16-bit data, base 0, 64 KiB */
gdt_end:
gdt_ptr:
    .word gdt_end - gdt - 1
    .long gdt

rm_idt:
    .word 0x3FF                  /* 256 vectors x 4 bytes */
    .long 0

.align 4
saved_esp:  .long 0
regs_ptr:   .long 0
rm_regs:    .skip REGS_SIZE

/* The very end of loader.bin (see loader.ld): stage 1 checks for it to
   know that all of stage 2 was read. */
.section .magic, "a"
.global loader_magic
loader_magic:   .ascii "MYLD"
