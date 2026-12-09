/* gfx.c — the graphics screen: finding it, and drawing rectangles and text.

   The bootloader tells us where the framebuffer is, how big the screen is, how many
   bytes each row takes (the "pitch", which can be more than width x bytes
   per pixel) and how a colour is packed into a pixel. Most screens use 32
   bits per pixel (blue, green, red, unused); 24 and 16 bits work too. */

#include <stddef.h>
#include "gfx.h"
#include "pmm.h"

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
       aligns it to 112 (checked: GRUB 2 fills in 112-117). MyOS's own
       loader (boot/loader.c) puts it at 112 too. */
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

/* ---------- Where drawing goes ----------
   At first straight onto the screen. Once the desktop starts, into a
   copy of the screen in RAM (the "back buffer", always 0x00RRGGBB per
   pixel); gfx_present() then copies finished areas to the screen. A
   picture assembled off-screen like that never flickers, even when
   windows overlap and get drawn on top of each other. */
static uint32_t *back = NULL;
static int clip_x0, clip_y0, clip_x1, clip_y1;   /* drawing stays inside this */
static bool clipping = false;

/* 0xRRGGBB -> the screen's own pixel format. */
static uint32_t fb_pixel(uint32_t rgb) {
    uint32_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    return ((r >> (8 - rsize)) << rpos) | ((g >> (8 - gsize)) << gpos) | ((b >> (8 - bsize)) << bpos);
}

static inline void fb_put(uint8_t *p, uint32_t v) {
    switch (bytes_pp) {
        case 4: *(uint32_t *)p = v; break;
        case 3: p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); break;
        default: *(uint16_t *)p = (uint16_t)v; break;
    }
}

/* One row of `n` pixels at x,y, in the drawing target. */
static inline void row_fill(int x, int y, int n, uint32_t rgb) {
    if (back) {
        uint32_t *q = back + (size_t)y * width + x;
        for (int i = 0; i < n; i++) q[i] = rgb;
        return;
    }
    uint32_t v = fb_pixel(rgb);
    uint8_t *p = fb + (size_t)y * pitch + (size_t)x * bytes_pp;
    if (bytes_pp == 4) { uint32_t *q = (uint32_t *)p; for (int i = 0; i < n; i++) q[i] = v; }
    else for (int i = 0; i < n; i++, p += bytes_pp) fb_put(p, v);
}

static inline void put_pixel(int x, int y, uint32_t rgb) {
    if (back) back[(size_t)y * width + x] = rgb;
    else fb_put(fb + (size_t)y * pitch + (size_t)x * bytes_pp, fb_pixel(rgb));
}

/* Cuts x,y,w,h down to the part on screen (and inside the clip
   rectangle); false if none of it is. */
static bool clip(int *x, int *y, int *w, int *h) {
    int x0 = 0, y0 = 0, x1 = (int)width, y1 = (int)height;
    if (clipping) { x0 = clip_x0; y0 = clip_y0; x1 = clip_x1; y1 = clip_y1; }
    if (*x < x0) { *w -= x0 - *x; *x = x0; }
    if (*y < y0) { *h -= y0 - *y; *y = y0; }
    if (*x + *w > x1) *w = x1 - *x;
    if (*y + *h > y1) *h = y1 - *y;
    return *w > 0 && *h > 0;
}

void gfx_clip(int x, int y, int w, int h) {
    clipping = true;
    clip_x0 = x < 0 ? 0 : x;
    clip_y0 = y < 0 ? 0 : y;
    clip_x1 = x + w > (int)width ? (int)width : x + w;
    clip_y1 = y + h > (int)height ? (int)height : y + h;
}
void gfx_clip_off(void) { clipping = false; }

void gfx_fill(int x, int y, int w, int h, uint32_t rgb) {
    if (!active || !clip(&x, &y, &w, &h)) return;
    for (int r = 0; r < h; r++) row_fill(x, y + r, w, rgb);
}

void gfx_blit(int x, int y, int w, int h, const uint32_t *pixels, int stride) {
    if (!active || !back) return;
    int cx = x, cy = y, cw = w, ch = h;
    if (!clip(&cx, &cy, &cw, &ch)) return;
    for (int r = 0; r < ch; r++) {
        const uint32_t *src = pixels + (size_t)(cy - y + r) * stride + (cx - x);
        uint32_t *dst = back + (size_t)(cy + r) * width + cx;
        for (int i = 0; i < cw; i++) dst[i] = src[i] & 0xFFFFFF;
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
    int cx = x, cy = y, cw = FONT_W, ch = FONT_H;
    if (!clip(&cx, &cy, &cw, &ch)) return;
    const uint8_t *g = &font8x16[c * FONT_H];
    if (back && cw == FONT_W && ch == FONT_H) {            /* the common case, fast */
        for (int r = 0; r < FONT_H; r++) {
            uint8_t bits = g[r];
            uint32_t *q = back + (size_t)(y + r) * width + x;
            for (int i = 0; i < 8; i++) q[i] = (bits & (0x80 >> i)) ? fg : bg;
        }
        return;
    }
    for (int r = cy - y; r < cy - y + ch; r++)
        for (int i = cx - x; i < cx - x + cw; i++)
            put_pixel(x + i, y + r, (g[r] & (0x80 >> i)) ? fg : bg);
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

/* ---------- The mouse pointer ----------
   Drawn on the real screen, on top of what gfx_present() copied there;
   moving it just copies that spot from the back buffer again. */
#define PTR_W 17
#define PTR_H 17
#define PTR_HOT_X 8                            /* the point that clicks: the centre */
#define PTR_HOT_Y 8
static const char *const crosshair[PTR_H] = {  /* X = outline, # = fill */
    ".......X#X.......",
    ".......X#X.......",
    ".......X#X.......",
    ".......X#X.......",
    ".......X#X.......",
    ".......XXX.......",
    ".................",
    "XXXXXX.XXX.XXXXXX",
    "#####X.X#X.X#####",
    "XXXXXX.XXX.XXXXXX",
    ".................",
    ".......XXX.......",
    ".......X#X.......",
    ".......X#X.......",
    ".......X#X.......",
    ".......X#X.......",
    ".......X#X.......",
};
static bool ptr_visible = false;
static int  ptr_x, ptr_y;                      /* top-left of the picture */

static void ptr_draw(void) {
    uint32_t outline = fb_pixel(0x000000), fill = fb_pixel(0xFFFFFF);
    for (int r = 0; r < PTR_H; r++)
        for (int c = 0; c < PTR_W; c++) {
            int x = ptr_x + c, y = ptr_y + r;
            if (crosshair[r][c] == '.' || x < 0 || y < 0 || x >= (int)width || y >= (int)height) continue;
            fb_put(fb + (size_t)y * pitch + (size_t)x * bytes_pp, crosshair[r][c] == 'X' ? outline : fill);
        }
}

/* Copies x,y,w,h from the back buffer to the screen (no pointer). */
static void copy_out(int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > (int)width) w = (int)width - x;
    if (y + h > (int)height) h = (int)height - y;
    if (w <= 0 || h <= 0) return;
    bool same = bytes_pp == 4 && rpos == 16 && gpos == 8 && bpos == 0;   /* the usual layout */
    for (int r = 0; r < h; r++) {
        const uint32_t *src = back + (size_t)(y + r) * width + x;
        uint8_t *dst = fb + (size_t)(y + r) * pitch + (size_t)x * bytes_pp;
        if (same) { uint32_t *d = (uint32_t *)dst; for (int i = 0; i < w; i++) d[i] = src[i]; }
        else for (int i = 0; i < w; i++, dst += bytes_pp) fb_put(dst, fb_pixel(src[i]));
    }
}

void gfx_present(int x, int y, int w, int h) {
    if (!active || !back) return;
    copy_out(x, y, w, h);
    if (ptr_visible && x < ptr_x + PTR_W && y < ptr_y + PTR_H && x + w > ptr_x && y + h > ptr_y)
        ptr_draw();
}

void gfx_pointer(bool visible, int x, int y) {
    if (!active || !back) return;
    int nx = x - PTR_HOT_X, ny = y - PTR_HOT_Y;   /* x,y is where the centre goes */
    if (ptr_visible == visible && nx == ptr_x && ny == ptr_y) return;
    if (ptr_visible) copy_out(ptr_x, ptr_y, PTR_W, PTR_H);   /* take it off */
    ptr_visible = visible;
    ptr_x = nx; ptr_y = ny;
    if (visible) ptr_draw();
}

bool gfx_use_back_buffer(void) {
    if (!active) return false;
    if (back) return true;
    uint32_t pages = (uint32_t)(((size_t)width * height * 4 + PAGE_SIZE - 1) / PAGE_SIZE);
    uint32_t mem = pmm_alloc_pages(pages);
    if (!mem) return false;
    back = (uint32_t *)(uintptr_t)mem;
    for (size_t i = 0; i < (size_t)width * height; i++) back[i] = 0;
    return true;
}
