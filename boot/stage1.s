/* boot/stage1.s — the first part of Crimson OS's own bootloader (replacing GRUB).

   The CD's boot record (El Torito, "no emulation" mode) points at
   /boot/loader.bin. The BIOS copies its first 2 KB (one CD sector: this
   file) to 0x7C00 and jumps here in 16-bit real mode, with the CD drive's
   number in DL. Stage 1 then:
     1. reads the rest of loader.bin (stage 2) to 0x8400, right after itself,
     2. checks it arrived whole (it ends with the word "MYLD"),
     3. jumps to stage 2.

   Where is the rest of loader.bin on the CD? xorriso's -boot-info-table
   option writes that into bytes 8-63 of this file when it builds the CD.

   Everything stage 1 needs must fit in these 2 KB: the BIOS loads no more.
   The routines here (print, print_hex32, print_hex8, halt) are shared with
   stage 2, since both are linked into the one loader.bin. Text goes both to
   the screen (through the BIOS) and to the serial port (COM1), so a test
   run can read it from QEMU's -serial output. */

.code16
.section .stage1, "ax"

.global _start
_start:
    jmp start1

/* The boot information table (filled in by xorriso, see above). */
    .org 8
.global bi_pvd_lba, bi_file_lba, bi_file_len
bi_pvd_lba:     .long 0          /* the CD's primary volume descriptor (stage 2 reads it) */
bi_file_lba:    .long 0          /* first CD sector (2 KB each) of loader.bin */
bi_file_len:    .long 0          /* its length in bytes */
bi_checksum:    .long 0          /* (unused) */
    .org 64                      /* bytes 24-63: reserved */
/* (Ed11 V2) From a USB stick, boot/mbr.s loads us instead of the BIOS, and
   sets this to 1: its sectors are 512 bytes, so 4 to each of the CD's. */
.global from_usb
from_usb:       .byte 0
/* 1: tell Crimson OS to leave the PC's own disks alone. mbr.s sets it too; in the
   image for sticks it's always 1 (tools/mkusb.py), because a BIOS may show a stick
   as a CD, and then mbr.s never runs. */
.global live
live:           .byte 0
    .org 68
                .ascii "MYL1"    /* so mbr.s can tell it's really us */

start1:
    /* Some BIOSes jump to 07C0:0000 rather than 0000:7C00. Both are the
       same byte, but our addresses assume segment 0, so make it so. */
    cli
    ljmp $0, $1f
1:  xor %ax, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    mov $0x7C00, %sp             /* the stack grows down from just below us */
    sti
    cld

    mov %dl, boot_drive
    call serial_init
    mov $msg_hello, %si
    call print

    /* How many more 2 KB sectors does loader.bin have after this one? */
    mov bi_file_len, %eax
    cmp $2048, %eax
    jbe no_stage2                /* none: the CD wasn't built right */
    add $2047, %eax
    shr $11, %eax
    dec %eax
    mov %eax, sectors_left

    mov bi_file_lba, %eax
    inc %eax
    mov %eax, next_lba
    movw $(0x8400 >> 4), dap_seg /* stage 2 goes to 0840:0000 = 0x8400 */

    /* Read them, 16 sectors (32 KB) at a time, with INT 13h function 42h:
       "extended read", which takes a sector number rather than the old
       cylinder/head/sector. CD drives always support it. */
read_loop:
    mov sectors_left, %eax
    cmp $16, %eax
    jbe 2f
    mov $16, %eax
2:  mov %ax, chunk
    movzwl %ax, %eax
    mov next_lba, %ebx
    cmpb $0, from_usb
    je 9f
    shl $2, %eax                 /* a stick: 4 times as many, 4 times as far */
    shl $2, %ebx
9:  mov %ax, dap_count
    mov %ebx, dap_lba
    movl $0, dap_lba + 4
    movw $0, dap_off
    mov $dap, %si
    mov boot_drive, %dl
    mov $0x42, %ah
    int $0x13
    jc disk_error

    movzwl chunk, %eax
    add %eax, next_lba           /* next sector to read */
    shl $7, %ax                  /* chunk x 2048 bytes / 16 = segment step */
    add %ax, dap_seg
    movzwl chunk, %eax
    sub %eax, sectors_left
    jnz read_loop

    /* Did all of it arrive? The last 4 bytes of loader.bin spell "MYLD".
       They may be past the first 64 KB, so reach them through ES:
       segment = address / 16, offset = address % 16. */
    movl $loader_magic, %eax
    mov %eax, %ebx
    shr $4, %eax
    mov %ax, %es
    and $0x0F, %bx
    cmpl $0x444C594D, %es:(%bx)
    jne bad_stage2
    xor %ax, %ax
    mov %ax, %es

    ljmp $0, $stage2_start

/* ---------- Errors: say what went wrong and stop ---------- */
disk_error:
    push %ax
    mov $msg_disk_error, %si
    call print
    pop %ax
    mov %ah, %al                 /* the BIOS's error code */
    call print_hex8
    mov $msg_newline, %si
    call print
    jmp halt

no_stage2:
    mov $msg_no_stage2, %si
    call print
    jmp halt

bad_stage2:
    mov $msg_bad_stage2, %si
    call print
    /* fall through */

.global halt
halt:
    cli
3:  hlt
    jmp 3b

/* ---------- Text output (also used by stage 2) ---------- */

/* print: writes the zero-terminated string at DS:SI. "\n" becomes "\r\n". */
.global print
print:
    push %ax
    push %si
4:  lodsb
    test %al, %al
    jz 5f
    cmp $10, %al                  /* "\n" ... */
    jne 6f
    mov $13, %al                  /* ... is sent as "\r\n" */
    call putc
    mov $10, %al
6:  call putc
    jmp 4b
5:  pop %si
    pop %ax
    ret

/* print_hex32: writes EAX as "0x" and 8 hex digits. */
.global print_hex32
print_hex32:
    push %eax
    push %ecx
    push %edx
    mov %eax, %edx
    mov $0x30, %al                /* "0" */
    call putc
    mov $0x78, %al                /* "x" */
    call putc
    mov $8, %cx
7:  rol $4, %edx
    mov %dl, %al
    call put_nibble
    loop 7b
    pop %edx
    pop %ecx
    pop %eax
    ret

/* print_hex8: writes AL as "0x" and 2 hex digits. */
.global print_hex8
print_hex8:
    push %ax
    push %ax
    mov $0x30, %al                /* "0" */
    call putc
    mov $0x78, %al                /* "x" */
    call putc
    pop %ax
    push %ax
    shr $4, %al
    call put_nibble
    pop %ax
    call put_nibble
    pop %ax
    ret

/* put_nibble: writes the low 4 bits of AL as one hex digit. */
put_nibble:
    and $0x0F, %al
    add $0x30, %al                /* 0-9 -> "0"-"9" */
    cmp $0x39, %al
    jbe putc
    add $7, %al                   /* 10-15 -> "A"-"F" */
    /* fall through */

/* putc: writes the character in AL to the screen and to COM1. */
putc:
    push %ax
    push %bx
    push %dx
    mov $0x0E, %ah               /* BIOS "teletype": write and move on */
    mov $0x0007, %bx             /* page 0, light grey */
    push %ax
    int $0x10
    pop %ax
    mov %al, %ah
    mov $0x3FD, %dx              /* wait until COM1 can take a byte */
8:  in %dx, %al
    test $0x20, %al              /* (no port at all reads 0xFF: no hang) */
    jz 8b
    mov %ah, %al
    mov $0x3F8, %dx
    out %al, %dx
    pop %dx
    pop %bx
    pop %ax
    ret

/* serial_init: COM1 at 38400 baud, 8 data bits, no parity, 1 stop bit.
   (Crimson OS sets the port up again its own way once it is running.) */
serial_init:
    mov $0x3F9, %dx
    mov $0x00, %al               /* no interrupts */
    out %al, %dx
    mov $0x3FB, %dx
    mov $0x80, %al               /* next two bytes set the speed */
    out %al, %dx
    mov $0x3F8, %dx
    mov $3, %al                  /* 115200 / 3 = 38400 baud */
    out %al, %dx
    mov $0x3F9, %dx
    mov $0, %al
    out %al, %dx
    mov $0x3FB, %dx
    mov $0x03, %al               /* 8N1 */
    out %al, %dx
    mov $0x3FA, %dx
    mov $0xC7, %al               /* FIFOs on and cleared */
    out %al, %dx
    mov $0x3FC, %dx
    mov $0x03, %al               /* DTR and RTS: "ready" */
    out %al, %dx
    ret

/* ---------- Data ---------- */
.global boot_drive
boot_drive:     .byte 0
chunk:          .word 0
.align 4
sectors_left:   .long 0
next_lba:       .long 0          /* in CD sectors, also from a stick */

/* The "disk address packet" INT 13h function 42h reads from. */
dap:            .byte 0x10, 0    /* its size, then a zero */
dap_count:      .word 0          /* sectors to read */
dap_off:        .word 0          /* where to: offset ... */
dap_seg:        .word 0          /* ... and segment */
dap_lba:        .long 0, 0       /* first sector (64-bit) */

msg_hello:      .asciz "Crimson OS loader\n"
msg_disk_error: .asciz "Couldn't read the CD or USB stick. BIOS error "
msg_no_stage2:  .asciz "loader.bin has no stage 2 (was the CD built with -boot-info-table?)\n"
msg_bad_stage2: .asciz "Stage 2 didn't load completely.\n"
.global msg_newline
msg_newline:    .asciz "\n"

    .org 2048                    /* exactly one CD sector; the build fails if we outgrow it */
