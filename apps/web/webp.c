/* webp.c — WebP pictures, Crimson OS's own decoder (Edition 10 V6).

   A WebP file is a RIFF container holding one of:
   - VP8L: lossless. Pixels are coded with prefix (Huffman) codes, LZ77
     back-references and a small cache of recent colours, then undone by up
     to four transforms (prediction from neighbours, colour decorrelation,
     green subtracted, a palette).
   - VP8: lossy, like a single frame of the VP8 video codec (vp8.c).
   - VP8X: an extended header, with the picture's alpha in an ALPH chunk
     (raw or VP8L-coded, optionally filtered) next to a VP8 picture.
   Animated WebP shows its first frame.

   Written from the WebP format's published descriptions (the lossless
   bitstream specification and RFC 6386 for VP8); no code from libwebp. */
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include "image.h"
#include "webp.h"

static void say(char *why, int max, const char *s) { if (why && max > 0) { int i = 0; for (; s[i] && i < max - 1; i++) why[i] = s[i]; why[i] = 0; } }
static unsigned le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24; }
static unsigned le24(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16; }

/* ---------- VP8L: reading bits, least significant first ---------- */
struct bits {
    const unsigned char *p;
    long len, pos;                       /* bytes; the next byte to load */
    uint64_t val;                        /* bits not yet used, lowest first */
    int n;                               /* how many */
    int bad;                             /* ran past the end */
};
static void fill_bits(struct bits *b) {
    while (b->n <= 56) {
        if (b->pos < b->len) b->val |= (uint64_t)b->p[b->pos] << b->n;
        else if (b->pos >= b->len + 8) { b->bad = 1; return; }   /* (past the end by more than a word: broken) */
        b->pos++;
        b->n += 8;
    }
}
static unsigned get_bits(struct bits *b, int k) {        /* k <= 32 */
    if (!k) return 0;
    if (b->n < k) fill_bits(b);
    unsigned v = (unsigned)(b->val & (k == 32 ? 0xFFFFFFFFu : (1u << k) - 1));
    b->val >>= k;
    b->n -= k;
    return v;
}

/* ---------- Prefix codes ----------
   Canonical codes from code lengths. Codes up to FAST bits are found in a
   table indexed by the next bits (reversed, as they arrive lowest first);
   longer ones the slow way, a bit at a time. A code with one symbol uses no
   bits at all. */
#define FAST 10
#define MAXLEN 15
struct code {
    int nsyms;                           /* alphabet size */
    int single;                          /* -1, or the only symbol (zero bits) */
    unsigned *fast;                      /* 1 << FAST entries: symbol | length << 16 (length 0: not in the table) */
    short count[MAXLEN + 1];             /* codes of each length */
    int *sorted;                         /* symbols by (length, symbol) */
};
static void free_code(struct code *c) { free(c->fast); free(c->sorted); c->fast = 0; c->sorted = 0; }
/* 0 = fine; -1 = not a proper code */
static int build_code(struct code *c, const unsigned char *lens, int n) {
    memset(c, 0, sizeof *c);
    c->nsyms = n;
    c->single = -1;
    int used = 0, last = 0;
    for (int i = 0; i < n; i++) if (lens[i]) { if (lens[i] > MAXLEN) return -1; c->count[lens[i]]++; used++; last = i; }
    if (used == 0) return -1;
    if (used == 1) { c->single = last; return 0; }
    /* it must be a complete code */
    long left = 1;
    for (int l = 1; l <= MAXLEN; l++) { left <<= 1; left -= c->count[l]; if (left < 0) return -1; }
    if (left != 0) return -1;
    c->sorted = malloc((size_t)used * sizeof *c->sorted);
    c->fast = calloc((size_t)1 << FAST, sizeof *c->fast);
    if (!c->sorted || !c->fast) { free_code(c); return -1; }
    int offs[MAXLEN + 2];
    offs[1] = 0;
    for (int l = 1; l <= MAXLEN; l++) offs[l + 1] = offs[l] + c->count[l];
    int at[MAXLEN + 2];
    memcpy(at, offs, sizeof at);
    for (int i = 0; i < n; i++) if (lens[i]) c->sorted[at[lens[i]]++] = i;
    /* the table: each code's bits reversed */
    unsigned code = 0;
    int k = 0;
    for (int l = 1; l <= MAXLEN; l++) {
        for (int j = 0; j < c->count[l]; j++, k++, code++) {
            if (l <= FAST) {
                unsigned r = 0;
                for (int b = 0; b < l; b++) if (code & (1u << b)) r |= 1u << (l - 1 - b);
                for (unsigned f = r; f < (1u << FAST); f += 1u << l) c->fast[f] = (unsigned)c->sorted[k] | (unsigned)l << 16;
            }
        }
        code <<= 1;
    }
    return 0;
}
static int read_symbol(const struct code *c, struct bits *b) {
    if (c->single >= 0) return c->single;
    if (b->n < MAXLEN) fill_bits(b);
    unsigned e = c->fast[b->val & ((1u << FAST) - 1)];
    if (e >> 16) { int l = (int)(e >> 16); b->val >>= l; b->n -= l; return (int)(e & 0xFFFF); }
    /* the slow way: a bit at a time (canonical codes: first code of each length) */
    int code = 0, first = 0, index = 0;
    for (int l = 1; l <= MAXLEN; l++) {
        code |= (int)get_bits(b, 1);
        int cnt = c->count[l];
        if (code - first < cnt) return c->sorted[index + code - first];
        index += cnt;
        first += cnt;
        first <<= 1;
        code <<= 1;
    }
    b->bad = 1;
    return 0;
}

/* One prefix code, as VP8L writes it: "simple" (one or two symbols) or
   code lengths, themselves coded with a small code. */
static int read_code(struct bits *b, int alphabet, struct code *out) {
    unsigned char *lens = calloc((size_t)alphabet, 1);
    if (!lens) return -1;
    int r = -1;
    if (get_bits(b, 1)) {                                    /* simple */
        int nsym = (int)get_bits(b, 1) + 1;
        int first8 = (int)get_bits(b, 1);
        int s0 = (int)get_bits(b, first8 ? 8 : 1);
        if (s0 < alphabet) lens[s0] = 1;
        if (nsym == 2) { int s1 = (int)get_bits(b, 8); if (s1 < alphabet) lens[s1] = 1; }
        r = build_code(out, lens, alphabet);
    } else {
        static const unsigned char order[19] = { 17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
        unsigned char cl[19] = { 0 };
        int ncl = 4 + (int)get_bits(b, 4);
        for (int i = 0; i < ncl && i < 19; i++) cl[order[i]] = (unsigned char)get_bits(b, 3);
        struct code clc;
        if (build_code(&clc, cl, 19) == 0) {
            int max_symbol = alphabet;
            if (get_bits(b, 1)) {
                int nb = 2 + 2 * (int)get_bits(b, 3);
                max_symbol = 2 + (int)get_bits(b, nb);
                if (max_symbol > alphabet) max_symbol = -1;
            }
            int prev = 8, sym = 0;
            r = max_symbol < 0 ? -1 : 0;
            while (r == 0 && sym < alphabet) {
                if (max_symbol-- == 0) break;
                int len = read_symbol(&clc, b);
                if (len < 16) { lens[sym++] = (unsigned char)len; if (len) prev = len; }
                else {
                    static const int extra[3] = { 2, 3, 7 }, offset[3] = { 3, 3, 11 };
                    int slot = len - 16;
                    int rep = (int)get_bits(b, extra[slot]) + offset[slot];
                    if (sym + rep > alphabet) { r = -1; break; }
                    unsigned char v = len == 16 ? (unsigned char)prev : 0;
                    while (rep--) lens[sym++] = v;
                }
                if (b->bad) r = -1;
            }
            free_code(&clc);
            if (r == 0) r = build_code(out, lens, alphabet);
        }
    }
    free(lens);
    return b->bad ? -1 : r;
}

/* ---------- VP8L: an entropy-coded image ---------- */
struct group { struct code c[5]; };                       /* green+length+cache, red, blue, alpha, distance */
static void free_groups(struct group *g, int n) { if (!g) return; for (int i = 0; i < n; i++) for (int k = 0; k < 5; k++) free_code(&g[i].c[k]); free(g); }

static int prefix_value(struct bits *b, int prefix) {     /* a length or distance from its prefix symbol */
    if (prefix < 4) return prefix + 1;
    int extra = (prefix - 2) >> 1;
    int offset = (2 + (prefix & 1)) << extra;
    return offset + (int)get_bits(b, extra) + 1;
}
static const unsigned char code_to_plane[120] = {
    0x18, 0x07, 0x17, 0x19, 0x28, 0x06, 0x27, 0x29, 0x16, 0x1a, 0x26, 0x2a, 0x38, 0x05, 0x37, 0x39, 0x15, 0x1b, 0x36, 0x3a,
    0x25, 0x2b, 0x48, 0x04, 0x47, 0x49, 0x14, 0x1c, 0x35, 0x3b, 0x46, 0x4a, 0x24, 0x2c, 0x58, 0x45, 0x4b, 0x34, 0x3c, 0x03,
    0x57, 0x59, 0x13, 0x1d, 0x56, 0x5a, 0x23, 0x2d, 0x44, 0x4c, 0x55, 0x5b, 0x33, 0x3d, 0x68, 0x02, 0x67, 0x69, 0x12, 0x1e,
    0x66, 0x6a, 0x22, 0x2e, 0x54, 0x5c, 0x43, 0x4d, 0x65, 0x6b, 0x32, 0x3e, 0x78, 0x01, 0x77, 0x79, 0x53, 0x5d, 0x11, 0x1f,
    0x64, 0x6c, 0x42, 0x4e, 0x76, 0x7a, 0x21, 0x2f, 0x75, 0x7b, 0x31, 0x3f, 0x63, 0x6d, 0x52, 0x5e, 0x00, 0x74, 0x7c, 0x41,
    0x4f, 0x10, 0x20, 0x62, 0x6e, 0x30, 0x73, 0x7d, 0x51, 0x5f, 0x40, 0x72, 0x7e, 0x61, 0x6f, 0x50, 0x71, 0x7f, 0x60, 0x70 };
static long plane_distance(int xsize, int code) {
    if (code > 120) return code - 120;
    int c = code_to_plane[code - 1];
    long d = (long)(c >> 4) * xsize + (8 - (c & 15));
    return d >= 1 ? d : 1;
}

static int decode_image(struct bits *b, int xsize, int ysize, int level0, unsigned **out);

/* The pixels of an image xsize x ysize: colour cache, (top level only) meta
   prefix codes, then the codes and the pixels themselves. */
static int decode_pixels(struct bits *b, int xsize, int ysize, int level0, unsigned *px) {
    int cache_bits = 0;
    if (get_bits(b, 1)) { cache_bits = (int)get_bits(b, 4); if (cache_bits < 1 || cache_bits > 11) return -1; }
    int meta_bits = 0, meta_w = 0, ngroups = 1;
    unsigned *meta = 0;
    if (level0 && get_bits(b, 1)) {
        meta_bits = (int)get_bits(b, 3) + 2;
        meta_w = (xsize + (1 << meta_bits) - 1) >> meta_bits;
        int meta_h = (ysize + (1 << meta_bits) - 1) >> meta_bits;
        if (decode_image(b, meta_w, meta_h, 0, &meta) < 0) return -1;
        for (long i = 0; i < (long)meta_w * meta_h; i++) { meta[i] = (meta[i] >> 8) & 0xFFFF; if ((int)meta[i] + 1 > ngroups) ngroups = (int)meta[i] + 1; }
    }
    int cache_size = cache_bits ? 1 << cache_bits : 0;
    struct group *g = calloc((size_t)ngroups, sizeof *g);
    if (!g) { free(meta); return -1; }
    static const int base_alpha[5] = { 256 + 24, 256, 256, 256, 40 };
    for (int i = 0; i < ngroups; i++)
        for (int k = 0; k < 5; k++)
            if (read_code(b, base_alpha[k] + (k == 0 ? cache_size : 0), &g[i].c[k]) < 0) { free_groups(g, ngroups); free(meta); return -1; }
    unsigned *cache = cache_size ? calloc((size_t)cache_size, sizeof *cache) : 0;
    if (cache_size && !cache) { free_groups(g, ngroups); free(meta); return -1; }
    long total = (long)xsize * ysize, pos = 0, cached = 0;
    int ok = 0;
    while (pos < total) {
        int x = (int)(pos % xsize), y = (int)(pos / xsize);
        const struct group *gr = &g[meta ? meta[(long)(y >> meta_bits) * meta_w + (x >> meta_bits)] : 0];
        int s = read_symbol(&gr->c[0], b);
        if (s < 256) {
            int red = read_symbol(&gr->c[1], b), blue = read_symbol(&gr->c[2], b), alpha = read_symbol(&gr->c[3], b);
            px[pos++] = (unsigned)alpha << 24 | (unsigned)red << 16 | (unsigned)s << 8 | (unsigned)blue;
        } else if (s < 256 + 24) {
            long len = prefix_value(b, s - 256);
            int ds = read_symbol(&gr->c[4], b);
            long dist = plane_distance(xsize, prefix_value(b, ds));
            if (dist > pos || pos + len > total) goto done;
            for (long i = 0; i < len; i++, pos++) px[pos] = px[pos - dist];
        } else {
            int k = s - 280;
            if (k >= cache_size) goto done;
            while (cached < pos) { unsigned c = px[cached++]; cache[(0x1e35a7bdu * c) >> (32 - cache_bits)] = c; }
            px[pos++] = cache[k];
        }
        if (cache) while (cached < pos) { unsigned c = px[cached++]; cache[(0x1e35a7bdu * c) >> (32 - cache_bits)] = c; }
        if (b->bad) goto done;
    }
    ok = 1;
done:
    free(cache);
    free_groups(g, ngroups);
    free(meta);
    return ok ? 0 : -1;
}

/* ---------- VP8L: transforms ---------- */
enum { T_PREDICT, T_COLOUR, T_SUB_GREEN, T_PALETTE };
struct transform { int kind, bits, xsize; unsigned *data; int ncolours; };

static unsigned avg2(unsigned a, unsigned b) { return (((a ^ b) & 0xFEFEFEFEu) >> 1) + (a & b); }   /* per byte */
static unsigned add_px(unsigned a, unsigned b) {
    unsigned ag = (a & 0xFF00FF00u) + (b & 0xFF00FF00u), rb = (a & 0x00FF00FFu) + (b & 0x00FF00FFu);
    return (ag & 0xFF00FF00u) | (rb & 0x00FF00FFu);
}
static int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
static unsigned clamp_add_sub_full(unsigned a, unsigned b, unsigned c) {
    unsigned r = 0;
    for (int s = 0; s < 32; s += 8) r |= (unsigned)clamp255((int)(a >> s & 255) + (int)(b >> s & 255) - (int)(c >> s & 255)) << s;
    return r;
}
static unsigned clamp_add_sub_half(unsigned a, unsigned b) {
    unsigned r = 0;
    for (int s = 0; s < 32; s += 8) { int x = (int)(a >> s & 255), y = (int)(b >> s & 255); r |= (unsigned)clamp255(x + (x - y) / 2) << s; }
    return r;
}
static unsigned select_px(unsigned L, unsigned T, unsigned TL) {
    int pl = 0, pt = 0;
    for (int s = 0; s < 32; s += 8) {
        int l = (int)(L >> s & 255), t = (int)(T >> s & 255), tl = (int)(TL >> s & 255);
        pl += abs(t - tl);                                   /* |(l + t - tl) - l| */
        pt += abs(l - tl);
    }
    return pl < pt ? L : T;
}
static unsigned predict(int mode, const unsigned *px, long pos, int w) {
    unsigned L = px[pos - 1], T = px[pos - w], TR = px[pos - w + 1], TL = px[pos - w - 1];
    switch (mode) {
    case 0: return 0xFF000000u;
    case 1: return L;
    case 2: return T;
    case 3: return TR;
    case 4: return TL;
    case 5: return avg2(avg2(L, TR), T);
    case 6: return avg2(L, TL);
    case 7: return avg2(L, T);
    case 8: return avg2(TL, T);
    case 9: return avg2(T, TR);
    case 10: return avg2(avg2(L, TL), avg2(T, TR));
    case 11: return select_px(L, T, TL);
    case 12: return clamp_add_sub_full(L, T, TL);
    case 13: return clamp_add_sub_half(avg2(L, T), TL);
    default: return 0xFF000000u;
    }
}
static void undo_predict(const struct transform *t, unsigned *px, int w, int h) {
    int bw = (w + (1 << t->bits) - 1) >> t->bits;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            long pos = (long)y * w + x;
            unsigned p;
            if (!y && !x) p = 0xFF000000u;
            else if (!y) p = px[pos - 1];
            else if (!x) p = px[pos - w];
            else p = predict((int)(t->data[(long)(y >> t->bits) * bw + (x >> t->bits)] >> 8 & 15), px, pos, w);
            px[pos] = add_px(px[pos], p);
        }
}
static int delta(int8_t t, int8_t c) { return ((int)t * (int)c) >> 5; }
static void undo_colour(const struct transform *t, unsigned *px, int w, int h) {
    int bw = (w + (1 << t->bits) - 1) >> t->bits;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            unsigned e = t->data[(long)(y >> t->bits) * bw + (x >> t->bits)];
            int8_t g2r = (int8_t)(e & 255), g2b = (int8_t)(e >> 8 & 255), r2b = (int8_t)(e >> 16 & 255);
            unsigned *p = &px[(long)y * w + x];
            int g = (int8_t)(*p >> 8 & 255);
            int red = (int)(*p >> 16 & 255), blue = (int)(*p & 255);
            red = (red + delta(g2r, (int8_t)g)) & 255;
            blue = (blue + delta(g2b, (int8_t)g)) & 255;
            blue = (blue + delta(r2b, (int8_t)red)) & 255;
            *p = (*p & 0xFF00FF00u) | (unsigned)red << 16 | (unsigned)blue;
        }
}
static void undo_sub_green(unsigned *px, long n) {
    for (long i = 0; i < n; i++) {
        unsigned g = px[i] >> 8 & 255;
        unsigned rb = (px[i] & 0x00FF00FFu) + (g << 16 | g);
        px[i] = (px[i] & 0xFF00FF00u) | (rb & 0x00FF00FFu);
    }
}
/* palette: packed indices (in green) -> colours; from width pw to w */
static void undo_palette(const struct transform *t, const unsigned *in, int pw, unsigned *out, int w, int h) {
    int per = 1 << t->bits, bits_each = 8 >> t->bits, mask = (1 << bits_each) - 1;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            unsigned packed = in[(long)y * pw + (x >> t->bits)] >> 8 & 255;
            int idx = (int)(packed >> ((x & (per - 1)) * bits_each)) & mask;
            out[(long)y * w + x] = idx < t->ncolours ? t->data[idx] : 0;
        }
}

/* An image: (top level) its transforms, then its pixels; the transforms undone. */
static int decode_image(struct bits *b, int xsize, int ysize, int level0, unsigned **out) {
    struct transform tr[4];
    int ntr = 0, seen = 0, w = xsize, r = -1;
    *out = 0;
    memset(tr, 0, sizeof tr);
    while (level0 && get_bits(b, 1)) {
        int kind = (int)get_bits(b, 2);
        if (seen & (1 << kind) || ntr >= 4) goto fail;
        seen |= 1 << kind;
        struct transform *t = &tr[ntr++];
        t->kind = kind;
        t->xsize = w;
        if (kind == T_PREDICT || kind == T_COLOUR) {
            t->bits = (int)get_bits(b, 3) + 2;
            if (decode_image(b, (w + (1 << t->bits) - 1) >> t->bits, (ysize + (1 << t->bits) - 1) >> t->bits, 0, &t->data) < 0) goto fail;
        } else if (kind == T_PALETTE) {
            t->ncolours = (int)get_bits(b, 8) + 1;
            if (decode_image(b, t->ncolours, 1, 0, &t->data) < 0) goto fail;
            for (int i = 1; i < t->ncolours; i++) t->data[i] = add_px(t->data[i], t->data[i - 1]);   /* (stored as differences) */
            t->bits = t->ncolours <= 2 ? 3 : t->ncolours <= 4 ? 2 : t->ncolours <= 16 ? 1 : 0;
            w = (w + (1 << t->bits) - 1) >> t->bits;
        }
        if (b->bad) goto fail;
    }
    if ((long)w * ysize > IMAGE_MAX_PIXELS) goto fail;
    unsigned *px = malloc((size_t)w * ysize * sizeof *px);
    if (!px) goto fail;
    if (decode_pixels(b, w, ysize, level0, px) < 0) { free(px); goto fail; }
    for (int i = ntr - 1; i >= 0; i--) {                    /* undone last first */
        struct transform *t = &tr[i];
        if (t->kind == T_PREDICT) undo_predict(t, px, w, ysize);
        else if (t->kind == T_COLOUR) undo_colour(t, px, w, ysize);
        else if (t->kind == T_SUB_GREEN) undo_sub_green(px, (long)w * ysize);
        else {
            unsigned *full = malloc((size_t)t->xsize * ysize * sizeof *full);
            if (!full) { free(px); goto fail; }
            undo_palette(t, px, w, full, t->xsize, ysize);
            free(px);
            px = full;
            w = t->xsize;
        }
    }
    *out = px;
    r = 0;
fail:
    for (int i = 0; i < ntr; i++) free(tr[i].data);
    return r;
}

/* A VP8L stream (with its 5-byte header) -> ARGB pixels. */
static unsigned *vp8l_decode(const unsigned char *d, long len, int *w, int *h) {
    if (len < 5 || d[0] != 0x2F) return 0;
    struct bits b = { d + 1, len - 1, 0, 0, 0, 0 };
    *w = (int)get_bits(&b, 14) + 1;
    *h = (int)get_bits(&b, 14) + 1;
    get_bits(&b, 1);                                         /* (alpha is used: a hint) */
    if (get_bits(&b, 3) != 0) return 0;                      /* version */
    if (*w > IMAGE_MAX_SIDE || *h > IMAGE_MAX_SIDE || (long)*w * *h > IMAGE_MAX_PIXELS) return 0;
    unsigned *px;
    if (decode_image(&b, *w, *h, 1, &px) < 0) return 0;
    return px;
}

/* ---------- ALPH: a lossy picture's alpha ---------- */
static int apply_alpha(const unsigned char *a, long len, unsigned *px, int w, int h) {
    if (len < 1) return -1;
    int filter = a[0] >> 2 & 3, compression = a[0] & 3;
    unsigned char *al = malloc((size_t)w * h);
    if (!al) return -1;
    if (compression == 0) {
        if (len - 1 < (long)w * h) { free(al); return -1; }
        memcpy(al, a + 1, (size_t)w * h);
    } else if (compression == 1) {                          /* a VP8L stream without its header: alpha in green */
        struct bits b = { a + 1, len - 1, 0, 0, 0, 0 };
        unsigned *g;
        if (decode_image(&b, w, h, 1, &g) < 0) { free(al); return -1; }
        for (long i = 0; i < (long)w * h; i++) al[i] = (unsigned char)(g[i] >> 8);
        free(g);
    } else { free(al); return -1; }
    if (filter) {                                            /* undo the prediction: 1 left, 2 above, 3 gradient */
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                long i = (long)y * w + x;
                int p;
                if (!x && !y) p = 0;
                else if (!y) p = al[i - 1];
                else if (!x) p = al[i - w];
                else if (filter == 1) p = al[i - 1];
                else if (filter == 2) p = al[i - w];
                else p = clamp255((int)al[i - 1] + al[i - w] - al[i - w - 1]);
                al[i] = (unsigned char)(al[i] + p);
            }
    }
    for (long i = 0; i < (long)w * h; i++) px[i] = (px[i] & 0x00FFFFFFu) | (unsigned)al[i] << 24;
    free(al);
    return 0;
}

/* ---------- The container ---------- */
int webp_is_webp(const unsigned char *d, long len) { return len >= 16 && !memcmp(d, "RIFF", 4) && !memcmp(d + 8, "WEBP", 4); }

struct web_image *webp_decode(const unsigned char *d, long len, char *why, int whymax) {
    if (!webp_is_webp(d, len)) { say(why, whymax, "not a WebP picture"); return 0; }
    long end = 8 + (long)le32(d + 4);
    if (end > len) end = len;
    const unsigned char *vp8 = 0, *vp8l = 0, *alph = 0;
    long vp8_len = 0, vp8l_len = 0, alph_len = 0;
    for (long at = 12; at + 8 <= end; ) {
        const unsigned char *c = d + at;
        long size = (long)le32(c + 4);
        const unsigned char *body = c + 8;
        if (size > end - at - 8) size = end - at - 8;
        if (!memcmp(c, "VP8 ", 4) && !vp8 && !vp8l) { vp8 = body; vp8_len = size; }
        else if (!memcmp(c, "VP8L", 4) && !vp8 && !vp8l) { vp8l = body; vp8l_len = size; }
        else if (!memcmp(c, "ALPH", 4) && !alph) { alph = body; alph_len = size; }
        else if (!memcmp(c, "ANMF", 4) && !vp8 && !vp8l && size > 16) {   /* animated: the first frame's chunks */
            for (long a2 = 16; a2 + 8 <= size; ) {
                const unsigned char *s = body + a2;
                long sz = (long)le32(s + 4);
                if (sz > size - a2 - 8) sz = size - a2 - 8;
                if (!memcmp(s, "VP8 ", 4)) { vp8 = s + 8; vp8_len = sz; }
                else if (!memcmp(s, "VP8L", 4)) { vp8l = s + 8; vp8l_len = sz; }
                else if (!memcmp(s, "ALPH", 4)) { alph = s + 8; alph_len = sz; }
                a2 += 8 + sz + (sz & 1);
            }
        }
        at += 8 + size + (size & 1);
    }
    int w = 0, h = 0;
    unsigned *px = 0;
    if (vp8l) {
        px = vp8l_decode(vp8l, vp8l_len, &w, &h);
        if (!px) { say(why, whymax, "a lossless WebP picture the Browser couldn't read"); return 0; }
    } else if (vp8) {
        px = vp8_decode(vp8, vp8_len, &w, &h);
        if (!px) { say(why, whymax, "a WebP picture the Browser couldn't read"); return 0; }
        if (alph) apply_alpha(alph, alph_len, px, w, h);     /* (if it fails: solid) */
    } else { say(why, whymax, "a WebP file with no picture in it"); return 0; }
    struct web_image *im = malloc(sizeof *im);
    if (!im) { free(px); return 0; }
    im->width = w; im->height = h; im->pixels = px;
    (void)le24;
    return im;
}
