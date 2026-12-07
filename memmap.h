/* memmap.h — the memory map GRUB hands the kernel at boot. */
#ifndef MEMMAP_H
#define MEMMAP_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define MULTIBOOT_BOOTLOADER_MAGIC 0x2BADB002

/* Saves GRUB's information; returns false if it's missing or invalid. */
bool memmap_init(uint32_t magic, uint32_t info_addr);
void memmap_print(void);

/* For the page allocator: region i of the map (false when i is past the end). */
bool memmap_region(size_t i, uint64_t *base, uint64_t *len, uint32_t *type);

/* Where GRUB's information and memory map sit in memory, so the allocator
   can avoid handing those bytes out. Fills up to 2 [start, end) ranges and
   returns how many. */
size_t memmap_boot_data(uint32_t starts[2], uint32_t ends[2]);

#endif
