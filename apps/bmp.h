/* bmp.h — reading and writing BMP pictures, the standard Windows format
   that every computer can open. Used by Paint (and Files); plain C, so it
   can also be tested on the Mac (tools/ has no copy: it's included).

   Saving picks the smallest of:
     - 8 bits a pixel with RLE compression ("this colour x N pixels"), when
       the picture has 256 colours or fewer. Drawings are mostly flat
       areas of colour, so this is usually tiny;
     - 8 bits a pixel without compression (also 256 colours or fewer);
     - 24 bits a pixel (any number of colours).
   Reading understands 1, 4, 8 (plain or RLE), 24 and 32 bits a pixel,
   stored bottom-up (the usual way) or top-down.

   Pixels are 0xRRGGBB, the first row at the top. Needs malloc and free. */
#ifndef BMP_H
#define BMP_H

#define BMP_MAX_SIDE 4096

static void bmp_put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void bmp_put32(unsigned char *p, unsigned v) { bmp_put16(p, v & 0xFFFF); bmp_put16(p + 2, v >> 16); }
static unsigned bmp_get16(const unsigned char *p) { return p[0] | (unsigned)p[1] << 8; }
static unsigned bmp_get32(const unsigned char *p) { return bmp_get16(p) | bmp_get16(p + 2) << 16; }

/* ---------- Saving ---------- */

/* The picture's colours (up to 256) and each pixel's number among them.
   Returns how many colours, or 257 for "more than 256". */
static int bmp_palette(const unsigned *px, long n, unsigned *pal, unsigned char *index) {
    static unsigned keys[1024];
    static short slot[1024];
    int count = 0;
    for (int i = 0; i < 1024; i++) slot[i] = -1;
    for (long i = 0; i < n; i++) {
        unsigned c = px[i] & 0xFFFFFF;
        unsigned h = (c * 2654435761u) >> 22;            /* 0..1023 */
        while (slot[h] >= 0 && keys[h] != c) h = (h + 1) & 1023;
        if (slot[h] < 0) {
            if (count == 256) return 257;
            keys[h] = c;
            slot[h] = (short)count;
            pal[count++] = c;
        }
        index[i] = (unsigned char)slot[h];
    }
    return count;
}

/* One row in RLE8: runs of a colour as (count, colour); stretches with no
   runs as (0, count, colours..., padded to an even length). */
static long bmp_rle_row(const unsigned char *row, int w, unsigned char *o) {
    long n = 0;
    int i = 0;
    while (i < w) {
        int run = 1;
        while (i + run < w && run < 255 && row[i + run] == row[i]) run++;
        if (run >= 3 || w - i < 3) {                      /* a run (or the last few pixels) */
            if (run < 3) run = 1;
            o[n++] = (unsigned char)run; o[n++] = row[i];
            i += run;
            continue;
        }
        int j = i;                                       /* a stretch without runs of 3 */
        while (j < w && j - i < 255) {
            if (j + 2 < w && row[j] == row[j + 1] && row[j] == row[j + 2]) break;
            j++;
        }
        int len = j - i;
        if (len < 3) {
            for (int k = 0; k < len; k++) { o[n++] = 1; o[n++] = row[i + k]; }
        } else {
            o[n++] = 0; o[n++] = (unsigned char)len;
            for (int k = 0; k < len; k++) o[n++] = row[i + k];
            if (len & 1) o[n++] = 0;
        }
        i = j;
    }
    o[n++] = 0; o[n++] = 0;                              /* end of the row */
    return n;
}

/* Makes the file in memory; *out is malloc'ed (free it). Returns its size,
   or -1 if there's not enough memory. */
static long bmp_encode(const unsigned *px, int w, int h, unsigned char **out) {
    long n = (long)w * h;
    unsigned pal[256];
    unsigned char *index = malloc(n);
    if (!index) return -1;
    int colours = bmp_palette(px, n, pal, index);

    long stride8 = ((long)w + 3) & ~3L, stride24 = ((long)w * 3 + 3) & ~3L;
    long head = 14 + 40;
    unsigned char *f;
    long size, data_size;
    int bits, compression = 0;

    if (colours <= 256) {
        bits = 8;
        long pal_bytes = 4L * colours;
        long worst = (long)h * ((long)w * 2 + 2) + 2;      /* RLE can be at most this big */
        f = malloc(head + pal_bytes + (worst > stride8 * h ? worst : stride8 * h));
        if (!f) { free(index); return -1; }
        unsigned char *d = f + head + pal_bytes;
        long rle = 0;
        for (int y = h - 1; y >= 0; y--) rle += bmp_rle_row(index + (long)y * w, w, d + rle);
        d[rle - 1] = 1;                                  /* the last "end of row" becomes "end of picture" */
        if (rle < stride8 * h) { compression = 1; data_size = rle; }
        else {                                           /* no smaller: plain 8-bit */
            data_size = stride8 * h;
            for (int y = h - 1, r = 0; y >= 0; y--, r++) {
                unsigned char *row = d + r * stride8;
                for (int x = 0; x < w; x++) row[x] = index[(long)y * w + x];
                for (long x = w; x < stride8; x++) row[x] = 0;
            }
        }
        for (int i = 0; i < colours; i++) {
            unsigned char *e = f + head + 4 * i;
            e[0] = (unsigned char)pal[i]; e[1] = (unsigned char)(pal[i] >> 8); e[2] = (unsigned char)(pal[i] >> 16); e[3] = 0;
        }
        size = head + pal_bytes + data_size;
    } else {
        bits = 24;
        colours = 0;
        data_size = stride24 * h;
        f = malloc(head + data_size);
        if (!f) { free(index); return -1; }
        for (int y = h - 1, r = 0; y >= 0; y--, r++) {
            unsigned char *row = f + head + r * stride24;
            for (int x = 0; x < w; x++) {
                unsigned c = px[(long)y * w + x];
                row[3 * x] = (unsigned char)c; row[3 * x + 1] = (unsigned char)(c >> 8); row[3 * x + 2] = (unsigned char)(c >> 16);
            }
            for (long x = 3L * w; x < stride24; x++) row[x] = 0;
        }
        size = head + data_size;
    }
    free(index);

    f[0] = 'B'; f[1] = 'M';
    bmp_put32(f + 2, (unsigned)size);
    bmp_put32(f + 6, 0);
    bmp_put32(f + 10, (unsigned)(head + 4L * colours));  /* where the pixels start */
    bmp_put32(f + 14, 40);
    bmp_put32(f + 18, (unsigned)w);
    bmp_put32(f + 22, (unsigned)h);                      /* positive: bottom row first */
    bmp_put16(f + 26, 1);
    bmp_put16(f + 28, (unsigned)bits);
    bmp_put32(f + 30, (unsigned)compression);
    bmp_put32(f + 34, (unsigned)data_size);
    bmp_put32(f + 38, 2835);                             /* 72 dots per inch */
    bmp_put32(f + 42, 2835);
    bmp_put32(f + 46, (unsigned)colours);
    bmp_put32(f + 50, 0);
    *out = f;
    return size;
}

/* ---------- Reading ---------- */

/* RLE8 (compression 1) into index[] (rows top-first). 0 = damaged. */
static int bmp_unrle8(const unsigned char *d, long len, int w, int h, int bottom_up, unsigned char *index) {
    long i = 0;
    int x = 0, r = 0;                                    /* r counts rows in file order */
    while (i + 1 < len) {
        unsigned a = d[i], b = d[i + 1];
        i += 2;
        if (a) {                                         /* a run */
            for (unsigned k = 0; k < a && x < w; k++, x++)
                if (r < h) index[(long)(bottom_up ? h - 1 - r : r) * w + x] = (unsigned char)b;
        } else if (b == 0) { x = 0; r++; }               /* end of the row */
        else if (b == 1) return 1;                       /* end of the picture */
        else if (b == 2) {                               /* skip ahead */
            if (i + 1 >= len) return 0;
            x += d[i]; r += d[i + 1]; i += 2;
        } else {                                         /* b colours as they are */
            if (i + b > len) return 0;
            for (unsigned k = 0; k < b; k++, x++)
                if (x < w && r < h) index[(long)(bottom_up ? h - 1 - r : r) * w + x] = d[i + k];
            i += b + (b & 1);
        }
    }
    return 1;
}

/* Reads a BMP file held in memory. On success returns 0 and sets *w, *h
   and *px (malloc'ed); otherwise a short reason. */
static const char *bmp_decode(const unsigned char *f, long len, int *pw, int *ph, unsigned **ppx) {
    if (len < 54 || f[0] != 'B' || f[1] != 'M') return "it isn't a BMP picture";
    unsigned off = bmp_get32(f + 10), hsize = bmp_get32(f + 14);
    if (hsize < 40 || 14 + (long)hsize > len) return "it's a kind of BMP Crimson OS can't read";
    int w = (int)bmp_get32(f + 18), h = (int)bmp_get32(f + 22);
    unsigned bits = bmp_get16(f + 28), comp = bmp_get32(f + 30), used = bmp_get32(f + 46);
    int bottom_up = h > 0;
    if (h < 0) h = -h;
    if (w <= 0 || h <= 0 || w > BMP_MAX_SIDE || h > BMP_MAX_SIDE) return "it's too big (the limit is 4096 x 4096)";
    if (off >= (unsigned long)len) return "the file is damaged";
    int indexed = bits == 1 || bits == 4 || bits == 8;
    if (!(indexed || bits == 24 || bits == 32)) return "it uses a colour depth Crimson OS can't read";
    if (!(comp == 0 || (comp == 1 && bits == 8) || (comp == 3 && bits == 32))) return "it uses a compression Crimson OS can't read";

    unsigned pal[256];
    for (int i = 0; i < 256; i++) pal[i] = 0;
    if (indexed) {
        unsigned n = used ? used : 1u << bits;
        if (n > 256) n = 256;
        const unsigned char *p = f + 14 + hsize;
        if (comp == 3) p += 12;
        for (unsigned i = 0; i < n && p + 4 * i + 3 < f + len; i++)
            pal[i] = p[4 * i] | (unsigned)p[4 * i + 1] << 8 | (unsigned)p[4 * i + 2] << 16;
    }

    unsigned *px = malloc((long)w * h * 4);
    if (!px) return "there isn't enough memory";
    const unsigned char *d = f + off;
    long dlen = len - off;

    if (comp == 1) {
        unsigned char *index = malloc((long)w * h);
        if (!index) { free(px); return "there isn't enough memory"; }
        for (long i = 0; i < (long)w * h; i++) index[i] = 0;
        if (!bmp_unrle8(d, dlen, w, h, bottom_up, index)) { free(index); free(px); return "the file is damaged"; }
        for (long i = 0; i < (long)w * h; i++) px[i] = pal[index[i]];
        free(index);
    } else {
        long stride = (((long)w * bits + 31) / 32) * 4;
        if (stride * h > dlen) { free(px); return "the file is damaged (it's cut short)"; }
        for (int r = 0; r < h; r++) {
            const unsigned char *row = d + r * stride;
            unsigned *out = px + (long)(bottom_up ? h - 1 - r : r) * w;
            for (int x = 0; x < w; x++) {
                unsigned c;
                if (bits == 24) c = row[3 * x] | (unsigned)row[3 * x + 1] << 8 | (unsigned)row[3 * x + 2] << 16;
                else if (bits == 32) c = row[4 * x] | (unsigned)row[4 * x + 1] << 8 | (unsigned)row[4 * x + 2] << 16;
                else if (bits == 8) c = pal[row[x]];
                else if (bits == 4) c = pal[(row[x / 2] >> (x & 1 ? 0 : 4)) & 15];
                else c = pal[(row[x / 8] >> (7 - x % 8)) & 1];
                out[x] = c;
            }
        }
    }
    *pw = w; *ph = h; *ppx = px;
    return 0;
}

#endif
