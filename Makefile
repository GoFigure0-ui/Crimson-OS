CC            = x86_64-elf-gcc
AS            = x86_64-elf-as
AR            = x86_64-elf-ar
# Only for `make iso-grub` (the default CD uses boot/, MyOS's own loader).
# The i686 GRUB is fine: it boots on any PC BIOS and can load a 64-bit kernel.
GRUB_MKRESCUE = i686-elf-grub-mkrescue

# -mno-red-zone: 64-bit code may normally use 128 bytes below the stack
#   pointer without reserving them; an interrupt would overwrite them.
# -mgeneral-regs-only: no SSE/floating point, whose registers the interrupt
#   handlers don't save (and which we never switched on).
# -fstack-protector-strong (Ed7 V10): a canary below return addresses
#   catches stack overflows (hardening.c sets it and handles a failure).
CFLAGS        = -std=gnu99 -ffreestanding -O2 -Wall -Wextra -mno-red-zone -mgeneral-regs-only -fstack-protector-strong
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

# These run while the canary's value is being set, so they can't check it.
kernel.o hardening.o: CFLAGS += -fno-stack-protector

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
APP_CFLAGS  = -std=gnu99 -ffreestanding -O2 -Wall -Wextra -fpie -fstack-protector-strong
APP_SOURCES = $(filter-out apps/libmyos.c apps/libui.c,$(wildcard apps/*.c))
APP_BINS    = $(APP_SOURCES:apps/%.c=apps/build/%)
WINDOW_APPS = browser,calendar,editor,files,mixer,paint                 # these open a window: "apps" in the sidebar (comma-separated)

apps/build/%: apps/%.c apps/libmyos.c apps/libui.c apps/myos.h apps/crt0.s apps/app.ld
	mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -Iapps $(APP_EXTRA) -nostdlib -static -no-pie -Wl,-T,apps/app.ld -Wl,-z,max-page-size=0x1000 \
		-o $@ apps/crt0.s $< apps/libmyos.c apps/libui.c $(APP_LIBS) -lgcc

# ---------- HTTPS for programs (Edition 8 V4) ----------
# Mbed TLS (third_party/mbedtls, Apache-2.0) with Crimson OS's settings
# (apps/tls), the small C library it needs (apps/libc), and the trusted root
# certificates (third_party/certs), all in apps/build/libtls.a. Only the
# programs in TLS_APPS link it, with apps/web (Ed8 V5): getting pages and
# reading HTML, shared by fetch and the Browser.
TLS_APPS    = fetch browser
WEB_SRC     = apps/web/web.c apps/web/html.c apps/web/dom.c apps/web/css.c apps/web/layout.c apps/web/paint.c \
              apps/web/image.c apps/web/webp.c apps/web/vp8.c apps/web/cookies.c apps/web/svg.c
TLS_INC     = -Iapps/libc/include -Iapps/tls -Ithird_party/mbedtls/include -Iapps/build \
              '-DMBEDTLS_USER_CONFIG_FILE="crimson_tls_config.h"'
TLS_SRC     = $(wildcard third_party/mbedtls/library/*.c) apps/tls/tls_platform.c apps/libc/libc.c apps/libc/libm.c
TLS_OBJ     = $(TLS_SRC:%.c=apps/build/tls/%.o)
apps/build/tls/%.o: %.c apps/tls/crimson_tls_config.h $(wildcard apps/libc/include/*.h)
	mkdir -p $(dir $@)
	$(CC) -std=gnu99 -ffreestanding -O2 -fpie -fstack-protector-strong -ffunction-sections -fdata-sections \
		-Ithird_party/mbedtls/library $(TLS_INC) -c $< -o $@
apps/build/libtls.a: $(TLS_OBJ)
	rm -f $@
	$(AR) rcs $@ $^
apps/build/cacerts.h: third_party/certs/cacert.pem tools/mkcerts.py
	mkdir -p apps/build
	python3 -I tools/mkcerts.py $< $@
$(TLS_APPS:%=apps/build/%): apps/build/libtls.a apps/build/cacerts.h $(WEB_SRC) $(wildcard apps/web/*.h)
$(TLS_APPS:%=apps/build/%): APP_EXTRA = $(TLS_INC) -Iapps -Iapps/web -Ithird_party/stb -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--no-relax
$(TLS_APPS:%=apps/build/%): APP_LIBS = $(WEB_SRC) apps/build/libtls.a

# ---------- JavaScript for the Browser (Edition 8 V8) ----------
# QuickJS (third_party/quickjs, MIT) as apps/build/libjs.a; only the
# programs in JS_APPS link it.
JS_APPS  = browser
JS_SRC   = $(addprefix third_party/quickjs/,quickjs.c libregexp.c libunicode.c cutils.c dtoa.c)
JS_OBJ   = $(JS_SRC:%.c=apps/build/js/%.o)
JS_FLAGS = -std=gnu11 -ffreestanding -O2 -fpie -fstack-protector-strong -ffunction-sections -fdata-sections \
           -D__CRIMSON__ -DCONFIG_VERSION='"2026-06-04"' -Iapps/libc/include -Ithird_party/quickjs
apps/build/js/%.o: %.c $(wildcard third_party/quickjs/*.h) $(wildcard apps/libc/include/*.h)
	mkdir -p $(dir $@)
	$(CC) $(JS_FLAGS) -w -c $< -o $@
apps/build/libjs.a: $(JS_OBJ)
	rm -f $@
	$(AR) rcs $@ $^
apps/build/js_prelude.h: apps/web/prelude.js tools/mkprelude.py
	mkdir -p apps/build
	python3 -I tools/mkprelude.py $< $@
$(JS_APPS:%=apps/build/%): apps/build/libjs.a apps/web/js.c apps/build/js_prelude.h
$(JS_APPS:%=apps/build/%): APP_EXTRA = $(TLS_INC) -Iapps -Iapps/web -Ithird_party/stb -isystem third_party/quickjs -D__CRIMSON__ \
	-ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--no-relax
$(JS_APPS:%=apps/build/%): APP_LIBS = $(WEB_SRC) apps/web/js.c apps/build/libjs.a apps/build/libtls.a

# ---------- Windows programs (Edition 9) ----------
# winrun runs Windows programs (.exe, PE32+) with Crimson's own versions of
# the Windows functions (apps/winrun); it is several files, so it has its
# own rule. The test .exe files in tests/win are made by the same x86_64-elf
# tools in PE mode (ld -m i386pep), linked against a stand-in kernel32.dll
# that only tells the linker the names; on the CD they have no extension,
# like every program.
WINRUN_SRC = apps/winrun/main.c apps/winrun/kernel32.c apps/winrun/ucrt.c apps/winrun/printf.c apps/winrun/missing.s \
             apps/winrun/path.c apps/winrun/file.c apps/winrun/stdio.c apps/winrun/user32.c apps/winrun/gdi32.c apps/winrun/memory.c apps/winrun/threads.c apps/winrun/exc.c apps/winrun/controls.c apps/winrun/dialog.c
apps/build/winrun: $(WINRUN_SRC) apps/winrun/win.h apps/winrun/wnd.h apps/libmyos.c apps/libui.c apps/myos.h apps/crt0.s apps/app.ld
	mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -Iapps -Iapps/winrun -nostdlib -static -no-pie -Wl,-T,apps/app.ld -Wl,-z,max-page-size=0x1000 \
		-o $@ apps/crt0.s $(WINRUN_SRC) apps/libmyos.c apps/libui.c -lgcc

PE_LD     = x86_64-elf-ld -m i386pep
PE_CFLAGS = -std=gnu99 -ffreestanding -O2 -Wall -Wextra -fno-asynchronous-unwind-tables -fno-ident -mno-red-zone -mcmodel=large
WIN_TESTS = winhello winmissing
WIN_TEST_BINS = $(WIN_TESTS:%=apps/build/%)
apps/build/win/kernel32.dll: tests/win/kernel32_stub.c
	mkdir -p $(dir $@)
	$(CC) $(PE_CFLAGS) -c $< -o apps/build/win/kernel32_stub.o
	$(PE_LD) --shared --export-all-symbols -o $@ apps/build/win/kernel32_stub.o
$(WIN_TEST_BINS): apps/build/%: tests/win/%.c apps/build/win/kernel32.dll
	$(CC) $(PE_CFLAGS) -c $< -o apps/build/win/$*.o
	$(PE_LD) --subsystem console --dynamicbase --entry start -o $@ apps/build/win/$*.o apps/build/win/kernel32.dll

# (Ed9 V2) Ordinary Windows programs, built unchanged by the standard
# MinGW-w64 compiler (Homebrew: mingw-w64), with its own C runtime start-up.
# Without that compiler they are left off the CD (with a note).
MINGW_CC    := $(shell command -v x86_64-w64-mingw32-gcc 2>/dev/null)
MINGW_TESTS  = hellowin wintls wcwin linewin filewin boxwin beepwin guiwin msgwin memwin thrwin excwin ctlwin notewin calcwin
MINGW_GUI    = guiwin msgwin ctlwin notewin calcwin   # (Ed9 V6) built as Windows GUI programs (-mwindows)
MINGW_CXX_TESTS = throwwin                     # (Ed9 V9) C++, its library built in
ifneq ($(MINGW_CC),)
MINGW_TEST_BINS = $(MINGW_TESTS:%=apps/build/%) $(MINGW_CXX_TESTS:%=apps/build/%)
else
$(info Note: x86_64-w64-mingw32-gcc not found, so the MinGW test programs ($(MINGW_TESTS)) aren't on the CD.)
endif
$(filter-out $(MINGW_CXX_TESTS:%=apps/build/%),$(MINGW_TEST_BINS)): apps/build/%: tests/win/%.c
	mkdir -p $(dir $@)
	$(if $(wildcard tests/win/$*.rc),$(MINGW_CC:gcc=windres) tests/win/$*.rc -O coff -o $@.res.o)
	$(MINGW_CC) -O2 -Wall -Wextra $(if $(filter $*,$(MINGW_GUI)),-mwindows) -s -o $@.exe $< $(if $(wildcard tests/win/$*.rc),$@.res.o) -lcomdlg32
	@# winrun has the newer C runtime (UCRT), which this compiler uses by default; an older
	@# MinGW that defaults to msvcrt.dll would build programs needing functions winrun lacks.
	@$(MINGW_CC:gcc=objdump) -p $@.exe | grep -q 'api-ms-win-crt-' || \
		{ echo "$@: built for msvcrt.dll, not UCRT; Crimson needs a UCRT MinGW (Homebrew's mingw-w64 is one)."; rm -f $@.exe; exit 1; }
	mv $@.exe $@
	rm -f $@.res.o
$(MINGW_CXX_TESTS:%=apps/build/%): apps/build/%: tests/win/%.cpp
	mkdir -p $(dir $@)
	$(MINGW_CC:gcc=g++) -O2 -Wall -Wextra -static-libgcc -static-libstdc++ -s -o $@.exe $<
	mv $@.exe $@

CD_BINS = $(APP_BINS) apps/build/winrun $(WIN_TEST_BINS) $(MINGW_TEST_BINS) $(EXTRA_CD_BINS)   # (EXTRA_CD_BINS: test-only builds)

# Which programs are on the CD, written down only when the list changes, so
# leaving out EXTRA_CD_BINS after a test build rebuilds the CD's list too.
apps/build/cd_bins.list: FORCE
	@mkdir -p apps/build
	@echo '$(CD_BINS)' | cmp -s - $@ || echo '$(CD_BINS)' > $@
FORCE:
.PHONY: FORCE

apps.bin: $(CD_BINS) tools/mkapps.py apps/build/cd_bins.list
	python3 -I tools/mkapps.py $@ --window "$(strip $(WINDOW_APPS))" $(CD_BINS)

# (Ed7 V10) Every program's fingerprint, compiled into the kernel (signing.c):
# programs the kernel didn't come with, or that changed, are spotted.
apps/build/signed_apps.h: $(CD_BINS) tools/mksigned.py apps/build/cd_bins.list
	python3 -I tools/mksigned.py $@ $(CD_BINS)
signing.o: apps/build/signed_apps.h
apps/build/eq_table.h: tools/mkeq.py
	mkdir -p apps/build
	python3 -I tools/mkeq.py $@
sound.o: apps/build/eq_table.h

# ---------- Downloadable programs (Edition 8 V7) ----------
# The Crimson OS key: the public half (keys/, in git) is built into the
# kernel; the secret half stays on this Mac (SIGN_KEY, never in git), and
# signs programs. `make signing-key` makes a pair, once.
SIGN_KEY   ?= $(HOME)/.crimson/signing.key
CRIMSON_PUB = keys/crimson-signing.pub
apps/build/crimson_key.h: $(CRIMSON_PUB) tools/mkkey.py
	mkdir -p apps/build
	python3 -I tools/mkkey.py $< $@
programs.o: apps/build/crimson_key.h

tools/build/crimson-sign: tools/crimson-sign.c ed25519.c ed25519.h package.h
	mkdir -p tools/build
	cc -O2 -Wall -Wextra -DED25519_SIGNING -iquote . -o $@ tools/crimson-sign.c ed25519.c

signing-key: tools/build/crimson-sign
	mkdir -m 700 -p $(dir $(SIGN_KEY))
	tools/build/crimson-sign key $(SIGN_KEY) $(CRIMSON_PUB)

# Programs that aren't on the CD but can be downloaded (apps/dl): `make
# packages` packs them into dist/programs as .crimson files, signed or
# not, and `make serve` shares that folder for the Browser to download
# from (SERVE_ADDR: 127.0.0.1:8080 for QEMU, 192.168.64.1:8080 for UTM).
DL_SIGNED   = stopwatch
DL_UNSIGNED = peek
DL_WINDOWED = stopwatch
PUBLISHER   = Nicholas Totev
ABOUT_stopwatch = A stopwatch: start, stop, laps.
ABOUT_peek      = A test program: tries to look at your files, the clipboard and the internet, and says what it was allowed.
SERVE_ADDR ?= 127.0.0.1:8080
apps/build/dl/%: apps/dl/%.c apps/libmyos.c apps/libui.c apps/myos.h apps/crt0.s apps/app.ld
	mkdir -p apps/build/dl
	$(CC) $(APP_CFLAGS) -Iapps -nostdlib -static -no-pie -Wl,-T,apps/app.ld -Wl,-z,max-page-size=0x1000 \
		-o $@ apps/crt0.s $< apps/libmyos.c apps/libui.c -lgcc
dist/programs/%.crimson: apps/build/dl/% tools/build/crimson-sign
	mkdir -p dist/programs
	tools/build/crimson-sign pack $< $* $(if $(filter $*,$(DL_WINDOWED)),1,0) "$(PUBLISHER)" "$(ABOUT_$*)" $@ \
		$(if $(filter $*,$(DL_SIGNED)),$(SIGN_KEY))
packages: $(DL_SIGNED:%=dist/programs/%.crimson) $(DL_UNSIGNED:%=dist/programs/%.crimson)
serve: packages
	python3 -I tools/serve.py dist/programs $(SERVE_ADDR)
.PHONY: packages serve signing-key

# The built-in AI's two models (`ai`'s and `do`'s), made by tools/export.py and tools/mkmodel.c (see
# tools/README-ai.md). If one is missing, the ISO is built without it and
# that command says so.
AI_MODEL = model-src/smollm2-135m.myai
AI_DO    = model-src/crimson-do.myai
AI_KV    = model-src/ai.kv

# Which of them there are, with sizes and dates, written down only when that
# changes: a model put in with an older date, or taken away, makes a new CD.
AI_LIST  = apps/build/ai_files.list
$(AI_LIST): FORCE
	@mkdir -p apps/build
	@for f in $(AI_MODEL) $(AI_DO) $(AI_KV); do if [ -f $$f ]; then ls -lLT $$f 2>/dev/null || ls -lL --full-time $$f; else echo "no $$f"; fi; done > $@.new
	@if cmp -s $@.new $@; then rm $@.new; else mv $@.new $@; fi

# ---------- The bootloader (boot/, see boot/README.md) ----------
# MyOS's own BIOS bootloader for CDs: stage 1 (the 2 KB the BIOS loads)
# and stage 2 (stage2.s and loader.c), linked into one plain binary,
# boot/loader.bin. It's 16- and 32-bit code, so it uses the i686 tools.
# (Explicit and static pattern rules, so make 3.81 doesn't use the
# kernel's %.o rules for these.)
LOADER_AS     = i686-elf-as
LOADER_CC     = i686-elf-gcc
LOADER_LD     = i686-elf-ld
# -Os: small (the loader must stay below 64 KB); no position-independent
# code, stack protector or unwind tables: nothing here would provide them.
LOADER_CFLAGS = -std=gnu99 -ffreestanding -Os -Wall -Wextra -fno-pic \
                -fno-stack-protector -fno-asynchronous-unwind-tables
LOADER_ASM    = boot/stage1.o boot/stage2.o
LOADER_OBJS   = $(LOADER_ASM) boot/loader.o

$(LOADER_ASM): boot/%.o: boot/%.s
	$(LOADER_AS) $< -o $@

boot/loader.o: boot/loader.c
	$(LOADER_CC) $(LOADER_CFLAGS) -c $< -o $@

boot/loader.bin: $(LOADER_OBJS) boot/loader.ld
	$(LOADER_LD) -T boot/loader.ld -o $@ $(LOADER_OBJS)

# (Ed11 V2) The first sector, for when the image is on a USB stick. It runs at 0x600.
boot/mbr.bin: boot/mbr.s
	$(LOADER_AS) $< -o boot/mbr.o
	$(LOADER_LD) -Ttext 0x600 -e _start --oformat binary -o $@ boot/mbr.o

# ---------- The CD ----------
# myos.iso boots with MyOS's own loader. It holds the kernel, the programs
# and (if built) the AI's files, under the names the loader looks for.
# -l: full file names (up to 31 characters) in the plain ISO 9660 names
# the loader reads, so ai.myai isn't cut to AI.MYA;
# -b: the boot file; -no-emul-boot: start it as a program, not a floppy
# image; -boot-load-size 4: the BIOS loads 4 x 512 bytes (stage 1);
# -boot-info-table: write where loader.bin is into its bytes 8-63.
myos.iso: boot/loader.bin boot/mbr.bin tools/mkusb.py myos.bin apps.bin $(AI_LIST)
	rm -rf isodir
	mkdir -p isodir/boot
	cp boot/loader.bin isodir/boot/loader.bin
	cp myos.bin isodir/boot/myos.bin
	cp apps.bin isodir/boot/apps.bin
	if [ -f "$(AI_MODEL)" ]; then cp "$(AI_MODEL)" isodir/boot/ai.myai; fi
	if [ -f "$(AI_DO)" ]; then cp "$(AI_DO)" isodir/boot/ai-do.myai; fi
	if [ -f "$(AI_KV)" ]; then cp "$(AI_KV)" isodir/boot/ai.kv; fi
	xorriso -as mkisofs -quiet -l -R -J -o $@ \
		-b boot/loader.bin -c boot/boot.cat -no-emul-boot -boot-load-size 4 -boot-info-table \
		isodir
	python3 -I tools/mkusb.py $@ boot/mbr.bin

# (Ed11 V2) The same, for USB sticks: `make usb`. It never touches the PC's own disks.
crimson-usb.img: myos.iso boot/mbr.bin tools/mkusb.py
	python3 -I tools/mkusb.py myos.iso boot/mbr.bin $@
usb: crimson-usb.img
.PHONY: usb

# The same CD booted by GRUB instead (as up to Edition 7): `make iso-grub`.
# MyOS works with either; grub.cfg loads the same files by the same names.
myos-grub.iso: myos.bin grub.cfg apps.bin $(AI_LIST)
	rm -rf isodir-grub
	mkdir -p isodir-grub/boot/grub
	cp myos.bin isodir-grub/boot/myos.bin
	cp apps.bin isodir-grub/boot/apps.bin
	cp grub.cfg isodir-grub/boot/grub/grub.cfg
	if [ -f "$(AI_MODEL)" ]; then cp "$(AI_MODEL)" isodir-grub/boot/ai.myai; fi
	if [ -f "$(AI_DO)" ]; then cp "$(AI_DO)" isodir-grub/boot/ai-do.myai; fi
	if [ -f "$(AI_KV)" ]; then cp "$(AI_KV)" isodir-grub/boot/ai.kv; fi
	$(GRUB_MKRESCUE) -o $@ isodir-grub

iso-grub: myos-grub.iso

# Optional: needs "brew install qemu". Serial output appears in Terminal.
# 1 GB, so the AI's files (about 290 MB) and its memory fit; QEMU's default is 128 MB.
run: myos.iso
	qemu-system-x86_64 -m 1G -cdrom myos.iso -serial stdio

run-grub: myos-grub.iso
	qemu-system-x86_64 -m 1G -cdrom myos-grub.iso -serial stdio

# Like run, but stops instead of rebooting on a crash and logs interrupts to qemu.log.
debug: myos.iso
	qemu-system-x86_64 -m 1G -cdrom myos.iso -serial stdio -no-reboot -no-shutdown -d int,cpu_reset -D qemu.log

clean:
	rm -rf *.o myos.bin myos.iso isodir qemu.log apps.bin apps/build
	rm -rf boot/*.o boot/loader.bin boot/mbr.bin crimson-usb.img myos-grub.iso isodir-grub

.PHONY: all run run-grub debug clean iso-grub
