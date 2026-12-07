/* linker.ld — places the kernel at 1 MiB, with the Multiboot header first,
   and marks where the kernel starts and ends in memory. */
ENTRY(_start)

SECTIONS
{
    . = 1M;
    kernel_start = .;   /* first byte of the kernel (usable from C) */

    .text BLOCK(4K) : ALIGN(4K)
    {
        *(.multiboot)   /* must be within the first 8 KiB of the file */
        *(.text)
    }
    .rodata BLOCK(4K) : ALIGN(4K) { *(.rodata) }
    .data   BLOCK(4K) : ALIGN(4K) { *(.data) }
    .bss    BLOCK(4K) : ALIGN(4K) { *(COMMON) *(.bss) }

    kernel_end = .;     /* first byte after the kernel, including its stack */
}
