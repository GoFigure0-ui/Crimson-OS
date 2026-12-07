/* pmm.h — the physical memory manager: hands out RAM one 4 KiB page at a time. */
#ifndef PMM_H
#define PMM_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define PAGE_SIZE 4096

bool     pmm_init(void);            /* needs memmap_init() to have succeeded */

uint32_t pmm_alloc_page(void);      /* address of a free page, or 0 if none left */
bool     pmm_free_page(uint32_t addr);

/* n pages in a row, e.g. for a DMA buffer or the heap. 0 if no run is long enough. */
uint32_t pmm_alloc_pages(uint32_t n);
bool     pmm_free_pages(uint32_t addr, uint32_t n);

uint32_t pmm_usable_pages(void);    /* all RAM the allocator manages */
uint32_t pmm_free_page_count(void); /* how much of it is still free */

#endif
