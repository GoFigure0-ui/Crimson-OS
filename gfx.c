/* gfx.c — the graphics screen: finding it, and drawing rectangles and text.

   GRUB tells us where the framebuffer is, how big the screen is, how many
   bytes each row takes (the "pitch", which can be more than width x bytes
   per pixel) and how a colour is packed into a pixel. Most screens use 32
   bits per pixel (blue, green, red, unused); 24 and 16 bits work too. */

#include <stddef.h>
#include "gfx.h"

/* The part of the Multiboot information we need (offsets from the spec). */
#define MB_MAGIC        0x2BADB002
#define MB_FLAG_FB      (1u << 12)
#define MB_FB_TYPE_RGB  1

struct mb_fb_info {
    uint64_t addr;          /* offset 88 */
    uint32_t pitch;         /* 96 */
    uint32_t width;         /* 100 */
    uint32_t height;        /* 104 */
    uint8_t  bpp;           /* 108 */
    uint8_t  type;          /* 109: 0 palette, 1 RGB, 2 text */
    /* The spec puts the colour layout at 110, but GRUB's own structure
       aligns it to 112 (checked: GRUB 2 fills in 112-117). */
    uint8_t  pad[2];
    uint8_t  red_pos, red_size, green_pos, green_size, blue_pos, blue_size;
} __attribute__((packed));

static bool     active = false;
static uint8_t *fb;
static uint32_t pitch, width, height, bpp, bytes_pp;
static uint8_t  rpos, rsize, gpos, gsize, bpos, bsize;

/* ---------- Making sure the framebuffer is reachable ----------
   boot.s maps the first 4 GiB, where the framebuffer nearly always is.
   If it's higher up, map it here with 2 MiB pages, using page directories
   kept in this file (the page allocator isn't running yet this early). */
extern uint64_t pdpt[512];
static uint64_t extra_dirs[2][512] __attribute__((aligned(4096)));

static bool map_high(uint64_t addr, uint64_t size) {
    uint64_t end = addr + size;
    if (end <= 0x100000000ull) return true;          /* already mapped */
    if (end > 0x8000000000ull) return false;         /* past what one PML4 entry covers */
    size_t used = 0;
    for (uint64_t a = addr & ~0x1FFFFFull; a < end; a += 0x200000) {
        size_t gi = (size_t)(a >> 30), di = (size_t)((a >> 21) & 511);
        if (gi < 4) continue;
        if (!(pdpt[gi] & 1)) {
            if (used == 2) return false;
            for (size_t i = 0; i < 512; i++) extra_dirs[used][i] = 0;
            pdpt[gi] = (uint64_t)(uintptr_t)extra_dirs[used] | 0x3;
            used++;
        }
        uint64_t *dir = (uint64_t *)(uintptr_t)(pdpt[gi] & ~0xFFFull);
        dir[di] = a | 0x83;                          /* present, writable, 2 MiB */
        __asm__ volatile ("invlpg (%0)" :: "r"(a) : "memory");
    }
    return true;
}

bool gfx_init(uint32_t magic, uint32_t info_addr) {
    active = false;
    if (magic != MB_MAGIC || info_addr == 0) return false;
    const uint8_t *info = (const uint8_t *)(uintptr_t)info_addr;
    uint32_t flags = *(const uint32_t *)info;
    if (!(flags & MB_FLAG_FB)) return false;
    const struct mb_fb_info *f = (const struct mb_fb_info *)(info + 88);
    if (f->type != MB_FB_TYPE_RGB) return false;     /* text mode, or a palette mode */
    if (f->bpp != 32 && f->bpp != 24 && f->bpp != 16 && f->bpp != 15) return false;
    if (f->width < 640 || f->height < 400) return false;
    if (!map_high(f->addr, (uint64_t)f->pitch * f->height)) return false;

    fb = (uint8_t *)(uintptr_t)f->addr;
    pitch = f->pitch; width = f->width; height = f->height;
    bpp = f->bpp; bytes_pp = (bpp + 7) / 8;
    rpos = f->red_pos;   rsize = f->red_size;
    gpos = f->green_pos; gsize = f->green_size;
    bpos = f->blue_pos;  bsize = f->blue_size;
    active = true;
    gfx_fill(0, 0, (int)width, (int)height, 0x000000);
    return true;
}

bool     gfx_active(void) { return active; }
uint32_t gfx_width(void)  { return width; }
uint32_t gfx_height(void) { return height; }
uint32_t gfx_bpp(void)    { return bpp; }

/* 0xRRGGBB -> the screen's own pixel format. */
static uint32_t pixel(uint32_t rgb) {
    uint32_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    return ((r >> (8 - rsize)) << rpos) | ((g >> (8 - gsize)) << gpos) | ((b >> (8 - bsize)) << bpos);
}

static inline void put(uint8_t *p, uint32_t v) {
    switch (bytes_pp) {
        case 4: *(uint32_t *)p = v; break;
        case 3: p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); break;
        default: *(uint16_t *)p = (uint16_t)v; break;
    }
}

/* Cuts x,y,w,h down to the part on screen; false if none of it is. */
static bool clip(int *x, int *y, int *w, int *h) {
    if (*x < 0) { *w += *x; *x = 0; }
    if (*y < 0) { *h += *y; *y = 0; }
    if (*x + *w > (int)width)  *w = (int)width - *x;
    if (*y + *h > (int)height) *h = (int)height - *y;
    return *w > 0 && *h > 0;
}

void gfx_fill(int x, int y, int w, int h, uint32_t rgb) {
    if (!active || !clip(&x, &y, &w, &h)) return;
    uint32_t v = pixel(rgb);
    for (int r = 0; r < h; r++) {
        uint8_t *p = fb + (size_t)(y + r) * pitch + (size_t)x * bytes_pp;
        if (bytes_pp == 4) {
            uint32_t *q = (uint32_t *)p;
            for (int i = 0; i < w; i++) q[i] = v;
        } else {
            for (int i = 0; i < w; i++, p += bytes_pp) put(p, v);
        }
    }
}

void gfx_frame(int x, int y, int w, int h, int t, uint32_t rgb) {
    gfx_fill(x, y, w, t, rgb);
    gfx_fill(x, y + h - t, w, t, rgb);
    gfx_fill(x, y + t, t, h - 2 * t, rgb);
    gfx_fill(x + w - t, y + t, t, h - 2 * t, rgb);
}

void gfx_char(int x, int y, uint8_t c, uint32_t fg, uint32_t bg) {
    if (!active) return;
    const uint8_t *g = &font8x16[c * FONT_H];
    uint32_t vf = pixel(fg), vb = pixel(bg);
    bool inside = x >= 0 && y >= 0 && x + FONT_W <= (int)width && y + FONT_H <= (int)height;
    for (int r = 0; r < FONT_H; r++) {
        uint8_t bits = g[r];
        if (inside && bytes_pp == 4) {               /* the common case, fast */
            uint32_t *q = (uint32_t *)(fb + (size_t)(y + r) * pitch) + x;
            for (int i = 0; i < 8; i++) q[i] = (bits & (0x80 >> i)) ? vf : vb;
            continue;
        }
        int yy = y + r;
        if (yy < 0 || yy >= (int)height) continue;
        for (int i = 0; i < 8; i++) {
            int xx = x + i;
            if (xx < 0 || xx >= (int)width) continue;
            put(fb + (size_t)yy * pitch + (size_t)xx * bytes_pp, (bits & (0x80 >> i)) ? vf : vb);
        }
    }
}

int gfx_text(int x, int y, const char *s, uint32_t fg, uint32_t bg, int spacing) {
    int x0 = x;
    for (; *s; s++) {
        gfx_char(x, y, (uint8_t)*s, fg, bg);
        if (spacing > 0 && s[1]) gfx_fill(x + FONT_W, y, spacing, FONT_H, bg);
        x += FONT_W + spacing;
    }
    return x - x0 - (x > x0 ? spacing : 0);
}
