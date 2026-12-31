# How Crimson OS boots

Since Edition 7 V5, Crimson OS's CD (`myos.iso`, built by `make`) starts with
Crimson OS's own bootloader, in this folder. Up to Ed7 V4.1 it started with GRUB. GRUB still works:
`make iso-grub` builds `myos-grub.iso`, and `make run-grub` starts it. The
kernel can't tell the difference, except in `about`, which names the loader.

The loader is for PCs that start the old way ("BIOS" or "legacy" boot),
from a CD or (since Edition 11 V2) a USB stick. That's how QEMU and the UTM
machine start by default. It doesn't do UEFI-only machines.

## What happens, step by step

1. **The BIOS** finds the CD's boot record (El Torito, "no emulation"
   mode), copies the first 2 KB of `/boot/loader.bin` to address `0x7C00`
   and jumps there, in 16-bit real mode.
2. **Stage 1** (`stage1.s`, exactly those 2 KB) reads the rest of
   `loader.bin` to `0x8400`, using the BIOS's "extended read" (INT 13h,
   function 42h). It knows where the file is on the CD because `xorriso`
   writes that into bytes 8-63 when it builds the CD (`-boot-info-table`).
   It checks that the file arrived whole (it ends with `MYLD`), then jumps
   to stage 2.
3. **Stage 2** (`stage2.s`) switches to 32-bit protected mode and calls
   `loader_main()` in `loader.c`. Everything after this is in C. When the C
   code needs the BIOS (which only works in real mode), `bios_int()` drops
   back to real mode for the call and returns.
4. **`loader.c`**:
   - switches on the **A20 line**, so memory above 1 MiB is really there
     (asking the BIOS, then port `0x92`, then the keyboard controller);
   - asks the BIOS for the **memory map** (E820);
   - finds `/boot/myos.bin` by reading the CD's folders (ISO 9660) and
     copies the kernel's parts to where its ELF headers say (1 MiB);
   - loads the **files Crimson OS looks up by name**, each on a 4 KB boundary
     after the kernel, with a percentage while it goes:

     | File on the CD   | Name Crimson OS knows it by | Needed?                    |
     |------------------|-----------------------|----------------------------|
     | `/boot/apps.bin` | `apps`                | yes                        |
     | `/boot/ai-do.myai` | `ai-do`             | no                         |
     | `/boot/ai.myai`  | `ai-model`            | no                         |
     | `/boot/ai.kv`    | `ai-kv`               | no                         |

     An optional file is left out if it doesn't fit, or if less than 256 MB
     would be left for Crimson OS and its programs. With 512 MB, `do` has its
     model but `ai` doesn't; with 1 GB both do. The kernel keeps at most 5
     files safe (`MEMMAP_BOOT_RANGES` in `memmap.h`).
     (GRUB stops with "out of memory" instead.)
   - picks a **graphics screen** through the graphics card's BIOS (VBE):
     the size the kernel asks for in its Multiboot header (1280 x 720,
     32 bits per pixel), else the same list `grub.cfg` tries, else the
     best mode on offer, else text mode;
   - fills in the **Multiboot information** and jumps to the kernel's
     `_start` (in `boot.s`) exactly as GRUB does: 32-bit protected mode,
     `EAX = 0x2BADB002`, `EBX` = the address of the information.

Messages go to the screen and to the serial port (COM1). Once the screen is
in graphics mode, only the serial port shows them. If something goes
wrong, the loader says what and stops, e.g. `Can't start Crimson OS: /boot/myos.bin
isn't on the CD`.

## From a USB stick (Edition 11 V2)

`myos.iso` works on both. A CD's first 32 KB are unused, and that's exactly where
a PC looks on a stick, so `tools/mkusb.py` puts `mbr.s` there, with a partition
table (some BIOSes only start a stick that has one).

1. The BIOS copies the stick's first 512 bytes (`mbr.s`) to `0x7C00`. It moves
   itself to `0x0600`, reads stage 1 to `0x7C00`, sets its `from_usb` byte, and
   jumps there. From then on it's the same loader.
2. Sectors on a stick are 512 bytes, not 2048, so with `from_usb` set the loader
   asks the BIOS for four times as many, four times as far.
3. The loader gives the kernel the word `usb` on its command line. Crimson OS then
   leaves the PC's own disks alone (`ata.c` refuses every read and write), and
   keeps your files in memory. `grub.cfg` does the same for the GRUB image.

**`make usb` makes `crimson-usb.img`, the image to use for a stick.** It's the same,
except that the loader always says `usb`. That matters because some PCs can show a
stick as a CD: then `mbr.s` never runs, and with the ISO Crimson OS would think it's in
a CD drive and use the PC's disk.

## Keys while it loads (Edition 11 V2)

The AI's files are about 290 MB, which can take minutes from a stick on an old PC.

- **N** starts Crimson OS without the AI, also when it's halfway through loading it.
- **Q** starts it without the sound card.

After that, the start screen names what it's busy with, small under the logo. A step
that takes longer than 4 seconds counts them. If the seconds stop as well, the whole PC
hangs, not just that step.

## Where things are in memory

| Address             | What                                                 |
|---------------------|------------------------------------------------------|
| below `0x7C00`      | the loader's stack                                   |
| `0x7C00`-`0x83FF`   | stage 1                                              |
| `0x8400`-...        | stage 2 (all of the loader must stay below 64 KB)    |
| `0x10000`           | the Multiboot information (120 bytes, like GRUB's)   |
| `0x10100`           | its memory map                                       |
| `0x10E00`           | its list of files                                    |
| `0x11000`           | the loader's name, then the files' names             |
| `0x16000`, `0x16200`| the graphics card's VBE information, the mode's details |
| `0x11F00`           | the kernel's command line (`usb`, `noai`, `nosound`) |
| `0x20000`-`0x2F7FF` | CD sectors arrive here first, 62 KB at a time        |
| `0x100000` (1 MiB)  | the kernel, then the files                           |

Everything the kernel is handed (apart from the files themselves) is below
1 MiB, which Crimson OS never gives out (`pmm.c`), so it can't be overwritten
later. That matters for the files' names: Crimson OS compares them every time a
program starts.

## Two things that differ from the Multiboot specification

- **The colour layout** of the screen is at offset 112 of the Multiboot
  information, not 110 as the specification says. That's where GRUB puts
  it, and `gfx.c` reads it there.
- **File names on the CD.** The loader reads the plain ISO 9660 names
  (capitals, ending in `;1`) and compares them ignoring case. `xorriso`
  is run with `-l` so they aren't cut short (`ai.myai` would otherwise be
  `AI.MYA`).

## Building and trying it

```
make            # myos.iso, booted by Crimson OS's loader
make run        # start it in QEMU (1 GB, so the AI fits)
make iso-grub   # myos-grub.iso, booted by GRUB
make run-grub
```

The loader is built with the i686 tools (`i686-elf-as`, `-gcc`, `-ld`),
since it's 16- and 32-bit code, and `xorriso` makes the CD.
