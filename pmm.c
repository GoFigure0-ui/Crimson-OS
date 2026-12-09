/* pmm.c — tracks every 4 KiB page of physical memory with one bit in a
   "bitmap": 1 = in use (or not RAM at all), 0 = free.

   Setup (pmm_init):
     1. Find the highest usable address, to know how many pages to track.
     2. Pick a spot for the bitmap itself in free RAM.
     3. Start with every page marked used, then mark the "Available" regions
        from the bootloader's memory map free.
     4. Mark used again anything that must never be handed out: the first
        MiB (BIOS data, VGA memory), the kernel, the bootloader's boot data, and the
        bitmap itself.

   Only memory below 4 GiB is used: that is all boot.s maps, and physical
   addresses are kept as 32-bit numbers. (Addresses are identity-mapped, so
   a physical address can be used directly as a pointer.) */

#include "pmm.h"
#include "memmap.h"
#include "string.h"
#include "thread.h"

#define MAX_ADDR     0x100000000ULL   /* 4 GiB */
#define MAX_RESERVED 16

extern char kernel_start[], kernel_end[];   /* from linker.ld */

static uint8_t *bitmap = 0;
static uint32_t total_pages = 0;   /* pages tracked by the bitmap, from address 0 */
static uint32_t usable_pages = 0;
static uint32_t free_pages = 0;
static uint32_t search_hint = 0;   /* where to start looking for a free page */

static struct { uint32_t start, end; } reserved[MAX_RESERVED];
static size_t reserved_count = 0;

static uint32_t align_up(uint32_t a)   { return (a + PAGE_SIZE - 1) & ~(uint32_t)(PAGE_SIZE - 1); }
static uint32_t align_down(uint32_t a) { return a & ~(uint32_t)(PAGE_SIZE - 1); }

static bool is_used(uint32_t p)  { return bitmap[p / 8] & (1 << (p % 8)); }
static void mark_used(uint32_t p) { bitmap[p / 8] |= (uint8_t)(1 << (p % 8)); }
static void mark_free(uint32_t p) { bitmap[p / 8] &= (uint8_t)~(1 << (p % 8)); }

static void add_reserved(uint32_t start, uint32_t end) {
    if (reserved_count < MAX_RESERVED && end > start) {
        reserved[reserved_count].start = start;
        reserved[reserved_count].end = end;
        reserved_count++;
    }
}

/* Does [start, end) touch a reserved range? If so, *skip_to is where it ends. */
static bool hits_reserved(uint32_t start, uint32_t end, uint32_t *skip_to) {
    for (size_t i = 0; i < reserved_count; i++) {
        if (start < reserved[i].end && end > reserved[i].start) {
            *skip_to = reserved[i].end;
            return true;
        }
    }
    return false;
}

/* A region from the map, clipped to below 4 GiB. False if nothing is left. */
static bool region_clipped(size_t i, uint64_t *base, uint64_t *end, uint32_t *type, bool *valid) {
    uint64_t len;
    if (!memmap_region(i, base, &len, type)) return false;
    *end = *base + len;
    if (*end > MAX_ADDR) *end = MAX_ADDR;
    *valid = *base < *end;
    return true;
}

bool pmm_init(void) {
    uint64_t base, end;
    uint32_t type;
    bool valid;

    /* 1. How much to track. */
    uint64_t top = 0;
    for (size_t i = 0; region_clipped(i, &base, &end, &type, &valid); i++)
        if (valid && type == 1 && end > top) top = end;
    if (top == 0) return false;
    total_pages = (uint32_t)(top >> 12);
    uint32_t bitmap_bytes = (total_pages + 7) / 8;

    /* Things the bitmap must not be placed on (and that are never handed out). */
    add_reserved(0, 0x100000);                                       /* first MiB */
    add_reserved((uint32_t)(uintptr_t)kernel_start, align_up((uint32_t)(uintptr_t)kernel_end));
    uint32_t bs[MEMMAP_BOOT_RANGES], be[MEMMAP_BOOT_RANGES];
    size_t nboot = memmap_boot_data(bs, be);
    for (size_t i = 0; i < nboot; i++) add_reserved(align_down(bs[i]), align_up(be[i]));

    /* 2. Find room for the bitmap in an available region. */
    for (size_t i = 0; !bitmap && region_clipped(i, &base, &end, &type, &valid); i++) {
        if (!valid || type != 1) continue;
        uint32_t cand = align_up((uint32_t)base);
        uint32_t limit = (uint32_t)(end - 1);         /* last usable byte (avoids overflow at 4 GiB) */
        uint32_t skip;
        while (cand <= limit && limit - cand + 1 >= bitmap_bytes) {
            if (hits_reserved(cand, cand + bitmap_bytes, &skip)) cand = align_up(skip);
            else { bitmap = (uint8_t *)(uintptr_t)cand; break; }
        }
    }
    if (!bitmap) return false;
    add_reserved((uint32_t)(uintptr_t)bitmap, align_up((uint32_t)(uintptr_t)bitmap + bitmap_bytes));

    /* 3. Everything used, then free the whole pages inside available regions. */
    memset(bitmap, 0xFF, bitmap_bytes);
    for (size_t i = 0; region_clipped(i, &base, &end, &type, &valid); i++) {
        if (!valid || type != 1) continue;
        uint32_t first = align_up((uint32_t)base) / PAGE_SIZE;
        uint32_t last  = (uint32_t)(end >> 12);       /* one past the last whole page */
        for (uint32_t p = first; p < last && p < total_pages; p++) mark_free(p);
    }
    /* Regions marked anything other than available win if the map overlaps itself. */
    for (size_t i = 0; region_clipped(i, &base, &end, &type, &valid); i++) {
        if (!valid || type == 1) continue;
        uint32_t first = (uint32_t)(base >> 12);
        uint64_t last64 = (end + PAGE_SIZE - 1) >> 12;
        for (uint32_t p = first; p < last64 && p < total_pages; p++) mark_used(p);
    }
    for (uint32_t p = 0; p < total_pages; p++) if (!is_used(p)) usable_pages++;

    /* 4. Protect the reserved ranges. */
    for (size_t i = 0; i < reserved_count; i++)
        for (uint32_t p = reserved[i].start / PAGE_SIZE; p < reserved[i].end / PAGE_SIZE && p < total_pages; p++)
            mark_used(p);
    for (uint32_t p = 0; p < total_pages; p++) if (!is_used(p)) free_pages++;

    search_hint = 0;
    return true;
}

static uint32_t pmm_alloc_pages_unlocked(uint32_t n) {
    if (!bitmap || n == 0 || n > free_pages) return 0;
    uint32_t run = 0;
    for (uint32_t p = 0; p < total_pages; p++) {
        run = is_used(p) ? 0 : run + 1;
        if (run == n) {
            uint32_t first = p - n + 1;
            for (uint32_t q = first; q <= p; q++) mark_used(q);
            free_pages -= n;
            return first * PAGE_SIZE;
        }
    }
    return 0;
}

static uint32_t pmm_alloc_page_unlocked(void) {
    if (!bitmap || free_pages == 0) return 0;
    /* Start at the hint and wrap around once. Whole bytes of 0xFF are skipped fast. */
    for (uint32_t i = 0; i < total_pages; ) {
        uint32_t p = (search_hint + i) % total_pages;
        if (p % 8 == 0 && bitmap[p / 8] == 0xFF && i + 8 <= total_pages) { i += 8; continue; }
        if (!is_used(p)) {
            mark_used(p);
            free_pages--;
            search_hint = p + 1;
            return p * PAGE_SIZE;
        }
        i++;
    }
    return 0;
}

/* Is [start, end) entirely inside RAM marked "Available", and nowhere the map
   marks as something else? The bitmap alone can't tell "allocated" apart from
   "not RAM at all", since both are 1s, so frees are checked against the map. */
static bool is_available_ram(uint64_t start, uint64_t end) {
    uint64_t base, rend;
    uint32_t type;
    bool valid, inside = false;
    for (size_t i = 0; region_clipped(i, &base, &rend, &type, &valid); i++) {
        if (!valid) continue;
        if (type == 1 && start >= base && end <= rend) inside = true;
        if (type != 1 && start < rend && end > base) return false;
    }
    return inside;
}

static bool pmm_free_pages_unlocked(uint32_t addr, uint32_t n) {
    if (!bitmap || addr % PAGE_SIZE != 0 || n == 0) return false;
    uint32_t first = addr / PAGE_SIZE;
    if (first >= total_pages || n > total_pages - first) return false;
    uint32_t skip;
    if (hits_reserved(addr, addr + n * PAGE_SIZE, &skip)) return false;  /* never free the kernel etc. */
    if (!is_available_ram(addr, (uint64_t)addr + (uint64_t)n * PAGE_SIZE)) return false;
    for (uint32_t p = first; p < first + n; p++)
        if (!is_used(p)) return false;                                   /* double free */
    for (uint32_t p = first; p < first + n; p++) mark_free(p);
    free_pages += n;
    if (first < search_hint) search_hint = first;
    return true;
}

static bool pmm_free_page_unlocked(uint32_t addr) {
    return pmm_free_pages(addr, 1);
}

uint32_t pmm_usable_pages(void)    { return usable_pages; }
uint32_t pmm_free_page_count(void) { return free_pages; }

/* ---------- Locked entry points ----------
   Threads may call these at the same time; each takes the lock around
   the real work above. */
uint32_t pmm_alloc_pages(uint32_t n) {
    uint64_t irq = irq_save();
    uint32_t result = pmm_alloc_pages_unlocked(n);
    irq_restore(irq);
    return result;
}

uint32_t pmm_alloc_page(void) {
    uint64_t irq = irq_save();
    uint32_t result = pmm_alloc_page_unlocked();
    irq_restore(irq);
    return result;
}

bool pmm_free_pages(uint32_t addr, uint32_t n) {
    uint64_t irq = irq_save();
    bool result = pmm_free_pages_unlocked(addr, n);
    irq_restore(irq);
    return result;
}

bool pmm_free_page(uint32_t addr) {
    uint64_t irq = irq_save();
    bool result = pmm_free_page_unlocked(addr);
    irq_restore(irq);
    return result;
}
