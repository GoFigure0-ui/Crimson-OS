/* libmyos.c — a program's side of MyOS's system calls, plus a few helpers.
   Each system call is "int $0x80" with its number in rax and up to three
   arguments in rdi, rsi and rdx (process.c has the other side). */
#include "myos.h"

enum {
    SYS_EXIT, SYS_WRITE, SYS_GETKEY, SYS_KEY_WAITING, SYS_SLEEP, SYS_UPTIME, SYS_CLEAR, SYS_COLOR,
    SYS_SBRK, SYS_FILE_READ, SYS_FILE_WRITE, SYS_FILE_INFO, SYS_FILE_DELETE, SYS_DIR_LIST, SYS_MKDIR, SYS_RENAME,
};

static long syscall4(long n, long a, long b, long c, long d) {
    long r;
    register long r10 __asm__("r10") = d;          /* the 4th argument goes in r10 */
    __asm__ volatile ("int $0x80" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10) : "memory");
    return r;
}
static long syscall3(long n, long a, long b, long c) { return syscall4(n, a, b, c, 0); }

/* ---------- Files ---------- */
long file_read(const char *path, long offset, void *buf, long len) { return syscall4(SYS_FILE_READ, (long)path, (long)buf, len, offset); }
long file_write(const char *path, const void *buf, long len)       { return syscall4(SYS_FILE_WRITE, (long)path, (long)buf, len, 0); }
long file_append(const char *path, const void *buf, long len)      { return syscall4(SYS_FILE_WRITE, (long)path, (long)buf, len, 1); }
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
    if (e == -1) return "MyOS refused (a bad pointer or size)";
    if (e < 0 && -e < (long)(sizeof text / sizeof text[0])) return text[-e];
    return "unknown error";
}

/* ---------- Memory ----------
   A simple allocator: blocks with a small header, reused first-fit when
   freed, and more memory from MyOS (SYS_SBRK) when none fits. */
struct block { long size; struct block *next; int free; int pad; };
static struct block *blocks;

void *malloc(long size) {
    if (size <= 0) return 0;
    size = (size + 15) & ~15L;
    for (struct block *b = blocks; b; b = b->next)
        if (b->free && b->size >= size) { b->free = 0; return b + 1; }
    long got = syscall3(SYS_SBRK, (long)sizeof(struct block) + size, 0, 0);
    if (got == -1) return 0;
    struct block *b = (struct block *)got;
    b->size = size; b->free = 0; b->next = blocks; blocks = b;
    return b + 1;
}

void free(void *ptr) { if (ptr) ((struct block *)ptr - 1)->free = 1; }

int  str_len(const char *s)    { int n = 0; while (s[n]) n++; return n; }
void print(const char *s)      { syscall3(SYS_WRITE, (long)s, str_len(s), 0); }
void print_char(char c)        { syscall3(SYS_WRITE, (long)&c, 1, 0); }
void clear_screen(void)        { syscall3(SYS_CLEAR, 0, 0, 0); }
void set_color(int colour)     { syscall3(SYS_COLOR, colour, 0, 0); }
int  getkey(void)              { return (int)syscall3(SYS_GETKEY, 0, 0, 0); }
int  key_waiting(void)         { return (int)syscall3(SYS_KEY_WAITING, 0, 0, 0); }
void sleep_ms(long ms)         { syscall3(SYS_SLEEP, ms, 0, 0); }
long uptime_ms(void)           { return syscall3(SYS_UPTIME, 0, 0, 0); }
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

/* gcc may turn loops into calls to these. */
void *memset(void *d, int c, unsigned long n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, unsigned long n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }
