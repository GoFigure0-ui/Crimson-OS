/* paint.c — draw pictures, and open and save them as BMP files.

   Run it from the sidebar, from Files (double-click a .bmp), or in a
   terminal: `paint` or `paint cat.bmp` (opens it, or starts a new picture
   that will be saved under that name).

   Layout: tools down the left (with brush sizes under them), buttons along
   the top, colours along the bottom, and the picture in the middle. The
   window can be resized; the picture keeps its own size and never gets
   stretched (scroll bars and zoom show the rest).

   Keys: Ctrl+Z undo, Ctrl+Y redo, Ctrl+S save, Ctrl+O open, Ctrl+N new;
   + and - zoom, the arrows scroll; P pencil, B brush, E eraser, A spray,
   F fill, K colour picker, L line, R rectangle (Shift+R filled), O ellipse
   (Shift+O filled), T text; 1-4 the size. Double-click a colour (or click
   the big one) to mix your own. */
#include "myos.h"
#include "bmp.h"

#define BG    UI_BG
#define FG    UI_FG
#define DIM   UI_DIM
#define RED   UI_RED
#define WHITE UI_WHITE
#define AROUND 0x1A1A1A          /* the desk around the picture */

#define LEFT_W 78                /* tools */
#define TOP_H  32                /* buttons */
#define BOT_H  58                /* colours */
#define SBW    12                /* scroll bars */
#define MAX_SIDE 4096
#define MAX_UNDO 16

static struct picture pic;       /* the window */
static int W, H;
static int vx, vy, vw, vh;       /* where the picture is shown */

/* ---------- The picture ---------- */
static int iw, ih;
static unsigned *img;
static char path[128];           /* "" = not saved yet */
static int dirty;
static char status[96];

struct snap { int w, h; unsigned *px; };
static struct snap undos[MAX_UNDO], redos[MAX_UNDO];
static int nundo, nredo;

static int levels(void) {        /* how many undo steps fit in 192 MB (at least 2) */
    long each = (long)iw * ih * 4, n = (192L << 20) / (each ? each : 1);
    return n < 2 ? 2 : n > MAX_UNDO ? MAX_UNDO : (int)n;
}
static void copy_px(unsigned *d, const unsigned *s, long n) { for (long i = 0; i < n; i++) d[i] = s[i]; }

static struct snap take(void) {
    struct snap s = { iw, ih, malloc((long)iw * ih * 4) };
    if (s.px) copy_px(s.px, img, (long)iw * ih);
    return s;
}
static void drop_all(struct snap *list, int *n) { for (int i = 0; i < *n; i++) free(list[i].px); *n = 0; }

/* Before every change: remember the picture as it is. */
static int push_undo(void) {
    drop_all(redos, &nredo);
    while (nundo >= levels()) {               /* forget the oldest */
        free(undos[0].px);
        for (int i = 1; i < nundo; i++) undos[i - 1] = undos[i];
        nundo--;
    }
    struct snap s = take();
    if (!s.px) { tell("Paint", "Out of memory: this change can't be undone,\nso it isn't made. Try a smaller picture."); return 0; }
    undos[nundo++] = s;
    return 1;
}
static void pop_undo(void) { if (nundo) free(undos[--nundo].px); }   /* nothing changed after all */

static void set_picture(int w, int h, unsigned *px) {
    free(img);
    iw = w; ih = h; img = px;
}

/* ---------- Text helpers ---------- */
static char *put(char *o, const char *s) { while (*s) *o++ = *s++; *o = 0; return o; }
static char *put_num(char *o, long n) {
    char t[24]; int k = 0;
    if (n < 0) { *o++ = '-'; n = -n; }
    do { t[k++] = (char)('0' + n % 10); n /= 10; } while (n);
    while (k) *o++ = t[--k];
    *o = 0;
    return o;
}
static const char *base_name(const char *p) {
    const char *b = p;
    for (; *p; p++) if (*p == '/') b = p + 1;
    return b;
}

/* ---------- Tools ---------- */
enum { T_PENCIL, T_BRUSH, T_ERASER, T_SPRAY, T_FILL, T_PICK, T_LINE, T_TEXT, T_RECT, T_RECT_F, T_OVAL, T_OVAL_F, T_COUNT };
static const char *const tool_names[T_COUNT] = {
    "Pencil", "Brush", "Eraser", "Spray", "Fill", "Colour picker", "Line", "Text",
    "Rectangle", "Filled rectangle", "Ellipse", "Filled ellipse",
};
static int tool = T_BRUSH, before_pick = T_BRUSH, size_i = 1;
static unsigned colour = 0x000000;
static unsigned palette[28] = {
    0x000000, 0x5F5E5A, 0x800000, 0x808000, 0x008000, 0x008080, 0x000080, 0x800080, 0x808040, 0x004040, 0x0080FF, 0x004080, 0x8000FF, 0x804000,
    0xFFFFFF, 0xC2C3C7, 0xFF0000, 0xFFFF00, 0x00FF00, 0x00FFFF, 0x0000FF, 0xFF00FF, 0xFFFF80, 0x00FF80, 0x80FFFF, 0x8080FF, 0xFF004D, 0xFF8040,
};
static const int radius[4] = { 0, 1, 3, 6 };          /* brush, line and shape thickness */
static const int eraser_side[4] = { 4, 8, 14, 24 };
static const int spray_r[4] = { 5, 9, 14, 22 };

/* ---------- Drawing into the picture ----------
   Everything changed is gathered into a box (bx0..bx1, by0..by1), which
   is then shown in one go. */
static int bx0, by0, bx1, by1 = -1;                   /* by1 < by0: nothing */
static void touch(int x0, int y0, int x1, int y1) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= iw) x1 = iw - 1;
    if (y1 >= ih) y1 = ih - 1;
    if (x0 > x1 || y0 > y1) return;
    if (by1 < by0) { bx0 = x0; by0 = y0; bx1 = x1; by1 = y1; return; }
    if (x0 < bx0) bx0 = x0;
    if (y0 < by0) by0 = y0;
    if (x1 > bx1) bx1 = x1;
    if (y1 > by1) by1 = y1;
}

static void span(int x0, int x1, int y, unsigned c) {   /* a row of pixels, x0..x1 */
    if (y < 0 || y >= ih) return;
    if (x0 < 0) x0 = 0;
    if (x1 >= iw) x1 = iw - 1;
    if (x0 > x1) return;
    unsigned *p = img + (long)y * iw;
    for (int x = x0; x <= x1; x++) p[x] = c;
    touch(x0, y, x1, y);
}
static void block(int x0, int y0, int x1, int y1, unsigned c) { for (int y = y0; y <= y1; y++) span(x0, x1, y, c); }

static long isqrt(long n) {
    if (n <= 0) return 0;
    long x = n, y = (x + 1) / 2;
    while (y < x) { x = y; y = (x + n / x) / 2; }
    return x;
}

static void disc(int cx, int cy, int r, unsigned c) {
    for (int dy = -r; dy <= r; dy++) {
        int dx = (int)isqrt((long)r * r + r - (long)dy * dy);   /* (+ r: rounder small discs) */
        span(cx - dx, cx + dx, cy + dy, c);
    }
}

/* What one point of the current tool looks like. */
static void stamp(int x, int y) {
    if (tool == T_PENCIL) span(x, x, y, colour);
    else if (tool == T_ERASER) { int s = eraser_side[size_i]; block(x - s / 2, y - s / 2, x - s / 2 + s - 1, y - s / 2 + s - 1, 0xFFFFFF); }
    else disc(x, y, radius[size_i], colour);
}

static void line_of(int x0, int y0, int x1, int y1, void (*dot)(int, int)) {   /* Bresenham's */
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        dot(x0, y0);
        if (x0 == x1 && y0 == y1) return;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void spray(int x, int y) {
    int r = spray_r[size_i];
    for (int i = 0; i < 6 + 3 * size_i; i++) {
        int dx = (int)(random_number() % (2 * r + 1)) - r, dy = (int)(random_number() % (2 * r + 1)) - r;
        if (dx * dx + dy * dy <= r * r) span(x + dx, x + dx, y + dy, colour);
    }
}

/* The pixels of row y inside the ellipse that fills the box x0..x1,
   y0..y1 (whole numbers only: twice the real sizes). 0 = none. */
static long half_down(long n) { return n >= 0 ? n / 2 : -((-n + 1) / 2); }
static int oval_row(int x0, int y0, int x1, int y1, int y, int *a, int *b) {
    if (y < y0 || y > y1 || x0 > x1) return 0;
    long rx = x1 - x0 + 1, ry = y1 - y0 + 1, cx = (long)x0 + x1 + 1;
    long dy = 2L * y + 1 - ((long)y0 + y1 + 1);         /* this row's middle, from the centre */
    long hw = rx * isqrt(ry * ry - dy * dy) / ry;
    *a = (int)half_down(cx - hw);                       /* pixels whose middle (2x+1) is within cx +- hw */
    *b = (int)half_down(cx + hw - 1);
    return *a <= *b;
}

static void norm(int *x0, int *y0, int *x1, int *y1) {
    if (*x0 > *x1) { int t = *x0; *x0 = *x1; *x1 = t; }
    if (*y0 > *y1) { int t = *y0; *y0 = *y1; *y1 = t; }
}

static void shape(int t, int x0, int y0, int x1, int y1) {
    norm(&x0, &y0, &x1, &y1);
    int th = 2 * radius[size_i] + 1;                    /* thickness */
    if (t == T_RECT_F) { block(x0, y0, x1, y1, colour); return; }
    if (t == T_RECT) {
        if (x1 - x0 < 2 * th || y1 - y0 < 2 * th) { block(x0, y0, x1, y1, colour); return; }
        block(x0, y0, x1, y0 + th - 1, colour);
        block(x0, y1 - th + 1, x1, y1, colour);
        block(x0, y0, x0 + th - 1, y1, colour);
        block(x1 - th + 1, y0, x1, y1, colour);
        return;
    }
    for (int y = y0; y <= y1; y++) {                    /* ellipses, row by row */
        int a, b, c, d;
        if (!oval_row(x0, y0, x1, y1, y, &a, &b)) continue;
        if (t == T_OVAL && oval_row(x0 + th, y0 + th, x1 - th, y1 - th, y, &c, &d)) {
            span(a, c - 1, y, colour);                  /* the ring: outer minus inner */
            span(d + 1, b, y, colour);
        } else span(a, b, y, colour);
    }
}

/* Fills the area of one colour around x,y (a row at a time). */
static void flood(int x, int y) {
    unsigned old = img[(long)y * iw + x];
    if (old == colour) return;
    long cap = 4096, n = 0;
    int *st = malloc(cap * 2 * 4);
    if (!st) return;
    st[n * 2] = x; st[n * 2 + 1] = y; n++;
    while (n) {
        n--;
        int sx = st[n * 2], sy = st[n * 2 + 1];
        unsigned *row = img + (long)sy * iw;
        if (row[sx] != old) continue;
        int a = sx, b = sx;
        while (a > 0 && row[a - 1] == old) a--;
        while (b < iw - 1 && row[b + 1] == old) b++;
        span(a, b, sy, colour);
        for (int dir = -1; dir <= 1; dir += 2) {        /* the rows above and below */
            int ny = sy + dir;
            if (ny < 0 || ny >= ih) continue;
            unsigned *nr = img + (long)ny * iw;
            for (int i = a; i <= b; i++) {
                if (nr[i] != old || (i > a && nr[i - 1] == old)) continue;   /* one push per stretch */
                if (n == cap) {
                    int *bigger = malloc(cap * 4 * 4);
                    if (!bigger) { free(st); return; }
                    for (long k = 0; k < cap * 2; k++) bigger[k] = st[k];
                    free(st); st = bigger; cap *= 2;
                }
                st[n * 2] = i; st[n * 2 + 1] = ny; n++;
            }
        }
    }
    free(st);
}

/* Puts back part of the picture as it was when this change started. */
static void restore(int x0, int y0, int x1, int y1) {
    if (!nundo || undos[nundo - 1].w != iw || undos[nundo - 1].h != ih) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= iw) x1 = iw - 1;
    if (y1 >= ih) y1 = ih - 1;
    const unsigned *s = undos[nundo - 1].px;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) img[(long)y * iw + x] = s[(long)y * iw + x];
    touch(x0, y0, x1, y1);
}

/* ---------- Showing it ---------- */
static int zoom = 1, scroll_x, scroll_y;

static void layout(void) {
    W = pic.width; H = pic.height;
    vx = LEFT_W; vy = TOP_H;
    vw = W - LEFT_W - SBW; vh = H - TOP_H - BOT_H - SBW;
    if (vw < 16) vw = 16;
    if (vh < 16) vh = 16;
    int mx = iw * zoom - vw, my = ih * zoom - vh;
    if (scroll_x > mx) scroll_x = mx;
    if (scroll_y > my) scroll_y = my;
    if (scroll_x < 0) scroll_x = 0;
    if (scroll_y < 0) scroll_y = 0;
}

static void origin(int *ox, int *oy) {               /* where pixel 0,0 is on screen */
    int zw = iw * zoom, zh = ih * zoom;
    *ox = zw <= vw ? vx + (vw - zw) / 2 : vx - scroll_x;
    *oy = zh <= vh ? vy + (vh - zh) / 2 : vy - scroll_y;
}

static int floor_div(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
static void to_image(int sx, int sy, int *ix, int *iy) {
    int ox, oy;
    origin(&ox, &oy);
    *ix = floor_div(sx - ox, zoom);
    *iy = floor_div(sy - oy, zoom);
}

/* Draws the screen area x,y,w,h of the picture view. */
static void render(int x, int y, int w, int h) {
    if (x < vx) { w -= vx - x; x = vx; }
    if (y < vy) { h -= vy - y; y = vy; }
    if (x + w > vx + vw) w = vx + vw - x;
    if (y + h > vy + vh) h = vy + vh - y;
    if (w <= 0 || h <= 0) return;
    int ox, oy;
    origin(&ox, &oy);
    for (int sy = y; sy < y + h; sy++) {
        unsigned *out = pic.pixels + (long)sy * W;
        int iy = floor_div(sy - oy, zoom);
        if (iy < 0 || iy >= ih) { for (int sx = x; sx < x + w; sx++) out[sx] = AROUND; continue; }
        const unsigned *row = img + (long)iy * iw;
        for (int sx = x; sx < x + w; sx++) {
            int ix = floor_div(sx - ox, zoom);
            out[sx] = (ix < 0 || ix >= iw) ? AROUND : row[ix];
        }
    }
}

/* Shows the changed box (image pixels) on screen. */
static void show_changes(void) {
    if (by1 < by0) return;
    int ox, oy;
    origin(&ox, &oy);
    int x = ox + bx0 * zoom, y = oy + by0 * zoom, w = (bx1 - bx0 + 1) * zoom, h = (by1 - by0 + 1) * zoom;
    by1 = by0 - 1;
    render(x, y, w, h);
    if (x < vx) { w -= vx - x; x = vx; }
    if (y < vy) { h -= vy - y; y = vy; }
    if (x + w > vx + vw) w = vx + vw - x;
    if (y + h > vy + vh) h = vy + vh - y;
    window_show_part(&pic, x, y, w, h);
}

/* Scroll bars: thumb position and length along a track. */
static void thumb(int track, int total, int at, int *pos, int *len) {
    if (total <= track) { *pos = 0; *len = track; return; }
    *len = track * track / total;
    if (*len < 20) *len = 20;
    *pos = (track - *len) * at / (total - track);
}
static void draw_scroll_bars(void) {
    fill_rect(&pic, vx, vy + vh, vw + SBW, SBW, BG);
    fill_rect(&pic, vx + vw, vy, SBW, vh, BG);
    int p, l;
    fill_rect(&pic, vx, vy + vh + SBW / 2, vw, 1, DIM);
    if (iw * zoom > vw) { thumb(vw, iw * zoom, scroll_x, &p, &l); fill_rect(&pic, vx + p, vy + vh + 3, l, SBW - 5, FG); }
    fill_rect(&pic, vx + vw + SBW / 2, vy, 1, vh, DIM);
    if (ih * zoom > vh) { thumb(vh, ih * zoom, scroll_y, &p, &l); fill_rect(&pic, vx + vw + 3, vy + p, SBW - 5, l, FG); }
}

/* The tool icons, drawn small in a 32 x 32 button. */
static void icon(int t, int x, int y, unsigned c) {
    struct picture *p = &pic;
    switch (t) {
    case T_PENCIL:                                     /* a pencil: its two sides, the end, the tip */
        draw_line(p, x + 11, y + 18, x + 21, y + 8, c);
        draw_line(p, x + 14, y + 21, x + 24, y + 11, c);
        draw_line(p, x + 21, y + 8, x + 24, y + 11, c);
        draw_line(p, x + 11, y + 18, x + 8, y + 24, c);
        draw_line(p, x + 14, y + 21, x + 8, y + 24, c);
        break;
    case T_BRUSH:
        draw_line(p, x + 22, y + 8, x + 14, y + 17, c); draw_line(p, x + 23, y + 9, x + 15, y + 18, c);
        fill_circle(p, x + 12, y + 20, 4, c); break;
    case T_ERASER:
        draw_rect(p, x + 8, y + 12, 16, 9, c); fill_rect(p, x + 8, y + 12, 6, 9, c); break;
    case T_SPRAY:
        fill_rect(p, x + 15, y + 13, 8, 12, c); fill_rect(p, x + 17, y + 10, 4, 3, c);
        for (int k = 0; k < 6; k++) draw_pixel(p, x + 7 + (k * 5) % 7, y + 8 + (k * 3) % 9, c);
        break;
    case T_FILL:
        draw_rect(p, x + 9, y + 11, 12, 13, c); fill_rect(p, x + 9, y + 17, 12, 7, c);
        draw_line(p, x + 11, y + 11, x + 15, y + 7, c); draw_line(p, x + 19, y + 11, x + 15, y + 7, c);
        fill_rect(p, x + 23, y + 15, 2, 6, c); break;
    case T_PICK:
        draw_line(p, x + 9, y + 23, x + 19, y + 13, c); draw_line(p, x + 10, y + 23, x + 20, y + 13, c);
        fill_circle(p, x + 21, y + 11, 3, c); break;
    case T_LINE:
        draw_line(p, x + 8, y + 23, x + 23, y + 8, c); draw_line(p, x + 9, y + 23, x + 24, y + 8, c); break;
    case T_TEXT: draw_text(p, x + 9, y + 8, "A", c, 1); draw_text(p, x + 16, y + 8, "a", c, 1); break;
    case T_RECT: draw_rect(p, x + 7, y + 9, 18, 14, c); draw_rect(p, x + 8, y + 10, 16, 12, c); break;
    case T_RECT_F: fill_rect(p, x + 7, y + 9, 18, 14, c); break;
    case T_OVAL: draw_circle(p, x + 16, y + 16, 8, c); draw_circle(p, x + 16, y + 16, 7, c); break;
    case T_OVAL_F: fill_circle(p, x + 16, y + 16, 8, c); break;
    }
}

static int tool_x(int t) { return 4 + (t % 2) * 36; }
static int tool_y(int t) { return 8 + (t / 2) * 36; }
static int size_y(int k) { return tool_y(T_COUNT) + 26 + k * 24; }

static void draw_tools(void) {
    fill_rect(&pic, 0, 0, LEFT_W, H - BOT_H, BG);
    fill_rect(&pic, LEFT_W - 3, 0, 1, H - BOT_H, DIM);
    for (int t = 0; t < T_COUNT; t++) {
        int x = tool_x(t), y = tool_y(t);
        unsigned c = t == tool ? BG : FG;
        if (t == tool) fill_rect(&pic, x, y, 32, 32, RED);
        else draw_rect(&pic, x, y, 32, 32, DIM);
        icon(t, x, y, c);
    }
    draw_text(&pic, 6, tool_y(T_COUNT) + 4, "SIZE", DIM, 1);
    for (int k = 0; k < 4; k++) {
        int y = size_y(k);
        if (k == size_i) fill_rect(&pic, 4, y, 68, 20, RED);
        else draw_rect(&pic, 4, y, 68, 20, DIM);
        unsigned c = k == size_i ? BG : FG;
        if (tool == T_TEXT) {
            char t[4] = { (char)('1' + k), 'x', 0 };
            draw_text(&pic, 30, y + 2, t, c, 1);
        } else if (tool == T_ERASER) {
            int s = eraser_side[k] > 16 ? 16 : eraser_side[k];
            fill_rect(&pic, 38 - s / 2, y + 10 - s / 2, s, s, c);
        } else {
            int th = 2 * radius[k] + 1;
            if (th > 14) th = 14;
            fill_rect(&pic, 12, y + 10 - th / 2, 52, th, c);
        }
    }
}

/* The buttons along the top. */
enum { B_NEW, B_OPEN, B_SAVE, B_SAVE_AS, B_UNDO, B_REDO, B_SIZE, B_CLEAR, B_COUNT };
static const char *const top_labels[B_COUNT] = { "New", "Open", "Save", "Save as", "Undo", "Redo", "Size", "Clear" };
static int top_x(int b) {
    int x = LEFT_W + 4;
    for (int i = 0; i < b; i++) x += text_width(top_labels[i], 1) + 16 + 6 + (i == B_SAVE_AS || i == B_REDO ? 10 : 0);
    return x;
}
static int top_w(int b) { return text_width(top_labels[b], 1) + 16; }

static void draw_top(void) {
    fill_rect(&pic, LEFT_W - 2, 0, W - LEFT_W + 2, TOP_H, BG);
    for (int b = 0; b < B_COUNT; b++) {
        int off = (b == B_UNDO && !nundo) || (b == B_REDO && !nredo);
        if (top_x(b) + top_w(b) < W) ui_button(&pic, top_x(b), 4, top_w(b), 24, top_labels[b], off ? UI_OFF : UI_NORMAL);
    }
}

/* The colours, the zoom and the status line along the bottom. */
static int swatch_x(int i) { return 62 + (i % 14) * 21; }
static int swatch_y(int i) { return H - BOT_H + 9 + (i / 14) * 21; }
static int zoom_x(void) { int x = swatch_x(13) + 40; return x; }

static void draw_bottom(void) {
    int y = H - BOT_H;
    fill_rect(&pic, 0, y, W, BOT_H, BG);
    fill_rect(&pic, 0, y + 1, W, 1, DIM);
    fill_rect(&pic, 8, y + 9, 40, 40, colour);              /* the colour you draw with */
    draw_rect(&pic, 7, y + 8, 42, 42, FG);
    for (int i = 0; i < 28; i++) {
        int sx = swatch_x(i), sy = swatch_y(i);
        fill_rect(&pic, sx, sy, 18, 18, palette[i]);
        draw_rect(&pic, sx - 1, sy - 1, 20, 20, palette[i] == colour ? RED : DIM);
        if (palette[i] == colour) draw_rect(&pic, sx - 2, sy - 2, 22, 22, RED);
    }
    int zx = zoom_x();
    ui_button(&pic, zx, y + 9, 24, 20, "-", zoom > 1 ? UI_NORMAL : UI_OFF);
    char t[96], *o = put_num(t, zoom * 100);
    put(o, "%");
    draw_text(&pic, zx + 30, y + 11, t, FG, 1);
    ui_button(&pic, zx + 80, y + 9, 24, 20, "+", zoom < 8 ? UI_NORMAL : UI_OFF);
    o = put_num(t, iw); o = put(o, " x "); o = put_num(o, ih);
    draw_text(&pic, zx + 116, y + 11, t, DIM, 1);
    draw_text(&pic, zx, y + 34, status[0] ? status : tool_names[tool], status[0] ? FG : DIM, 1);
}

static void draw_all(void) {
    layout();
    fill_rect(&pic, 0, 0, W, H, BG);
    render(vx, vy, vw, vh);
    draw_scroll_bars();
    draw_tools();
    draw_top();
    draw_bottom();
    window_show(&pic);
}

static void show_bottom(void) { draw_bottom(); window_show_part(&pic, 0, H - BOT_H, W, BOT_H); }
static void show_tools(void)  { draw_tools(); window_show_part(&pic, 0, 0, LEFT_W, H - BOT_H); }
static void show_top(void)    { draw_top(); window_show_part(&pic, LEFT_W - 2, 0, W - LEFT_W + 2, TOP_H); }

static void say(const char *s) { put(status, s); show_bottom(); }

static void set_title(void) {
    char t[160], *o = put(t, "Paint - ");
    o = put(o, path[0] ? base_name(path) : "untitled");
    if (dirty) put(o, " *");
    window_title(t, "Paint");
}
static void changed(void) {
    if (!dirty) { dirty = 1; set_title(); }
    show_top();                                          /* Undo comes alive */
}

/* ---------- Files ---------- */
static long read_whole(const char *p, unsigned char **out) {
    long size = file_size(p);
    if (size < 0) return size;
    if (is_folder(p)) return -10;
    unsigned char *b = malloc(size ? size : 1);
    if (!b) return -100;
    for (long at = 0; at < size; ) {
        long n = size - at > (8L << 20) ? (8L << 20) : size - at;
        long got = file_read(p, at, b + at, n);
        if (got <= 0) { free(b); return got < 0 ? got : -7; }
        at += got;
    }
    *out = b;
    return size;
}

static int open_file(const char *p) {
    unsigned char *f;
    long n = read_whole(p, &f);
    char msg[200], *o;
    if (n < 0) {
        o = put(msg, "Can't open "); o = put(o, p); o = put(o, ":\n"); put(o, n == -100 ? "there isn't enough memory" : error_text(n));
        tell("Open", msg);
        return 0;
    }
    int w, h;
    unsigned *px;
    const char *err = bmp_decode(f, n, &w, &h, &px);
    free(f);
    if (err) {
        o = put(msg, "Can't open "); o = put(o, base_name(p)); o = put(o, ":\n"); put(o, err);
        tell("Open", msg);
        return 0;
    }
    set_picture(w, h, px);
    drop_all(undos, &nundo);
    drop_all(redos, &nredo);
    put(path, p);
    dirty = 0;
    scroll_x = scroll_y = 0;
    zoom = 1;
    set_title();
    status[0] = 0;
    return 1;
}

static int save_to(const char *p) {
    unsigned char *f;
    long n = bmp_encode(img, iw, ih, &f);
    if (n < 0) { tell("Save", "There isn't enough memory to save it."); return 0; }
    long r = 0;
    for (long at = 0; at < n && r >= 0; ) {              /* in pieces of 8 MB */
        long piece = n - at > (8L << 20) ? (8L << 20) : n - at;
        r = at == 0 ? file_write(p, f + at, piece) : file_append(p, f + at, piece);
        at += piece;
    }
    free(f);
    char msg[200], *o;
    if (r < 0) {
        o = put(msg, "Can't save "); o = put(o, p); o = put(o, ":\n"); put(o, error_text(r));
        tell("Save", msg);
        return 0;
    }
    put(path, p);
    dirty = 0;
    set_title();
    o = put(msg, "Saved ");
    o = put(o, base_name(p));
    o = put(o, " (");
    o = put_num(o, (n + 1023) / 1024);
    put(o, " KB)");
    put(status, msg);
    return 1;
}

static int save_as(void) {
    char p[128];
    put(p, path[0] ? path : "/untitled.bmp");
    if (!ask_text("Save as", "Save the picture as (a .bmp file):", p, sizeof p - 5) || !p[0]) return 0;
    const char *b = base_name(p);
    int dot = 0;
    for (const char *q = b; *q; q++) if (*q == '.') dot = 1;
    if (!dot) put(p + str_len(p), ".bmp");
    if (is_folder(p)) { tell("Save as", "That's a folder: add a file name."); return 0; }
    if (file_size(p) >= 0 && !str_eq(p, path)) {
        char msg[200], *o = put(msg, base_name(p));
        put(o, " already exists.\nReplace it?");
        if (ask_choice("Save as", msg, "Replace|Cancel") != 0) return 0;
    }
    return save_to(p);
}

static int save(void) { return path[0] ? save_to(path) : save_as(); }

/* Before the picture goes: 1 = go ahead. */
static int may_discard(void) {
    if (!dirty) return 1;
    char msg[200], *o = put(msg, "Save the changes to ");
    o = put(o, path[0] ? base_name(path) : "this picture");
    put(o, "?");
    int c = ask_choice("Paint", msg, "Save|Don't save|Cancel");
    if (c == 0) return save();
    return c == 1;
}

/* "640 x 400" -> 640, 400 */
static int parse_size(const char *s, int *w, int *h) {
    long a = str_to_num(s);
    while (*s == ' ') s++;
    while (*s >= '0' && *s <= '9') s++;
    while (*s == ' ' || *s == 'x' || *s == 'X' || *s == '*' || *s == ',') s++;
    long b = str_to_num(s);
    if (a < 1 || b < 1 || a > MAX_SIDE || b > MAX_SIDE) return 0;
    *w = (int)a; *h = (int)b;
    return 1;
}

static void blank(int w, int h) {
    unsigned *px = malloc((long)w * h * 4);
    if (!px) { tell("Paint", "There isn't enough memory for a picture that big."); return; }
    for (long i = 0; i < (long)w * h; i++) px[i] = 0xFFFFFF;
    set_picture(w, h, px);
}

static void new_picture(void) {
    if (!may_discard()) return;
    char s[32], *o = put_num(s, iw);
    o = put(o, " x ");
    put_num(o, ih);
    if (!ask_text("New picture", "Width x height, in pixels:", s, sizeof s)) return;
    int w, h;
    if (!parse_size(s, &w, &h)) { tell("New picture", "Give two numbers from 1 to 4096, like 640 x 400."); return; }
    blank(w, h);
    drop_all(undos, &nundo);
    drop_all(redos, &nredo);
    path[0] = 0;
    dirty = 0;
    scroll_x = scroll_y = 0;
    set_title();
    status[0] = 0;
}

static void open_picture(void) {
    if (!may_discard()) return;
    char p[128];
    put(p, path[0] ? path : "/");
    if (ask_text("Open", "Which picture? (a .bmp file)", p, sizeof p) && p[0]) open_file(p);
}

/* Gives the picture a new size: what fits is kept, new parts are white. */
static void resize_picture(void) {
    char s[32], *o = put_num(s, iw);
    o = put(o, " x ");
    put_num(o, ih);
    if (!ask_text("Picture size", "New width x height, in pixels\n(the picture is cut or extended, never stretched):", s, sizeof s)) return;
    int w, h;
    if (!parse_size(s, &w, &h)) { tell("Picture size", "Give two numbers from 1 to 4096, like 800 x 600."); return; }
    if (w == iw && h == ih) return;
    unsigned *px = malloc((long)w * h * 4);
    if (!px) { tell("Picture size", "There isn't enough memory for that size."); return; }
    if (!push_undo()) { free(px); return; }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) px[(long)y * w + x] = (x < iw && y < ih) ? img[(long)y * iw + x] : 0xFFFFFF;
    set_picture(w, h, px);
    dirty = 1;
    set_title();
}

static void undo_redo(int redo) {
    struct snap *from = redo ? redos : undos, *to = redo ? undos : redos;
    int *nf = redo ? &nredo : &nundo, *nt = redo ? &nundo : &nredo;
    if (!*nf) return;
    struct snap now = take();
    if (!now.px) return;
    if (*nt >= MAX_UNDO) { free(to[0].px); for (int i = 1; i < *nt; i++) to[i - 1] = to[i]; (*nt)--; }
    to[(*nt)++] = now;
    struct snap s = from[--*nf];
    free(img);
    iw = s.w; ih = s.h; img = s.px;
    dirty = 1;
    set_title();
}

/* ---------- Mixing a colour ---------- */
static int mixer(unsigned *c) {
    int v[3] = { (int)(*c >> 16) & 255, (int)(*c >> 8) & 255, (int)*c & 255 }, sel = 0, drag = -1;
    for (;;) {
        int w = 400, h = 190, x = (W - w) / 2, y = (H - h) / 2;
        if (x < 0) x = 0;
        if (y < 10) y = 10;
        int tx = x + 40;                                  /* slider tracks: tx .. tx + 255 */
        fill_rect(&pic, x - 2, y - 10, w + 4, h + 12, BG);
        draw_rect(&pic, x, y, w, h, FG);
        draw_rect(&pic, x + 1, y + 1, w - 2, h - 2, FG);
        fill_rect(&pic, x + 10, y - 7, text_width("MIX A COLOUR", 1) + 16, 16, RED);
        draw_text(&pic, x + 18, y - 7, "MIX A COLOUR", BG, 1);
        static const char *const nm[3] = { "R", "G", "B" };
        static const unsigned tint[3] = { 0xFF0000, 0x00FF00, 0x0000FF };
        for (int k = 0; k < 3; k++) {
            int ry = y + 22 + k * 34;
            draw_text(&pic, x + 18, ry, nm[k], k == sel ? RED : FG, 1);
            for (int i = 0; i < 256; i++) {               /* the track shades from black to the colour */
                unsigned t = tint[k], s = 0;
                for (int b = 0; b < 3; b++) {
                    unsigned part = (t >> (8 * b)) & 255;
                    s |= (part * (unsigned)i / 255) << (8 * b);
                }
                fill_rect(&pic, tx + i, ry + 4, 1, 8, s);
            }
            draw_rect(&pic, tx - 1, ry + 3, 258, 10, k == sel ? FG : DIM);
            fill_rect(&pic, tx + v[k] - 2, ry, 5, 18, WHITE);
            char num[8];
            put_num(num, v[k]);
            fill_rect(&pic, tx + 266, ry, 32, 16, BG);
            draw_text(&pic, tx + 266, ry, num, FG, 1);
        }
        unsigned now = (unsigned)(v[0] << 16 | v[1] << 8 | v[2]);
        fill_rect(&pic, x + w - 66, y + 20, 50, 50, now);
        draw_rect(&pic, x + w - 67, y + 19, 52, 52, FG);
        char hex[8] = "#000000";
        for (int i = 0; i < 6; i++) hex[1 + i] = "0123456789ABCDEF"[(now >> (20 - 4 * i)) & 15];
        draw_text(&pic, x + w - 72, y + 76, hex, FG, 1);
        draw_text(&pic, x + 18, y + h - 34, "Tab: next  Left/Right: change", DIM, 1);
        ui_button(&pic, x + w - 172, y + h - 38, 72, 26, "OK", UI_ACTIVE);
        ui_button(&pic, x + w - 92, y + h - 38, 76, 26, "Cancel", UI_NORMAL);
        window_show_part(&pic, x - 2, y - 10, w + 4, h + 12);

        struct event e;
        for (;;) {
            if (!wait_event(&e, 1000)) continue;
            if (e.type == EVENT_RESIZE) { window_resize(&pic, e.x, e.y); draw_all(); break; }
            if (e.type == EVENT_CLOSE || (e.type == EVENT_KEY && e.key == KEY_ESCAPE)) { draw_all(); return 0; }
            if (e.type == EVENT_KEY) {
                if (e.key == '\n' || e.key == '\r') { *c = now; draw_all(); return 1; }
                if (e.key == '\t' || e.key == KEY_DOWN) sel = (sel + 1) % 3;
                else if (e.key == KEY_UP) sel = (sel + 2) % 3;
                else if (e.key == KEY_LEFT) v[sel] = v[sel] > 0 ? v[sel] - 1 : 0;
                else if (e.key == KEY_RIGHT) v[sel] = v[sel] < 255 ? v[sel] + 1 : 255;
                else if (e.key == KEY_PAGE_DOWN) v[sel] = v[sel] > 16 ? v[sel] - 16 : 0;
                else if (e.key == KEY_PAGE_UP) v[sel] = v[sel] < 239 ? v[sel] + 16 : 255;
                else continue;
                break;
            }
            if (e.type == EVENT_MOUSE_DOWN) {
                if (ui_inside(e.x, e.y, x + w - 172, y + h - 38, 72, 26)) { *c = now; draw_all(); return 1; }
                if (ui_inside(e.x, e.y, x + w - 92, y + h - 38, 76, 26)) { draw_all(); return 0; }
                for (int k = 0; k < 3; k++)
                    if (ui_inside(e.x, e.y, tx - 8, y + 18 + k * 34, 272, 26)) { drag = sel = k; break; }
            }
            if (e.type == EVENT_MOUSE_UP) drag = -1;
            if ((e.type == EVENT_MOUSE_DOWN || e.type == EVENT_MOUSE_MOVE) && drag >= 0) {
                int nv = e.x - tx;
                v[drag] = nv < 0 ? 0 : nv > 255 ? 255 : nv;
                break;
            }
        }
    }
}

/* ---------- Typing text into the picture ---------- */
static int typing;                       /* the text tool has a place */
static int text_x, text_y, text_len;
static char text[128];
static int tb_x0, tb_y0, tb_x1, tb_y1 = -1;   /* where the text was drawn last */

static void draw_typed(void) {
    if (tb_y1 >= tb_y0) restore(tb_x0, tb_y0, tb_x1, tb_y1);
    text[text_len] = 0;
    struct picture onto = { iw, ih, img };
    int sc = size_i + 1;
    draw_text(&onto, text_x, text_y, text, colour, sc);
    tb_x0 = text_x; tb_y0 = text_y;
    tb_x1 = text_x + (text_len ? text_width(text, sc) : 1) - 1; tb_y1 = text_y + 16 * sc - 1;
    touch(tb_x0, tb_y0, tb_x1, tb_y1);
    show_changes();
    /* The caret, on screen only. */
    int ox, oy;
    origin(&ox, &oy);
    int cx = ox + (text_x + text_width(text, sc)) * zoom, cy = oy + text_y * zoom, chh = 16 * sc * zoom;
    if (cx >= vx && cx + 2 <= vx + vw) {
        for (int y = cy; y < cy + chh; y++)
            if (y >= vy && y < vy + vh) { pic.pixels[(long)y * W + cx] = RED; pic.pixels[(long)y * W + cx + 1] = RED; }
        window_show_part(&pic, cx, cy, 2, chh);
    }
}

static void end_typing(int keep) {
    if (!typing) return;
    typing = 0;
    if (!keep || text_len == 0) {
        if (tb_y1 >= tb_y0) restore(tb_x0, tb_y0, tb_x1, tb_y1);
        pop_undo();
    } else changed();
    /* Take the caret away. */
    touch(tb_x0, tb_y0, tb_x1 + 2, tb_y1);
    show_changes();
    tb_y1 = tb_y0 - 1;
    say("");
}

/* ---------- Mouse and keys ---------- */
static int stroking, sx0, sy0, lx, ly;           /* a drag that draws */
static int scrolling, sc_from, sc_start;         /* 1 = sideways bar, 2 = up-down bar */
static long last_click_ms;
static int shape_x0, shape_y0, shape_x1, shape_y1 = -1;   /* the shape drawn so far */
static int last_click_swatch = -1;

static void set_tool(int t) {
    end_typing(1);
    if (t == T_PICK && tool != T_PICK) before_pick = tool;
    tool = t;
    status[0] = 0;
    show_tools();
    show_bottom();
}

static void set_zoom(int z) {
    if (z < 1) z = 1;
    if (z > 8) z = 8;
    if (z == zoom) return;
    /* Keep the middle of the view where it was. */
    int cx = (scroll_x + vw / 2) / zoom, cy = (scroll_y + vh / 2) / zoom;
    zoom = z;
    scroll_x = cx * zoom - vw / 2;
    scroll_y = cy * zoom - vh / 2;
    draw_all();
}

static void scroll_by(int dx, int dy) {
    int ox = scroll_x, oy = scroll_y;
    scroll_x += dx; scroll_y += dy;
    layout();
    if (ox == scroll_x && oy == scroll_y) return;
    render(vx, vy, vw, vh);
    draw_scroll_bars();
    window_show_part(&pic, vx, vy, vw + SBW, vh + SBW);
}

static void press_view(int x, int y) {
    int ix, iy;
    to_image(x, y, &ix, &iy);
    int in = ix >= 0 && iy >= 0 && ix < iw && iy < ih;
    if (tool == T_TEXT) {
        end_typing(1);
        if (!in || !push_undo()) return;
        typing = 1; text_x = ix; text_y = iy; text_len = 0;
        tb_y1 = tb_y0 - 1;
        put(status, "Type, then Enter (Esc cancels)");
        show_bottom();
        draw_typed();
        return;
    }
    if (tool == T_PICK) {
        if (!in) return;
        colour = img[(long)iy * iw + ix];
        set_tool(before_pick);
        return;
    }
    if (tool == T_FILL) {
        if (!in || img[(long)iy * iw + ix] == colour || !push_undo()) return;
        flood(ix, iy);
        show_changes();
        changed();
        return;
    }
    if (!push_undo()) return;
    stroking = 1;
    sx0 = lx = ix; sy0 = ly = iy;
    if (tool == T_PENCIL || tool == T_BRUSH || tool == T_ERASER) stamp(ix, iy);
    else if (tool == T_SPRAY) spray(ix, iy);
    else shape_y1 = shape_y0 - 1;
    show_changes();
}

static void drag_view(int x, int y) {
    int ix, iy;
    to_image(x, y, &ix, &iy);
    if (tool == T_PENCIL || tool == T_BRUSH || tool == T_ERASER) line_of(lx, ly, ix, iy, stamp);
    else if (tool == T_SPRAY) spray(ix, iy);
    else {                                               /* line and shapes: drawn afresh each time */
        if (shape_y1 >= shape_y0) restore(shape_x0, shape_y0, shape_x1, shape_y1);
        int keep_x0 = bx0, keep_y0 = by0, keep_x1 = bx1, keep_y1 = by1;
        by1 = by0 - 1;
        if (tool == T_LINE) line_of(sx0, sy0, ix, iy, stamp);
        else shape(tool, sx0, sy0, ix, iy);
        shape_x0 = bx0; shape_y0 = by0; shape_x1 = bx1; shape_y1 = by1;
        if (keep_y1 >= keep_y0) touch(keep_x0, keep_y0, keep_x1, keep_y1);
    }
    lx = ix; ly = iy;
    show_changes();
}

static void release_view(void) {
    if (!stroking) return;
    stroking = 0;
    shape_y1 = shape_y0 - 1;
    changed();
}

static void press_bar(int which, int x, int y) {
    int p, l;
    if (which == 1) {
        thumb(vw, iw * zoom, scroll_x, &p, &l);
        if (x - vx < p || x - vx > p + l) scroll_by(x - vx < p ? -vw : vw, 0);   /* a page at a time */
        scrolling = 1; sc_from = x; sc_start = scroll_x;
    } else {
        thumb(vh, ih * zoom, scroll_y, &p, &l);
        if (y - vy < p || y - vy > p + l) scroll_by(0, y - vy < p ? -vh : vh);
        scrolling = 2; sc_from = y; sc_start = scroll_y;
    }
}

static void drag_bar(int x, int y) {
    if (scrolling == 1 && vw < iw * zoom) {
        int want = sc_start + (x - sc_from) * iw * zoom / vw;
        scroll_by(want - scroll_x, 0);
    } else if (scrolling == 2 && vh < ih * zoom) {
        int want = sc_start + (y - sc_from) * ih * zoom / vh;
        scroll_by(0, want - scroll_y);
    }
}

static void button(int b) {
    end_typing(1);
    switch (b) {
    case B_NEW:     new_picture(); break;
    case B_OPEN:    open_picture(); break;
    case B_SAVE:    save(); break;
    case B_SAVE_AS: save_as(); break;
    case B_UNDO:    undo_redo(0); break;
    case B_REDO:    undo_redo(1); break;
    case B_SIZE:    resize_picture(); break;
    case B_CLEAR:
        if (!push_undo()) break;
        for (long i = 0; i < (long)iw * ih; i++) img[i] = 0xFFFFFF;
        dirty = 1; set_title();
        break;
    }
    draw_all();
}

static void press(int x, int y) {
    if (ui_inside(x, y, vx, vy, vw, vh)) { press_view(x, y); return; }
    end_typing(1);
    if (ui_inside(x, y, vx, vy + vh, vw, SBW)) { press_bar(1, x, y); return; }
    if (ui_inside(x, y, vx + vw, vy, SBW, vh)) { press_bar(2, x, y); return; }
    for (int t = 0; t < T_COUNT; t++)
        if (ui_inside(x, y, tool_x(t), tool_y(t), 32, 32)) { set_tool(t); return; }
    for (int k = 0; k < 4; k++)
        if (ui_inside(x, y, 4, size_y(k), 68, 20)) { size_i = k; show_tools(); return; }
    for (int b = 0; b < B_COUNT; b++)
        if (ui_inside(x, y, top_x(b), 4, top_w(b), 24) && top_x(b) + top_w(b) < W) { button(b); return; }
    int by = H - BOT_H;
    if (ui_inside(x, y, 7, by + 8, 42, 42)) {             /* the big colour: mix it */
        if (mixer(&colour)) show_bottom();
        return;
    }
    for (int i = 0; i < 28; i++) {
        if (!ui_inside(x, y, swatch_x(i) - 1, swatch_y(i) - 1, 20, 20)) continue;
        long now = uptime_ms();
        if (i == last_click_swatch && now - last_click_ms < 450) {   /* double-click: change this colour */
            last_click_swatch = -1;
            if (mixer(&palette[i])) colour = palette[i];
        } else {
            last_click_swatch = i;
            last_click_ms = now;
            colour = palette[i];
        }
        if (tool == T_PICK) tool = before_pick;
        show_bottom();
        show_tools();
        return;
    }
    int zx = zoom_x();
    if (ui_inside(x, y, zx, by + 9, 24, 20)) set_zoom(zoom / 2);
    else if (ui_inside(x, y, zx + 80, by + 9, 24, 20)) set_zoom(zoom * 2);
}

static void key(int k) {
    if (typing) {
        if (k == '\n' || k == '\r') end_typing(1);
        else if (k == KEY_ESCAPE) end_typing(0);
        else if (k == '\b') { if (text_len) { text_len--; draw_typed(); } }
        else if (k >= ' ' && k <= '~' && text_len < (int)sizeof text - 1) { text[text_len++] = (char)k; draw_typed(); }
        return;
    }
    switch (k) {
    case KEY_CTRL('z'): button(B_UNDO); return;
    case KEY_CTRL('y'): button(B_REDO); return;
    case KEY_CTRL('s'): button(B_SAVE); return;
    case KEY_CTRL('o'): button(B_OPEN); return;
    case KEY_CTRL('n'): button(B_NEW); return;
    case '+': case '=': set_zoom(zoom * 2); return;
    case '-': set_zoom(zoom / 2); return;
    case KEY_LEFT:  scroll_by(-40, 0); return;
    case KEY_RIGHT: scroll_by(40, 0); return;
    case KEY_UP:    scroll_by(0, -40); return;
    case KEY_DOWN:  scroll_by(0, 40); return;
    case KEY_PAGE_UP:   scroll_by(0, -vh); return;
    case KEY_PAGE_DOWN: scroll_by(0, vh); return;
    case 'p': set_tool(T_PENCIL); return;
    case 'b': set_tool(T_BRUSH); return;
    case 'e': set_tool(T_ERASER); return;
    case 'a': set_tool(T_SPRAY); return;
    case 'f': set_tool(T_FILL); return;
    case 'k': set_tool(T_PICK); return;
    case 'l': set_tool(T_LINE); return;
    case 't': set_tool(T_TEXT); return;
    case 'r': set_tool(T_RECT); return;
    case 'R': set_tool(T_RECT_F); return;
    case 'o': set_tool(T_OVAL); return;
    case 'O': set_tool(T_OVAL_F); return;
    }
    if (k >= '1' && k <= '4') { size_i = k - '1'; show_tools(); }
}

int main(int argc, char **argv) {
    char arg[128];
    int n = 0;
    for (int i = 1; i < argc; i++) {                     /* the file name (spaces put back) */
        for (const char *s = argv[i]; *s && n < (int)sizeof arg - 2; s++) arg[n++] = *s;
        if (i + 1 < argc) arg[n++] = ' ';
    }
    arg[n] = 0;

    blank(640, 400);
    if (!img) { print("Not enough memory for Paint.\n"); return 1; }
    if (window_open_resizable(LEFT_W + 640 + SBW + 40, TOP_H + 400 + BOT_H + SBW + 40, "Paint", &pic) != 0) {
        print("Paint needs the desktop.\n");
        return 1;
    }
    ui_picture = &pic;
    ui_redraw = draw_all;
    layout();
    if (arg[0]) {
        if (file_size(arg) >= 0) open_file(arg);
        else { put(path, arg); put(status, "A new picture: Save puts it in that file"); }
    }
    set_title();
    draw_all();

    struct event e;
    for (;;) {
        if (!wait_event(&e, stroking && tool == T_SPRAY ? 50 : 1000)) {
            if (stroking && tool == T_SPRAY) { spray(lx, ly); show_changes(); }   /* keeps spraying while held */
            continue;
        }
        switch (e.type) {
        case EVENT_MOUSE_DOWN: press(e.x, e.y); break;
        case EVENT_MOUSE_MOVE:
            if (stroking) drag_view(e.x, e.y);
            else if (scrolling) drag_bar(e.x, e.y);
            break;
        case EVENT_MOUSE_UP:
            if (stroking) { drag_view(e.x, e.y); release_view(); }
            scrolling = 0;
            break;
        case EVENT_WHEEL: {
            if (ih * zoom > vh && !ui_inside(e.x, e.y, vx, vy + vh, vw, SBW)) scroll_by(0, e.key * 40);
            else scroll_by(e.key * 40, 0);
            break;
        }
        case EVENT_KEY: key(e.key); break;
        case EVENT_RESIZE:
            window_resize(&pic, e.x, e.y);
            draw_all();
            if (typing) draw_typed();
            break;
        case EVENT_CLOSE:
            end_typing(1);
            if (may_discard()) return 0;
            draw_all();
            break;
        }
    }
}
