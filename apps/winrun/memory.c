/* memory.c — Windows programs' memory (Ed9 V7): VirtualAlloc and friends,
   heaps (HeapAlloc, the C runtime's malloc), and the old Local/Global
   functions. Written for Crimson from what the functions are documented
   to do.

   Reserved memory comes from Crimson (vm_alloc in libmyos): a range of
   addresses first, then pages committed in it. Crimson never makes such
   memory runnable: code comes only from the program's sealed image, so a
   program can't write code and then run it (which also means programs
   that make their own code as they run, "JIT compilers", don't work).

   Heaps: every block has a 48-byte header in front of it, ending with a
   magic number. Small blocks come from libmyos's malloc; big ones (256 KB
   and up) are reserved memory of their own, so freeing one really gives
   the memory back. Each heap keeps a list of its blocks, so destroying a
   heap frees them all. */
#include "win.h"

#define ERROR_ACCESS_DENIED     5
#define ERROR_INVALID_HANDLE    6
#define ERROR_NOT_ENOUGH_MEMORY 8
#define ERROR_INVALID_PARAMETER 87
#define ERROR_INVALID_ADDRESS   487

/* Windows' page protections, as Crimson's 1 read / 2 write / 4 run. */
#define PAGE_NOACCESS 0x01
#define PAGE_READONLY 0x02
#define PAGE_READWRITE 0x04
#define PAGE_WRITECOPY 0x08
#define PAGE_EXECUTE 0x10
#define PAGE_EXECUTE_READ 0x20
#define PAGE_EXECUTE_READWRITE 0x40
#define PAGE_EXECUTE_WRITECOPY 0x80
#define PAGE_GUARD 0x100
#define MEM_COMMIT   0x1000
#define MEM_RESERVE  0x2000
#define MEM_DECOMMIT 0x4000
#define MEM_RELEASE  0x8000
#define MEM_FREE     0x10000
#define MEM_PRIVATE  0x20000
#define MEM_RESET    0x80000
#define MEM_IMAGE    0x1000000

static DWORD to_page_flags(int prot) {
    if (prot & 4) return prot & 2 ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    if (prot & 2) return PAGE_READWRITE;
    return prot & 1 ? PAGE_READONLY : PAGE_NOACCESS;
}
static int wants_write(DWORD flags) {
    return (flags & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}
static int wants_run(DWORD flags) {
    return (flags & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}
/* Crimson's protection for reserved memory: VM_NONE, VM_READ or
   VM_READ_WRITE; -1 for anything runnable or unknown. (PAGE_GUARD is
   ignored: Crimson's stacks grow by themselves.) */
static int vm_prot(DWORD flags) {
    flags &= ~(DWORD)PAGE_GUARD & 0xFF;
    if (wants_run(flags)) return -1;
    if (flags == PAGE_NOACCESS) return VM_NONE;
    if (flags == PAGE_READONLY) return VM_READ;
    if (flags == PAGE_READWRITE || flags == PAGE_WRITECOPY) return VM_READ_WRITE;
    return -2;
}

/* Said once, so the person running it knows why it may fail. */
static void refuse_runnable(void) {
    static int told;
    if (told) return;
    told = 1;
    print("["); print(win_program);
    print(" asked for memory it could write and then run as code. Crimson doesn't allow that, so it may not work.]\n");
}

static int in_image(u64 a) { return a >= (u64)win_image && a < (u64)win_image + win_image_size; }

/* ---------- VirtualAlloc and friends ---------- */
static WINAPI void *VirtualAlloc(void *addr, u64 size, DWORD type, DWORD flags) {
    if (type & MEM_RESET) return addr;           /* "contents no longer needed": nothing to do */
    int how = (type & MEM_RESERVE ? VM_RESERVE : 0) | (type & MEM_COMMIT ? VM_COMMIT : 0);
    int prot = vm_prot(flags);
    if (prot == -1) { refuse_runnable(); k32_set_last_error(ERROR_ACCESS_DENIED); return 0; }
    if (!how || prot < 0 || !size) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    if (how == VM_COMMIT && !addr) how |= VM_RESERVE;   /* (Windows does both, then) */
    long r = vm_alloc((unsigned long)addr, (unsigned long)size, how, prot);
    if (r < 0) {
        k32_set_last_error(r == -1 ? (addr ? ERROR_INVALID_ADDRESS : ERROR_INVALID_PARAMETER) : ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    return (void *)r;
}
static WINAPI BOOL VirtualFree(void *addr, u64 size, DWORD type) {
    long r;
    if (type == MEM_RELEASE) {
        if (size) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
        r = vm_release((unsigned long)addr);
    } else if (type == MEM_DECOMMIT) r = vm_decommit((unsigned long)addr, (unsigned long)size);
    else { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    if (r < 0) { k32_set_last_error(ERROR_INVALID_ADDRESS); return 0; }
    return 1;
}
/* The ...Ex versions, for this program only (GetCurrentProcess() is -1). */
static WINAPI void *VirtualAllocEx(HANDLE proc, void *addr, u64 size, DWORD type, DWORD flags) {
    if (proc != (HANDLE)-1) { k32_set_last_error(ERROR_ACCESS_DENIED); return 0; }
    return VirtualAlloc(addr, size, type, flags);
}
static WINAPI BOOL VirtualFreeEx(HANDLE proc, void *addr, u64 size, DWORD type) {
    if (proc != (HANDLE)-1) { k32_set_last_error(ERROR_ACCESS_DENIED); return 0; }
    return VirtualFree(addr, size, type);
}

/* Its image: MinGW's start-up code makes a part writable for a moment to
   fix addresses in it, then puts it back. Crimson lets data pages do
   that; code never changes, and nothing becomes runnable. Reserved
   memory: read, read-write or no access. */
static WINAPI BOOL VirtualProtect(void *addr, u64 size, DWORD flags, DWORD *old) {
    u64 a = (u64)addr, img = (u64)win_image;
    if (!size) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    if (!in_image(a)) {
        int prot = vm_prot(flags);
        if (prot == -1) { refuse_runnable(); k32_set_last_error(ERROR_ACCESS_DENIED); return 0; }
        if (prot < 0) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
        long r = vm_protect((unsigned long)a, (unsigned long)size, prot);
        if (r < 0) { k32_set_last_error(ERROR_INVALID_ADDRESS); return 0; }
        if (old) *old = to_page_flags((int)r);
        return 1;
    }
    if (size > img + win_image_size - a) { k32_set_last_error(ERROR_INVALID_ADDRESS); return 0; }
    u64 first = (a - img) / 4096, last = (a + size - 1 - img) / 4096;
    if (old) *old = to_page_flags(win_page_prot[first]);
    int code = 0;
    for (u64 p = first; p <= last; p++) if (win_page_prot[p] & 4) code = 1;
    if (code) {
        /* Asking code to stay as it is (read and run) is fine; anything else isn't. */
        if (flags == PAGE_EXECUTE_READ || flags == PAGE_EXECUTE) return 1;
        k32_set_last_error(ERROR_ACCESS_DENIED);
        return 0;
    }
    int w = wants_write(flags);
    if (win_protect(addr, (long)size, w) < 0) { k32_set_last_error(ERROR_ACCESS_DENIED); return 0; }
    for (u64 p = first; p <= last; p++) win_page_prot[p] = (BYTE)(1 | (w ? 2 : 0));
    return 1;
}
static WINAPI BOOL VirtualProtectEx(HANDLE proc, void *addr, u64 size, DWORD flags, DWORD *old) {
    if (proc != (HANDLE)-1) { k32_set_last_error(ERROR_ACCESS_DENIED); return 0; }
    return VirtualProtect(addr, size, flags, old);
}

struct memory_info {                             /* MEMORY_BASIC_INFORMATION (64-bit), 48 bytes */
    void *base, *allocation_base;
    DWORD allocation_protect; WORD partition, pad1;
    u64 region_size;
    DWORD state, protect, type, pad2;
};

static WINAPI u64 VirtualQuery(const void *addr, struct memory_info *mi, u64 len) {
    u64 a = (u64)addr, img = (u64)win_image;
    if (!mi || len < sizeof *mi) { k32_set_last_error(24); return 0; }        /* ERROR_BAD_LENGTH */
    for (unsigned i = 0; i < sizeof *mi; i++) ((BYTE *)mi)[i] = 0;
    if (in_image(a)) {
        u64 page = (a - img) / 4096, pages = win_image_size / 4096, end = page;
        int prot = win_page_prot[page];
        while (end < pages && win_page_prot[end] == prot) end++;
        mi->base = (void *)(img + page * 4096);
        mi->allocation_base = win_image;
        mi->allocation_protect = PAGE_EXECUTE_WRITECOPY;
        mi->region_size = (end - page) * 4096;
        mi->state = MEM_COMMIT;
        mi->protect = to_page_flags(prot);
        mi->type = MEM_IMAGE;
        return sizeof *mi;
    }
    struct vm_info v;
    if (vm_query((unsigned long)a, &v) < 0) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    mi->base = (void *)v.base;
    mi->region_size = v.size;
    if (v.state == 0) { mi->state = MEM_FREE; mi->protect = PAGE_NOACCESS; return sizeof *mi; }
    mi->allocation_base = (void *)v.alloc_base;
    mi->allocation_protect = PAGE_READWRITE;
    mi->type = MEM_PRIVATE;
    mi->state = v.state == 2 ? MEM_COMMIT : MEM_RESERVE;
    mi->protect = v.state == 2 ? to_page_flags((int)v.prot) : 0;
    return sizeof *mi;
}

/* SYSTEM_INFO: one x64 processor, 4 KB pages, reservations on 64 KB. */
static WINAPI void GetSystemInfo(BYTE *si) {
    if (!si) return;
    for (int i = 0; i < 48; i++) si[i] = 0;
    *(WORD *)si = 9;                             /* PROCESSOR_ARCHITECTURE_AMD64 */
    *(DWORD *)(si + 4) = 4096;
    *(u64 *)(si + 8)  = 0x8000000000ull;         /* where programs' memory starts on Crimson */
    *(u64 *)(si + 16) = 0x8FFFFFFFFFull;         /* and ends (64 GB) */
    *(u64 *)(si + 24) = 1;
    *(DWORD *)(si + 32) = 1;
    *(DWORD *)(si + 36) = 8664;                  /* PROCESSOR_AMD_X8664 */
    *(DWORD *)(si + 40) = 65536;
    *(WORD *)(si + 44) = 6;
}

/* PROCESS_MEMORY_COUNTERS (72 bytes, or 80 for the _EX one): how much
   memory it uses, as Crimson's Monitor counts it. */
static WINAPI BOOL K32GetProcessMemoryInfo(HANDLE proc, BYTE *pmc, DWORD cb) {
    static u64 peak;
    if (proc != (HANDLE)-1 || !pmc || cb < 72) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    struct vm_info v;
    vm_query(0, &v);                             /* (fails for address 0, but fills in process_kb) */
    u64 bytes = (u64)v.process_kb * 1024;
    if (bytes > peak) peak = bytes;
    for (DWORD i = 4; i < cb && i < 80; i++) pmc[i] = 0;
    *(DWORD *)pmc = cb >= 80 ? 80 : 72;
    *(u64 *)(pmc + 8)  = peak;                   /* PeakWorkingSetSize */
    *(u64 *)(pmc + 16) = bytes;                  /* WorkingSetSize */
    *(u64 *)(pmc + 56) = bytes;                  /* PagefileUsage (committed) */
    *(u64 *)(pmc + 64) = peak;                   /* PeakPagefileUsage */
    if (cb >= 80) *(u64 *)(pmc + 72) = bytes;    /* PrivateUsage */
    return 1;
}

/* ---------- Heaps ---------- */
#define HEAP_MAGIC   0x5045414843524d43ull       /* not an address a pointer could hold */
#define HEAP_ID      0x48455031u
#define BIG_BLOCK    (256u << 10)
#define HEAP_NO_SERIALIZE 0x1
#define HEAP_ZERO_MEMORY  0x8
#define HEAP_REALLOC_IN_PLACE_ONLY 0x10

struct heap;
struct hblock {                                  /* 48 bytes, before each block */
    struct hblock *prev, *next;
    struct heap *heap;
    u64 size, room;                              /* asked for; fits */
    u64 magic;                                   /* last, right before the block */
};
struct heap { DWORD id, flags; struct hblock *first; u64 count; };
static struct heap process_heap = { HEAP_ID, 0, 0, 0 };
static struct lock heap_lock = LOCK_INIT;        /* (Ed9 V8) the heaps' block lists */

/* The block's header, or NULL if p isn't a heap block (memory from
   winrun's own malloc, say: then the C runtime falls back to that). */
static struct hblock *header_of(const void *p) {
    if (!p || ((u64)p & 15)) return 0;
    const u64 *m = (const u64 *)p - 1;
    if (*m != HEAP_MAGIC) return 0;
    struct hblock *b = (struct hblock *)p - 1;
    return b->heap && b->heap->id == HEAP_ID ? b : 0;
}
static int heap_ok(HANDLE h) { return h && ((struct heap *)h)->id == HEAP_ID; }

static void *heap_alloc(struct heap *h, u64 size, int zero) {
    if (size > ((u64)1 << 40)) return 0;
    u64 need = sizeof(struct hblock) + (size ? size : 1);
    struct hblock *b;
    u64 room;
    if (need >= BIG_BLOCK) {
        u64 bytes = (need + 4095) & ~(u64)4095;
        long r = vm_alloc(0, bytes, VM_RESERVE | VM_COMMIT, VM_READ_WRITE);
        if (r < 0) return 0;
        b = (struct hblock *)r;
        room = bytes - sizeof *b;
        zero = 0;                                /* (fresh pages are zeroed) */
    } else {
        b = malloc((long)need);
        if (!b) return 0;
        room = (u64)malloc_size(b) - sizeof *b;
    }
    b->heap = h; b->size = size; b->room = room; b->magic = HEAP_MAGIC;
    lock_take(&heap_lock);
    b->prev = 0; b->next = h->first;
    if (h->first) h->first->prev = b;
    h->first = b;
    h->count++;
    lock_give(&heap_lock);
    if (zero) for (u64 i = 0; i < size; i++) ((BYTE *)(b + 1))[i] = 0;
    return b + 1;
}
static void heap_free_block(struct hblock *b) {
    struct heap *h = b->heap;
    lock_take(&heap_lock);
    if (b->prev) b->prev->next = b->next; else h->first = b->next;
    if (b->next) b->next->prev = b->prev;
    h->count--;
    b->magic = 0;
    lock_give(&heap_lock);
    if (b->room + sizeof *b >= BIG_BLOCK && ((u64)b & 0xFFFF) == 0 && vm_release((unsigned long)b) == 0) return;
    free(b);
}
static void *heap_realloc(struct heap *h, void *p, u64 size, DWORD flags) {
    struct hblock *b = header_of(p);
    if (!b) return 0;
    if (size <= b->room) {                       /* fits where it is */
        if ((flags & HEAP_ZERO_MEMORY) && size > b->size)
            for (u64 i = b->size; i < size; i++) ((BYTE *)p)[i] = 0;
        b->size = size;
        return p;
    }
    if (flags & HEAP_REALLOC_IN_PLACE_ONLY) return 0;
    BYTE *n = heap_alloc(h, size, 0);
    if (!n) return 0;
    for (u64 i = 0; i < b->size; i++) n[i] = ((BYTE *)p)[i];
    if (flags & HEAP_ZERO_MEMORY) for (u64 i = b->size; i < size; i++) n[i] = 0;
    heap_free_block(b);
    return n;
}

static WINAPI HANDLE GetProcessHeap(void) { return &process_heap; }
static WINAPI DWORD GetProcessHeaps(DWORD n, HANDLE *out) { if (n >= 1 && out) out[0] = &process_heap; return 1; }
static WINAPI HANDLE HeapCreate(DWORD options, u64 initial, u64 max) {
    (void)initial; (void)max;
    struct heap *h = malloc(sizeof *h);
    if (!h) { k32_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return 0; }
    h->id = HEAP_ID; h->flags = options; h->first = 0; h->count = 0;
    return h;
}
static WINAPI BOOL HeapDestroy(HANDLE hh) {
    struct heap *h = hh;
    if (!heap_ok(h) || h == &process_heap) { k32_set_last_error(ERROR_INVALID_HANDLE); return 0; }
    for (;;) {
        lock_take(&heap_lock);
        struct hblock *b = h->first;
        lock_give(&heap_lock);
        if (!b) break;
        heap_free_block(b);
    }
    h->id = 0;
    free(h);
    return 1;
}
static WINAPI void *HeapAlloc(HANDLE h, DWORD flags, u64 size) {
    if (!heap_ok(h)) { k32_set_last_error(ERROR_INVALID_HANDLE); return 0; }
    void *p = heap_alloc(h, size, (flags | ((struct heap *)h)->flags) & HEAP_ZERO_MEMORY);
    if (!p) k32_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return p;
}
static WINAPI BOOL HeapFree(HANDLE h, DWORD flags, void *p) {
    (void)flags;
    if (!p) return 1;
    struct hblock *b = header_of(p);
    if (!heap_ok(h) || !b) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    heap_free_block(b);                          /* (from its own heap, whichever was named) */
    return 1;
}
static WINAPI void *HeapReAlloc(HANDLE h, DWORD flags, void *p, u64 size) {
    if (!heap_ok(h) || !header_of(p)) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    void *n = heap_realloc(header_of(p)->heap, p, size, flags);
    if (!n) k32_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return n;
}
static WINAPI u64 HeapSize(HANDLE h, DWORD flags, const void *p) {
    (void)flags;
    struct hblock *b = header_of(p);
    if (!heap_ok(h) || !b) { k32_set_last_error(ERROR_INVALID_PARAMETER); return (u64)-1; }
    return b->size;
}
static WINAPI BOOL HeapValidate(HANDLE h, DWORD flags, const void *p) {
    (void)flags;
    return heap_ok(h) && (!p || header_of(p));
}
static WINAPI BOOL HeapLock(HANDLE h)   { return heap_ok(h); }     /* (one thread for now) */
static WINAPI BOOL HeapUnlock(HANDLE h) { return heap_ok(h); }
static WINAPI u64 HeapCompact(HANDLE h, DWORD flags) { (void)flags; return heap_ok(h) ? BIG_BLOCK : 0; }
static WINAPI BOOL HeapSetInformation(HANDLE h, int cls, void *info, u64 len) {
    (void)h; (void)cls; (void)info; (void)len;
    return 1;                                    /* (hints only) */
}
static WINAPI BOOL HeapQueryInformation(HANDLE h, int cls, void *info, u64 len, u64 *ret) {
    if (!heap_ok(h) || cls != 0 || !info || len < 4) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    *(DWORD *)info = 2;                          /* HeapCompatibilityInformation: "low-fragmentation" */
    if (ret) *ret = 4;
    return 1;
}

/* ---------- Local and Global (16-bit Windows' names, still used) ----------
   Crimson's blocks never move, so a handle is the block itself. */
#define LMEM_MOVEABLE 0x2
#define LMEM_ZEROINIT 0x40
static WINAPI void *LocalAlloc(DWORD flags, u64 size) {
    void *p = heap_alloc(&process_heap, size, (flags & LMEM_ZEROINIT) != 0);
    if (!p) k32_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return p;
}
static WINAPI void *LocalFree(void *p) {
    if (!p) return 0;
    struct hblock *b = header_of(p);
    if (!b) { k32_set_last_error(ERROR_INVALID_HANDLE); return p; }
    heap_free_block(b);
    return 0;
}
static WINAPI void *LocalReAlloc(void *p, u64 size, DWORD flags) {
    if (!header_of(p)) { k32_set_last_error(ERROR_INVALID_HANDLE); return 0; }
    void *n = heap_realloc(header_of(p)->heap, p, size, (flags & LMEM_ZEROINIT) ? HEAP_ZERO_MEMORY : 0);
    if (!n) k32_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return n;
}
static WINAPI u64 LocalSize(void *p) { struct hblock *b = header_of(p); return b ? b->size : 0; }
static WINAPI void *LocalLock(void *p) { return p; }
static WINAPI BOOL LocalUnlock(void *p) { (void)p; k32_set_last_error(0); return 0; }
static WINAPI void *LocalHandle(void *p) { return p; }

/* ---------- For the C runtime (ucrt.c): malloc is the process heap ----------
   A block winrun itself made with libmyos's malloc (strdup, say) has no
   header: those fall back to libmyos. */
void *win_malloc(u64 n) { return heap_alloc(&process_heap, n, 0); }
void win_free(void *p) {
    if (!p) return;
    struct hblock *b = header_of(p);
    if (b) heap_free_block(b); else free(p);
}
u64 win_msize(void *p) {
    struct hblock *b = header_of(p);
    return b ? b->size : (u64)malloc_size(p);
}
void *win_realloc(void *p, u64 n) {
    if (header_of(p)) return heap_realloc(header_of(p)->heap, p, n, 0);
    BYTE *q = win_malloc(n);                     /* (from libmyos: move it onto the heap) */
    if (!q) return 0;
    u64 have = (u64)malloc_size(p);
    for (u64 i = 0; i < have && i < n; i++) q[i] = ((BYTE *)p)[i];
    free(p);
    return q;
}

static const struct win_export mem_list[] = {
    { "kernel32", "GetProcessHeap",            (void *)GetProcessHeap },
    { "kernel32", "GetProcessHeaps",           (void *)GetProcessHeaps },
    { "kernel32", "GetSystemInfo",             (void *)GetSystemInfo },
    { "kernel32", "GetNativeSystemInfo",       (void *)GetSystemInfo },
    { "kernel32", "GlobalAlloc",               (void *)LocalAlloc },
    { "kernel32", "GlobalFree",                (void *)LocalFree },
    { "kernel32", "GlobalHandle",              (void *)LocalHandle },
    { "kernel32", "GlobalLock",                (void *)LocalLock },
    { "kernel32", "GlobalReAlloc",             (void *)LocalReAlloc },
    { "kernel32", "GlobalSize",                (void *)LocalSize },
    { "kernel32", "GlobalUnlock",              (void *)LocalUnlock },
    { "kernel32", "HeapAlloc",                 (void *)HeapAlloc },
    { "kernel32", "HeapCompact",               (void *)HeapCompact },
    { "kernel32", "HeapCreate",                (void *)HeapCreate },
    { "kernel32", "HeapDestroy",               (void *)HeapDestroy },
    { "kernel32", "HeapFree",                  (void *)HeapFree },
    { "kernel32", "HeapLock",                  (void *)HeapLock },
    { "kernel32", "HeapQueryInformation",      (void *)HeapQueryInformation },
    { "kernel32", "HeapReAlloc",               (void *)HeapReAlloc },
    { "kernel32", "HeapSetInformation",        (void *)HeapSetInformation },
    { "kernel32", "HeapSize",                  (void *)HeapSize },
    { "kernel32", "HeapUnlock",                (void *)HeapUnlock },
    { "kernel32", "HeapValidate",              (void *)HeapValidate },
    { "kernel32", "K32GetProcessMemoryInfo",   (void *)K32GetProcessMemoryInfo },
    { "psapi",    "GetProcessMemoryInfo",      (void *)K32GetProcessMemoryInfo },
    { "kernel32", "LocalAlloc",                (void *)LocalAlloc },
    { "kernel32", "LocalFree",                 (void *)LocalFree },
    { "kernel32", "LocalHandle",               (void *)LocalHandle },
    { "kernel32", "LocalLock",                 (void *)LocalLock },
    { "kernel32", "LocalReAlloc",              (void *)LocalReAlloc },
    { "kernel32", "LocalSize",                 (void *)LocalSize },
    { "kernel32", "LocalUnlock",               (void *)LocalUnlock },
    { "kernel32", "VirtualAlloc",              (void *)VirtualAlloc },
    { "kernel32", "VirtualAllocEx",            (void *)VirtualAllocEx },
    { "kernel32", "VirtualFree",               (void *)VirtualFree },
    { "kernel32", "VirtualFreeEx",             (void *)VirtualFreeEx },
    { "kernel32", "VirtualProtect",            (void *)VirtualProtect },
    { "kernel32", "VirtualProtectEx",          (void *)VirtualProtectEx },
    { "kernel32", "VirtualQuery",              (void *)VirtualQuery },
};
const struct win_module mem_module = { mem_list, sizeof mem_list / sizeof *mem_list };

/* The process heap's handle, for the process block (main.c). */
HANDLE win_process_heap(void) { return &process_heap; }
