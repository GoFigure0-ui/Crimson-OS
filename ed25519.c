/* ed25519.c — SHA-512 and Ed25519 signatures (Edition 8 V7); see ed25519.h.

   Numbers modulo p = 2^255 - 19 are kept as 16 pieces of 16 bits (in
   64-bit integers, so sums and products have room before they're carried).
   Points on the curve use "extended" coordinates (X, Y, Z, T), where the
   point is (X/Z, Y/Z) and T = XY/Z, so adding needs no division. The
   curve's constants (d, the square root of -1, the base point) are worked
   out at the start rather than written in. The layout follows the
   well-known public-domain TweetNaCl. */
#include "ed25519.h"

/* ---------- SHA-512 ---------- */
static const uint64_t K512[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};

static uint64_t ror64(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }

static void sha512_block(uint64_t h[8], const uint8_t *b) {
    uint64_t w[80];
    for (int i = 0; i < 16; i++) {
        uint64_t v = 0;
        for (int k = 0; k < 8; k++) v = v << 8 | b[8 * i + k];
        w[i] = v;
    }
    for (int i = 16; i < 80; i++) {
        uint64_t s0 = ror64(w[i - 15], 1) ^ ror64(w[i - 15], 8) ^ (w[i - 15] >> 7);
        uint64_t s1 = ror64(w[i - 2], 19) ^ ror64(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint64_t a = h[0], bb = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 80; i++) {
        uint64_t t1 = hh + (ror64(e, 14) ^ ror64(e, 18) ^ ror64(e, 41)) + ((e & f) ^ (~e & g)) + K512[i] + w[i];
        uint64_t t2 = (ror64(a, 28) ^ ror64(a, 34) ^ ror64(a, 39)) + ((a & bb) ^ (a & c) ^ (bb & c));
        hh = g; g = f; f = e; e = d + t1; d = c; c = bb; bb = a; a = t1 + t2;
    }
    h[0] += a; h[1] += bb; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

void sha512_init(struct sha512 *s) {
    static const uint64_t start[8] = {
        0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
        0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL };
    for (int i = 0; i < 8; i++) s->h[i] = start[i];
    s->used = 0;
    s->total = 0;
}

void sha512_add(struct sha512 *s, const void *data, size_t len) {
    const uint8_t *p = data;
    s->total += len;
    while (len) {
        if (s->used == 0 && len >= 128) { sha512_block(s->h, p); p += 128; len -= 128; continue; }
        size_t n = 128 - s->used;
        if (n > len) n = len;
        for (size_t i = 0; i < n; i++) s->buf[s->used + i] = p[i];
        s->used += n; p += n; len -= n;
        if (s->used == 128) { sha512_block(s->h, s->buf); s->used = 0; }
    }
}

void sha512_done(struct sha512 *s, uint8_t out[64]) {
    uint64_t bits = s->total * 8;
    uint8_t pad = 0x80;
    sha512_add(s, &pad, 1);
    uint8_t zero = 0;
    while (s->used != 112) sha512_add(s, &zero, 1);
    uint8_t len[16] = { 0 };
    for (int i = 0; i < 8; i++) len[15 - i] = (uint8_t)(bits >> (8 * i));
    sha512_add(s, len, 16);
    for (int i = 0; i < 8; i++)
        for (int k = 0; k < 8; k++) out[8 * i + k] = (uint8_t)(s->h[i] >> (56 - 8 * k));
}

/* ---------- Numbers modulo p = 2^255 - 19 ---------- */
typedef int64_t gf[16];

static void set(gf r, const gf a) { for (int i = 0; i < 16; i++) r[i] = a[i]; }
static void small(gf r, int64_t v) { for (int i = 0; i < 16; i++) r[i] = 0; r[0] = v; }

static void carry(gf o) {
    for (int i = 0; i < 16; i++) {
        int64_t c = o[i] >> 16;                     /* (arithmetic shift: negative pieces carry too) */
        o[i] -= c << 16;
        if (i < 15) o[i + 1] += c;
        else o[0] += 38 * c;                        /* 2^256 = 38 (mod p) */
    }
}

static void add(gf o, const gf a, const gf b) { for (int i = 0; i < 16; i++) o[i] = a[i] + b[i]; }
static void sub(gf o, const gf a, const gf b) { for (int i = 0; i < 16; i++) o[i] = a[i] - b[i]; }

static void mul(gf o, const gf a, const gf b) {
    int64_t t[31] = { 0 };
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++) t[i + j] += a[i] * b[j];
    for (int i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; i++) o[i] = t[i];
    carry(o);
    carry(o);
}

static void sq(gf o, const gf a) { mul(o, a, a); }

/* Swaps p and q if b is 1 (without a branch on b). */
static void swap_if(gf p, gf q, int b) {
    int64_t mask = ~((int64_t)b - 1);
    for (int i = 0; i < 16; i++) { int64_t t = mask & (p[i] ^ q[i]); p[i] ^= t; q[i] ^= t; }
}

/* To 32 bytes, fully reduced (0 <= value < p). */
static void pack(uint8_t o[32], const gf n) {
    gf t, m;
    set(t, n);
    carry(t); carry(t); carry(t);
    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        swap_if(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) { o[2 * i] = (uint8_t)(t[i] & 0xff); o[2 * i + 1] = (uint8_t)(t[i] >> 8); }
}

static void unpack(gf o, const uint8_t n[32]) {
    for (int i = 0; i < 16; i++) o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}

static int same(const gf a, const gf b) {
    uint8_t x[32], y[32];
    pack(x, a); pack(y, b);
    int d = 0;
    for (int i = 0; i < 32; i++) d |= x[i] ^ y[i];
    return d == 0;
}

static int odd(const gf a) { uint8_t d[32]; pack(d, a); return d[0] & 1; }

static void inverse(gf o, const gf i) {             /* i^(p-2) */
    gf c;
    set(c, i);
    for (int a = 253; a >= 0; a--) { sq(c, c); if (a != 2 && a != 4) mul(c, c, i); }
    set(o, c);
}

static void pow2523(gf o, const gf i) {             /* i^((p-5)/8) */
    gf c;
    set(c, i);
    for (int a = 250; a >= 0; a--) { sq(c, c); if (a != 1) mul(c, c, i); }
    set(o, c);
}

/* ---------- The curve: -x^2 + y^2 = 1 + d x^2 y^2 ---------- */
static gf D, D2, SQRTM1, BX, BY;
static int ready;

typedef int64_t point[4][16];                      /* X, Y, Z, T */

static void point_add(point p, point q) {
    gf a, b, c, d, t, e, f, g, h;
    sub(a, p[1], p[0]); sub(t, q[1], q[0]); mul(a, a, t);
    add(b, p[0], p[1]); add(t, q[0], q[1]); mul(b, b, t);
    mul(c, p[3], q[3]); mul(c, c, D2);
    mul(d, p[2], q[2]); add(d, d, d);
    sub(e, b, a); sub(f, d, c); add(g, d, c); add(h, b, a);
    mul(p[0], e, f); mul(p[1], h, g); mul(p[2], g, f); mul(p[3], e, h);
}

static void point_swap_if(point p, point q, int b) { for (int i = 0; i < 4; i++) swap_if(p[i], q[i], b); }

static void point_pack(uint8_t r[32], point p) {
    gf tx, ty, zi;
    inverse(zi, p[2]);
    mul(tx, p[0], zi);
    mul(ty, p[1], zi);
    pack(r, ty);
    r[31] ^= (uint8_t)(odd(tx) << 7);
}

/* p = s * q (s: 32 bytes, little-endian). */
static void scalar_mult(point p, point q, const uint8_t s[32]) {
    small(p[0], 0); small(p[1], 1); small(p[2], 1); small(p[3], 0);
    for (int i = 255; i >= 0; i--) {
        int b = (s[i / 8] >> (i & 7)) & 1;
        point_swap_if(p, q, b);
        point_add(q, p);
        point_add(p, p);
        point_swap_if(p, q, b);
    }
}

static void scalar_base(point p, const uint8_t s[32]) {
    point q;
    set(q[0], BX); set(q[1], BY); small(q[2], 1); mul(q[3], BX, BY);
    scalar_mult(p, q, s);
}

/* From 32 bytes to a point, negated (what checking needs). 0 = not a point. */
static int unpack_negated(point r, const uint8_t p[32]) {
    gf t, chk, num, den, den2, den4, den6;
    small(r[2], 1);
    unpack(r[1], p);
    sq(num, r[1]);
    mul(den, num, D);
    sub(num, num, r[2]);
    add(den, r[2], den);
    sq(den2, den); sq(den4, den2); mul(den6, den4, den2);
    mul(t, den6, num); mul(t, t, den);
    pow2523(t, t);
    mul(t, t, num); mul(t, t, den); mul(t, t, den);
    mul(r[0], t, den);
    sq(chk, r[0]); mul(chk, chk, den);
    if (!same(chk, num)) mul(r[0], r[0], SQRTM1);
    sq(chk, r[0]); mul(chk, chk, den);
    if (!same(chk, num)) return 0;
    if (odd(r[0]) == (p[31] >> 7)) { gf zero; small(zero, 0); sub(r[0], zero, r[0]); }
    mul(r[3], r[0], r[1]);
    return 1;
}

/* The curve's constants, worked out once. */
static void setup(void) {
    if (ready) return;
    gf a, b;
    small(a, 121665); small(b, 0); sub(a, b, a);    /* d = -121665 / 121666 */
    small(b, 121666); inverse(b, b); mul(D, a, b);
    add(D2, D, D);
    /* sqrt(-1) = 2^((p-1)/4), and (p-1)/4 = 2^253 - 5: so 2^(2^253) / 2^5. */
    gf two, thirty2;
    small(two, 2);
    for (int i = 0; i < 253; i++) sq(two, two);
    small(thirty2, 32);
    inverse(thirty2, thirty2);
    mul(SQRTM1, two, thirty2);
    /* The base point: y = 4/5, x even. */
    gf four, five;
    small(four, 4); small(five, 5); inverse(five, five); mul(BY, four, five);
    uint8_t by[32];
    pack(by, BY);                                    /* x's sign bit 0 */
    point nb;
    ready = 1;                                       /* (unpack_negated needs D and SQRTM1) */
    unpack_negated(nb, by);
    gf zero;
    small(zero, 0);
    sub(BX, zero, nb[0]);                            /* undo the negation */
}

/* ---------- Numbers modulo L, the curve's order ---------- */
static const int64_t L[32] = { 0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
                               0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10 };

static void mod_l(uint8_t r[32], int64_t x[64]) {
    int64_t c;
    int i, j;
    for (i = 63; i >= 32; i--) {
        c = 0;
        for (j = i - 32; j < i - 12; j++) {
            x[j] += c - 16 * x[i] * L[j - (i - 32)];
            c = (x[j] + 128) >> 8;
            x[j] -= c << 8;
        }
        x[j] += c;
        x[i] = 0;
    }
    c = 0;
    for (j = 0; j < 32; j++) {
        x[j] += c - (x[31] >> 4) * L[j];
        c = x[j] >> 8;
        x[j] &= 255;
    }
    for (j = 0; j < 32; j++) x[j] -= c * L[j];
    for (i = 0; i < 32; i++) {
        x[i + 1] += x[i] >> 8;
        r[i] = (uint8_t)(x[i] & 255);
    }
}

static void reduce(uint8_t r[64]) {                 /* 64 bytes -> 32, modulo L */
    int64_t x[64];
    for (int i = 0; i < 64; i++) x[i] = r[i];
    for (int i = 0; i < 64; i++) r[i] = 0;
    mod_l(r, x);
}

/* s < L? (a signature's second half must be, or it's been tampered with) */
static int below_l(const uint8_t s[32]) {
    for (int i = 31; i >= 0; i--) {
        if (s[i] < L[i]) return 1;
        if (s[i] > L[i]) return 0;
    }
    return 0;
}

/* ---------- Checking ---------- */
void ed25519_check_start(struct ed25519_check *c, const uint8_t sig[64], const uint8_t key[32]) {
    for (int i = 0; i < 64; i++) c->sig[i] = sig[i];
    for (int i = 0; i < 32; i++) c->key[i] = key[i];
    sha512_init(&c->hash);
    sha512_add(&c->hash, sig, 32);                   /* R */
    sha512_add(&c->hash, key, 32);                   /* A */
}

void ed25519_check_add(struct ed25519_check *c, const void *data, size_t len) { sha512_add(&c->hash, data, len); }

int ed25519_check_done(struct ed25519_check *c) {
    setup();
    uint8_t h[64], t[32];
    point p, q;
    sha512_done(&c->hash, h);
    if (!below_l(c->sig + 32)) return 0;
    if (!unpack_negated(q, c->key)) return 0;
    reduce(h);
    scalar_mult(p, q, h);                            /* -h A */
    scalar_base(q, c->sig + 32);                     /* S B */
    point_add(p, q);                                 /* S B - h A: should be R */
    point_pack(t, p);
    int d = 0;
    for (int i = 0; i < 32; i++) d |= t[i] ^ c->sig[i];
    return d == 0;
}

/* ---------- Signing (the Mac's tools only) ---------- */
#ifdef ED25519_SIGNING
static void expand(const uint8_t seed[32], uint8_t d[64]) {
    struct sha512 s;
    sha512_init(&s);
    sha512_add(&s, seed, 32);
    sha512_done(&s, d);
    d[0] &= 248; d[31] &= 127; d[31] |= 64;
}

void ed25519_public_key(const uint8_t seed[32], uint8_t key[32]) {
    setup();
    uint8_t d[64];
    point p;
    expand(seed, d);
    scalar_base(p, d);
    point_pack(key, p);
}

void ed25519_sign(const uint8_t seed[32], const void *msg, size_t len, uint8_t sig[64]) {
    setup();
    uint8_t d[64], r[64], h[64], key[32];
    point p;
    expand(seed, d);
    ed25519_public_key(seed, key);
    struct sha512 s;
    sha512_init(&s); sha512_add(&s, d + 32, 32); sha512_add(&s, msg, len); sha512_done(&s, r);
    reduce(r);
    scalar_base(p, r);
    point_pack(sig, p);                              /* R */
    sha512_init(&s); sha512_add(&s, sig, 32); sha512_add(&s, key, 32); sha512_add(&s, msg, len); sha512_done(&s, h);
    reduce(h);
    int64_t x[64] = { 0 };
    for (int i = 0; i < 32; i++) x[i] = r[i];
    for (int i = 0; i < 32; i++)
        for (int j = 0; j < 32; j++) x[i + j] += (int64_t)h[i] * d[j];
    mod_l(sig + 32, x);                              /* S = r + h a (mod L) */
}
#endif
