/* libmyos.c — a program's side of MyOS's system calls, plus a few helpers.
   Each system call is "int $0x80" with its number in rax and up to three
   arguments in rdi, rsi and rdx (process.c has the other side). */
#include "myos.h"

enum { SYS_EXIT, SYS_WRITE, SYS_GETKEY, SYS_KEY_WAITING, SYS_SLEEP, SYS_UPTIME, SYS_CLEAR, SYS_COLOR };

static long syscall3(long n, long a, long b, long c) {
    long r;
    __asm__ volatile ("int $0x80" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "memory");
    return r;
}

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
