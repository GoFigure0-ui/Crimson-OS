/* app.ld — how programs are laid out: everything from USER_BASE
   (process.h), code first. MyOS loads the "PT_LOAD" pieces where they say. */
ENTRY(_start)
SECTIONS
{
    . = 0x8000000000;
    .text   : { *(.text.start) *(.text*) }
    .rodata : { *(.rodata*) }
    . = ALIGN(4096);
    .data   : { *(.data*) }
    .bss    : { *(.bss*) *(COMMON) }
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
