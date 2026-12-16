/* image.c — decoding pictures (Edition 8 V8); see image.h.

   PNG: the chunks, "inflate" (the deflate compression it uses, RFC 1951,
   inside zlib's wrapping, RFC 1950), the five row filters, every colour
   type and bit depth, palettes and transparency, and interlacing.
   GIF: the first frame, with its colour tables, transparency and LZW
   compression. JPEG: stb_image (third_party/stb), behind jpeg_decode()
   alone, with the same size limits as the rest. */
#include <string.h>
#include <stdlib.h>
#include "image.h"
#include "webp.h"

static void say(char *why, int max, const char *m) {
    if (!why || max <= 0) return;
    int i = 0;
    for (; m[i] && i < max - 1; i++) why[i] = m[i];
    why[i] = 0;
}

static struct web_image *new_image(int w, int h) {
    if (w <= 0 || h <= 0 || w > IMAGE_MAX_SIDE || h > IMAGE_MAX_SIDE || (long)w * h > IMAGE_MAX_PIXELS) return 0;
    struct web_image *im = malloc(sizeof *im);
    if (!im) return 0;
    im->width = w; im->height = h;
    im->pixels = malloc((long)w * h * 4);
    if (!im->pixels) { free(im); return 0; }
    return im;
}

void image_free(struct web_image *im) { if (im) { free(im->pixels); free(im); } }

/* ---------- Inflate ---------- */
struct bits { const unsigned char *p, *end; unsigned long acc; int n; int bad; };

static int need(struct bits *b, int n) {
    while (b->n < n) {
        if (b->p >= b->end) { b->bad = 1; return 0; }
        b->acc |= (unsigned long)*b->p++ << b->n;
        b->n += 8;
    }
    return 1;
}
static unsigned get(struct bits *b, int n) {
    if (!n) return 0;
    if (!need(b, n)) return 0;
    unsigned v = (unsigned)(b->acc & ((1UL << n) - 1));
    b->acc >>= n; b->n -= n;
    return v;
}

struct huff { unsigned short count[16], symbol[320]; };

static int build(struct huff *h, const unsigned char *lengths, int n) {
    unsigned short offs[16];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[lengths[i]]++;
    h->count[0] = 0;
    int left = 1;
    for (int len = 1; len < 16; len++) { left <<= 1; left -= h->count[len]; if (left < 0) return -1; }
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = (unsigned short)(offs[len] + h->count[len]);
    for (int i = 0; i < n; i++) if (lengths[i]) h->symbol[offs[lengths[i]]++] = (unsigned short)i;
    return 0;
}

static int decode_sym(struct bits *b, const struct huff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= (int)get(b, 1);
        if (b->bad) return -1;
        int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count; first += count;
        first <<= 1; code <<= 1;
    }
    return -1;
}

static const unsigned short len_base[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const unsigned char len_extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const unsigned short dist_base[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
                                              4097, 6145, 8193, 12289, 16385, 24577 };
static const unsigned char dist_extra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

static int codes(struct bits *b, const struct huff *lit, const struct huff *dist, unsigned char *out, long *at, long max) {
    for (;;) {
        int sym = decode_sym(b, lit);
        if (sym < 0) return -1;
        if (sym < 256) { if (*at >= max) return -1; out[(*at)++] = (unsigned char)sym; continue; }
        if (sym == 256) return 0;
        sym -= 257;
        if (sym >= 29) return -1;
        int len = len_base[sym] + (int)get(b, len_extra[sym]);
        int ds = decode_sym(b, dist);
        if (ds < 0 || ds >= 30) return -1;
        long d = dist_base[ds] + get(b, dist_extra[ds]);
        if (b->bad || d > *at || *at + len > max) return -1;
        for (int i = 0; i < len; i++) { out[*at] = out[*at - d]; (*at)++; }
    }
}

long image_inflate(const unsigned char *in, long inlen, unsigned char *out, long outmax, int zlib) {
    struct bits b = { in, in + inlen, 0, 0, 0 };
    if (zlib) {
        if (inlen < 2 || (in[0] & 15) != 8 || ((in[0] << 8) | in[1]) % 31 || (in[1] & 0x20)) return -1;
        b.p += 2;
    }
    long at = 0;
    static struct huff lit, dist;
    int last;
    do {
        last = (int)get(&b, 1);
        int type = (int)get(&b, 2);
        if (b.bad) return -1;
        if (type == 0) {                                      /* stored */
            b.acc = 0; b.n = 0;
            if (b.end - b.p < 4) return -1;
            unsigned len = b.p[0] | b.p[1] << 8, nlen = b.p[2] | b.p[3] << 8;
            b.p += 4;
            if ((len ^ 0xFFFF) != nlen || b.end - b.p < (long)len || at + (long)len > outmax) return -1;
            memcpy(out + at, b.p, len);
            at += len; b.p += len;
        } else if (type == 1) {                               /* fixed codes */
            unsigned char l[320];
            int i = 0;
            for (; i < 144; i++) l[i] = 8;
            for (; i < 256; i++) l[i] = 9;
            for (; i < 280; i++) l[i] = 7;
            for (; i < 288; i++) l[i] = 8;
            build(&lit, l, 288);
            for (i = 0; i < 30; i++) l[i] = 5;
            build(&dist, l, 30);
            if (codes(&b, &lit, &dist, out, &at, outmax)) return -1;
        } else if (type == 2) {                               /* codes sent with the data */
            int nlen = (int)get(&b, 5) + 257, ndist = (int)get(&b, 5) + 1, ncode = (int)get(&b, 4) + 4;
            if (b.bad || nlen > 286 || ndist > 30) return -1;
            static const unsigned char order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
            unsigned char l[320];
            memset(l, 0, sizeof l);
            for (int i = 0; i < ncode; i++) l[order[i]] = (unsigned char)get(&b, 3);
            struct huff lens;
            if (build(&lens, l, 19)) return -1;
            int i = 0;
            while (i < nlen + ndist) {
                int sym = decode_sym(&b, &lens);
                if (sym < 0) return -1;
                if (sym < 16) { l[i++] = (unsigned char)sym; continue; }
                int rep = 0, val = 0;
                if (sym == 16) { if (!i) return -1; val = l[i - 1]; rep = 3 + (int)get(&b, 2); }
                else if (sym == 17) rep = 3 + (int)get(&b, 3);
                else rep = 11 + (int)get(&b, 7);
                if (i + rep > nlen + ndist) return -1;
                while (rep--) l[i++] = (unsigned char)val;
            }
            if (!l[256]) return -1;
            if (build(&lit, l, nlen) || build(&dist, l + nlen, ndist)) {
                /* (an incomplete distance code is allowed when there's at most one) */
                if (build(&lit, l, nlen)) return -1;
            }
            if (codes(&b, &lit, &dist, out, &at, outmax)) return -1;
        } else return -1;
    } while (!last);
    return at;
}

/* ---------- PNG ---------- */
static unsigned be32(const unsigned char *p) { return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3]; }

static int paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

/* Undoes the row filters of one (sub)image: rows of `rowbytes`, each with its filter byte first. */
static int unfilter(unsigned char *d, int rows, long rowbytes, int bpp) {
    unsigned char *prev = 0;
    for (int y = 0; y < rows; y++) {
        unsigned char *row = d + y * (rowbytes + 1), f = row[0], *r = row + 1;
        for (long i = 0; i < rowbytes; i++) {
            int a = i >= bpp ? r[i - bpp] : 0, b = prev ? prev[i] : 0, c = prev && i >= bpp ? prev[i - bpp] : 0;
            switch (f) {
            case 0: break;
            case 1: r[i] = (unsigned char)(r[i] + a); break;
            case 2: r[i] = (unsigned char)(r[i] + b); break;
            case 3: r[i] = (unsigned char)(r[i] + ((a + b) >> 1)); break;
            case 4: r[i] = (unsigned char)(r[i] + paeth(a, b, c)); break;
            default: return -1;
            }
        }
        prev = r;
    }
    return 0;
}

struct png { int w, h, depth, ctype, channels; unsigned palette[256]; int has_trns; unsigned trns_gray, trns_r, trns_g, trns_b; };

static unsigned sample(const unsigned char *r, long x, int depth, int idx) {   /* the idx-th sample of pixel x */
    if (depth == 8) return r[x * idx];
    return 0;
}

static unsigned png_pixel(const struct png *p, const unsigned char *r, long x) {
    int d = p->depth, ch = p->channels;
    if (d < 8) {                                                 /* 1, 2, 4 bits: grey or palette */
        long bit = x * d;
        unsigned v = (r[bit >> 3] >> (8 - d - (bit & 7))) & ((1u << d) - 1);
        if (p->ctype == 3) return p->palette[v];
        unsigned g = v * 255 / ((1u << d) - 1);
        unsigned a = p->has_trns && v == p->trns_gray ? 0 : 255;
        return a << 24 | g << 16 | g << 8 | g;
    }
    unsigned s[4];
    for (int i = 0; i < ch; i++) s[i] = d == 8 ? r[x * ch + i] : r[(x * ch + i) * 2];   /* 16 bits: the top byte */
    unsigned raw0 = d == 16 ? (unsigned)(r[x * ch * 2] << 8 | r[x * ch * 2 + 1]) : s[0];
    switch (p->ctype) {
    case 0: { unsigned a = p->has_trns && raw0 == p->trns_gray ? 0 : 255; return a << 24 | s[0] << 16 | s[0] << 8 | s[0]; }
    case 2: {
        unsigned a = 255;
        if (p->has_trns) {
            unsigned rr = d == 16 ? (unsigned)(r[x * 6] << 8 | r[x * 6 + 1]) : s[0], gg = d == 16 ? (unsigned)(r[x * 6 + 2] << 8 | r[x * 6 + 3]) : s[1],
                     bb = d == 16 ? (unsigned)(r[x * 6 + 4] << 8 | r[x * 6 + 5]) : s[2];
            if (rr == p->trns_r && gg == p->trns_g && bb == p->trns_b) a = 0;
        }
        return a << 24 | s[0] << 16 | s[1] << 8 | s[2];
    }
    case 3: return p->palette[s[0]];
    case 4: return s[1] << 24 | s[0] << 16 | s[0] << 8 | s[0];
    case 6: return s[3] << 24 | s[0] << 16 | s[1] << 8 | s[2];
    }
    (void)sample;
    return 0xFF000000;
}

static struct web_image *png_decode(const unsigned char *d, long len, char *why, int wm) {
    struct png p;
    memset(&p, 0, sizeof p);
    for (int i = 0; i < 256; i++) p.palette[i] = 0xFF000000;
    const unsigned char *at = d + 8, *end = d + len;
    unsigned char *z = 0;
    long zlen = 0, zroom = 0;
    int interlace = 0, have_header = 0;
    while (at + 12 <= end) {
        unsigned clen = be32(at);
        const unsigned char *type = at + 4, *data = at + 8;
        if ((long)clen > end - data - 4) break;
        if (!memcmp(type, "IHDR", 4) && clen >= 13) {
            p.w = (int)be32(data); p.h = (int)be32(data + 4); p.depth = data[8]; p.ctype = data[9]; interlace = data[12];
            have_header = 1;
        } else if (!memcmp(type, "PLTE", 4)) {
            for (unsigned i = 0; i < clen / 3 && i < 256; i++) p.palette[i] = 0xFF000000u | (unsigned)data[3 * i] << 16 | (unsigned)data[3 * i + 1] << 8 | data[3 * i + 2];
        } else if (!memcmp(type, "tRNS", 4)) {
            p.has_trns = 1;
            if (p.ctype == 3) for (unsigned i = 0; i < clen && i < 256; i++) p.palette[i] = (p.palette[i] & 0xFFFFFF) | (unsigned)data[i] << 24;
            else if (p.ctype == 0 && clen >= 2) p.trns_gray = (unsigned)(data[0] << 8 | data[1]);
            else if (p.ctype == 2 && clen >= 6) { p.trns_r = (unsigned)(data[0] << 8 | data[1]); p.trns_g = (unsigned)(data[2] << 8 | data[3]); p.trns_b = (unsigned)(data[4] << 8 | data[5]); }
        } else if (!memcmp(type, "IDAT", 4)) {
            if (zlen + clen > zroom) {
                long room = zroom ? zroom * 2 : 65536;
                while (room < zlen + (long)clen) room *= 2;
                unsigned char *m = realloc(z, (size_t)room);
                if (!m) { free(z); say(why, wm, "not enough memory"); return 0; }
                z = m; zroom = room;
            }
            memcpy(z + zlen, data, clen);
            zlen += clen;
        } else if (!memcmp(type, "IEND", 4)) break;
        at = data + clen + 4;
    }
    if (p.ctype == 0 && p.depth < 8 && p.has_trns) p.trns_gray &= (1u << p.depth) - 1;
    if (p.depth == 8 && p.has_trns && p.ctype == 0) p.trns_gray &= 0xFF;
    if (p.depth == 8 && p.has_trns && p.ctype == 2) { p.trns_r &= 0xFF; p.trns_g &= 0xFF; p.trns_b &= 0xFF; }
    static const int chans[7] = { 1, 0, 3, 1, 2, 0, 4 };
    if (!have_header || !z || p.ctype > 6 || !chans[p.ctype] || !(p.depth == 1 || p.depth == 2 || p.depth == 4 || p.depth == 8 || p.depth == 16) ||
        ((p.ctype == 2 || p.ctype == 4 || p.ctype == 6) && p.depth < 8) || (p.ctype == 3 && p.depth == 16)) {
        free(z); say(why, wm, "a PNG kind Crimson OS doesn't know"); return 0;
    }
    p.channels = chans[p.ctype];
    struct web_image *im = new_image(p.w, p.h);
    if (!im) { free(z); say(why, wm, "too big"); return 0; }
    int bits = p.depth * p.channels, bpp = (bits + 7) / 8;
    /* Adam7: 7 smaller pictures, or 1 */
    static const int sx[7] = { 0, 4, 0, 2, 0, 1, 0 }, sy[7] = { 0, 0, 4, 0, 2, 0, 1 }, dx[7] = { 8, 8, 4, 4, 2, 2, 1 }, dy[7] = { 8, 8, 8, 4, 4, 2, 2 };
    long total = 0;
    int passes = interlace ? 7 : 1;
    for (int k = 0; k < passes; k++) {
        long pw = interlace ? (p.w - sx[k] + dx[k] - 1) / dx[k] : p.w, ph = interlace ? (p.h - sy[k] + dy[k] - 1) / dy[k] : p.h;
        if (pw > 0 && ph > 0) total += ph * ((pw * bits + 7) / 8 + 1);
    }
    unsigned char *raw = malloc(total + 1);
    if (!raw) { image_free(im); free(z); say(why, wm, "not enough memory"); return 0; }
    long got = image_inflate(z, zlen, raw, total, 1);
    free(z);
    if (got < total) { if (got < 0) { free(raw); image_free(im); say(why, wm, "a damaged PNG"); return 0; } memset(raw + got, 0, (size_t)(total - got)); }
    long off = 0;
    for (int k = 0; k < passes; k++) {
        long pw = interlace ? (p.w - sx[k] + dx[k] - 1) / dx[k] : p.w, ph = interlace ? (p.h - sy[k] + dy[k] - 1) / dy[k] : p.h;
        if (pw <= 0 || ph <= 0) continue;
        long rowbytes = (pw * bits + 7) / 8;
        if (unfilter(raw + off, (int)ph, rowbytes, bpp)) { free(raw); image_free(im); say(why, wm, "a damaged PNG"); return 0; }
        for (long y = 0; y < ph; y++) {
            const unsigned char *r = raw + off + y * (rowbytes + 1) + 1;
            long oy = interlace ? sy[k] + y * dy[k] : y;
            for (long x = 0; x < pw; x++) {
                long ox = interlace ? sx[k] + x * dx[k] : x;
                im->pixels[oy * p.w + ox] = png_pixel(&p, r, x);
            }
        }
        off += ph * (rowbytes + 1);
    }
    free(raw);
    return im;
}

/* ---------- GIF ---------- */
static struct web_image *gif_decode(const unsigned char *d, long len, char *why, int wm) {
    if (len < 13) { say(why, wm, "a damaged GIF"); return 0; }
    int sw = d[6] | d[7] << 8, sh = d[8] | d[9] << 8, flags = d[10], bgi = d[11];
    (void)bgi;
    unsigned global[256], local[256];
    memset(global, 0, sizeof global);
    const unsigned char *p = d + 13, *end = d + len;
    int gsize = 0;
    if (flags & 0x80) {
        gsize = 2 << (flags & 7);
        if (end - p < gsize * 3) { say(why, wm, "a damaged GIF"); return 0; }
        for (int i = 0; i < gsize; i++) global[i] = 0xFF000000u | (unsigned)p[3 * i] << 16 | (unsigned)p[3 * i + 1] << 8 | p[3 * i + 2];
        p += gsize * 3;
    }
    int transparent = -1;
    while (p < end) {
        if (*p == 0x21) {                                     /* an extension */
            if (end - p < 3) break;
            int label = p[1];
            p += 2;
            if (label == 0xF9 && p < end && *p >= 4 && end - p >= 6) { if (p[1] & 1) transparent = p[4]; }
            while (p < end && *p) p += *p + 1;               /* its blocks */
            p++;
            continue;
        }
        if (*p != 0x2C) break;                                /* not an image: the end */
        if (end - p < 10) break;
        int ix = p[1] | p[2] << 8, iy = p[3] | p[4] << 8, iw = p[5] | p[6] << 8, ih = p[7] | p[8] << 8, f = p[9];
        p += 10;
        unsigned *pal = global;
        int psize = gsize;
        if (f & 0x80) {
            psize = 2 << (f & 7);
            if (end - p < psize * 3) break;
            for (int i = 0; i < psize; i++) local[i] = 0xFF000000u | (unsigned)p[3 * i] << 16 | (unsigned)p[3 * i + 1] << 8 | p[3 * i + 2];
            pal = local;
            p += psize * 3;
        }
        int interlaced = (f & 0x40) != 0;
        if (!sw || !sh) { sw = iw; sh = ih; }
        struct web_image *im = new_image(sw, sh);
        if (!im) { say(why, wm, "too big"); return 0; }
        memset(im->pixels, 0, (size_t)sw * sh * 4);          /* see-through until drawn */
        if (p >= end) { image_free(im); break; }
        int min_code = *p++;
        if (min_code < 2 || min_code > 8) { image_free(im); say(why, wm, "a damaged GIF"); return 0; }
        /* the data blocks, joined */
        long dl = 0;
        for (const unsigned char *q = p; q < end && *q; q += *q + 1) dl += *q;
        unsigned char *data = malloc(dl + 4);
        if (!data) { image_free(im); return 0; }
        long k = 0;
        while (p < end && *p) { int n = *p++; if (end - p < n) n = (int)(end - p); memcpy(data + k, p, (size_t)n); k += n; p += n; }
        /* LZW */
        unsigned short prefix[4096];                         /* (Ed10 V7: not static: pictures are decoded on a thread too) */
        unsigned char suffix[4096], stackb[4097];
        int clear = 1 << min_code, eoi = clear + 1, avail = clear + 2, size = min_code + 1, old = -1, first = 0;
        for (int i = 0; i < clear; i++) { prefix[i] = 0xFFFF; suffix[i] = (unsigned char)i; }
        long bitpos = 0, pix = 0, total = (long)iw * ih;
        int pass = 0, row = 0, col = 0;
        static const int istart[4] = { 0, 4, 2, 1 }, istep[4] = { 8, 8, 4, 2 };
        while (pix < total && bitpos + size <= k * 8) {
            int code = 0;
            for (int i = 0; i < size; i++, bitpos++) code |= ((data[bitpos >> 3] >> (bitpos & 7)) & 1) << i;
            if (code == clear) { size = min_code + 1; avail = clear + 2; old = -1; continue; }
            if (code == eoi) break;
            int sp = 0, c = code;
            if (old < 0) {
                if (code >= clear) break;
                stackb[sp++] = (unsigned char)code; first = code;
            } else {
                if (code > avail) break;
                if (code == avail) { stackb[sp++] = (unsigned char)first; c = old; }
                while (c >= clear && sp < 4096) { stackb[sp++] = suffix[c]; c = prefix[c]; }
                if (c >= clear) break;
                stackb[sp++] = (unsigned char)c;
                first = c;
                if (avail < 4096) { prefix[avail] = (unsigned short)old; suffix[avail] = (unsigned char)first; avail++; }
                if (avail == (1 << size) && size < 12) size++;
            }
            old = code;
            while (sp && pix < total) {
                int ci = stackb[--sp];
                int y = interlaced ? row : (int)(pix / iw), x = interlaced ? col : (int)(pix % iw);
                int ox = ix + x, oy = iy + y;
                if (ci != transparent && ci < (psize ? psize : 256) && ox < sw && oy < sh) im->pixels[oy * sw + ox] = pal[ci];
                pix++;
                if (interlaced && ++col == iw) {
                    col = 0;
                    row += istep[pass];
                    while (row >= ih && pass < 3) { pass++; row = istart[pass]; }
                }
            }
        }
        free(data);
        return im;                                            /* (the first frame only) */
    }
    say(why, wm, "a GIF with no picture in it");
    return 0;
}

/* ---------- JPEG: stb_image ---------- */
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_SIMD
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_THREAD_LOCALS
#define STBI_MAX_DIMENSIONS IMAGE_MAX_SIDE
#define STBI_ASSERT(x) ((void)0)
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif
#include "stb_image.h"
/* (the warnings stay off to the end: gcc reports stb's unused parts there) */

static struct web_image *jpeg_decode(const unsigned char *d, long len, char *why, int wm) {
    int w, h, n;
    if (!stbi_info_from_memory(d, (int)len, &w, &h, &n) || (long)w * h > IMAGE_MAX_PIXELS) { say(why, wm, "too big, or a damaged JPEG"); return 0; }
    unsigned char *rgb = stbi_load_from_memory(d, (int)len, &w, &h, &n, 3);
    if (!rgb) { say(why, wm, "a JPEG kind Crimson OS doesn't know"); return 0; }
    struct web_image *im = new_image(w, h);
    if (!im) { stbi_image_free(rgb); say(why, wm, "too big"); return 0; }
    for (long i = 0; i < (long)w * h; i++) im->pixels[i] = 0xFF000000u | (unsigned)rgb[3 * i] << 16 | (unsigned)rgb[3 * i + 1] << 8 | rgb[3 * i + 2];
    stbi_image_free(rgb);
    return im;
}

struct web_image *image_decode(const unsigned char *d, long len, char *why, int wm) {
    if (len >= 8 && !memcmp(d, "\x89PNG\r\n\x1a\n", 8)) return png_decode(d, len, why, wm);
    if (len >= 6 && (!memcmp(d, "GIF87a", 6) || !memcmp(d, "GIF89a", 6))) return gif_decode(d, len, why, wm);
    if (len >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return jpeg_decode(d, len, why, wm);
    if (webp_is_webp(d, len)) return webp_decode(d, len, why, wm);        /* (Ed10 V6: webp.c, vp8.c) */
    if (len >= 12 && !memcmp(d + 4, "ftypavif", 8)) { say(why, wm, "an AVIF picture (Crimson OS can't show those yet)"); return 0; }   /* (Ed10 V1) */
    if (len >= 5 && (!memcmp(d, "<svg", 4) || !memcmp(d, "<?xml", 5))) { say(why, wm, "an SVG drawing (Crimson OS can't show those yet)"); return 0; }
    say(why, wm, "not a picture Crimson OS knows");
    return 0;
}
