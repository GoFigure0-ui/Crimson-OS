/* boot.s — Multiboot header and entry point, and the switch to 64-bit mode.

   GRUB finds the header, loads the kernel, and jumps to _start in 32-bit
   protected mode. A 64-bit CPU only runs 64-bit code in "long mode", and
   long mode requires paging, so before any C code runs we:
     1. check that the CPU supports long mode at all,
     2. build page tables that identity-map the first 4 GiB (every virtual
        address equals its physical address, so nothing else has to change),
     3. switch on PAE, long mode and paging,
     4. load a 64-bit GDT and jump into 64-bit code, which calls kernel_main. */

.set ALIGN,    1<<0              /* align modules on page boundaries */
.set MEMINFO,  1<<1              /* ask GRUB for a memory map */
.set VIDEO,    1<<2              /* ask GRUB for a graphics screen (below) */
.set FLAGS,    ALIGN | MEMINFO | VIDEO
.set MAGIC,    0x1BADB002        /* Multiboot 1 magic number */
.set CHECKSUM, -(MAGIC + FLAGS)  /* magic + flags + checksum must equal 0 */

.section .multiboot
.align 4
.long MAGIC
.long FLAGS
.long CHECKSUM
/* Load addresses: only used with flag bit 16, which we don't set, but they
   must be here so the video fields land at the right offsets. */
.long 0, 0, 0, 0, 0
/* The screen we'd like: graphics (0), 1280 x 720 (16:9), 32 bits per pixel.
   grub.cfg lists what to try if the machine can't do exactly that. */
.long 0
.long 1280
.long 720
.long 32

/* 16 KiB stack, and the page tables. .bss is zeroed by GRUB, so every page
   table entry starts out "not present". */
.section .bss
.align 4096
pml4:       .skip 4096           /* level 4: one entry used, covering 512 GiB */

.global pdpt                     /* gfx.c adds to it for a framebuffer above 4 GiB */
pdpt:       .skip 4096           /* level 3: four entries used, 1 GiB each */
page_dirs:  .skip 4096 * 4       /* level 2: 4 x 512 entries, 2 MiB pages */
.align 16
stack_bottom:
.skip 16384
.global stack_top
stack_top:

/* A minimal 64-bit GDT, just enough to enter long mode.
   gdt_init() in gdt.c replaces it with the kernel's own right after. */
.section .rodata
.align 8
boot_gdt:
    .quad 0                      /* null entry */
    .quad 0x00AF9A000000FFFF     /* 0x08: 64-bit kernel code */
    .quad 0x00CF92000000FFFF     /* 0x10: kernel data */
boot_gdt_end:
boot_gdt_ptr:
    .word boot_gdt_end - boot_gdt - 1
    .long boot_gdt

/* ---------------------------------------------------------------------- */
.section .text
.code32
.global _start
.type _start, @function
_start:
    mov $stack_top, %esp

    /* GRUB leaves a magic number in eax and the address of its Multiboot
       information in ebx. Keep them in edi and esi, which is exactly where
       64-bit C code expects its first two arguments. */
    mov %eax, %edi
    mov %ebx, %esi

    /* 1. Does this CPU support long mode? CPUID leaf 0x80000001, edx bit 29. */
    mov $0x80000000, %eax
    cpuid
    cmp $0x80000001, %eax
    jb no_long_mode
    mov $0x80000001, %eax
    cpuid
    test $(1 << 29), %edx
    jz no_long_mode

    /* 2. Page tables. Each entry is 8 bytes; we only write the low 4 since
       every address here is below 4 GiB and the high half is already 0.
       Flags: 0x3 = present + writable, 0x83 = that plus "2 MiB page". */
    mov $pdpt, %eax
    or $0x3, %eax
    mov %eax, pml4

    mov $page_dirs, %eax          /* pdpt[0..3] -> the four page directories */
    or $0x3, %eax
    xor %ecx, %ecx
1:  mov %eax, pdpt(, %ecx, 8)
    add $4096, %eax
    inc %ecx
    cmp $4, %ecx
    jne 1b

    mov $0x83, %eax               /* page_dirs[n] -> physical n * 2 MiB */
    xor %ecx, %ecx
2:  mov %eax, page_dirs(, %ecx, 8)
    add $0x200000, %eax
    inc %ecx
    cmp $2048, %ecx
    jne 2b

    /* 3. Point the CPU at the tables and turn everything on. */
    mov $pml4, %eax
    mov %eax, %cr3
    mov %cr4, %eax
    or $(1 << 5), %eax            /* CR4.PAE: 64-bit page table entries */
    mov %eax, %cr4
    mov $0xC0000080, %ecx         /* the EFER register (an MSR) */
    rdmsr
    or $(1 << 8), %eax            /* EFER.LME: long mode enable */
    wrmsr
    mov %cr0, %eax
    or $(1 << 31), %eax           /* CR0.PG: paging on (protection is already on) */
    mov %eax, %cr0

    /* 4. Load the 64-bit GDT; the far jump reloads CS and lands in 64-bit code. */
    lgdt boot_gdt_ptr
    ljmp $0x08, $long_mode_start

/* Without long mode we can't go on: say so on screen (white on red) and stop. */
no_long_mode:
    mov $no_lm_msg, %esi
    mov $0xB8000, %edi
3:  lodsb
    test %al, %al
    jz 4f
    mov $0x4F, %ah
    stosw
    jmp 3b
4:  cli
    hlt
    jmp 4b

.size _start, . - _start

.section .rodata
no_lm_msg: .asciz "Crimson OS needs a 64-bit (x86-64) CPU. In UTM/QEMU, pick an x86_64 machine."

/* ---------------------------------------------------------------------- */
.section .text
.code64
long_mode_start:
    mov $0x10, %ax                /* kernel data segment */
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    mov $stack_top, %rsp

    /* The top halves of 64-bit registers are undefined after the switch;
       writing the 32-bit halves clears them. */
    mov %edi, %edi                /* magic */
    mov %esi, %esi                /* Multiboot info address */
    call kernel_main              /* kernel_main(magic, info_addr) */

    cli                           /* if kernel_main returns, halt forever */
5:  hlt
    jmp 5b
