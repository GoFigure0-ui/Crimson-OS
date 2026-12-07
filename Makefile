CC            = x86_64-elf-gcc
AS            = x86_64-elf-as
# The i686 GRUB is fine: it boots on any PC BIOS and can load a 64-bit kernel.
GRUB_MKRESCUE = i686-elf-grub-mkrescue

# -mno-red-zone: 64-bit code may normally use 128 bytes below the stack
#   pointer without reserving them; an interrupt would overwrite them.
# -mgeneral-regs-only: no SSE/floating point, whose registers the interrupt
#   handlers don't save (and which we never switched on).
CFLAGS        = -std=gnu99 -ffreestanding -O2 -Wall -Wextra -mno-red-zone -mgeneral-regs-only
# 64-bit linkers align sections to 2 MiB by default, which would push the
# Multiboot header past the first 8 KiB of the file, where GRUB looks for it.
LDFLAGS       = -T linker.ld -ffreestanding -O2 -nostdlib -Wl,-z,max-page-size=0x1000

# Every .c and .s file in this folder gets built and linked in.
C_SOURCES   = $(wildcard *.c)
ASM_SOURCES = $(wildcard *.s)
HEADERS     = $(wildcard *.h)
OBJS        = $(ASM_SOURCES:.s=.o) $(C_SOURCES:.c=.o)

all: myos.iso

%.o: %.c $(HEADERS)
	$(CC) $(CFLAGS) -c $< -o $@

%.o: %.s
	$(AS) $< -o $@

myos.bin: $(OBJS) linker.ld
	$(CC) $(LDFLAGS) -o $@ $(OBJS) -lgcc

myos.iso: myos.bin grub.cfg
	mkdir -p isodir/boot/grub
	cp myos.bin isodir/boot/myos.bin
	cp grub.cfg isodir/boot/grub/grub.cfg
	$(GRUB_MKRESCUE) -o myos.iso isodir

# Optional: needs "brew install qemu". Serial output appears in Terminal.
run: myos.iso
	qemu-system-x86_64 -cdrom myos.iso -serial stdio

# Like run, but stops instead of rebooting on a crash and logs interrupts to qemu.log.
debug: myos.iso
	qemu-system-x86_64 -cdrom myos.iso -serial stdio -no-reboot -no-shutdown -d int,cpu_reset -D qemu.log

clean:
	rm -rf *.o myos.bin myos.iso isodir qemu.log

.PHONY: all run debug clean
