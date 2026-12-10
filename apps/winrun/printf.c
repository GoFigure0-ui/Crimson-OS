/* printf.c — (Ed9 V2) printf-style formatting the way Windows programs
   expect it, written for Crimson. Differences from Crimson's own C
   library: the arguments come as a Windows va_list (a plain pointer to
   8-byte slots), "long" is 32 bits (%ld), and %I64d / %I32d exist.

   Supported: flags - + space # 0, width and precision (also *), length
   hh h l ll L I I32 I64 j z t, and conversions d i u o x X c s p n % f F
   e E g G a A (a/A as hex like the others: rarely used). */
#include "win.h"

struct out { win_put_fn put; void *ctx; int count; };

static void emit(struct out *o, const char *s, int n) {
    if (n > 0) { o->put(o->ctx, s, n); o->count += n; }
}
static void pad(struct out *o, char c, int n) {
    char buf[32];
    for (int i = 0; i < (int)sizeof buf; i++) buf[i] = c;
    while (n > 0) { int k = n > (int)sizeof buf ? (int)sizeof buf : n; emit(o, buf, k); n -= k; }
}

static u64 next_u64(char **ap) { u64 v = *(u64 *)*ap; *ap += 8; return v; }
static double next_double(char **ap) {
    double d;
    BYTE *src = (BYTE *)*ap, *dst = (BYTE *)&d;
    for (int i = 0; i < 8; i++) dst[i] = src[i];
    *ap += 8;
    return d;
}

/* A field: [sign/prefix][zeros][digits], padded to `width`. */
static void field(struct out *o, const char *prefix, int plen, const char *digits, int dlen,
                  int zeros, int width, int left, int zero_pad) {
    int total = plen + zeros + dlen;
    if (zero_pad && !left && total < width) { zeros += width - total; total = width; }
    if (!left) pad(o, ' ', width - total);
    emit(o, prefix, plen);
    pad(o, '0', zeros);
    emit(o, digits, dlen);
    if (left) pad(o, ' ', width - total);
}

/* ---------- Floating point ----------
   Exact, like Windows' own C runtime: a double is m x 2^e exactly, so its
   full decimal expansion is found with whole-number arithmetic (at most
   767 digits), then rounded to what was asked, half-to-even on exact
   ties. No rounding happens in floating point. */
#define LIMBS 100                        /* base 10^9: room for 900 digits */
#define DIG_MAX 800

struct decimal { char d[DIG_MAX]; int n, point; };   /* value = 0.d[0]d[1]... x 10^point */

static void exact_digits(double v, struct decimal *x) {
    u64 bits;
    BYTE *b = (BYTE *)&bits, *src = (BYTE *)&v;
    for (int i = 0; i < 8; i++) b[i] = src[i];
    u64 mant = bits & ((1ull << 52) - 1);
    int exp = (int)((bits >> 52) & 0x7FF);
    u64 m = exp ? mant | 1ull << 52 : mant;
    int e = exp ? exp - 1075 : -1074;
    x->n = 0; x->point = 0;
    if (!m) return;
    DWORD limb[LIMBS];
    int nl = 0;
    while (m) { limb[nl++] = (DWORD)(m % 1000000000u); m /= 1000000000u; }
    int times = e >= 0 ? e : -e, by = e >= 0 ? 2 : 5;
    for (int t = 0; t < times; t++) {               /* x 2^e, or x 5^-e (then / 10^-e) */
        u64 carry = 0;
        for (int i = 0; i < nl; i++) {
            u64 p = (u64)limb[i] * (u64)by + carry;
            limb[i] = (DWORD)(p % 1000000000u);
            carry = p / 1000000000u;
        }
        if (carry && nl < LIMBS) limb[nl++] = (DWORD)carry;
    }
    /* Into decimal digits, most significant first. */
    char tmp[9];
    for (int i = nl - 1; i >= 0; i--) {
        DWORD l = limb[i];
        for (int k = 8; k >= 0; k--) { tmp[k] = (char)('0' + l % 10); l /= 10; }
        int k = 0;
        if (i == nl - 1) while (k < 8 && tmp[k] == '0') k++;   /* no leading zeros */
        for (; k < 9 && x->n < DIG_MAX; k++) x->d[x->n++] = tmp[k];
    }
    x->point = x->n - (e < 0 ? -e : 0);
    while (x->n > 0 && x->d[x->n - 1] == '0') x->n--;       /* trailing zeros say nothing */
}

/* Keeps the first `keep` digits, rounded half-to-even. */
static void round_to(struct decimal *x, int keep) {
    if (keep >= x->n) return;
    if (keep < 0) { x->n = 0; return; }
    int up;
    char next = x->d[keep];
    if (next > '5') up = 1;
    else if (next < '5') up = 0;
    else {
        int rest = 0;
        for (int i = keep + 1; i < x->n; i++) if (x->d[i] != '0') rest = 1;
        up = rest || (keep > 0 && (x->d[keep - 1] - '0') % 2);
    }
    x->n = keep;
    if (!up) { while (x->n > 0 && x->d[x->n - 1] == '0') x->n--; return; }
    int i = keep - 1;
    while (i >= 0 && x->d[i] == '9') i--;
    if (i < 0) { x->d[0] = '1'; x->n = 1; x->point++; return; }   /* 999.. -> 1000.. */
    x->d[i]++;
    x->n = i + 1;
}

static char digit_at(const struct decimal *x, int i) { return i >= 0 && i < x->n ? x->d[i] : '0'; }

/* "123.456": `prec` decimals. */
static int fmt_fixed(char *buf, int room, double v, int prec, int alt) {
    struct decimal x;
    exact_digits(v, &x);
    round_to(&x, x.point + prec);
    int n = 0;
    if (x.point <= 0 || x.n == 0) buf[n++] = '0';
    else for (int i = 0; i < x.point && n < room - 2; i++) buf[n++] = digit_at(&x, i);
    if (prec > 0 || alt) buf[n++] = '.';
    for (int i = 0; i < prec && n < room; i++) buf[n++] = digit_at(&x, x.point + i);
    return n;
}

/* "1.234560e+02": `prec` decimals after the first digit. */
static int fmt_exp(char *buf, int room, double v, int prec, int upper, int alt) {
    struct decimal x;
    exact_digits(v, &x);
    round_to(&x, prec + 1);
    int e = x.n ? x.point - 1 : 0;
    int n = 0;
    buf[n++] = digit_at(&x, 0);
    if (prec > 0 || alt) buf[n++] = '.';
    for (int i = 1; i <= prec && n < room - 6; i++) buf[n++] = digit_at(&x, i);
    buf[n++] = upper ? 'E' : 'e';
    buf[n++] = e < 0 ? '-' : '+';
    if (e < 0) e = -e;
    if (e >= 100) buf[n++] = (char)('0' + e / 100);
    buf[n++] = (char)('0' + e / 10 % 10);
    buf[n++] = (char)('0' + e % 10);
    return n;
}

/* %g: %e or %f, whichever C says (by the exponent once rounded to `prec`
   significant digits), without trailing zeros unless #. */
static int fmt_general(char *buf, int room, double v, int prec, int upper, int alt) {
    if (prec == 0) prec = 1;
    struct decimal x;
    exact_digits(v, &x);
    round_to(&x, prec);
    int e = x.n ? x.point - 1 : 0;
    int n;
    if (e < -4 || e >= prec) n = fmt_exp(buf, room, v, prec - 1, upper, alt);
    else n = fmt_fixed(buf, room, v, prec - 1 - e, alt);
    if (!alt) {
        int dot = -1, exp_at = n;
        for (int i = 0; i < n; i++) { if (buf[i] == '.') dot = i; if (buf[i] == 'e' || buf[i] == 'E') { exp_at = i; break; } }
        if (dot >= 0) {
            int end = exp_at;
            while (end > dot + 1 && buf[end - 1] == '0') end--;
            if (end == dot + 1) end = dot;
            for (int i = exp_at; i < n; i++) buf[end + i - exp_at] = buf[i];
            n = end + (n - exp_at);
        }
    }
    return n;
}

int win_format(win_put_fn put, void *ctx, const char *fmt, char *ap) {
    struct out o = { put, ctx, 0 };
    if (!fmt) return -1;
    while (*fmt) {
        const char *start = fmt;
        while (*fmt && *fmt != '%') fmt++;
        emit(&o, start, (int)(fmt - start));
        if (!*fmt) break;
        fmt++;                                         /* past '%' */
        int left = 0, plus = 0, space = 0, alt = 0, zero = 0;
        for (;; fmt++) {
            if (*fmt == '-') left = 1;
            else if (*fmt == '+') plus = 1;
            else if (*fmt == ' ') space = 1;
            else if (*fmt == '#') alt = 1;
            else if (*fmt == '0') zero = 1;
            else break;
        }
        int width = 0, prec = -1;
        if (*fmt == '*') { width = (int)(LONG)next_u64(&ap); if (width < 0) { left = 1; width = -width; } fmt++; }
        else while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            if (*fmt == '*') { prec = (int)(LONG)next_u64(&ap); if (prec < 0) prec = -1; fmt++; }
            else while (*fmt >= '0' && *fmt <= '9') prec = prec * 10 + (*fmt++ - '0');
        }
        if (width > 4096) width = 4096;
        if (prec > 4096) prec = 4096;
        /* Length: bits of the argument (0: int, 32 bits). */
        int bits = 32;
        if (*fmt == 'h') { fmt++; bits = 16; if (*fmt == 'h') { fmt++; bits = 8; } }
        else if (*fmt == 'l') { fmt++; bits = 32; if (*fmt == 'l') { fmt++; bits = 64; } }   /* Windows: long is 32 bits */
        else if (*fmt == 'L' || *fmt == 'j' || *fmt == 'z' || *fmt == 't') { fmt++; bits = 64; }
        else if (*fmt == 'I') {
            fmt++;
            if (fmt[0] == '6' && fmt[1] == '4') { fmt += 2; bits = 64; }
            else if (fmt[0] == '3' && fmt[1] == '2') { fmt += 2; bits = 32; }
            else bits = 64;                                   /* %Iu: pointer-sized */
        }
        char c = *fmt;
        if (!c) break;
        fmt++;
        char digits[700];                              /* (%f of the biggest double, 300 decimals) */
        char prefix[3];
        int plen = 0, n = 0;
        switch (c) {
            case 'd': case 'i': {
                u64 raw = next_u64(&ap);
                i64 v = bits == 64 ? (i64)raw : bits == 16 ? (short)raw : bits == 8 ? (signed char)raw : (int)raw;
                u64 m = v < 0 ? (u64)0 - (u64)v : (u64)v;
                if (v < 0) prefix[plen++] = '-';
                else if (plus) prefix[plen++] = '+';
                else if (space) prefix[plen++] = ' ';
                char t[24]; int k = 0;
                do { t[k++] = (char)('0' + m % 10); m /= 10; } while (m);
                if (prec == 0 && v == 0) k = 0;
                while (k) digits[n++] = t[--k];
                field(&o, prefix, plen, digits, n, prec > n ? prec - n : 0, width, left, zero && prec < 0);
                break;
            }
            case 'u': case 'o': case 'x': case 'X': case 'p': {
                u64 v = next_u64(&ap);
                if (c == 'p') { bits = 64; if (prec < 0) prec = 16; }   /* Windows: 16 hex digits */
                if (bits == 32) v = (DWORD)v; else if (bits == 16) v = (WORD)v; else if (bits == 8) v = (BYTE)v;
                unsigned base = c == 'u' ? 10 : c == 'o' ? 8 : 16;
                const char *dig = c == 'x' ? "0123456789abcdef" : "0123456789ABCDEF";
                char t[24]; int k = 0;
                u64 m = v;
                do { t[k++] = dig[m % base]; m /= base; } while (m);
                if (prec == 0 && v == 0) k = 0;
                if (alt && v && (c == 'x' || c == 'X')) { prefix[plen++] = '0'; prefix[plen++] = c; }
                if (alt && c == 'o' && (v != 0 || k == 0) && prec <= k) prec = k + 1;   /* a leading 0, once */
                while (k) digits[n++] = t[--k];
                field(&o, prefix, plen, digits, n, prec > n ? prec - n : 0, width, left, zero && prec < 0);
                break;
            }
            case 'c': {
                char ch = (char)next_u64(&ap);
                field(&o, "", 0, &ch, 1, 0, width, left, 0);
                break;
            }
            case 's': case 'S': {
                const char *s = (const char *)next_u64(&ap);
                if (!s) s = "(null)";                        /* (wide strings, %ls and %S, come later) */
                int len = 0;
                while (s[len] && (prec < 0 || len < prec)) len++;
                field(&o, "", 0, s, len, 0, width, left, 0);
                break;
            }
            case 'n': {
                void *p = (void *)next_u64(&ap);
                if (p) {                                     /* as wide as the length says */
                    if (bits == 8) *(signed char *)p = (signed char)o.count;
                    else if (bits == 16) *(short *)p = (short)o.count;
                    else if (bits == 64) *(long long *)p = o.count;
                    else *(int *)p = o.count;
                }
                break;
            }
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
                double v = next_double(&ap);
                if (prec < 0) prec = 6;
                if (prec > 300) prec = 300;
                int neg = v < 0 || (v == 0 && 1 / v < 0);
                if (neg) v = -v;
                if (neg) prefix[plen++] = '-';
                else if (plus) prefix[plen++] = '+';
                else if (space) prefix[plen++] = ' ';
                int upper = c == 'F' || c == 'E' || c == 'G' || c == 'A';
                if (v != v) { field(&o, prefix, plen, upper ? "NAN" : "nan", 3, 0, width, left, 0); break; }
                if (v > 1.7976931348623157e308) { field(&o, prefix, plen, upper ? "INF" : "inf", 3, 0, width, left, 0); break; }
                if (c == 'f' || c == 'F') n = fmt_fixed(digits, sizeof digits, v, prec, alt);
                else if (c == 'e' || c == 'E' || c == 'a' || c == 'A') n = fmt_exp(digits, sizeof digits, v, prec, upper, alt);
                else n = fmt_general(digits, sizeof digits, v, prec, upper, alt);
                field(&o, prefix, plen, digits, n, 0, width, left, zero);
                break;
            }
            case '%': emit(&o, "%", 1); break;
            default:                                         /* unknown: print it as it was */
                emit(&o, "%", 1);
                emit(&o, &c, 1);
                break;
        }
    }
    return o.count;
}
