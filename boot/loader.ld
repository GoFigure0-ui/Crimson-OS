/* boot/loader.ld — lays out loader.bin: a plain binary (no ELF headers),
   since the BIOS just copies its bytes to 0x7C00 and jumps to the first one.
     0x7C00  stage 1, exactly 2 KB (what the BIOS loads)
     0x8400  stage 2: stage2.s, then loader.c (stage 1 loads it)
     ...     "MYLD", the last 4 bytes of the file, so stage 1 can tell all
             of it arrived
     ...     C's zero-initialised variables (.bss): not in the file;
             stage2.s clears them */
OUTPUT_FORMAT(binary)
ENTRY(_start)

SECTIONS
{
    . = 0x7C00;
    .stage1 : { *(.stage1) }
    .stage2 : { *(.stage2) *(.text*) *(.rodata*) *(.data*) }
    .magic  : { *(.magic) }
    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss*) *(COMMON)
        __bss_end = .;
    }
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}

ASSERT(ADDR(.stage2) == 0x8400, "stage 1 must be exactly 2 KB")
ASSERT(__bss_end <= 0x10000, "the loader must stay below 64 KB: its real-mode code uses segment 0")
