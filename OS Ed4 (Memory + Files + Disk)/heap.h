/* heap.h — kmalloc/kfree: memory in any size, carved out of pages from the PMM. */
#ifndef HEAP_H
#define HEAP_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define HEAP_SIZE (4 * 1024 * 1024)   /* 4 MiB */

/* Sets up the page allocator and the heap, printing a warning if either
   fails. Call once at boot, after memmap_init(). */
bool memory_init(void);

void *kmalloc(size_t size);   /* NULL if out of memory; memory is not cleared */
void *kzalloc(size_t size);   /* like kmalloc, but filled with zeros */
void  kfree(void *ptr);       /* kfree(NULL) is allowed and does nothing */

struct heap_stats {
    uint32_t base, size;          /* where the heap is and how big */
    uint32_t used_bytes, used_blocks;
    uint32_t free_bytes, free_blocks;
    uint32_t largest_free;        /* biggest single allocation that would succeed */
};
bool heap_get_stats(struct heap_stats *s);

#endif
