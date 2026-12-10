/* libc.c — Crimson OS's small C library (Edition 8 V4).

   The standard C functions that ordinary C code (like Mbed TLS) expects,
   built on libmyos: strings, memory, numbers, formatting (snprintf),
   printing to the terminal, and the clock. libmyos already has malloc,
   free, memcpy, memset and exit; this adds the rest. A first step towards
   running programs written for other systems. */
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include "../myos.h"

/* ---------- Memory and strings ---------- */
void *memmove(void *d, const void *s, size_t n) {
    unsigned char *a = d;
    const unsigned char *b = s;
    if (a < b) for (size_t i = 0; i < n; i++) a[i] = b[i];
    else for (size_t i = n; i > 0; i--) a[i - 1] = b[i - 1];
    return d;
}
int memcmp(const void *x, const void *y, size_t n) {
    const unsigned char *a = x, *b = y;
    for (size_t i = 0; i < n; i++) if (a[i] != b[i]) return a[i] - b[i];
    return 0;
}
void *memchr(const void *s, int c, size_t n) {
    const unsigned char *p = s;
    for (size_t i = 0; i < n; i++) if (p[i] == (unsigned char)c) return (void *)(p + i);
    return 0;
}
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
size_t strnlen(const char *s, size_t max) { size_t n = 0; while (n < max && s[n]) n++; return n; }
int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}
int strncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i] || !a[i]) return (unsigned char)a[i] - (unsigned char)b[i];
    }
    return 0;
}
char *strchr(const char *s, int c) {
    for (;; s++) { if (*s == (char)c) return (char *)s; if (!*s) return 0; }
}
char *strrchr(const char *s, int c) {
    const char *last = 0;
    for (;; s++) { if (*s == (char)c) last = s; if (!*s) return (char *)last; }
}
char *strstr(const char *h, const char *n) {
    size_t nl = strlen(n);
    if (!nl) return (char *)h;
    for (; *h; h++) if (!strncmp(h, n, nl)) return (char *)h;
    return 0;
}
char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) {} return r; }
char *strncpy(char *d, const char *s, size_t n) {
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}

void *calloc(size_t n, size_t size) {
    if (size && n > (size_t)-1 / size) return 0;
    unsigned char *p = malloc((long)(n * size));
    if (p) memset(p, 0, n * size);
    return p;
}
void *realloc(void *p, size_t size) {
    if (!p) return malloc((long)size);
    if (!size) { free(p); return 0; }
    size_t old = (size_t)malloc_size(p);
    if (old >= size) return p;
    void *q = malloc((long)size);
    if (!q) return 0;
    memcpy(q, p, old);
    free(p);
    return q;
}
void abort(void) { print("[abort: the program stopped itself]\n"); exit(134); }
int abs(int v) { return v < 0 ? -v : v; }

/* ---------- Numbers from text ---------- */
unsigned long strtoul(const char *s, char **end, int base) {
    while (*s == ' ' || *s == '\t' || *s == '\n') s++;
    if (*s == '+') s++;
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { s += 2; base = 16; }
    if (base == 0) base = s[0] == '0' ? 8 : 10;
    unsigned long v = 0;
    for (;; s++) {
        int d = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'z' ? *s - 'a' + 10 : *s >= 'A' && *s <= 'Z' ? *s - 'A' + 10 : 99;
        if (d >= base) break;
        v = v * (unsigned long)base + (unsigned long)d;
    }
    if (end) *end = (char *)s;
    return v;
}
long strtol(const char *s, char **end, int base) {
    while (*s == ' ' || *s == '\t' || *s == '\n') s++;
    int neg = *s == '-';
    if (neg || *s == '+') s++;
    unsigned long v = strtoul(s, end, base);
    return neg ? -(long)v : (long)v;
}
int atoi(const char *s) { return (int)strtol(s, 0, 10); }

void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *)) {
    unsigned char *b = base, tmp[256];
    if (size > sizeof tmp) return;                     /* (big elements: not needed so far) */
    for (size_t i = 1; i < n; i++)                     /* insertion sort: fine for small lists */
        for (size_t j = i; j > 0 && cmp(b + (j - 1) * size, b + j * size) > 0; j--) {
            memcpy(tmp, b + j * size, size);
            memcpy(b + j * size, b + (j - 1) * size, size);
            memcpy(b + (j - 1) * size, tmp, size);
        }
}

/* ---------- Formatting ---------- */
struct out { char *buf; size_t size, n; };
static void emit(struct out *o, char c) { if (o->n + 1 < o->size) o->buf[o->n] = c; o->n++; }

static void emit_num(struct out *o, unsigned long long v, int base, int upper, int neg,
                     int width, int prec, int zero, int left, int plus) {
    char t[32];
    int k = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (v == 0 && prec != 0) t[k++] = '0';
    while (v) { t[k++] = digits[v % (unsigned)base]; v /= (unsigned)base; }
    while (k < prec) t[k++] = '0';
    int sign = neg || plus;
    int len = k + sign;
    if (!left && !zero) for (int i = len; i < width; i++) emit(o, ' ');
    if (neg) emit(o, '-'); else if (plus) emit(o, '+');
    if (!left && zero) for (int i = len; i < width; i++) emit(o, '0');
    while (k) emit(o, t[--k]);
    if (left) for (int i = len; i < width; i++) emit(o, ' ');
}

int vsnprintf(char *buf, size_t size, const char *f, va_list ap) {
    struct out o = { buf, size, 0 };
    for (; *f; f++) {
        if (*f != '%') { emit(&o, *f); continue; }
        f++;
        int left = 0, zero = 0, plus = 0, width = 0, prec = -1, lng = 0;
        for (;; f++) {
            if (*f == '-') left = 1;
            else if (*f == '0') zero = 1;
            else if (*f == '+') plus = 1;
            else if (*f == ' ' || *f == '#') { }
            else break;
        }
        if (*f == '*') { width = va_arg(ap, int); f++; if (width < 0) { left = 1; width = -width; } }
        else while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
        if (*f == '.') {
            f++; prec = 0;
            if (*f == '*') { prec = va_arg(ap, int); f++; }
            else while (*f >= '0' && *f <= '9') prec = prec * 10 + (*f++ - '0');
        }
        while (*f == 'l' || *f == 'h' || *f == 'z' || *f == 'j' || *f == 't') { if (*f == 'l' || *f == 'z' || *f == 'j' || *f == 't') lng++; f++; }
        switch (*f) {
        case 'd': case 'i': {
            long long v = lng >= 2 ? va_arg(ap, long long) : lng ? va_arg(ap, long) : va_arg(ap, int);
            emit_num(&o, v < 0 ? -(unsigned long long)v : (unsigned long long)v, 10, 0, v < 0, width, prec, zero && prec < 0, left, plus);
            break;
        }
        case 'u': case 'x': case 'X': case 'o': {
            unsigned long long v = lng >= 2 ? va_arg(ap, unsigned long long) : lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned);
            emit_num(&o, v, *f == 'u' ? 10 : *f == 'o' ? 8 : 16, *f == 'X', 0, width, prec, zero && prec < 0, left, 0);
            break;
        }
        case 'p': {
            unsigned long v = (unsigned long)va_arg(ap, void *);
            emit(&o, '0'); emit(&o, 'x');
            emit_num(&o, v, 16, 0, 0, 0, -1, 0, 0, 0);
            break;
        }
        case 'c': emit(&o, (char)va_arg(ap, int)); break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int len = 0;
            while (s[len] && (prec < 0 || len < prec)) len++;
            if (!left) for (int i = len; i < width; i++) emit(&o, ' ');
            for (int i = 0; i < len; i++) emit(&o, s[i]);
            if (left) for (int i = len; i < width; i++) emit(&o, ' ');
            break;
        }
        case '%': emit(&o, '%'); break;
        default: emit(&o, '%'); if (*f) emit(&o, *f); else f--; break;
        }
    }
    if (size) buf[o.n < size ? o.n : size - 1] = 0;
    return (int)o.n;
}

int snprintf(char *buf, size_t size, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    int n = vsnprintf(buf, size, f, ap);
    va_end(ap);
    return n;
}

typedef struct crimson_file { int fd; } FILE;
static FILE files_[2] = { { 1 }, { 2 } };
FILE *stdout = &files_[0], *stderr = &files_[1];

static int print_formatted(const char *f, va_list ap) {
    char line[1024];
    int n = vsnprintf(line, sizeof line, f, ap);
    print(line);
    return n;
}
int printf(const char *f, ...) { va_list ap; va_start(ap, f); int n = print_formatted(f, ap); va_end(ap); return n; }
int fprintf(FILE *file, const char *f, ...) { (void)file; va_list ap; va_start(ap, f); int n = print_formatted(f, ap); va_end(ap); return n; }
int puts(const char *s) { print(s); print_char('\n'); return 0; }
int putchar(int c) { print_char((char)c); return c; }

void crimson_assert_failed(const char *what, const char *file, int line) {
    printf("[assert failed: %s (%s, line %d)]\n", what, file, line);
    exit(134);
}

/* ---------- The clock ---------- */
struct tm { int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst; long tm_gmtoff; const char *tm_zone; };   /* (as time.h) */

static long long days_from_civil(long long y, int m, int d) {   /* days since 1 Jan 1970 */
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    long long yoe = y - era * 400;
    long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

long long time(long long *t) {
    struct date_time n;
    long long v = 0;
    if (date_time(&n) == 0) v = days_from_civil(n.year, n.month, n.day) * 86400LL + n.hour * 3600 + n.minute * 60 + n.second;
    if (t) *t = v;
    return v;
}

struct tm *gmtime_r(const long long *tp, struct tm *out) {
    long long t = *tp, days = t / 86400, rem = t % 86400;
    if (rem < 0) { rem += 86400; days--; }
    out->tm_hour = (int)(rem / 3600); out->tm_min = (int)(rem % 3600 / 60); out->tm_sec = (int)(rem % 60);
    out->tm_wday = (int)((days + 4) % 7 + 7) % 7;
    long long z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    long long doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1), m = (int)(mp < 10 ? mp + 3 : mp - 9);
    y += m <= 2;
    out->tm_mday = d; out->tm_mon = m - 1; out->tm_year = (int)(y - 1900);
    out->tm_yday = (int)(days - days_from_civil(y, 1, 1));
    out->tm_isdst = 0;
    out->tm_gmtoff = 0;
    out->tm_zone = "UTC";
    return out;
}

/* ---------- (Ed8 V8) for JavaScript (QuickJS) ---------- */
struct tm *localtime_r(const long long *tp, struct tm *out) { return gmtime_r(tp, out); }   /* Crimson OS keeps UTC */

struct timeval { long tv_sec, tv_usec; };
int gettimeofday(struct timeval *tv, void *tz) {
    (void)tz;
    static long long base_s = -1;
    static long base_ms;
    if (base_s < 0) { base_s = time(0); base_ms = uptime_ms(); }   /* the clock's seconds, plus milliseconds since */
    long ms = uptime_ms() - base_ms;
    tv->tv_sec = (long)(base_s + ms / 1000);
    tv->tv_usec = (ms % 1000) * 1000;
    return 0;
}

int fputc(int c, FILE *f) { (void)f; print_char((char)c); return c; }
int fputs(const char *s, FILE *f) { (void)f; print(s); return 0; }
size_t fwrite(const void *p, size_t size, size_t n, FILE *f) {
    (void)f;
    const char *c = p;
    for (size_t i = 0; i < size * n; i++) print_char(c[i]);
    return n;
}

long long strtoll(const char *s, char **end, int base) { return strtol(s, end, base); }
unsigned long long strtoull(const char *s, char **end, int base) { return strtoul(s, end, base); }
