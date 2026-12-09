/* boot/loader.ld — lays out loader.bin: a plain binary (no ELF headers),
   since the BIOS just copies its bytes to 0x7C00 and jumps to the first one.
     0x7C00  stage 1, exactly 2 KB (what the BIOS loads)
     0x8400  stage 2 (stage 1 loads it)
     end     "MYLD", so stage 1 can tell all of it arrived */
OUTPUT_FORMAT(binary)
ENTRY(_start)

SECTIONS
{
    . = 0x7C00;
    .stage1 : { *(.stage1) }
    .stage2 : { *(.stage2) *(.text) *(.rodata*) *(.data) *(.bss) *(COMMON) }
    .magic  : { *(.magic) }
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame) }
}

ASSERT(ADDR(.stage2) == 0x8400, "stage 1 must be exactly 2 KB")
