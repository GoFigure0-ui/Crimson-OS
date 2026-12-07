CC            = i686-elf-gcc
AS            = i686-elf-as
GRUB_MKRESCUE = i686-elf-grub-mkrescue
CFLAGS        = -std=gnu99 -ffreestanding -O2 -Wall -Wextra

all: myos.iso

boot.o: boot.s
	$(AS) boot.s -o boot.o

kernel.o: kernel.c
	$(CC) $(CFLAGS) -c kernel.c -o kernel.o

myos.bin: boot.o kernel.o linker.ld
	$(CC) -T linker.ld -o myos.bin -ffreestanding -O2 -nostdlib boot.o kernel.o -lgcc

myos.iso: myos.bin grub.cfg
	mkdir -p isodir/boot/grub
	cp myos.bin isodir/boot/myos.bin
	cp grub.cfg isodir/boot/grub/grub.cfg
	$(GRUB_MKRESCUE) -o myos.iso isodir

clean:
	rm -rf *.o myos.bin myos.iso isodir

.PHONY: all clean
