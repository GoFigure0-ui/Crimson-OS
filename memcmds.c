/* memcmds.c — a status command and a self-test for the page allocator and heap. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "memcmds.h"
#include "pmm.h"
#include "heap.h"
#include "console.h"
#include "string.h"

static void print_kib(uint32_t bytes) {
    kprint_dec(bytes / 1024);
    kprint(" KiB");
}

/* Pages * 4 KiB, without overflowing 32 bits on machines with 4 GiB or more. */
static void print_pages_kib(uint32_t pages) {
    kprint_dec(pages * 4);
    kprint(" KiB");
}

void cmd_mem_info(const char *args) {
    (void)args;
    uint32_t usable = pmm_usable_pages(), free = pmm_free_page_count();
    if (usable == 0) { kprint("The page allocator is not running.\n"); return; }

    kprint("Physical memory (4 KiB pages):\n");
    kprint("  usable  "); kprint_dec(usable); kprint(" pages ("); print_pages_kib(usable); kprint(")\n");
    kprint("  in use  "); kprint_dec(usable - free); kprint(" pages ("); print_pages_kib(usable - free); kprint(")\n");
    kprint("  free    "); kprint_dec(free); kprint(" pages ("); print_pages_kib(free); kprint(")\n");

    struct heap_stats s;
    if (!heap_get_stats(&s)) { kprint("The heap is not running.\n"); return; }
    kprint("Heap at "); kprint_hex(s.base); kprint(", "); print_kib(s.size); kprint(":\n");
    kprint("  used    "); kprint_dec(s.used_bytes); kprint(" bytes in ");
    kprint_dec(s.used_blocks); kprint(" blocks\n");
    kprint("  free    "); kprint_dec(s.free_bytes); kprint(" bytes in ");
    kprint_dec(s.free_blocks); kprint(" blocks (largest "); kprint_dec(s.largest_free); kprint(")\n");
}

/* ---------- Self-test ---------- */
static int failures;

static void check(bool ok, const char *what) {
    if (ok) return;
    failures++;
    console_set_color(0x0C);
    kprint("  FAIL: "); kprint(what); kputc('\n');
    console_set_color(0x0F);
}

static bool filled_with(const uint8_t *p, size_t n, uint8_t value) {
    for (size_t i = 0; i < n; i++) if (p[i] != value) return false;
    return true;
}

#define N_SMALL 64
#define N_BIG   16

void cmd_mem_test(const char *args) {
    (void)args;
    failures = 0;
    struct heap_stats before, after;
    if (!heap_get_stats(&before)) { kprint("The heap is not running.\n"); return; }
    uint32_t pages_before = pmm_free_page_count();

    kprint("Testing the page allocator...\n");
    uint32_t pages[8];
    for (int i = 0; i < 8; i++) {
        pages[i] = pmm_alloc_page();
        check(pages[i] != 0, "a page was allocated");
        check(pages[i] % PAGE_SIZE == 0, "pages are 4 KiB aligned");
        for (int j = 0; j < i; j++) check(pages[i] != pages[j], "every page is different");
        if (pages[i]) memset((void *)(uintptr_t)pages[i], 0xAB, PAGE_SIZE);   /* the memory is really usable */
    }
    uint32_t run = pmm_alloc_pages(4);
    check(run != 0, "4 contiguous pages were allocated");
    for (int i = 0; i < 8; i++) check(pmm_free_page(pages[i]), "a page was freed");
    check(pmm_free_pages(run, 4), "the 4-page run was freed");
    check(!pmm_free_page(pages[0]), "freeing a page twice is refused");
    check(!pmm_free_page(0x100000), "freeing the kernel's memory is refused");
    check(!pmm_free_page(0xB8000), "freeing video memory is refused");
    check(pmm_free_page_count() == pages_before, "all pages came back");

    kprint("Testing the heap...\n");
    uint8_t *small[N_SMALL], *big[N_BIG];
    size_t small_size[N_SMALL];

    /* Allocate blocks of assorted sizes and fill each with its own byte value. */
    for (int i = 0; i < N_SMALL; i++) {
        small_size[i] = 1 + (size_t)(i * 37) % 500;
        small[i] = kmalloc(small_size[i]);
        check(small[i] != NULL, "a small block was allocated");
        check(((uintptr_t)small[i] % 16) == 0, "blocks are 16-byte aligned");
        if (small[i]) memset(small[i], i, small_size[i]);
    }
    /* Free every other one, leaving holes... */
    for (int i = 0; i < N_SMALL; i += 2) { kfree(small[i]); small[i] = NULL; }
    /* ...then allocate bigger blocks, which must fit around the survivors. */
    for (int i = 0; i < N_BIG; i++) {
        big[i] = kmalloc(1000 + (size_t)i * 100);
        check(big[i] != NULL, "a big block was allocated");
        if (big[i]) memset(big[i], 0xEE, 1000 + (size_t)i * 100);
    }
    /* No allocation may have overwritten another. */
    for (int i = 1; i < N_SMALL; i += 2)
        if (small[i]) check(filled_with(small[i], small_size[i], (uint8_t)i), "existing data was left untouched");

    uint8_t *zeros = kzalloc(256);
    check(zeros && filled_with(zeros, 256, 0), "kzalloc returns zeroed memory");
    check(kmalloc(0x7FFFFFFF) == NULL, "an impossible request returns NULL");

    /* Free everything; merging should restore the heap exactly. */
    kfree(zeros);
    for (int i = 0; i < N_SMALL; i++) kfree(small[i]);
    for (int i = 0; i < N_BIG; i++) kfree(big[i]);
    check(heap_get_stats(&after), "the heap is intact");
    check(after.free_bytes == before.free_bytes && after.free_blocks == before.free_blocks,
          "freed blocks merged back together");

    if (failures == 0) {
        console_set_color(0x0A);
        kprint("All memory tests passed.\n");
    } else {
        console_set_color(0x0C);
        kprint_dec((uint32_t)failures); kprint(" check(s) failed.\n");
    }
    console_set_color(0x0F);
}
