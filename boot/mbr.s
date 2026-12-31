/* boot/mbr.s — (Ed11 V2) the first sector of a USB stick with Crimson OS on it.

   The same image works on a CD and on a stick. From a CD, the BIOS finds
   loader.bin by itself (El Torito) and never looks at this sector. A stick looks
   like a hard disk to it: it copies this sector to 0x7C00 and jumps here in 16-bit
   real mode, with the stick's number in DL. We then:
     1. move out of the way, to 0x0600 (loader.bin expects to be at 0x7C00),
     2. read stage 1, the first 2 KB of loader.bin, to 0x7C00,
     3. set its from_usb byte (sectors are 512 bytes here, not 2048) and its live byte
        (Crimson OS then leaves the PC's own disks alone),
     4. jump to it.
   tools/mkusb.py puts this in the image, and fills in loader_lba and the partition
   table (which starts at byte 446, so the code must end before 440). */

.code16
.section .text
.global _start
_start:
    jmp 1f
    .org 4
loader_lba:     .long 0          /* loader.bin's first 512-byte sector (mkusb.py) */

1:  cli
    xor %ax, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    mov $0x7C00, %sp
    sti
    cld
    mov $0x7C00, %si
    mov $0x0600, %di
    mov $256, %cx
    rep movsw
    ljmp $0, $2f                 /* on in the copy */

2:  mov %dl, drive
    mov loader_lba, %eax
    mov %eax, dap_lba
    movb $3, tries
3:  movw $4, dap + 2             /* (a read that failed leaves here how far it got) */
    mov $dap, %si
    mov drive, %dl
    mov $0x42, %ah               /* "extended read": by sector number */
    int $0x13
    jnc 4f
    mov %ah, error
    xor %ah, %ah                 /* reset the drive, and try again */
    mov drive, %dl
    int $0x13
    decb tries
    jnz 3b
    mov $msg_read, %si
    call print
    mov error, %al               /* the BIOS's error code */
    shr $4, %al
    call digit
    mov error, %al
    and $15, %al
    call digit
    jmp stop

4:  cmpl $0x314C594D, 0x7C00 + 68   /* "MYL1": it is stage 1 */
    jne 5f
    movw $0x0101, 0x7C00 + 64       /* from_usb and live */
    mov drive, %dl
    ljmp $0, $0x7C00
5:  mov $msg_bad, %si
    call print
stop:
    hlt
    jmp stop

digit:                              /* AL (0-15) as a hex digit */
    add $0x30, %al
    cmp $0x39, %al
    jbe putc
    add $7, %al
putc:
    mov $0x0E, %ah
    mov $7, %bx
    int $0x10
    ret
print:
    lodsb
    test %al, %al
    jz 6f
    call putc
    jmp print
6:  ret

drive:          .byte 0
tries:          .byte 0
error:          .byte 0
.align 4
dap:            .byte 16, 0
                .word 4             /* 4 x 512 bytes */
                .word 0x7C00, 0
dap_lba:        .long 0, 0
msg_read:       .asciz "Crimson OS: can't read the USB stick. BIOS error "
msg_bad:        .asciz "Crimson OS: the USB stick wasn't written completely."
