CC            = i686-elf-gcc
AS            = i686-elf-as
GRUB_MKRESCUE = i686-elf-grub-mkrescue
CFLAGS        = -std=gnu99 -ffreestanding -O2 -Wall -Wextra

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
	$(CC) -T linker.ld -o $@ -ffreestanding -O2 -nostdlib $(OBJS) -lgcc

myos.iso: myos.bin grub.cfg
	mkdir -p isodir/boot/grub
	cp myos.bin isodir/boot/myos.bin
	cp grub.cfg isodir/boot/grub/grub.cfg
	$(GRUB_MKRESCUE) -o myos.iso isodir

# Optional: needs "brew install qemu". Serial output appears in Terminal.
run: myos.iso
	qemu-system-i386 -cdrom myos.iso -serial stdio

# Like run, but stops instead of rebooting on a crash and logs interrupts to qemu.log.
debug: myos.iso
	qemu-system-i386 -cdrom myos.iso -serial stdio -no-reboot -no-shutdown -d int,cpu_reset -D qemu.log

clean:
	rm -rf *.o myos.bin myos.iso isodir qemu.log

.PHONY: all run debug clean
