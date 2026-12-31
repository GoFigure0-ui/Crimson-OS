/* ucrt.c — (Ed9 V2) Crimson's own version of the Windows C runtime
   (the "Universal C Runtime", UCRT: ucrtbase.dll and the api-ms-win-crt-*
   names programs import it by). These are the functions an ordinary MinGW
   program's start-up and a printf "hello world" need, plus the common
   string and memory ones. Written for Crimson from the C standard and
   Microsoft's documentation of the start-up functions. */
#include "win.h"

/* ---------- Arguments and environment ---------- */
static int argc_;
static char **argv_;
static char **environ_;            /* (Ed9 V4) path.c's list */

/* Splits the command line the way Windows C programs do: spaces separate
   arguments except inside "quotes"; 2n backslashes before a quote become
   n and the quote counts; 2n+1 become n and a literal quote; "" inside
   quotes is a literal quote; other backslashes are kept as they are. */
static void split_command_line(void) {
    const char *s = win_command_line;
    long len = str_len(s);
    char *buf = malloc(len + 1);
    char **list = malloc((len / 2 + 2) * (long)sizeof(char *));
    if (!buf || !list) { static char *none[2]; none[0] = (char *)win_program; argv_ = none; argc_ = 1; return; }
    int n = 0;
    char *o = buf;
    while (*s) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        list[n++] = o;
        int quoted = 0;
        while (*s && (quoted || (*s != ' ' && *s != '\t'))) {
            if (*s == '\\') {
                int k = 0;
                while (*s == '\\') { k++; s++; }
                if (*s == '"') {
                    for (int i = 0; i < k / 2; i++) *o++ = '\\';
                    if (k % 2) { *o++ = '"'; s++; }
                } else for (int i = 0; i < k; i++) *o++ = '\\';
            } else if (*s == '"') {
                if (quoted && s[1] == '"') { *o++ = '"'; s += 2; }
                else { quoted = !quoted; s++; }
            } else *o++ = *s++;
        }
        *o++ = '\0';
    }
    list[n] = 0;
    argc_ = n;
    argv_ = list;
}

static WINAPI int *p_argc(void) { return &argc_; }
static WINAPI char ***p_argv(void) { return &argv_; }
static WINAPI char **p_acmdln(void) { return &win_command_line; }   /* (Ed9 V6) the whole command line, for WinMain */
static WINAPI char ***p_environ(void) { if (!environ_) environ_ = win_environ(); return &environ_; }
static WINAPI int configure_narrow_argv(int mode) { (void)mode; split_command_line(); return 0; }
static WINAPI int initialize_narrow_environment(void) { environ_ = win_environ(); return 0; }
/* The older msvcrt way, for programs built against msvcrt.dll. */
static WINAPI int getmainargs(int *argc, char ***argv, char ***env, int glob, void *info) {
    (void)glob; (void)info;
    split_command_line();
    environ_ = win_environ();
    *argc = argc_; *argv = argv_; *env = environ_;
    return 0;
}

/* ---------- Start-up and ending ---------- */
typedef void (WINAPI *vfn)(void);
typedef int  (WINAPI *ifn)(void);
static WINAPI void initterm(vfn *b, vfn *e) { for (; b < e; b++) if (*b) (*b)(); }
static WINAPI int initterm_e(ifn *b, ifn *e) {
    for (; b < e; b++) if (*b) { int r = (*b)(); if (r) return r; }
    return 0;
}

#define ATEXIT_MAX 64
static vfn atexit_list[ATEXIT_MAX];
static int natexit;
static WINAPI int crt_atexit(vfn f) { if (natexit == ATEXIT_MAX || !f) return -1; atexit_list[natexit++] = f; return 0; }
static void run_atexit(void) { while (natexit > 0) { vfn f = atexit_list[--natexit]; f(); } }
static WINAPI void cexit(void) { run_atexit(); }
static WINAPI void c_exit(void) { }
void ucrt_exit(int code) { run_atexit(); crt_flush_all(); exit(code); }
static WINAPI __attribute__((noreturn)) void exit_(int code) { ucrt_exit(code); }
static WINAPI __attribute__((noreturn)) void quick_exit_(int code) { exit(code); }
static WINAPI __attribute__((noreturn)) void abort_(void) {
    print("\nThis program asked to stop (abort).\n");
    exit(3);
}

static int fmode, commode, app_type, new_mode;
static WINAPI int *p_fmode(void) { return &fmode; }
static WINAPI int *p_commode(void) { return &commode; }
static WINAPI void set_app_type(int t) { app_type = t; }
static WINAPI int set_new_mode(int m) { int old = new_mode; new_mode = m; return old; }
static WINAPI void setusermatherr(void *f) { (void)f; }
static void *invalid_parameter_handler;
static WINAPI void *set_invalid_parameter_handler(void *h) { void *old = invalid_parameter_handler; invalid_parameter_handler = h; return old; }
static WINAPI int configthreadlocale(int mode) { (void)mode; return 2; }      /* _DISABLE_PER_THREAD_LOCALE */
static WINAPI void *signal_(int sig, void *handler) { (void)sig; (void)handler; return 0; }   /* SIG_DFL */
/* (Ed9 V8) errno is each thread's own, in its thread block. */
int *win_errno_ptr(void) {
    static int early;
    BYTE *t = cur_teb();
    return t ? (int *)(t + TEB_ERRNO) : &early;
}
static WINAPI int *errno_fn(void) { return win_errno_ptr(); }
static WINAPI int set_fmode(int m) { fmode = m; return 0; }
/* Exceptions are explained in V9; for now no handler claims them. */
static WINAPI int c_specific_handler(void *rec, void *frame, void *ctx, void *disp) {
    (void)rec; (void)frame; (void)ctx; (void)disp;
    return 1;                                     /* ExceptionContinueSearch */
}

/* ---------- Memory ---------- */
/* No single block bigger than this: a bigger request, often a size that
   went negative, gets NULL, not a tiny block. (Ed9 V7) Blocks come from
   the process heap (memory.c), the same as HeapAlloc's. */
#define ALLOC_MAX ((u64)1 << 31)
#define ENOMEM 12
#define ERANGE 34
static WINAPI void *malloc_(size_t n) {
    if (n > ALLOC_MAX) { errno_ = ENOMEM; return 0; }
    void *p = win_malloc(n ? n : 1);
    if (!p) errno_ = ENOMEM;
    return p;
}
static WINAPI void free_(void *p) { win_free(p); }
static WINAPI size_t msize_(void *p) { return p ? win_msize(p) : (size_t)-1; }
static WINAPI void *calloc_(size_t n, size_t size) {
    if (size && n > ALLOC_MAX / size) { errno_ = ENOMEM; return 0; }
    u64 total = n * size;
    BYTE *p = malloc_(total);
    if (p) for (u64 i = 0; i < total; i++) p[i] = 0;
    return p;
}
static WINAPI void *realloc_(void *old, size_t n) {
    if (!old) return malloc_(n);
    if (!n) { win_free(old); return 0; }
    if (n > ALLOC_MAX) { errno_ = ENOMEM; return 0; }   /* (the old block stays) */
    void *p = win_realloc(old, n);
    if (!p) errno_ = ENOMEM;
    return p;
}

/* ---------- Strings and memory blocks ---------- */
static WINAPI void *memcpy_(void *d, const void *s, size_t n) { BYTE *a = d; const BYTE *b = s; while (n--) *a++ = *b++; return d; }
static WINAPI void *memmove_(void *d, const void *s, size_t n) {
    BYTE *a = d; const BYTE *b = s;
    if (a < b) while (n--) *a++ = *b++;
    else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}
static WINAPI void *memset_(void *d, int c, size_t n) { BYTE *a = d; while (n--) *a++ = (BYTE)c; return d; }
static WINAPI int memcmp_(const void *x, const void *y, size_t n) {
    const BYTE *a = x, *b = y;
    for (; n; n--, a++, b++) if (*a != *b) return *a < *b ? -1 : 1;
    return 0;
}
static WINAPI void *memchr_(const void *s, int c, size_t n) {
    const BYTE *a = s;
    for (; n; n--, a++) if (*a == (BYTE)c) return (void *)a;
    return 0;
}
static WINAPI size_t strlen_(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
static WINAPI int strcmp_(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (BYTE)*a < (BYTE)*b ? -1 : (BYTE)*a > (BYTE)*b;
}
static WINAPI int strncmp_(const char *a, const char *b, size_t n) {
    for (; n; n--, a++, b++) {
        if (*a != *b) return (BYTE)*a < (BYTE)*b ? -1 : 1;
        if (!*a) return 0;
    }
    return 0;
}
static WINAPI char *strcpy_(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) {} return r; }
static WINAPI char *strncpy_(char *d, const char *s, size_t n) {
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}
static WINAPI char *strcat_(char *d, const char *s) { char *e = d; while (*e) e++; while ((*e++ = *s++)) {} return d; }
static WINAPI char *strchr_(const char *s, int c) {
    for (;; s++) { if (*s == (char)c) return (char *)s; if (!*s) return 0; }
}
static WINAPI char *strrchr_(const char *s, int c) {
    const char *r = 0;
    for (;; s++) { if (*s == (char)c) r = s; if (!*s) return (char *)r; }
}
static WINAPI char *strstr_(const char *h, const char *n) {
    if (!*n) return (char *)h;
    for (; *h; h++) {
        const char *a = h, *b = n;
        while (*a && *a == *b) { a++; b++; }
        if (!*b) return (char *)h;
    }
    return 0;
}
static int is_space(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
static int digit_value(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 : c >= 'A' && c <= 'Z' ? c - 'A' + 10 : 99;
}
/* The digits of a number: its size, the sign, and whether it was too big
   for 64 bits. *end: just past the digits (or s if there were none). */
static u64 parse_number(const char *s, char **end, int base, int *neg, int *over) {
    const char *p = s;
    *neg = 0; *over = 0;
    if (base < 0 || base == 1 || base > 36) { if (end) *end = (char *)s; return 0; }
    while (is_space(*p)) p++;
    if (*p == '-' || *p == '+') *neg = *p++ == '-';
    /* "0x" only counts when a hex digit follows; otherwise it's just "0". */
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && digit_value(p[2]) < 16) { p += 2; base = 16; }
    else if (base == 0) base = *p == '0' ? 8 : 10;
    u64 v = 0;
    const char *digits_start = p;
    for (;; p++) {
        int d = digit_value(*p);
        if (d >= base) break;
        if (v > ((u64)-1 - (u64)d) / (u64)base) *over = 1;
        else v = v * (u64)base + (u64)d;
    }
    if (end) *end = (char *)(p == digits_start ? s : p);
    return v;
}
/* Signed: clamped to [lo, hi] (ERANGE if it didn't fit). */
static i64 to_signed(u64 v, int neg, int over, i64 lo, i64 hi) {
    if (!neg && (over || v > (u64)hi)) { errno_ = ERANGE; return hi; }
    if (neg && (over || v > (u64)hi + 1)) { errno_ = ERANGE; return lo; }
    return neg ? (i64)(0 - v) : (i64)v;
}
static WINAPI long long strtoll_(const char *s, char **end, int base) {
    int neg, over;
    u64 v = parse_number(s, end, base, &neg, &over);
    return to_signed(v, neg, over, (i64)1 << 63, (i64)(((u64)1 << 63) - 1));
}
static WINAPI LONG strtol_(const char *s, char **end, int base) {      /* Windows: long is 32 bits */
    int neg, over;
    u64 v = parse_number(s, end, base, &neg, &over);
    return (LONG)to_signed(v, neg, over, -2147483647 - 1, 2147483647);
}
static WINAPI DWORD strtoul_(const char *s, char **end, int base) {
    int neg, over;
    u64 v = parse_number(s, end, base, &neg, &over);
    if (over || v > 0xFFFFFFFFu) { errno_ = ERANGE; return 0xFFFFFFFFu; }
    return neg ? (DWORD)(0 - v) : (DWORD)v;                  /* (C: "-1" is 0xFFFFFFFF) */
}
static WINAPI int atoi_(const char *s) { return (int)strtoll_(s, 0, 10); }
static WINAPI LONG atol_(const char *s) { return (LONG)strtoll_(s, 0, 10); }
static WINAPI long long atoll_(const char *s) { return strtoll_(s, 0, 10); }
static WINAPI int toupper_(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static WINAPI int tolower_(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static WINAPI int isdigit_(int c) { return c >= '0' && c <= '9'; }
static WINAPI int isalpha_(int c) { return (c | 32) >= 'a' && (c | 32) <= 'z'; }
static WINAPI int isspace_(int c) { return is_space(c); }
static WINAPI int isupper_(int c) { return c >= 'A' && c <= 'Z'; }
static WINAPI int islower_(int c) { return c >= 'a' && c <= 'z'; }
static WINAPI int isalnum_(int c) { return isdigit_(c) || isalpha_(c); }
static WINAPI int isxdigit_(int c) { return isdigit_(c) || ((c | 32) >= 'a' && (c | 32) <= 'f'); }
static WINAPI int isprint_(int c) { return c >= 32 && c < 127; }
static WINAPI int ispunct_(int c) { return isprint_(c) && c != ' ' && !isalnum_(c); }
static WINAPI int abs_(int v) { return v < 0 ? -v : v; }
static WINAPI LONG labs_(LONG v) { return v < 0 ? -v : v; }

/* sprintf and snprintf: into a buffer of `room` characters. */
struct buffer { char *buf; u64 room, used; };
static void put_buffer(void *ctx, const char *s, int n) {
    struct buffer *b = ctx;
    for (int i = 0; i < n; i++, b->used++) if (b->used < b->room) b->buf[b->used] = s[i];
}
#define STANDARD_SNPRINTF 2u            /* _CRT_INTERNAL_PRINTF_STANDARD_SNPRINTF_BEHAVIOR */
/* Two ways, as in Windows:
   - standard (snprintf): always ends with '\0' (cut short if needed) and
     returns the whole length;
   - the old way (_snprintf): an exact fit has no '\0' and returns its
     length; too long fills the buffer and returns -1. */
static WINAPI int stdio_common_vsprintf(u64 options, char *buf, size_t room, const char *fmt, void *locale, char *ap) {
    (void)locale;
    if (!buf) room = 0;
    struct buffer b = { buf, room, 0 };
    int n = win_format(put_buffer, &b, fmt, ap);
    if (n < 0) { if (room) buf[0] = '\0'; return n; }
    if (options & STANDARD_SNPRINTF) {
        if (room) buf[(u64)n < room ? (u64)n : room - 1] = '\0';
        return n;
    }
    if (!buf) return n;                                   /* (just measuring) */
    if ((u64)n < room) { buf[n] = '\0'; return n; }
    if ((u64)n == room) return n;
    return -1;
}

static const struct win_export ucrt_list[] = {
    { "crt", "__C_specific_handler",            (void *)c_specific_handler },
    { "crt", "__getmainargs",                   (void *)getmainargs },
    { "crt", "__p___argc",                      (void *)p_argc },
    { "crt", "__p__acmdln",                   (void *)p_acmdln },
    { "crt", "__p___argv",                      (void *)p_argv },
    { "crt", "__p__commode",                    (void *)p_commode },
    { "crt", "__p__environ",                    (void *)p_environ },
    { "crt", "__p__fmode",                      (void *)p_fmode },
    { "crt", "__set_app_type",                  (void *)set_app_type },
    { "crt", "__setusermatherr",                (void *)setusermatherr },
    { "crt", "__stdio_common_vsprintf",         (void *)stdio_common_vsprintf },
    { "crt", "_c_exit",                         (void *)c_exit },
    { "crt", "_cexit",                          (void *)cexit },
    { "crt", "_configthreadlocale",             (void *)configthreadlocale },
    { "crt", "_configure_narrow_argv",          (void *)configure_narrow_argv },
    { "crt", "_crt_atexit",                     (void *)crt_atexit },
    { "crt", "_errno",                          (void *)errno_fn },
    { "crt", "_exit",                           (void *)quick_exit_ },
    { "crt", "_initialize_narrow_environment",  (void *)initialize_narrow_environment },
    { "crt", "_initterm",                       (void *)initterm },
    { "crt", "_initterm_e",                     (void *)initterm_e },
    { "crt", "_set_app_type",                   (void *)set_app_type },
    { "crt", "_set_fmode",                      (void *)set_fmode },
    { "crt", "_set_invalid_parameter_handler",  (void *)set_invalid_parameter_handler },
    { "crt", "_set_new_mode",                   (void *)set_new_mode },
    { "crt", "abort",                           (void *)abort_ },
    { "crt", "abs",                             (void *)abs_ },
    { "crt", "atexit",                          (void *)crt_atexit },
    { "crt", "atoi",                            (void *)atoi_ },
    { "crt", "atol",                            (void *)atol_ },
    { "crt", "atoll",                           (void *)atoll_ },
    { "crt", "calloc",                          (void *)calloc_ },
    { "crt", "exit",                            (void *)exit_ },
    { "crt", "free",                            (void *)free_ },
    { "crt", "_msize",                          (void *)msize_ },
    { "crt", "isalnum",                         (void *)isalnum_ },
    { "crt", "isalpha",                         (void *)isalpha_ },
    { "crt", "isdigit",                         (void *)isdigit_ },
    { "crt", "islower",                         (void *)islower_ },
    { "crt", "isprint",                         (void *)isprint_ },
    { "crt", "ispunct",                         (void *)ispunct_ },
    { "crt", "isspace",                         (void *)isspace_ },
    { "crt", "isupper",                         (void *)isupper_ },
    { "crt", "isxdigit",                        (void *)isxdigit_ },
    { "crt", "labs",                            (void *)labs_ },
    { "crt", "malloc",                          (void *)malloc_ },
    { "crt", "memchr",                          (void *)memchr_ },
    { "crt", "memcmp",                          (void *)memcmp_ },
    { "crt", "memcpy",                          (void *)memcpy_ },
    { "crt", "memmove",                         (void *)memmove_ },
    { "crt", "memset",                          (void *)memset_ },
    { "crt", "quick_exit",                      (void *)quick_exit_ },
    { "crt", "realloc",                         (void *)realloc_ },
    { "crt", "signal",                          (void *)signal_ },
    { "crt", "strcat",                          (void *)strcat_ },
    { "crt", "strchr",                          (void *)strchr_ },
    { "crt", "strcmp",                          (void *)strcmp_ },
    { "crt", "strcpy",                          (void *)strcpy_ },
    { "crt", "strlen",                          (void *)strlen_ },
    { "crt", "strncmp",                         (void *)strncmp_ },
    { "crt", "strncpy",                         (void *)strncpy_ },
    { "crt", "strrchr",                         (void *)strrchr_ },
    { "crt", "strstr",                          (void *)strstr_ },
    { "crt", "strtol",                          (void *)strtol_ },
    { "crt", "strtoll",                         (void *)strtoll_ },
    { "crt", "strtoul",                         (void *)strtoul_ },
    { "crt", "tolower",                         (void *)tolower_ },
    { "crt", "toupper",                         (void *)toupper_ },
};
const struct win_module ucrt_module = { ucrt_list, sizeof ucrt_list / sizeof *ucrt_list };

/* ---------- (Ed9 V9) More of the C runtime, for C++ programs ---------- */
static WINAPI size_t strnlen_(const char *s, size_t max) { size_t n = 0; while (n < max && s[n]) n++; return n; }
static WINAPI size_t wcslen_(const WORD *s) { size_t n = 0; while (s[n]) n++; return n; }
static WINAPI size_t wcsnlen_(const WORD *s, size_t max) { size_t n = 0; while (n < max && s[n]) n++; return n; }
/* The "C" locale: a full stop for decimals, nothing else. lconv: ten
   char *, eight chars, then eight wchar_t * (ucrt's layout). */
static WINAPI void *localeconv_(void) {
    static u64 lc[32];
    static WORD wempty[1], wdot[2] = { '.', 0 };
    static char dot[] = ".", empty[] = "";
    if (!lc[0]) {
        for (int i = 0; i < 10; i++) lc[i] = (u64)empty;
        lc[0] = (u64)dot;
        BYTE *c = (BYTE *)&lc[10];
        for (int i = 0; i < 8; i++) c[i] = 127;      /* CHAR_MAX: "not given" */
        for (int i = 11; i < 19; i++) lc[i] = (u64)wempty;
        lc[11] = (u64)wdot;
    }
    return lc;
}
/* Wide characters in the "C" locale: bytes as they are (Latin-1). */
static WINAPI size_t mbrtowc_(WORD *wc, const char *s, size_t n, void *state) {
    (void)state;
    if (!s) return 0;
    if (!n) return (size_t)-2;
    if (wc) *wc = (BYTE)*s;
    return *s ? 1 : 0;
}
static WINAPI size_t wcrtomb_(char *s, WORD wc, void *state) {
    (void)state;
    if (!s) return 1;
    if (wc > 255) { errno_ = 42; return (size_t)-1; }   /* EILSEQ */
    *s = (char)wc;
    return 1;
}
static WINAPI int rand_s_(unsigned *v) {
    if (!v) return 22;                               /* EINVAL */
    if (random_bytes(v, sizeof *v) < 0) { *v = 0; return 22; }   /* (Ed11 V3: programs make keys with this, so nothing weaker is passed off) */
    return 0;
}
/* (Ed9 V10) strtod and atof: decimal numbers (with an exponent), "inf"
   and "nan". Close, though not always to the last bit. */
static WINAPI double strtod_(const char *s, char **end) {
    const char *p = s;
    while (*p == ' ' || (*p >= 9 && *p <= 13)) p++;
    int neg = 0;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    if ((p[0] | 32) == 'i' && (p[1] | 32) == 'n' && (p[2] | 32) == 'f') { if (end) *end = (char *)p + 3; return neg ? -__builtin_inf() : __builtin_inf(); }
    if ((p[0] | 32) == 'n' && (p[1] | 32) == 'a' && (p[2] | 32) == 'n') { if (end) *end = (char *)p + 3; return __builtin_nan(""); }
    double v = 0;
    int digits = 0, exp10 = 0;
    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p++ - '0'); digits++; }
    if (*p == '.') { p++; while (*p >= '0' && *p <= '9') { v = v * 10 + (*p++ - '0'); exp10--; digits++; } }
    if (!digits) { if (end) *end = (char *)s; return 0; }
    if ((*p | 32) == 'e') {
        const char *q = p + 1;
        int eneg = 0, e = 0, any = 0;
        if (*q == '+' || *q == '-') eneg = *q++ == '-';
        while (*q >= '0' && *q <= '9') { if (e < 10000) e = e * 10 + (*q - '0'); q++; any = 1; }
        if (any) { exp10 += eneg ? -e : e; p = q; }
    }
    double scale = 1, ten = 10;
    int e = exp10 < 0 ? -exp10 : exp10;
    while (e) { if (e & 1) scale *= ten; ten *= ten; e >>= 1; }
    v = exp10 < 0 ? v / scale : v * scale;
    if (end) *end = (char *)p;
    return neg ? -v : v;
}
static WINAPI double atof_(const char *s) { return strtod_(s, 0); }

static const struct win_export ucrt_more_list[] = {
    { "crt", "atof",                            (void *)atof_ },
    { "crt", "strtod",                          (void *)strtod_ },
    { "crt", "localeconv",                      (void *)localeconv_ },
    { "crt", "mbrtowc",                         (void *)mbrtowc_ },
    { "crt", "rand_s",                          (void *)rand_s_ },
    { "crt", "strnlen",                         (void *)strnlen_ },
    { "crt", "wcrtomb",                         (void *)wcrtomb_ },
    { "crt", "wcslen",                          (void *)wcslen_ },
    { "crt", "wcsnlen",                         (void *)wcsnlen_ },
};
const struct win_module ucrt_more_module = { ucrt_more_list, sizeof ucrt_more_list / sizeof *ucrt_more_list };
