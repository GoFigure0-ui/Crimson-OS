/* libm.c — maths for Crimson OS programs (Edition 8 V8), mainly so
   JavaScript's Math works.

   The x86's own maths unit (the "x87", in every 64-bit PC) does the hard
   parts: logarithms (fyl2x), powers of two (f2xm1, fscale), angles
   (fsin, fcos, fptan, fpatan) and exact remainders (fprem). It works with
   64-bit mantissas, eleven bits more than a double has, so results
   rounded back to doubles are as good as JavaScript needs. Special values
   (NaN, infinities, minus zero) are handled first, as C and JavaScript
   expect. */
#include <math.h>
#include <stdint.h>

typedef long double ld;

static uint64_t bits(double x) { union { double d; uint64_t u; } v = { x }; return v.u; }
static double from_bits(uint64_t u) { union { uint64_t u; double d; } v = { u }; return v.d; }

double fabs(double x) { return from_bits(bits(x) & ~(1ULL << 63)); }
float fabsf(float x) { return (float)fabs(x); }
double copysign(double x, double y) { return from_bits((bits(x) & ~(1ULL << 63)) | (bits(y) & (1ULL << 63))); }

double sqrt(double x) { double r; __asm__ ("sqrtsd %1, %0" : "=x"(r) : "x"(x)); return r; }
float sqrtf(float x) { return (float)sqrt(x); }
static ld sqrtl_(ld x) { ld r; __asm__ ("fsqrt" : "=t"(r) : "0"(x)); return r; }

/* ---------- Rounding ---------- */
double trunc(double x) {
    if (!(fabs(x) < 4503599627370496.0)) return x;            /* 2^52 and up (and NaN, inf): already whole */
    double t = (double)(long long)x;
    return t == 0 ? copysign(0.0, x) : t;
}
double floor(double x) { double t = trunc(x); return t > x ? t - 1 : t; }
double ceil(double x) { double t = trunc(x); t = t < x ? t + 1 : t; return t == 0 ? copysign(0.0, x) : t; }
double round(double x) {                                      /* halves away from zero */
    double t = trunc(x), f = fabs(x - t);
    if (f >= 0.5) t += x > 0 ? 1 : -1;
    return t == 0 ? copysign(0.0, x) : t;
}
double rint(double x) {                                       /* in the current rounding mode */
    if (!(fabs(x) < 4503599627370496.0)) return x;
    double big = copysign(4503599627370496.0, x);
    volatile double t = x + big;
    double r = t - big;
    return r == 0 ? copysign(0.0, x) : r;
}
double nearbyint(double x) { return rint(x); }
long lrint(double x) { return (long)rint(x); }
long long llrint(double x) { return (long long)rint(x); }

double fmod(double x, double y) {
    if (isnan(x) || isnan(y) || isinf(x) || y == 0) return NAN;
    if (isinf(y)) return x;
    ld r;
    __asm__ ("1: fprem\n\t fnstsw %%ax\n\t sahf\n\t jp 1b" : "=t"(r) : "0"((ld)x), "u"((ld)y) : "ax", "cc");
    return (double)r;
}
double remainder(double x, double y) {
    if (isnan(x) || isnan(y) || isinf(x) || y == 0) return NAN;
    if (isinf(y)) return x;
    ld r;
    __asm__ ("1: fprem1\n\t fnstsw %%ax\n\t sahf\n\t jp 1b" : "=t"(r) : "0"((ld)x), "u"((ld)y) : "ax", "cc");
    return (double)r;
}

double fmin(double a, double b) { if (isnan(a)) return b; if (isnan(b)) return a; if (a == b) return signbit(a) ? a : b; return a < b ? a : b; }
double fmax(double a, double b) { if (isnan(a)) return b; if (isnan(b)) return a; if (a == b) return signbit(a) ? b : a; return a > b ? a : b; }

double ldexp(double x, int e) { ld r; __asm__ ("fscale" : "=t"(r) : "0"((ld)x), "u"((ld)e)); return (double)r; }
double scalbn(double x, int e) { return ldexp(x, e); }
double frexp(double x, int *e) {
    *e = 0;
    if (x == 0 || isnan(x) || isinf(x)) return x;
    uint64_t u = bits(x);
    int ex = (int)(u >> 52 & 0x7FF);
    if (!ex) { x *= 18014398509481984.0; u = bits(x); ex = (int)(u >> 52 & 0x7FF) - 54; }   /* tiny: scale up first */
    *e += ex - 1022;
    return from_bits((u & ~(0x7FFULL << 52)) | (1022ULL << 52));
}
double modf(double x, double *ip) { double t = trunc(x); *ip = t; return isinf(x) ? copysign(0.0, x) : x - t; }

/* ---------- Logarithms ---------- */
static ld ln2_ld(void) { ld r; __asm__ ("fldln2" : "=t"(r)); return r; }
static ld lg2_ld(void) { ld r; __asm__ ("fldlg2" : "=t"(r)); return r; }
static ld l2e_ld(void) { ld r; __asm__ ("fldl2e" : "=t"(r)); return r; }
static ld fyl2x(ld y, ld x) { ld r; __asm__ ("fyl2x" : "=t"(r) : "0"(x), "u"(y) : "st(1)"); return r; }      /* y * log2(x) */
static ld fyl2xp1(ld y, ld x) { ld r; __asm__ ("fyl2xp1" : "=t"(r) : "0"(x), "u"(y) : "st(1)"); return r; } /* y * log2(1+x) */

static int log_special(double x, double *out) {
    if (isnan(x)) { *out = x; return 1; }
    if (x < 0) { *out = NAN; return 1; }
    if (x == 0) { *out = -INFINITY; return 1; }
    if (isinf(x)) { *out = x; return 1; }
    return 0;
}
double log(double x)   { double s; if (log_special(x, &s)) return s; return (double)fyl2x(ln2_ld(), x); }
double log2(double x)  { double s; if (log_special(x, &s)) return s; return (double)fyl2x(1.0L, x); }
double log10(double x) { double s; if (log_special(x, &s)) return s; return (double)fyl2x(lg2_ld(), x); }
double log1p(double x) {
    if (isnan(x)) return x;
    if (x < -1) return NAN;
    if (x == -1) return -INFINITY;
    if (isinf(x)) return x;
    if (x == 0) return x;
    if (fabs(x) < 0.29) return (double)fyl2xp1(ln2_ld(), x);  /* (the instruction's range: accurate near 0) */
    return (double)fyl2x(ln2_ld(), 1.0L + x);
}

/* ---------- Powers ---------- */
/* 2^t for any t (long double), done as 2^frac * 2^int. */
static ld exp2_ld(ld t) {
    ld i, f, r;
    __asm__ ("frndint" : "=t"(i) : "0"(t));
    f = t - i;                                                /* -0.5 .. 0.5 */
    __asm__ ("f2xm1" : "=t"(r) : "0"(f));
    r += 1.0L;
    __asm__ ("fscale" : "=t"(r) : "0"(r), "u"(i));
    return r;
}
double exp2(double x) {
    if (isnan(x)) return x;
    if (isinf(x)) return x > 0 ? x : 0.0;
    if (x > 1100) return INFINITY;
    if (x < -1100) return 0.0;
    return (double)exp2_ld(x);
}
double exp(double x) {
    if (isnan(x)) return x;
    if (isinf(x)) return x > 0 ? x : 0.0;
    if (x > 710) return INFINITY;
    if (x < -746) return 0.0;
    return (double)exp2_ld((ld)x * l2e_ld());
}
double expm1(double x) {
    if (isnan(x) || x == 0) return x;
    if (isinf(x)) return x > 0 ? x : -1.0;
    if (x > 710) return INFINITY;
    if (x < -50) return -1.0;
    ld t = (ld)x * l2e_ld();
    if (t > -1 && t < 1) { ld r; __asm__ ("f2xm1" : "=t"(r) : "0"(t)); return (double)r; }   /* accurate near 0 */
    return (double)(exp2_ld(t) - 1.0L);
}

static int is_int(double y) { return !isinf(y) && trunc(y) == y; }
static int is_odd(double y) { return is_int(y) && fabs(y) < 9007199254740992.0 && ((long long)y & 1); }

double pow(double x, double y) {
    if (y == 0) return 1.0;
    if (x == 1) return 1.0;
    if (isnan(x) || isnan(y)) return NAN;
    if (isinf(y)) {
        double ax = fabs(x);
        if (ax == 1) return 1.0;
        return (ax > 1) == (y > 0) ? INFINITY : 0.0;
    }
    if (x == 0) {
        if (y < 0) return is_odd(y) ? copysign(INFINITY, x) : INFINITY;
        return is_odd(y) ? x : 0.0;
    }
    if (isinf(x)) {
        if (x > 0) return y > 0 ? INFINITY : 0.0;
        if (y > 0) return is_odd(y) ? -INFINITY : INFINITY;
        return is_odd(y) ? -0.0 : 0.0;
    }
    int neg = 0;
    if (x < 0) {
        if (!is_int(y)) return NAN;
        neg = is_odd(y);
        x = -x;
    }
    ld r;
    if (is_int(y) && fabs(y) <= 64) {                          /* whole powers: exactly, by squaring */
        long n = (long)fabs(y);
        ld b = x;
        r = 1.0L;
        while (n) { if (n & 1) r *= b; b *= b; n >>= 1; }
        if (y < 0) r = 1.0L / r;
    } else {
        ld t = fyl2x((ld)y, (ld)x);                           /* y * log2(x) */
        if (t > 1100) return neg ? -INFINITY : INFINITY;
        if (t < -1100) return neg ? -0.0 : 0.0;
        r = exp2_ld(t);
    }
    double d = (double)r;
    return neg ? -d : d;
}

double cbrt(double x) {
    if (x == 0 || isnan(x) || isinf(x)) return x;
    ld ax = fabs(x);
    ld y = exp2_ld(fyl2x(1.0L, ax) / 3.0L);
    y = y - (y * y * y - ax) / (3.0L * y * y);                /* one Newton step, for exact cubes */
    return copysign((double)y, x);
}

double hypot(double x, double y) {
    if (isinf(x) || isinf(y)) return INFINITY;
    if (isnan(x) || isnan(y)) return NAN;
    ld a = x, b = y;
    return (double)sqrtl_(a * a + b * b);                    /* (long double: no overflow on the way) */
}

/* ---------- Angles ---------- */
static ld fabsl_(ld x) { return x < 0 ? -x : x; }
/* x reduced to within the instructions' range (|x| < 2^63). Angles beyond
   that (about 10^19) come out only roughly right: the reduction would need
   pi to hundreds of bits, and no page needs such angles. Below it, results
   are within a bit of exact (tested against the Mac's libm). */
static ld reduce(ld x) {
    if (fabsl_(x) < 9.2e18L) return x;
    ld twopi = 6.283185307179586476925286766559L, r;
    __asm__ ("1: fprem1\n\t fnstsw %%ax\n\t sahf\n\t jp 1b" : "=t"(r) : "0"(x), "u"(twopi) : "ax", "cc");
    return r;
}

double sin(double x) { if (isnan(x) || isinf(x)) return NAN; if (x == 0) return x; ld r; __asm__ ("fsin" : "=t"(r) : "0"(reduce(x))); return (double)r; }
double cos(double x) { if (isnan(x) || isinf(x)) return NAN; ld r; __asm__ ("fcos" : "=t"(r) : "0"(reduce(x))); return (double)r; }
double tan(double x) {
    if (isnan(x) || isinf(x)) return NAN;
    if (x == 0) return x;
    ld r, one;
    __asm__ ("fptan" : "=t"(one), "=u"(r) : "0"(reduce(x)));
    (void)one;
    return (double)r;
}
static ld fpatan(ld y, ld x) { ld r; __asm__ ("fpatan" : "=t"(r) : "0"(x), "u"(y) : "st(1)"); return r; }   /* atan2(y, x) */
double atan2(double y, double x) { if (isnan(x) || isnan(y)) return NAN; return (double)fpatan(y, x); }
double atan(double x) { if (isnan(x)) return x; if (x == 0) return x; return (double)fpatan(x, 1.0L); }
double asin(double x) {
    if (isnan(x) || fabs(x) > 1) return NAN;
    if (x == 0) return x;
    ld a = x;
    return (double)fpatan(a, sqrtl_((1.0L - a) * (1.0L + a)));
}
double acos(double x) {
    if (isnan(x) || fabs(x) > 1) return NAN;
    ld a = x;
    return (double)fpatan(sqrtl_((1.0L - a) * (1.0L + a)), a);
}

/* ---------- Hyperbolic ---------- */
double sinh(double x) {
    if (isnan(x) || isinf(x) || x == 0) return x;
    if (fabs(x) < 1) { double e = expm1(fabs(x)); return copysign((e + e / (e + 1)) / 2, x); }
    if (fabs(x) > 710.5) return copysign(INFINITY, x);
    ld e = exp2_ld((ld)fabs(x) * l2e_ld());
    return copysign((double)((e - 1.0L / e) / 2), x);
}
double cosh(double x) {
    if (isnan(x)) return x;
    if (isinf(x)) return INFINITY;
    if (fabs(x) > 710.5) return INFINITY;
    ld e = exp2_ld((ld)fabs(x) * l2e_ld());
    return (double)((e + 1.0L / e) / 2);
}
double tanh(double x) {
    if (isnan(x) || x == 0) return x;
    if (fabs(x) > 22) return copysign(1.0, x);
    double e = expm1(2 * fabs(x));
    return copysign(e / (e + 2), x);
}
double asinh(double x) {
    if (isnan(x) || isinf(x) || x == 0) return x;
    double a = fabs(x);
    double r = a < 0.5 ? log1p(a + a * a / (1 + sqrt(1 + a * a))) : (double)fyl2x(ln2_ld(), (ld)a + sqrtl_((ld)a * a + 1.0L));
    return copysign(r, x);
}
double acosh(double x) {
    if (isnan(x) || x < 1) return NAN;
    if (isinf(x)) return x;
    return (double)fyl2x(ln2_ld(), (ld)x + sqrtl_(((ld)x - 1.0L) * ((ld)x + 1.0L)));
}
double atanh(double x) {
    if (isnan(x) || fabs(x) > 1) return NAN;
    if (x == 0) return x;
    if (fabs(x) == 1) return copysign(INFINITY, x);
    ld a = x, t = 2.0L * a / (1.0L - a);                       /* atanh(x) = ln(1+t)/2, all in long double */
    ld r = (t > -0.29L && t < 0.29L) ? fyl2xp1(ln2_ld(), t) : fyl2x(ln2_ld(), 1.0L + t);
    return (double)(r / 2);
}
