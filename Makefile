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

# The AI's maths (llm.c) is the one file that uses floating point (SSE).
# thread.c saves the SSE registers when it switches threads; interrupt
# handlers don't touch them, since everything else is built without.
# -fno-math-errno lets sqrtf be a single instruction instead of a call.
# -fno-tree-vectorize: plain code turned out faster than SSE vector code
# under emulation (QEMU, as in UTM on a Mac with Apple silicon).
llm.o: llm.c llm.h
	$(CC) $(filter-out -mgeneral-regs-only,$(CFLAGS)) -msse2 -fno-math-errno -fno-tree-vectorize -c $< -o $@

%.o: %.s
	$(AS) $< -o $@

myos.bin: $(OBJS) linker.ld
	$(CC) $(LDFLAGS) -o $@ $(OBJS) -lgcc

# ---------- Programs (Edition 7) ----------
# Each apps/<name>.c becomes a program, linked with libmyos at USER_BASE
# (apps/app.ld), and all of them are bundled into apps.bin for the CD.
# -fpie: code that finds its data relative to itself (needed so far above
# the first 2 GiB). Programs may use floating point (MyOS saves it).
APP_CFLAGS  = -std=gnu99 -ffreestanding -O2 -Wall -Wextra -fpie -fno-stack-protector
APP_SOURCES = $(filter-out apps/libmyos.c apps/libui.c,$(wildcard apps/*.c))
APP_BINS    = $(APP_SOURCES:apps/%.c=apps/build/%)
WINDOW_APPS = calendar,files,paint                 # these open a window: "apps" in the sidebar (comma-separated)

apps/build/%: apps/%.c apps/libmyos.c apps/libui.c apps/myos.h apps/crt0.s apps/app.ld
	mkdir -p apps/build
	$(CC) $(APP_CFLAGS) -nostdlib -static -no-pie -Wl,-T,apps/app.ld -Wl,-z,max-page-size=0x1000 \
		-o $@ apps/crt0.s $< apps/libmyos.c apps/libui.c -lgcc

apps.bin: $(APP_BINS) tools/mkapps.py
	python3 -I tools/mkapps.py $@ --window "$(strip $(WINDOW_APPS))" $(APP_BINS)

# The built-in AI's model, made by tools/export.py and tools/mkmodel.c (see
# tools/README-ai.md). If it's missing, the ISO is built without it and
# the 'ai' and 'do' commands say so.
AI_MODEL = model-src/smollm2-135m.myai
AI_KV    = model-src/ai.kv

myos.iso: myos.bin grub.cfg apps.bin $(wildcard $(AI_MODEL) $(AI_KV))
	mkdir -p isodir/boot/grub
	cp myos.bin isodir/boot/myos.bin
	cp apps.bin isodir/boot/apps.bin
	cp grub.cfg isodir/boot/grub/grub.cfg
	if [ -f "$(AI_MODEL)" ]; then cp "$(AI_MODEL)" isodir/boot/ai.myai; else rm -f isodir/boot/ai.myai; fi
	if [ -f "$(AI_KV)" ]; then cp "$(AI_KV)" isodir/boot/ai.kv; else rm -f isodir/boot/ai.kv; fi
	$(GRUB_MKRESCUE) -o myos.iso isodir

# Optional: needs "brew install qemu". Serial output appears in Terminal.
run: myos.iso
	qemu-system-x86_64 -cdrom myos.iso -serial stdio

# Like run, but stops instead of rebooting on a crash and logs interrupts to qemu.log.
debug: myos.iso
	qemu-system-x86_64 -cdrom myos.iso -serial stdio -no-reboot -no-shutdown -d int,cpu_reset -D qemu.log

# ---------- MyOS's own bootloader (in progress; GRUB still builds myos.iso) ----------
# boot/ holds a BIOS bootloader for CDs: stage 1 (the 2 KB the BIOS loads)
# and stage 2, linked into one plain binary, boot/loader.bin. It's 16- and
# 32-bit code, so it uses the i686 tools. `make loader-iso` builds a CD that
# boots it; `make run-loader` starts that CD in QEMU.
# (A static pattern rule, so make 3.81 doesn't use the kernel's %.o: %.s.)
LOADER_AS   = i686-elf-as
LOADER_LD   = i686-elf-ld
LOADER_OBJS = boot/stage1.o boot/stage2.o

$(LOADER_OBJS): boot/%.o: boot/%.s
	$(LOADER_AS) $< -o $@

boot/loader.bin: $(LOADER_OBJS) boot/loader.ld
	$(LOADER_LD) -T boot/loader.ld -o $@ $(LOADER_OBJS)

# -b: the boot file; -no-emul-boot: start it as a program, not a floppy
# image; -boot-load-size 4: the BIOS loads 4 x 512 bytes (stage 1);
# -boot-info-table: write where loader.bin is into its bytes 8-63.
myos-loader.iso: boot/loader.bin
	rm -rf loaderdir
	mkdir -p loaderdir/boot
	cp boot/loader.bin loaderdir/boot/loader.bin
	xorriso -as mkisofs -quiet -R -J -o $@ \
		-b boot/loader.bin -c boot/boot.cat -no-emul-boot -boot-load-size 4 -boot-info-table \
		loaderdir

loader-iso: myos-loader.iso

run-loader: myos-loader.iso
	qemu-system-x86_64 -cdrom myos-loader.iso -serial stdio

clean:
	rm -rf *.o myos.bin myos.iso isodir qemu.log apps.bin apps/build
	rm -rf boot/*.o boot/loader.bin loaderdir myos-loader.iso

.PHONY: all run debug clean loader-iso run-loader
