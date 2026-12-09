/* boot/stage2.s — the second part of MyOS's own bootloader.

   Stage 1 loads this to 0x8400 and jumps here, still in 16-bit real mode.
   Later milestones will fill it in: the memory map, the kernel and its
   files, the graphics screen, and the jump into MyOS. For now (milestone 1)
   it only proves it arrived: it says how big loader.bin is and which drive
   it came from, then stops. */

.code16
.section .stage2, "ax"

.global stage2_start
stage2_start:
    mov $msg_running, %si
    call print
    mov bi_file_len, %eax
    call print_hex32
    mov $msg_from_drive, %si
    call print
    mov boot_drive, %al
    call print_hex8
    mov $msg_done, %si
    call print
    jmp halt

msg_running:    .asciz "Stage 2 running. loader.bin is "
msg_from_drive: .asciz " bytes, from BIOS drive "
msg_done:       .asciz ".\nMilestone 1 done: stopping here.\n"

/* The very end of loader.bin (see loader.ld): stage 1 checks for it to
   know that all of stage 2 was read. */
.section .magic, "a"
.global loader_magic
loader_magic:   .ascii "MYLD"
