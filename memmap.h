/* memmap.h — the memory map the bootloader hands the kernel at boot. */
#ifndef MEMMAP_H
#define MEMMAP_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define MULTIBOOT_BOOTLOADER_MAGIC 0x2BADB002

/* Saves the bootloader's information; returns false if it's missing or invalid. */
bool memmap_init(uint32_t magic, uint32_t info_addr);
void memmap_print(void);

/* For the page allocator: region i of the map (false when i is past the end). */
bool memmap_region(size_t i, uint64_t *base, uint64_t *len, uint32_t *type);

/* Where the bootloader's information, memory map and loaded files sit in memory, so
   the allocator can avoid handing those bytes out. Fills up to
   MEMMAP_BOOT_RANGES [start, end) ranges and returns how many. */
#define MEMMAP_BOOT_RANGES 8
size_t memmap_boot_data(uint32_t starts[MEMMAP_BOOT_RANGES], uint32_t ends[MEMMAP_BOOT_RANGES]);

/* File i that the bootloader loaded alongside the kernel (a "module"): where it is.
   False if there's no such file. */
bool memmap_module(size_t i, uint32_t *start, uint32_t *end);
/* The same, found by its name: the word after the file in grub.cfg's
   "module" line, e.g. "apps", or the name in boot/loader.c's list (not the
   file's own name). */
bool memmap_module_find(const char *name, uint32_t *start, uint32_t *end);

/* The bootloader's name, as it gave it (e.g. "MyOS loader" or "GRUB 2.12"),
   or "an unknown bootloader" if it gave none. */
const char *memmap_loader_name(void);

/* (Ed11 V2) Crimson OS runs from a USB stick: the PC's own disks are left alone. */
bool memmap_from_usb(void);
/* A word on the kernel's command line: "noai", "nosound" (keys pressed while the loader was busy). */
bool memmap_option(const char *word);

#endif
