/* libmyos.c — a program's side of MyOS's system calls, plus a few helpers.
   Each system call is "int $0x80" with its number in rax and up to three
   arguments in rdi, rsi and rdx (process.c has the other side). */
#include "myos.h"

enum {
    SYS_EXIT, SYS_WRITE, SYS_GETKEY, SYS_KEY_WAITING, SYS_SLEEP, SYS_UPTIME, SYS_CLEAR, SYS_COLOR,
    SYS_SBRK, SYS_FILE_READ, SYS_FILE_WRITE, SYS_FILE_INFO, SYS_FILE_DELETE, SYS_DIR_LIST, SYS_MKDIR, SYS_RENAME,
    SYS_WIN_OPEN, SYS_WIN_SHOW, SYS_EVENT, SYS_DATE_TIME, SYS_FONT,
    SYS_LAUNCH, SYS_WIN_TITLE, SYS_CLIP_SET, SYS_CLIP_GET,
    SYS_NET_CONNECT, SYS_NET_SEND, SYS_NET_RECV, SYS_NET_CLOSE,
    SYS_RANDOM,
    SYS_INSTALL, SYS_UNINSTALL, SYS_PROGRAM_INFO,
    SYS_WIN_INFO, SYS_WIN_SEAL,                    /* Ed9 V1: for winrun only */
    SYS_WIN_SET_TEB, SYS_WIN_PROTECT,              /* Ed9 V2 */
    SYS_FILE_WRITE_AT, SYS_FILE_TRUNCATE,          /* Ed9 V4 */
    SYS_SOUND_OPEN, SYS_SOUND_WRITE, SYS_SOUND_CTL, SYS_BEEP,   /* Ed9 V5 */
    SYS_VMEM_ALLOC, SYS_VMEM_PROTECT, SYS_VMEM_FREE, SYS_VMEM_QUERY,   /* Ed9 V7 */
    SYS_THREAD_CREATE, SYS_THREAD_EXIT, SYS_THREAD_WAIT, SYS_THREAD_SELF,   /* Ed9 V8 */
    SYS_WAIT_ADDR, SYS_WAKE_ADDR,
    SYS_WIN_SET_EXC, SYS_WIN_RESUME,               /* Ed9 V9 */
    SYS_WIN_NEW, SYS_WIN_SIZE, SYS_WIN_PUT, SYS_WIN_RETITLE, SYS_WIN_CLOSE, SYS_KEY_MODS,   /* Ed9 V10 */
    SYS_CRASH_NOTE,                                /* Ed10 V1 */
    SYS_TAB_START, SYS_CHAN_SEND, SYS_CHAN_RECV, SYS_TAB_STOP, SYS_TAB_LEND, SYS_TAB_SHOW,   /* Ed10 V8 */
    SYS_SOUND_GET, SYS_SOUND_SET, SYS_PLAYER,      /* Ed11 V1 */
};

static long syscall5(long n, long a, long b, long c, long d, long e) {
    long r;
    register long r10 __asm__("r10") = d;          /* the 4th argument goes in r10, the 5th in r8 */
    register long r8 __asm__("r8") = e;
    __asm__ volatile ("int $0x80" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8) : "memory");
    return r;
}
static long syscall4(long n, long a, long b, long c, long d) { return syscall5(n, a, b, c, d, 0); }
static long syscall3(long n, long a, long b, long c) { return syscall5(n, a, b, c, 0, 0); }

/* ---------- (Ed9 V5) Sound ---------- */
int  sound_open(int rate, int channels, int bits) { return (int)syscall3(SYS_SOUND_OPEN, rate, channels, bits); }
long sound_write(int voice, const void *data, long len) { return syscall3(SYS_SOUND_WRITE, voice, (long)data, len); }
int  sound_pause(int voice, int on) { return (int)syscall3(SYS_SOUND_CTL, voice, on ? 3 : 4, 0); }
int  sound_forget(int voice)  { return (int)syscall3(SYS_SOUND_CTL, voice, 5, 0); }
int  sound_get(struct sound_state *s) { return (int)syscall3(SYS_SOUND_GET, (long)s, 0, 0); }
int  sound_set(int what, int value)   { return (int)syscall3(SYS_SOUND_SET, what, value, 0); }
int  player_report(const char *title, int playing, long at_ms, long long_ms) { return (int)syscall4(SYS_PLAYER, (long)title, playing, at_ms, long_ms); }
int  sound_finish(int voice)  { return (int)syscall3(SYS_SOUND_CTL, voice, 1, 0); }
int  sound_close(int voice)   { return (int)syscall3(SYS_SOUND_CTL, voice, 0, 0); }
long sound_waiting(int voice) { return syscall3(SYS_SOUND_CTL, voice, 2, 0); }
void beep(int hz, int ms)     { syscall3(SYS_BEEP, hz, ms, 0); }
long vm_alloc(unsigned long addr, unsigned long size, int how, int prot) { return syscall4(SYS_VMEM_ALLOC, (long)addr, (long)size, how, prot); }
long vm_protect(unsigned long addr, unsigned long size, int prot) { return syscall3(SYS_VMEM_PROTECT, (long)addr, (long)size, prot); }
long vm_decommit(unsigned long addr, unsigned long size) { return syscall3(SYS_VMEM_FREE, (long)addr, (long)size, 1); }
long vm_release(unsigned long base) { return syscall3(SYS_VMEM_FREE, (long)base, 0, 2); }
long vm_query(unsigned long addr, struct vm_info *out) { return syscall3(SYS_VMEM_QUERY, (long)addr, (long)out, 0); }

/* ---------- Threads (Ed9 V8) ---------- */
long thread_create_raw(void *rip, unsigned long rsp, void *arg) { return syscall3(SYS_THREAD_CREATE, (long)rip, (long)rsp, (long)arg); }
void thread_end(int code) { syscall3(SYS_THREAD_EXIT, code, 0, 0); for (;;) {} }
int  thread_join(long id, unsigned long ms) { return (int)syscall3(SYS_THREAD_WAIT, id, (long)ms, 0); }
long thread_self(void) { return syscall3(SYS_THREAD_SELF, 0, 0, 0); }
int  wait_addr(volatile unsigned *addr, unsigned expected, unsigned long ms) { return (int)syscall3(SYS_WAIT_ADDR, (long)addr, expected, (long)ms); }
void wake_addr(volatile unsigned *addr) { syscall3(SYS_WAKE_ADDR, (long)addr, 0, 0); }

/* 0 free, 1 taken, 2 taken and someone may be waiting (only then does
   giving it back need a system call). */
void lock_take(struct lock *l) {
    unsigned c = __sync_val_compare_and_swap(&l->v, 0, 1);
    if (!c) return;
    do {
        if (c == 2 || __sync_val_compare_and_swap(&l->v, 1, 2) != 0) wait_addr(&l->v, 2, 0xFFFFFFFFul);
    } while ((c = __sync_val_compare_and_swap(&l->v, 0, 2)) != 0);
}
void lock_give(struct lock *l) {
    if (__sync_fetch_and_sub(&l->v, 1) != 1) { l->v = 0; wake_addr(&l->v); }
}

/* A new thread starts here, its function and argument at its stack's top. */
struct thread_rec { void (*fn)(void *); void *arg; };
static void thread_entry(struct thread_rec *r) {
    r->fn(r->arg);
    thread_end(0);
}
long thread_new(void (*fn)(void *), void *arg) {
    unsigned long size = 256 << 10;
    long base = vm_alloc(0, size, VM_RESERVE | VM_STACK_REGION, VM_READ_WRITE);
    if (base < 0) return base;
    if (vm_alloc((unsigned long)base + size - 16384, 16384, VM_COMMIT, VM_READ_WRITE) < 0) { vm_release((unsigned long)base); return -2; }
    struct thread_rec *r = (struct thread_rec *)(base + size - 64);
    r->fn = fn; r->arg = arg;
    long id = thread_create_raw((void *)thread_entry, (unsigned long)r, r);
    if (id < 0) vm_release((unsigned long)base);
    return id;
}

/* ---------- Files ---------- */
long file_read(const char *path, long offset, void *buf, long len) { return syscall4(SYS_FILE_READ, (long)path, (long)buf, len, offset); }
long file_write(const char *path, const void *buf, long len)       { return syscall4(SYS_FILE_WRITE, (long)path, (long)buf, len, 0); }
long file_append(const char *path, const void *buf, long len)      { return syscall4(SYS_FILE_WRITE, (long)path, (long)buf, len, 1); }
long file_write_at(const char *path, long offset, const void *buf, long len) { return syscall4(SYS_FILE_WRITE_AT, (long)path, (long)buf, len, offset); }
long file_truncate(const char *path, long size)    { return syscall3(SYS_FILE_TRUNCATE, (long)path, size, 0); }
int  file_delete(const char *path)                 { return (int)syscall3(SYS_FILE_DELETE, (long)path, 0, 0); }
int  make_folder(const char *path)                 { return (int)syscall3(SYS_MKDIR, (long)path, 0, 0); }
int  file_rename(const char *from, const char *to) { return (int)syscall3(SYS_RENAME, (long)from, (long)to, 0); }
int  list_folder(const char *path, long *cursor, struct entry *e) { return (int)syscall3(SYS_DIR_LIST, (long)path, (long)cursor, (long)e); }

struct info { long size; int is_dir; int reserved; };
long file_size(const char *path) {
    struct info i;
    long r = syscall3(SYS_FILE_INFO, (long)path, (long)&i, 0);
    return r < 0 ? r : i.size;
}
/* (Ed9 V4) 1 = a folder, 0 = a file, negative = an error; *size if not 0. */
int file_info(const char *path, long *size) {
    struct info i;
    long r = syscall3(SYS_FILE_INFO, (long)path, (long)&i, 0);
    if (r < 0) return (int)r;
    if (size) *size = i.size;
    return i.is_dir ? 1 : 0;
}
int is_folder(const char *path) {
    struct info i;
    return syscall3(SYS_FILE_INFO, (long)path, (long)&i, 0) == 0 && i.is_dir;
}

const char *error_text(long e) {
    static const char *const text[] = {
        "no error", "bad name", "the disk is full", "too many files", "too big", "not found",
        "already exists", "disk error", "no filesystem", "not a folder", "it's a folder",
        "the folder isn't empty", "in use", "can't move a folder into itself",
    };
    if (e == -1) return "Crimson OS refused (a bad pointer or size)";
    if (e == -20) return "not allowed (Crimson OS protects that, or you said no)";
    if (e == -30) return "the other side refused, or couldn't be reached";
    if (e == -31) return "no answer in time";
    if (e == -32) return "the connection was broken off";
    if (e == -33) return "there's no network address yet";
    if (e == -34) return "that name wasn't found";
    if (e == -40) return "there's no sound card Crimson OS can use";
    if (e == -41) return "a kind of sound Crimson OS can't play";
    if (e == -42) return "every voice is in use";
    if (e == -43) return "not one of this program's sounds";
    if (e == -35) return "too many connections are open";
    if (e == -36) return "no internet for this program (you said no, or it's sandboxed)";
    if (e == -37) return "this computer has no hardware random-number generator";
    if (e == -40) return "not installed: you said no";
    if (e == -41) return "that isn't a Crimson OS program (or it's damaged)";
    if (e == -42) return "its signature doesn't match: it was changed after it was signed";
    if (e == -43) return "Crimson OS already has a command or program by that name";
    if (e == -44) return "safe mode installs and runs only programs signed by Crimson OS";
    if (e == -45) return "too many programs are installed";
    if (e == -46) return "it couldn't be saved";
    if (e == -47) return "no installed program has that name";
    if (e == -48) return "it's a Windows program Crimson can't run ('security' says why)";
    if (e < 0 && -e < (long)(sizeof text / sizeof text[0])) return text[-e];
    return "unknown error";
}

/* ---------- Memory ----------
   (Ed8 V8) Blocks come in sizes that double (16, 32, 64 ... 1 MB bytes):
   a freed block goes on the list for its size, and the next request of
   that size takes it straight back. New blocks are cut from 1 MB pieces
   asked of MyOS (SYS_SBRK) a piece at a time. So malloc() and free() take
   the same short time however many blocks a program has (the first
   allocator searched them all, which made big web pages very slow).
   Bigger blocks are asked of MyOS each, and kept for reuse when freed. */
struct block { long size; struct block *next; };          /* 16 bytes, before each block */
#define SMALL_CLASSES 17                                   /* 16 << 16 = 1 MB */
static struct block *free_small[SMALL_CLASSES], *free_large;
static char *piece;
static long piece_left;

static long from_os, free_bytes;                          /* (Ed10 V5) for malloc_stats */
static void *more(long n) {                               /* fresh memory from MyOS */
    long got = syscall3(SYS_SBRK, n, 0, 0);
    if (got != -1) from_os += n;
    return got == -1 ? 0 : (void *)got;
}

static struct lock heap_lock = LOCK_INIT;            /* (Ed9 V8) for programs with threads */
static void *malloc_unlocked(long size);
void *malloc(long size) {
    lock_take(&heap_lock);
    void *p = malloc_unlocked(size);
    lock_give(&heap_lock);
    return p;
}
static void *malloc_unlocked(long size) {
    if (size <= 0) size = 1;
    if (size <= (16L << (SMALL_CLASSES - 1))) {
        int c = 0;
        long cs = 16;
        while (cs < size) { cs <<= 1; c++; }
        struct block *b = free_small[c];
        if (b) { free_small[c] = b->next; free_bytes -= b->size; return b + 1; }
        long need = cs + (long)sizeof(struct block);
        if (piece_left < need) {
            /* (Ed10 V5) What's left of the old piece goes on the free lists, cut
               into the biggest blocks that fit: it used to be thrown away,
               up to 1 MB each time, and a big site lost tens of MB that way. */
            while (piece_left >= 16 + (long)sizeof(struct block)) {
                int k = 0;
                while (k + 1 < SMALL_CLASSES && (16L << (k + 1)) + (long)sizeof(struct block) <= piece_left) k++;
                struct block *f = (struct block *)piece;
                f->size = 16L << k;
                piece += f->size + (long)sizeof(struct block);
                piece_left -= f->size + (long)sizeof(struct block);
                f->next = free_small[k]; free_small[k] = f;
                free_bytes += f->size;
            }
            long chunk = need > (1L << 20) ? need : (1L << 20);
            char *m = more(chunk);
            if (!m) return 0;
            piece = m;
            piece_left = chunk;
        }
        b = (struct block *)piece;
        piece += need;
        piece_left -= need;
        b->size = cs;
        return b + 1;
    }
    size = (size + 4095) & ~4095L;
    for (struct block **at = &free_large; *at; at = &(*at)->next) {
        struct block *b = *at;
        if (b->size >= size && b->size <= size * 2) { *at = b->next; free_bytes -= b->size; return b + 1; }
    }
    struct block *b = more((long)sizeof(struct block) + size);
    if (!b) return 0;
    b->size = size;
    return b + 1;
}

/* (Ed10 V4) A debug mode for finding memory used after it was freed:
   freed blocks are filled with 0x5A (a pointer made of those isn't an
   address, so using one stops the program at once, where it happened),
   and wait in a queue before they can be given out again.
   (Ed10 V5) 0x5A, not 0xEB: a count made of 0xEB bytes is below zero, so
   a loop over a freed node's attributes ran no times and hid the bug. */
static int heap_debug;
#define QUARANTINE 8192
#define QUARANTINE_BYTES (64L << 20)        /* (Ed10 V5) at most 64 MB held back: 8192 big blocks ran into the 512 MB limit */
#define QUARANTINE_BIG (256L << 10)         /* (and blocks bigger than this aren't held at all) */
static struct block *quarantine[QUARANTINE];
static int q_head, q_n;
static long q_bytes;
void malloc_debug(int on) { heap_debug = on; }
/* (Ed10 V5) Memory taken from MyOS so far; how much of it is freed, waiting
   to be used again (by a block of its own size); and held back by malloc_debug. */
void malloc_stats(long *taken, long *waiting, long *held) {
    lock_take(&heap_lock);
    if (taken) *taken = from_os;
    if (waiting) *waiting = free_bytes + piece_left;
    if (held) *held = q_bytes;
    lock_give(&heap_lock);
}

static void release(struct block *b) {      /* (back to the free lists: the heap lock is held) */
    free_bytes += b->size;
    if (b->size <= (16L << (SMALL_CLASSES - 1))) {
        int c = 0;
        while ((16L << c) < b->size) c++;
        b->next = free_small[c];
        free_small[c] = b;
    } else {
        b->next = free_large;
        free_large = b;
    }
}

void free(void *ptr) {
    if (!ptr) return;
    lock_take(&heap_lock);
    struct block *b = (struct block *)ptr - 1;
    if (heap_debug) {
        unsigned long *w = (unsigned long *)ptr;
        for (long i = 0; i < b->size / 8; i++) w[i] = 0x5A5A5A5A5A5A5A5Aul;
        if (b->size <= QUARANTINE_BIG) {
            while (q_n && (q_n == QUARANTINE || q_bytes + b->size > QUARANTINE_BYTES)) {   /* (the oldest go back for reuse) */
                struct block *old = quarantine[q_head];
                q_head = (q_head + 1) % QUARANTINE; q_n--; q_bytes -= old->size;
                release(old);
            }
            quarantine[(q_head + q_n) % QUARANTINE] = b; q_n++; q_bytes += b->size;
            lock_give(&heap_lock);
            return;
        }
    }
    release(b);
    lock_give(&heap_lock);
}
long malloc_size(void *ptr) { return ptr ? ((struct block *)ptr - 1)->size : 0; }   /* (Ed8 V4: for realloc) */

int  str_len(const char *s)    { int n = 0; while (s[n]) n++; return n; }
void print(const char *s)      { syscall3(SYS_WRITE, (long)s, str_len(s), 0); }
void print_char(char c)        { syscall3(SYS_WRITE, (long)&c, 1, 0); }
void print_text(const char *s, long len) {          /* (Ed9 V1) any length, no '\0' needed */
    while (len > 0) {
        long n = len > 65536 ? 65536 : len;
        syscall3(SYS_WRITE, (long)s, n, 0);
        s += n; len -= n;
    }
}

/* (Ed9 V1) Only for winrun, which runs Windows programs: the kernel says
   no to any other program. */
int win_info(struct win_info *out)                 { return (int)syscall3(SYS_WIN_INFO, (long)out, 0, 0); }
int win_seal(const struct win_seal *parts, long n) { return (int)syscall3(SYS_WIN_SEAL, (long)parts, n, 0); }
int win_set_teb(void *teb)                         { return (int)syscall3(SYS_WIN_SET_TEB, (long)teb, 0, 0); }
int win_set_exc(void *handler)                     { return (int)syscall3(SYS_WIN_SET_EXC, (long)handler, 0, 0); }
int win_resume(const void *context)                { return (int)syscall3(SYS_WIN_RESUME, (long)context, 0, 0); }
int win_protect(void *addr, long len, int writable) { return (int)syscall3(SYS_WIN_PROTECT, (long)addr, len, writable); }
void clear_screen(void)        { syscall3(SYS_CLEAR, 0, 0, 0); }
void set_color(int colour)     { syscall3(SYS_COLOR, colour, 0, 0); }
int  getkey(void)              { return (int)syscall3(SYS_GETKEY, 0, 0, 0); }
int  key_waiting(void)         { return (int)syscall3(SYS_KEY_WAITING, 0, 0, 0); }
void sleep_ms(long ms)         { syscall3(SYS_SLEEP, ms, 0, 0); }
long uptime_ms(void)           { return syscall3(SYS_UPTIME, 0, 0, 0); }
long asked_ms(void)            { return syscall3(SYS_UPTIME, 1, 0, 0); }
void exit(int code)            { syscall3(SYS_EXIT, code, 0, 0); for (;;) {} }

void print_num(long n) {
    char buf[24];
    int i = 0;
    unsigned long u = n < 0 ? -(unsigned long)n : (unsigned long)n;
    do { buf[i++] = (char)('0' + u % 10); u /= 10; } while (u);
    if (n < 0) buf[i++] = '-';
    while (i) print_char(buf[--i]);
}

int read_line(char *buf, int max) {
    int n = 0;
    for (;;) {
        int c = getkey();
        if (c == '\n') { print_char('\n'); buf[n] = 0; return n; }
        if (c == '\b') { if (n > 0) { n--; print_char('\b'); } continue; }
        if (c >= ' ' && c <= '~' && n < max - 1) { buf[n++] = (char)c; print_char((char)c); }
    }
}

long str_to_num(const char *s) {
    long n = 0;
    int neg = 0;
    while (*s == ' ') s++;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') n = n * 10 + (*s++ - '0');
    return neg ? -n : n;
}

int str_eq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static unsigned seed;
unsigned random_number(void) {
    if (!seed) seed = (unsigned)uptime_ms() * 2654435761u + 12345;
    seed = seed * 1103515245u + 12345;
    return seed >> 8;
}

/* ---------- The stack canary (Ed7 V10) ----------
   Programs are built with -fstack-protector-strong: gcc checks this value
   below each return address. It's made fresh (from the CPU's time
   counter) before main() runs; this function itself has no canary. */
unsigned long __stack_chk_guard = 0x2F8A6C1D5E3B4907ul;
__attribute__((no_stack_protector)) void __crimson_start(void) {
    unsigned lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    unsigned long v = ((unsigned long)hi << 32 | lo) * 0x9E3779B97F4A7C15ul;
    v ^= v >> 29;
    __stack_chk_guard = v & ~0xFFul;           /* a zero byte stops string overflows copying past it */
}
void __stack_chk_fail(void) __attribute__((noreturn));
void __stack_chk_fail(void) {
    print("\n[Stack overflow caught: this program wrote past the end of something on its\n"
          " stack. It was stopped before the damage could be used.]\n");
    exit(134);
}

/* gcc may turn loops into calls to these. */
void *memset(void *d, int c, unsigned long n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
/* (Ed10 V8) Big copies 8 bytes at a time (rep movsq), then the rest: about 8 times faster
   than a byte at a time for a window's rows (3 MB: 0.9 ms against 7 ms in QEMU). Small ones
   (encryption, unpacking: very many) stay a plain loop: rep has a cost to start. Not for
   overlapping memory. */
void *memcpy(void *d, const void *s, unsigned long n) {
    void *ret = d;
    if (n < 512) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return ret; }
    unsigned long q = n >> 3, r = n & 7;
    __asm__ volatile ("rep movsq" : "+D"(d), "+S"(s), "+c"(q) : : "memory");
    __asm__ volatile ("rep movsb" : "+D"(d), "+S"(s), "+c"(r) : : "memory");
    return ret;
}

/* ---------- Date, windows and events ---------- */
int date_time(struct date_time *t) { return (int)syscall3(SYS_DATE_TIME, (long)t, 0, 0); }

static int open_window(int width, int height, const char *title, struct picture *pic, int flags) {
    long r = syscall4(SYS_WIN_OPEN, width, height, (long)title, flags);
    if (r < 0) return -1;
    pic->width = (int)(r >> 32);
    pic->height = (int)(r & 0xFFFFFFFF);
    pic->pixels = malloc((long)pic->width * pic->height * 4);
    if (!pic->pixels) exit(1);               /* (the window closes with us) */
    fill_rect(pic, 0, 0, pic->width, pic->height, 0x000000);
    return 0;
}
int window_open(int width, int height, const char *title, struct picture *pic) {
    return open_window(width, height, title, pic, 0);
}
int window_open_resizable(int width, int height, const char *title, struct picture *pic) {
    return open_window(width, height, title, pic, 1);
}
int window_resize(struct picture *pic, int width, int height) {
    unsigned *p = malloc((long)width * height * 4);
    if (!p) return -1;
    free(pic->pixels);
    pic->pixels = p;
    pic->width = width;
    pic->height = height;
    fill_rect(pic, 0, 0, width, height, 0x000000);
    return 0;
}
static long picture_size(struct picture *pic) { return ((long)pic->width << 32) | (unsigned)pic->height; }
void window_show(struct picture *pic) { syscall5(SYS_WIN_SHOW, (long)pic->pixels, 0, 0, 0, picture_size(pic)); }
void window_show_part(struct picture *pic, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    syscall5(SYS_WIN_SHOW, (long)pic->pixels, x, y, ((long)w << 32) | (unsigned)h, picture_size(pic));
}
void window_title(const char *title, const char *task) { syscall3(SYS_WIN_TITLE, (long)title, (long)(task ? task : title), 0); }

/* (Ed9 V10) Several windows. */
static int new_picture(struct picture *pic, long size) {
    int w = (int)(size >> 32), h = (int)(size & 0xFFFFFFFF);
    unsigned *px = malloc((long)w * h * 4);
    if (!px) return -1;
    for (long i = 0; i < (long)w * h; i++) px[i] = 0;
    if (pic->pixels) free(pic->pixels);
    pic->pixels = px; pic->width = w; pic->height = h;
    return 0;
}
int window_new(int width, int height, const char *title, int flags, struct picture *pic) {
    long n = syscall4(SYS_WIN_NEW, width, height, (long)title, flags & 3);
    if (n < 0) return (int)n;
    long size = syscall3(SYS_WIN_SIZE, n, 0, 0);
    pic->pixels = 0;
    if (size < 0 || new_picture(pic, size) < 0) { if (n) syscall3(SYS_WIN_CLOSE, n, 0, 0); return -2; }
    return (int)n;
}
int window_new_size(int n, struct picture *pic) {
    long size = syscall3(SYS_WIN_SIZE, n, 0, 0);
    return size < 0 ? -1 : new_picture(pic, size);
}
void window_put(int n, struct picture *pic, int x, int y, int w, int h) {
    syscall5(SYS_WIN_PUT, n, (long)pic->pixels, ((long)x << 32) | (unsigned)y, ((long)w << 32) | (unsigned)h,
             ((long)pic->width << 32) | (unsigned)pic->height);
}
void window_retitle(int n, const char *title) { syscall3(SYS_WIN_RETITLE, n, (long)title, 0); }
int  window_close(int n) { return (int)syscall3(SYS_WIN_CLOSE, n, 0, 0); }
int  key_mods(void) { return (int)syscall3(SYS_KEY_MODS, 0, 0, 0); }
int  crash_note(const char *what) { return (int)syscall3(SYS_CRASH_NOTE, (long)what, 0, 0); }
int  net_connect(const char *host, int port)           { return (int)syscall3(SYS_NET_CONNECT, (long)host, port, 0); }
long net_send(int h, const void *data, long len)         { return syscall3(SYS_NET_SEND, h, (long)data, len); }
long net_recv(int h, void *buf, long max, long wait_ms)  { return syscall4(SYS_NET_RECV, h, (long)buf, max, wait_ms); }
void net_close(int h)                                    { syscall3(SYS_NET_CLOSE, h, 0, 0); }
int  random_bytes(void *buf, long len)                   { return (int)syscall3(SYS_RANDOM, (long)buf, len, 0); }
int launch(const char *program, const char *args) { return (int)syscall3(SYS_LAUNCH, (long)program, (long)(args ? args : ""), 0); }
int open_terminal(const char *command)            { return (int)syscall3(SYS_LAUNCH, (long)command, (long)"", 1); }
int wait_event(struct event *e, long wait_ms) { return (int)syscall3(SYS_EVENT, (long)e, wait_ms, 0); }

/* (Ed10 V8) Tabs: a copy of this program in a strict sandbox, and messages. */
int  tab_start(const char *args) { return (int)syscall3(SYS_TAB_START, (long)(args ? args : ""), 0, 0); }
long chan_send(int ch, const void *msg, long len) { return syscall3(SYS_CHAN_SEND, ch, (long)msg, len); }
long chan_recv(int ch, void *buf, long room) { return syscall3(SYS_CHAN_RECV, ch, (long)buf, room); }
int  tab_stop(int tab) { return (int)syscall3(SYS_TAB_STOP, tab, 0, 0); }
int  tab_lend(int tab, int window, int x, int y, int w, int h) {
    return (int)syscall4(SYS_TAB_LEND, tab, window, (long)((unsigned long)(unsigned)x << 32 | (unsigned)y),
                         (long)((unsigned long)(unsigned)w << 32 | (unsigned)h));
}
int  tab_show(struct picture *pic, int x, int y, int w, int h) {
    return (int)syscall5(SYS_TAB_SHOW, (long)pic->pixels, (long)((unsigned long)(unsigned)pic->width << 32 | (unsigned)pic->height),
                         (long)((unsigned long)(unsigned)x << 32 | (unsigned)y), (long)((unsigned long)(unsigned)w << 32 | (unsigned)h), 0);
}

/* ---------- Drawing ---------- */
void draw_pixel(struct picture *p, int x, int y, unsigned c) {
    if (x >= 0 && y >= 0 && x < p->width && y < p->height) p->pixels[y * p->width + x] = c;
}
void fill_rect(struct picture *p, int x, int y, int w, int h, unsigned c) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > p->width) w = p->width - x;
    if (y + h > p->height) h = p->height - y;
    for (int r = 0; r < h; r++) {
        unsigned *q = p->pixels + (y + r) * p->width + x;
        for (int i = 0; i < w; i++) q[i] = c;
    }
}
void draw_rect(struct picture *p, int x, int y, int w, int h, unsigned c) {
    fill_rect(p, x, y, w, 1, c);
    fill_rect(p, x, y + h - 1, w, 1, c);
    fill_rect(p, x, y, 1, h, c);
    fill_rect(p, x + w - 1, y, 1, h, c);
}
void draw_line(struct picture *p, int x0, int y0, int x1, int y1, unsigned c) {   /* Bresenham's */
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        draw_pixel(p, x0, y0, c);
        if (x0 == x1 && y0 == y1) return;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}
void draw_circle(struct picture *p, int cx, int cy, int r, unsigned c) {   /* midpoint circle */
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {
        draw_pixel(p, cx + x, cy + y, c); draw_pixel(p, cx - x, cy + y, c);
        draw_pixel(p, cx + x, cy - y, c); draw_pixel(p, cx - x, cy - y, c);
        draw_pixel(p, cx + y, cy + x, c); draw_pixel(p, cx - y, cy + x, c);
        draw_pixel(p, cx + y, cy - x, c); draw_pixel(p, cx - y, cy - x, c);
        y++;
        if (err < 0) err += 2 * y + 1;
        else { x--; err += 2 * (y - x) + 1; }
    }
}
void fill_circle(struct picture *p, int cx, int cy, int r, unsigned c) {
    for (int y = -r; y <= r; y++) {
        int x = 0;
        while ((x + 1) * (x + 1) + y * y <= r * r) x++;
        fill_rect(p, cx - x, cy + y, 2 * x + 1, 1, c);
    }
}

static unsigned char font[4096];
static int font_loaded;
const unsigned char *font_8x16(void) {
    if (!font_loaded) { syscall3(SYS_FONT, (long)font, 0, 0); font_loaded = 1; }
    return font;
}
int  clipboard_set(const char *text, long len) { return (int)syscall3(SYS_CLIP_SET, (long)text, len, 0); }
long clipboard_get(char *buf, long room)       { return syscall3(SYS_CLIP_GET, (long)buf, room, 0); }
int text_width(const char *s, int scale) { return str_len(s) * 8 * (scale < 1 ? 1 : scale); }
int draw_text(struct picture *p, int x, int y, const char *s, unsigned c, int scale) {
    if (!font_loaded) { syscall3(SYS_FONT, (long)font, 0, 0); font_loaded = 1; }
    if (scale < 1) scale = 1;
    int x0 = x;
    for (; *s; s++, x += 8 * scale) {
        const unsigned char *g = font + (unsigned char)*s * 16;
        for (int r = 0; r < 16; r++)
            for (int i = 0; i < 8; i++)
                if (g[r] & (0x80 >> i)) fill_rect(p, x + i * scale, y + r * scale, scale, scale, c);
    }
    return x - x0;
}

/* (Ed8 V7) Downloaded programs: the kernel does the asking. */
int install_program(const char *path)   { return (int)syscall3(SYS_INSTALL, (long)path, 0, 0); }
int uninstall_program(const char *name) { return (int)syscall3(SYS_UNINSTALL, (long)name, 0, 0); }
int program_info(int i, struct program_info *out) { return (int)syscall3(SYS_PROGRAM_INFO, i, (long)out, 0); }
