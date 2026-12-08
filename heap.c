/* heap.c — a "first fit" heap. The heap is one big run of pages, divided
   into blocks laid end to end. Each block starts with a 16-byte header:

       [header|data........][header|data....][header|data..............]

   kmalloc walks the blocks from the start and takes the first free one
   that's big enough, splitting off whatever is left over as a new free
   block. kfree marks a block free and merges it with free neighbors, so
   free space doesn't get chopped into ever-smaller pieces.

   The magic number in every header catches bad pointers and corruption:
   if a header doesn't have it, something wrote where it shouldn't. */

#include "heap.h"
#include "pmm.h"
#include "console.h"
#include "string.h"
#include "thread.h"

#define BLOCK_MAGIC 0xC0FFEE42
#define ALIGN       16          /* every allocation starts on a 16-byte boundary */

/* 16 bytes on a 32-bit build, 32 on a 64-bit one (pointers are bigger);
   either way a multiple of ALIGN, so the data after it stays aligned. */
struct block {
    uint32_t magic;
    uint32_t free;
    size_t size;                /* bytes of data after this header */
    struct block *prev;         /* previous block in memory, NULL for the first */
} __attribute__((aligned(ALIGN)));
_Static_assert(sizeof(struct block) % ALIGN == 0, "block header size must keep data aligned");

static struct block *heap_start = 0;
static uint8_t *heap_end = 0;

static struct block *next_block(struct block *b) {
    uint8_t *n = (uint8_t *)(b + 1) + b->size;
    return n < heap_end ? (struct block *)n : NULL;
}

static void corruption(const struct block *b) {
    console_set_color(0x0C);
    kprint("heap: corrupted block header at ");
    kprint_hex64((uint64_t)(uintptr_t)b);
    kprint("\n");
    console_set_color(0x0F);
}

static bool heap_init(uint32_t bytes) {
    uint32_t pages = bytes / PAGE_SIZE;
    uint32_t addr = pmm_alloc_pages(pages);
    if (!addr) return false;
    heap_start = (struct block *)(uintptr_t)addr;
    heap_end = (uint8_t *)(uintptr_t)addr + pages * PAGE_SIZE;
    heap_start->magic = BLOCK_MAGIC;
    heap_start->size  = pages * PAGE_SIZE - sizeof(struct block);
    heap_start->prev  = NULL;
    heap_start->free  = 1;
    return true;
}

bool memory_init(void) {
    if (!pmm_init()) {
        console_set_color(0x0E);
        kprint("Warning: page allocator could not start (no usable memory map).\n");
        console_set_color(0x0F);
        return false;
    }
    /* Try the full size first, then settle for less on a small machine. */
    if (!heap_init(HEAP_SIZE) && !heap_init(HEAP_SIZE / 4)) {
        console_set_color(0x0E);
        kprint("Warning: not enough contiguous memory for the heap.\n");
        console_set_color(0x0F);
        return false;
    }
    return true;
}

static void * kmalloc_unlocked(size_t size) {
    if (!heap_start || size == 0) return NULL;
    if (size > (size_t)(heap_end - (uint8_t *)heap_start)) return NULL;
    size = (size + ALIGN - 1) & ~(size_t)(ALIGN - 1);

    for (struct block *b = heap_start; b; b = next_block(b)) {
        if (b->magic != BLOCK_MAGIC) { corruption(b); return NULL; }
        if (!b->free || b->size < size) continue;

        /* Split if the leftover can hold a header plus at least ALIGN bytes. */
        if (b->size >= size + sizeof(struct block) + ALIGN) {
            struct block *rest = (struct block *)((uint8_t *)(b + 1) + size);
            rest->magic = BLOCK_MAGIC;
            rest->size  = b->size - size - sizeof(struct block);
            rest->prev  = b;
            rest->free  = 1;
            b->size = size;
            struct block *after = next_block(rest);
            if (after) after->prev = rest;
        }
        b->free = 0;
        return b + 1;
    }
    return NULL;  /* nothing big enough */
}

void *kzalloc(size_t size) {
    void *p = kmalloc(size);
    if (p) memset(p, 0, size);
    return p;
}

static void kfree_unlocked(void *ptr) {
    if (!ptr) return;
    struct block *b = (struct block *)ptr - 1;
    if ((uint8_t *)b < (uint8_t *)heap_start || (uint8_t *)ptr >= heap_end || b->magic != BLOCK_MAGIC) {
        console_set_color(0x0C);
        kprint("kfree: not a heap pointer: ");
        kprint_hex64((uint64_t)(uintptr_t)ptr);
        kprint("\n");
        console_set_color(0x0F);
        return;
    }
    if (b->free) {
        console_set_color(0x0C);
        kprint("kfree: double free of ");
        kprint_hex64((uint64_t)(uintptr_t)ptr);
        kprint("\n");
        console_set_color(0x0F);
        return;
    }
    b->free = 1;

    /* Merge with the next block if it's free. */
    struct block *n = next_block(b);
    if (n && n->free) {
        b->size += sizeof(struct block) + n->size;
        n->magic = 0;                       /* so a stale pointer to it is caught */
        struct block *after = next_block(b);
        if (after) after->prev = b;
    }
    /* Merge into the previous block if it's free. */
    if (b->prev && b->prev->free) {
        struct block *p = b->prev;
        p->size += sizeof(struct block) + b->size;
        b->magic = 0;
        struct block *after = next_block(p);
        if (after) after->prev = p;
    }
}

static bool heap_get_stats_unlocked(struct heap_stats *s) {
    if (!heap_start) return false;
    memset(s, 0, sizeof(*s));
    s->base = (uint32_t)(uintptr_t)heap_start;
    s->size = (uint32_t)(heap_end - (uint8_t *)heap_start);
    for (struct block *b = heap_start; b; b = next_block(b)) {
        if (b->magic != BLOCK_MAGIC) { corruption(b); return false; }
        if (b->free) {
            s->free_bytes += b->size;
            s->free_blocks++;
            if (b->size > s->largest_free) s->largest_free = b->size;
        } else {
            s->used_bytes += b->size;
            s->used_blocks++;
        }
    }
    return true;
}

/* ---------- Locked entry points ----------
   Threads may call these at the same time; each takes the lock around
   the real work above. */
void * kmalloc(size_t size) {
    uint64_t irq = irq_save();
    void * result = kmalloc_unlocked(size);
    irq_restore(irq);
    return result;
}

void kfree(void *ptr) {
    uint64_t irq = irq_save();
    kfree_unlocked(ptr);
    irq_restore(irq);
}

bool heap_get_stats(struct heap_stats *s) {
    uint64_t irq = irq_save();
    bool result = heap_get_stats_unlocked(s);
    irq_restore(irq);
    return result;
}
