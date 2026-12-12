/* gdi32.c — (Ed9 V6) Crimson's own versions of Windows' drawing functions
   (gdi32.dll, plus user32's FillRect, FrameRect and DrawText). Written
   for Crimson from what the functions are documented to do.

   A device context (HDC) draws into a picture: the window's (user32.c
   shows the changed part on screen), or a bitmap's. Pens draw outlines,
   brushes fill, fonts are Crimson's 8x16 one (bigger fonts are it
   doubled). Windows colours are 0x00BBGGRR (COLORREF): they're turned
   into Crimson's 0xRRGGBB wherever they come in. Pixels of a 32-bit DIB
   are already 0x00RRGGBB, so those are copied as they are. */
#include "win.h"

static long slen(const char *s) { long n = 0; while (s[n]) n++; return n; }
static unsigned rgb(DWORD colorref) { return (colorref & 0xFF) << 16 | (colorref & 0xFF00) | (colorref >> 16 & 0xFF); }
static DWORD colorref(unsigned c) { return (c >> 16 & 0xFF) | (c & 0xFF00) | (c & 0xFF) << 16; }

/* ---------- Pictures ---------- */
int gdi_take_dirty(struct gpic *g, int *x, int *y, int *w, int *h) {
    if (!g->dirty) return 0;
    *x = g->dx0; *y = g->dy0; *w = g->dx1 - g->dx0; *h = g->dy1 - g->dy0;
    g->dirty = 0;
    return *w > 0 && *h > 0;
}
static void touched(struct gpic *g, int x0, int y0, int x1, int y1) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > g->w) x1 = g->w;
    if (y1 > g->h) y1 = g->h;
    if (x0 >= x1 || y0 >= y1) return;
    if (g->root) { x0 += g->rx; x1 += g->rx; y0 += g->ry; y1 += g->ry; g = g->root; }
    if (!g->track) return;
    if (!g->dirty) { g->dx0 = x0; g->dy0 = y0; g->dx1 = x1; g->dy1 = y1; g->dirty = 1; return; }
    if (x0 < g->dx0) g->dx0 = x0;
    if (y0 < g->dy0) g->dy0 = y0;
    if (x1 > g->dx1) g->dx1 = x1;
    if (y1 > g->dy1) g->dy1 = y1;
}
static inline unsigned *at(struct gpic *g, int x, int y) {
    return g->px + (long)(g->bottom_up ? g->h - 1 - y : y) * (g->stride ? g->stride : g->w) + x;
}
static void put(struct gpic *g, int x, int y, unsigned c) {
    if (!g->px || x < 0 || y < 0 || x >= g->w || y >= g->h) return;
    *at(g, x, y) = c;
    touched(g, x, y, x + 1, y + 1);
}
static void box(struct gpic *g, int x0, int y0, int x1, int y1, unsigned c) {   /* [x0,x1) x [y0,y1) */
    if (!g->px) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > g->w) x1 = g->w;
    if (y1 > g->h) y1 = g->h;
    for (int y = y0; y < y1; y++) { unsigned *p = at(g, x0, y); for (int x = x0; x < x1; x++) *p++ = c; }
    touched(g, x0, y0, x1, y1);
}

/* ---------- Objects: pens, brushes, fonts, bitmaps ---------- */
#define OBJ_PEN 1
#define OBJ_BRUSH 2
#define OBJ_DC 3
#define OBJ_FONT 6
#define OBJ_BITMAP 7
struct gobj {
    int kind, stock;
    unsigned color;                       /* pens and brushes (0xRRGGBB) */
    int none;                             /* a null pen or brush: draws nothing */
    int width;                            /* pens */
    int scale;                            /* fonts: 1 = 8x16 */
    struct gpic pic;                      /* bitmaps */
    int bpp;
};
#define MAX_OBJ 512
#define OBJ_BASE 0x30000
static struct gobj objs[MAX_OBJ];

static HANDLE obj_handle(int i) { return (HANDLE)(u64)(OBJ_BASE + 4 * i); }
static struct gobj *obj_of(HANDLE h) {
    u64 v = (u64)h;
    if (v < OBJ_BASE || (v - OBJ_BASE) % 4 || (v - OBJ_BASE) / 4 >= MAX_OBJ) return 0;
    struct gobj *o = &objs[(v - OBJ_BASE) / 4];
    return o->kind ? o : 0;
}
static HANDLE new_obj(int kind, struct gobj **out) {
    for (int i = 20; i < MAX_OBJ; i++)                  /* (0-19: the stock objects) */
        if (!objs[i].kind) {
            struct gobj *o = &objs[i];
            BYTE *b = (BYTE *)o;
            for (unsigned k = 0; k < sizeof *o; k++) b[k] = 0;
            o->kind = kind;
            *out = o;
            return obj_handle(i);
        }
    k32_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return 0;
}

/* The system's colours (GetSysColor), Windows 10's. */
static const unsigned sys_colors[31] = {
    0xC8C8C8, 0x000000, 0x99B4D1, 0xBFCDDB, 0xF0F0F0, 0xFFFFFF, 0x646464, 0x000000, 0x000000, 0x000000,
    0xB4B4B4, 0xF4F7FC, 0xABABAB, 0x0078D7, 0xFFFFFF, 0xF0F0F0, 0xA0A0A0, 0x6D6D6D, 0x000000, 0x000000,
    0xFFFFFF, 0x696969, 0xE3E3E3, 0x000000, 0xFFFFE1, 0x000000, 0x0066CC, 0xB9D1EA, 0xD7E4F2, 0x0078D7, 0xF0F0F0,
};
static void stock_init(void) {
    static int done;
    if (done) return;
    done = 1;
    static const unsigned brush[6] = { 0xFFFFFF, 0xC0C0C0, 0x808080, 0x404040, 0x000000, 0 };
    for (int i = 0; i <= 5; i++) { objs[i].kind = OBJ_BRUSH; objs[i].stock = 1; objs[i].color = brush[i]; objs[i].none = i == 5; }
    objs[6].kind = OBJ_PEN; objs[6].color = 0xFFFFFF; objs[6].width = 1;
    objs[7].kind = OBJ_PEN; objs[7].color = 0x000000; objs[7].width = 1;
    objs[8].kind = OBJ_PEN; objs[8].none = 1;
    for (int i = 10; i <= 17; i++) if (i != 15) { objs[i].kind = OBJ_FONT; objs[i].scale = 1; }
    objs[15].kind = OBJ_BRUSH;                           /* (DEFAULT_PALETTE: nothing to do) */
    objs[18].kind = OBJ_BRUSH; objs[18].color = 0xFFFFFF;    /* DC_BRUSH */
    objs[19].kind = OBJ_PEN; objs[19].color = 0x000000; objs[19].width = 1;   /* DC_PEN */
    objs[9].kind = OBJ_BITMAP;                           /* the 1x1 bitmap a new memory DC starts with */
    static unsigned one;
    objs[9].pic.w = objs[9].pic.h = 1; objs[9].pic.px = &one; objs[9].bpp = 32;
    for (int i = 0; i < 20; i++) objs[i].stock = 1;
}

/* A brush handle: one of ours, or a system colour (COLOR_x + 1, as
   window classes use). 0 = no brush. */
int gdi_brush_color(HANDLE h, unsigned *c) {
    stock_init();
    u64 v = (u64)h;
    if (v >= 1 && v <= 31) { *c = sys_colors[v - 1]; return 1; }
    struct gobj *o = obj_of(h);
    if (!o || o->kind != OBJ_BRUSH || o->none) return 0;
    *c = o->color;
    return 1;
}

static WINAPI HANDLE GetStockObject(int i) {
    stock_init();
    if (i < 0 || i > 19 || i == 9) return 0;
    return obj_handle(i);
}
static WINAPI HANDLE CreateSolidBrush(DWORD color) {
    stock_init();
    struct gobj *o;
    HANDLE h = new_obj(OBJ_BRUSH, &o);
    if (h) o->color = rgb(color);
    return h;
}
static WINAPI HANDLE CreateHatchBrush(int style, DWORD color) { (void)style; return CreateSolidBrush(color); }   /* (solid, here) */
struct logbrush { unsigned style; DWORD color; u64 hatch; };
static WINAPI HANDLE CreateBrushIndirect(const struct logbrush *lb) {
    if (!lb) return 0;
    if (lb->style == 1) return GetStockObject(5);         /* BS_NULL */
    return CreateSolidBrush(lb->color);
}
static WINAPI HANDLE GetSysColorBrush(int i) {
    stock_init();
    if (i < 0 || i > 30) return 0;
    static HANDLE made[31];
    if (!made[i]) { made[i] = CreateSolidBrush(colorref(sys_colors[i])); if (made[i]) obj_of(made[i])->stock = 1; }
    return made[i];
}
static WINAPI DWORD GetSysColor(int i) { return i >= 0 && i <= 30 ? colorref(sys_colors[i]) : 0; }
static WINAPI HANDLE CreatePen(int style, int width, DWORD color) {
    stock_init();
    struct gobj *o;
    HANDLE h = new_obj(OBJ_PEN, &o);
    if (!h) return 0;
    o->color = rgb(color);
    o->width = width < 1 ? 1 : width;
    o->none = (style & 0xF) == 5;                        /* PS_NULL */
    return h;
}
/* Fonts: Crimson has one, 8x16. A font asked for 28 pixels tall or more
   is it doubled (and 44 or more, tripled). */
static HANDLE make_font(int height) {
    stock_init();
    struct gobj *o;
    HANDLE h = new_obj(OBJ_FONT, &o);
    if (!h) return 0;
    int hh = height < 0 ? -height : height;
    o->scale = hh >= 44 ? 3 : hh >= 28 ? 2 : 1;
    return h;
}
static WINAPI HANDLE CreateFontA(int height, int w, int esc, int orient, int weight, DWORD italic, DWORD underline,
                                 DWORD strike, DWORD charset, DWORD outp, DWORD clip, DWORD quality, DWORD pitch, const char *face) {
    (void)w; (void)esc; (void)orient; (void)weight; (void)italic; (void)underline; (void)strike; (void)charset;
    (void)outp; (void)clip; (void)quality; (void)pitch; (void)face;
    return make_font(height);
}
static WINAPI HANDLE CreateFontW(int height, int w, int esc, int orient, int weight, DWORD italic, DWORD underline,
                                 DWORD strike, DWORD charset, DWORD outp, DWORD clip, DWORD quality, DWORD pitch, const WORD *face) {
    (void)w; (void)esc; (void)orient; (void)weight; (void)italic; (void)underline; (void)strike; (void)charset;
    (void)outp; (void)clip; (void)quality; (void)pitch; (void)face;
    return make_font(height);
}
static WINAPI HANDLE CreateFontIndirectA(const LONG *lf) { return lf ? make_font(lf[0]) : 0; }   /* (lfHeight comes first) */
static WINAPI HANDLE CreateFontIndirectW(const LONG *lf) { return lf ? make_font(lf[0]) : 0; }

/* ---------- Device contexts ---------- */
struct gdc {
    int used, window;
    struct gpic *wpic;                    /* (Ed9 V10) a window DC's picture (or view) */
    HANDLE pen, brush, font, bitmap;
    unsigned text, bk;
    int bkmode, align, x, y, ox, oy;
};
#define MAX_DC 128
#define DC_BASE 0x40000
static struct gdc dcs[MAX_DC];

static struct gdc *dc_of(HANDLE h) {
    u64 v = (u64)h;
    if (v < DC_BASE || (v - DC_BASE) % 4 || (v - DC_BASE) / 4 >= MAX_DC) return 0;
    struct gdc *d = &dcs[(v - DC_BASE) / 4];
    return d->used ? d : 0;
}
static HANDLE new_dc(int window) {
    stock_init();
    for (int i = 0; i < MAX_DC; i++)
        if (!dcs[i].used) {
            struct gdc *d = &dcs[i];
            BYTE *b = (BYTE *)d;
            for (unsigned k = 0; k < sizeof *d; k++) b[k] = 0;
            d->used = 1; d->window = window;
            d->pen = obj_handle(7); d->brush = obj_handle(0); d->font = obj_handle(13);
            d->bitmap = window ? 0 : obj_handle(9);
            d->text = 0x000000; d->bk = 0xFFFFFF; d->bkmode = 2;   /* OPAQUE */
            return (HANDLE)(u64)(DC_BASE + 4 * i);
        }
    return 0;
}
/* (Ed9 V10) A window's (or a control's) DC: one per GetDC or BeginPaint,
   given back by ReleaseDC or EndPaint. */
HANDLE gdi_dc_for(struct gpic *view) {
    HANDLE h = new_dc(1);
    struct gdc *d = dc_of(h);
    if (d) d->wpic = view;
    return h;
}
void gdi_dc_free(HANDLE h) {
    struct gdc *d = dc_of(h);
    if (d && d->window) d->used = 0;
}

static struct gpic *target(struct gdc *d) {
    if (d->window) return d->wpic;
    struct gobj *b = obj_of(d->bitmap);
    return b ? &b->pic : 0;
}

static WINAPI HANDLE SelectObject(HANDLE hdc, HANDLE h) {
    struct gdc *d = dc_of(hdc);
    struct gobj *o = obj_of(h);
    if (!d || !o) return 0;
    HANDLE old = 0;
    switch (o->kind) {
        case OBJ_PEN:    old = d->pen; d->pen = h; break;
        case OBJ_BRUSH:  old = d->brush; d->brush = h; break;
        case OBJ_FONT:   old = d->font; d->font = h; break;
        case OBJ_BITMAP: if (d->window) return 0; old = d->bitmap; d->bitmap = h; break;
    }
    return old;
}
static WINAPI BOOL DeleteObject(HANDLE h) {
    struct gobj *o = obj_of(h);
    if (!o) return 0;
    if (o->stock) return 1;
    if (o->kind == OBJ_BITMAP && o->pic.px) free(o->pic.px);
    o->kind = 0;
    return 1;
}
static WINAPI HANDLE GetCurrentObject(HANDLE hdc, unsigned type) {
    struct gdc *d = dc_of(hdc);
    if (!d) return 0;
    return type == OBJ_PEN ? d->pen : type == OBJ_BRUSH ? d->brush : type == OBJ_FONT ? d->font : type == OBJ_BITMAP ? d->bitmap : 0;
}
static WINAPI HANDLE CreateCompatibleDC(HANDLE hdc) { (void)hdc; return new_dc(0); }
static WINAPI BOOL DeleteDC(HANDLE hdc) {
    struct gdc *d = dc_of(hdc);
    if (!d || d->window) return d != 0;
    d->used = 0;
    return 1;
}
static WINAPI DWORD SetTextColor(HANDLE hdc, DWORD c) { struct gdc *d = dc_of(hdc); if (!d) return 0xFFFFFFFF; DWORD o = colorref(d->text); d->text = rgb(c); return o; }
static WINAPI DWORD GetTextColor(HANDLE hdc) { struct gdc *d = dc_of(hdc); return d ? colorref(d->text) : 0; }
static WINAPI DWORD SetBkColor(HANDLE hdc, DWORD c) { struct gdc *d = dc_of(hdc); if (!d) return 0xFFFFFFFF; DWORD o = colorref(d->bk); d->bk = rgb(c); return o; }
static WINAPI DWORD GetBkColor(HANDLE hdc) { struct gdc *d = dc_of(hdc); return d ? colorref(d->bk) : 0; }
static WINAPI int SetBkMode(HANDLE hdc, int m) { struct gdc *d = dc_of(hdc); if (!d) return 0; int o = d->bkmode; d->bkmode = m; return o; }
static WINAPI int GetBkMode(HANDLE hdc) { struct gdc *d = dc_of(hdc); return d ? d->bkmode : 0; }
static WINAPI unsigned SetTextAlign(HANDLE hdc, unsigned a) { struct gdc *d = dc_of(hdc); if (!d) return 0xFFFFFFFF; unsigned o = (unsigned)d->align; d->align = (int)a; return o; }
static WINAPI DWORD SetDCBrushColor(HANDLE hdc, DWORD c) { (void)hdc; DWORD o = colorref(objs[18].color); objs[18].color = rgb(c); return o; }
static WINAPI DWORD SetDCPenColor(HANDLE hdc, DWORD c) { (void)hdc; DWORD o = colorref(objs[19].color); objs[19].color = rgb(c); return o; }
static WINAPI BOOL SetViewportOrgEx(HANDLE hdc, int x, int y, LONG *old) {
    struct gdc *d = dc_of(hdc);
    if (!d) return 0;
    if (old) { old[0] = d->ox; old[1] = d->oy; }
    d->ox = x; d->oy = y;
    return 1;
}
static WINAPI int GetDeviceCaps(HANDLE hdc, int i) {
    (void)hdc;
    switch (i) {
        case 8: return 1280;   case 10: return 720;     /* HORZRES, VERTRES */
        case 12: return 32;    case 14: return 1;       /* BITSPIXEL, PLANES */
        case 88: case 90: return 96;                    /* LOGPIXELSX, Y */
        case 24: return -1;                             /* NUMCOLORS */
        case 116: return 60;                            /* VREFRESH */
    }
    return 0;
}

/* ---------- Drawing ---------- */
static void line(struct gpic *g, int x0, int y0, int x1, int y1, unsigned c, int w) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = -(y1 > y0 ? y1 - y0 : y0 - y1);
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;
    for (;;) {
        if (x0 == x1 && y0 == y1) break;              /* (Windows leaves out the last point) */
        if (w <= 1) put(g, x0, y0, c);
        else box(g, x0 - w / 2, y0 - w / 2, x0 - w / 2 + w, y0 - w / 2 + w, c);
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}
static int isqrt(long v) { long r = 0; while ((r + 1) * (r + 1) <= v) r++; return (int)r; }

static WINAPI BOOL MoveToEx(HANDLE hdc, int x, int y, LONG *old) {
    struct gdc *d = dc_of(hdc);
    if (!d) return 0;
    if (old) { old[0] = d->x; old[1] = d->y; }
    d->x = x; d->y = y;
    return 1;
}
static WINAPI BOOL LineTo(HANDLE hdc, int x, int y) {
    struct gdc *d = dc_of(hdc);
    struct gpic *g = d ? target(d) : 0;
    if (!g) return 0;
    struct gobj *p = obj_of(d->pen);
    if (p && !p->none) line(g, d->x + d->ox, d->y + d->oy, x + d->ox, y + d->oy, p->color, p->width);
    d->x = x; d->y = y;
    return 1;
}
static WINAPI BOOL Polyline(HANDLE hdc, const LONG *pt, int n) {
    struct gdc *d = dc_of(hdc);
    if (!d || !pt || n < 2) return 0;
    int sx = d->x, sy = d->y;
    MoveToEx(hdc, pt[0], pt[1], 0);
    for (int i = 1; i < n; i++) LineTo(hdc, pt[2 * i], pt[2 * i + 1]);
    d->x = sx; d->y = sy;
    return 1;
}
static WINAPI BOOL SetPixelV(HANDLE hdc, int x, int y, DWORD c) {
    struct gdc *d = dc_of(hdc);
    struct gpic *g = d ? target(d) : 0;
    if (!g) return 0;
    put(g, x + d->ox, y + d->oy, rgb(c));
    return 1;
}
static WINAPI DWORD SetPixel(HANDLE hdc, int x, int y, DWORD c) { return SetPixelV(hdc, x, y, c) ? c : 0xFFFFFFFF; }
static WINAPI DWORD GetPixel(HANDLE hdc, int x, int y) {
    struct gdc *d = dc_of(hdc);
    struct gpic *g = d ? target(d) : 0;
    x += d ? d->ox : 0; y += d ? d->oy : 0;
    if (!g || !g->px || x < 0 || y < 0 || x >= g->w || y >= g->h) return 0xFFFFFFFF;
    return colorref(*at(g, x, y));
}

/* A rectangle, filled with the brush and outlined with the pen. */
static WINAPI BOOL Rectangle(HANDLE hdc, int l, int t, int r, int b) {
    struct gdc *d = dc_of(hdc);
    struct gpic *g = d ? target(d) : 0;
    if (!g) return 0;
    l += d->ox; r += d->ox; t += d->oy; b += d->oy;
    struct gobj *br = obj_of(d->brush), *pn = obj_of(d->pen);
    int pw = pn && !pn->none ? pn->width : 0;
    if (br && !br->none) box(g, l + pw, t + pw, r - pw, b - pw, br->color);
    if (pw) {
        box(g, l, t, r, t + pw, pn->color); box(g, l, b - pw, r, b, pn->color);
        box(g, l, t, l + pw, b, pn->color); box(g, r - pw, t, r, b, pn->color);
    }
    return 1;
}
static WINAPI BOOL RoundRect(HANDLE hdc, int l, int t, int r, int b, int w, int h) { (void)w; (void)h; return Rectangle(hdc, l, t, r, b); }
static WINAPI BOOL Ellipse(HANDLE hdc, int l, int t, int r, int b) {
    struct gdc *d = dc_of(hdc);
    struct gpic *g = d ? target(d) : 0;
    if (!g) return 0;
    l += d->ox; r += d->ox; t += d->oy; b += d->oy;
    struct gobj *br = obj_of(d->brush), *pn = obj_of(d->pen);
    int pw = pn && !pn->none ? pn->width : 0;
    long a2 = (long)(r - l) * (r - l), b2 = (long)(b - t) * (b - t);   /* (doubled radii, squared) */
    if (a2 <= 0 || b2 <= 0) return 1;
    for (int y = t; y < b; y++) {
        long dy = 2 * (long)(y - t) + 1 - (b - t);   /* doubled offset from the centre */
        long span2 = a2 - a2 * dy * dy / b2;          /* (doubled half-width)^2 */
        if (span2 < 0) continue;
        int half = isqrt(span2);                       /* doubled half-width */
        int x0 = (l + r - half) / 2, x1 = (l + r + half + 1) / 2;
        if (br && !br->none) box(g, x0, y, x1, y + 1, br->color);
        if (pw) {
            /* The outline: the ends of this row, and enough to join the row above. */
            long dyp = dy - 2, sp = a2 - a2 * dyp * dyp / b2;
            int hp = sp > 0 ? isqrt(sp) : 0;
            int px0 = (l + r - hp) / 2, px1 = (l + r + hp + 1) / 2;
            if (y == t || y == b - 1) box(g, x0, y, x1, y + 1, pn->color);
            else {
                int a = x0 < px0 ? x0 : px0, e = x0 < px0 ? px0 : x0;
                box(g, a, y, (e > a ? e : a + 1) + pw - 1, y + 1, pn->color);
                a = x1 < px1 ? x1 : px1; e = x1 < px1 ? px1 : x1;
                box(g, (a < e ? a : e - 1) - pw + 1, y, e, y + 1, pn->color);
            }
        }
    }
    return 1;
}
/* Polygons: filled row by row (alternate filling), then outlined. */
static WINAPI BOOL Polygon(HANDLE hdc, const LONG *pt, int n) {
    struct gdc *d = dc_of(hdc);
    struct gpic *g = d ? target(d) : 0;
    if (!g || !pt || n < 2) return 0;
    struct gobj *br = obj_of(d->brush), *pn = obj_of(d->pen);
    if (br && !br->none && n >= 3) {
        int ymin = pt[1], ymax = pt[1];
        for (int i = 1; i < n; i++) { if (pt[2 * i + 1] < ymin) ymin = pt[2 * i + 1]; if (pt[2 * i + 1] > ymax) ymax = pt[2 * i + 1]; }
        int xs[64];
        for (int y = ymin; y < ymax; y++) {
            int k = 0;
            for (int i = 0; i < n && k < 64; i++) {
                int x0 = pt[2 * i], y0 = pt[2 * i + 1], x1 = pt[2 * ((i + 1) % n)], y1 = pt[2 * ((i + 1) % n) + 1];
                if ((y0 <= y && y1 > y) || (y1 <= y && y0 > y))
                    xs[k++] = x0 + (int)((long)(y - y0) * (x1 - x0) / (y1 - y0));
            }
            for (int i = 1; i < k; i++) for (int j = i; j > 0 && xs[j - 1] > xs[j]; j--) { int s = xs[j]; xs[j] = xs[j - 1]; xs[j - 1] = s; }
            for (int i = 0; i + 1 < k; i += 2) box(g, xs[i] + d->ox, y + d->oy, xs[i + 1] + d->ox, y + d->oy + 1, br->color);
        }
    }
    if (pn && !pn->none)
        for (int i = 0; i < n; i++)
            line(g, pt[2 * i] + d->ox, pt[2 * i + 1] + d->oy, pt[2 * ((i + 1) % n)] + d->ox, pt[2 * ((i + 1) % n) + 1] + d->oy, pn->color, pn->width);
    return 1;
}

/* ---------- Text ---------- */
static int font_scale(struct gdc *d) { struct gobj *f = obj_of(d->font); return f && f->kind == OBJ_FONT && f->scale ? f->scale : 1; }

/* Draws n characters (the screen's characters: code page 437) at x, y. */
static void text_at(struct gdc *d, struct gpic *g, int x, int y, const BYTE *s, int n) {
    int sc = font_scale(d);
    const unsigned char *font = font_8x16();
    if (d->bkmode == 2) box(g, x, y, x + n * 8 * sc, y + 16 * sc, d->bk);
    for (int i = 0; i < n; i++)
        for (int r = 0; r < 16; r++) {
            BYTE bits = font[s[i] * 16 + r];
            for (int c = 0; c < 8; c++)
                if (bits & (0x80 >> c)) {
                    if (sc == 1) put(g, x + i * 8 + c, y + r, d->text);
                    else box(g, x + (i * 8 + c) * sc, y + r * sc, x + (i * 8 + c + 1) * sc, y + (r + 1) * sc, d->text);
                }
        }
}
/* UTF-8 (narrow Windows text, as winrun takes it) -> the screen's characters. */
static int to_screen(const char *s, int n, BYTE *out, int room) {
    DWORD st = 0;
    int k = 0;
    for (int i = 0; i < n && k < room; i++) {
        DWORD u = win_utf8_feed(&st, (BYTE)s[i]);
        if (u != 0xFFFFFFFF) out[k++] = win_screen_char(u);
    }
    return k;
}
static int wide_to_screen(const WORD *s, int n, BYTE *out, int room) {
    int k = 0;
    for (int i = 0; i < n && k < room; i++) out[k++] = win_screen_char(s[i]);
    return k;
}
static void text_out(struct gdc *d, int x, int y, const BYTE *s, int n) {
    struct gpic *g = target(d);
    if (!g) return;
    int sc = font_scale(d), w = n * 8 * sc;
    if (d->align & 1) { x = d->x; y = d->y; }       /* TA_UPDATECP */
    int h = d->align & 6;
    if (h == 6) x -= w / 2; else if (h == 2) x -= w;    /* TA_CENTER, TA_RIGHT */
    if ((d->align & 24) == 24) y -= 12 * sc;            /* TA_BASELINE */
    else if (d->align & 8) y -= 16 * sc;                /* TA_BOTTOM */
    text_at(d, g, x + d->ox, y + d->oy, s, n);
    if (d->align & 1) d->x = (h == 2) ? d->x - w : d->x + w;
}
/* (Ed9 V10) For controls (controls.c, dialog.c): UTF-8 text in a colour,
   on whatever is behind it; and a 1-pixel frame. */
int gdi_text(HANDLE hdc, int x, int y, const char *s, int n, unsigned rgb_colour) {
    struct gdc *d = dc_of(hdc);
    struct gpic *g = d ? target(d) : 0;
    if (!g || !s) return 0;
    BYTE buf[1024];
    int k = to_screen(s, n < 0 ? (int)slen(s) : n, buf, sizeof buf);
    unsigned t = d->text; int bm = d->bkmode;
    d->text = rgb_colour; d->bkmode = 1;
    text_at(d, g, x + d->ox, y + d->oy, buf, k);
    d->text = t; d->bkmode = bm;
    return k;
}
void gdi_frame(HANDLE hdc, int l, int t, int r, int b, unsigned rgb_colour) {
    struct gdc *d = dc_of(hdc);
    struct gpic *g = d ? target(d) : 0;
    if (!g || r <= l || b <= t) return;
    l += d->ox; r += d->ox; t += d->oy; b += d->oy;
    box(g, l, t, r, t + 1, rgb_colour); box(g, l, b - 1, r, b, rgb_colour);
    box(g, l, t, l + 1, b, rgb_colour); box(g, r - 1, t, r, b, rgb_colour);
}

static WINAPI BOOL TextOutA(HANDLE hdc, int x, int y, const char *s, int n) {
    struct gdc *d = dc_of(hdc);
    if (!d || !s || n < 0) return 0;
    BYTE buf[1024];
    int k = to_screen(s, n, buf, sizeof buf);
    text_out(d, x, y, buf, k);
    return 1;
}
static WINAPI BOOL TextOutW(HANDLE hdc, int x, int y, const WORD *s, int n) {
    struct gdc *d = dc_of(hdc);
    if (!d || !s || n < 0) return 0;
    BYTE buf[1024];
    int k = wide_to_screen(s, n, buf, sizeof buf);
    text_out(d, x, y, buf, k);
    return 1;
}
#define ETO_OPAQUE 2
static WINAPI BOOL ExtTextOutA(HANDLE hdc, int x, int y, unsigned opt, const LONG *rc, const char *s, unsigned n, const int *dx) {
    (void)dx;
    struct gdc *d = dc_of(hdc);
    struct gpic *g = d ? target(d) : 0;
    if (!g) return 0;
    if ((opt & ETO_OPAQUE) && rc) box(g, rc[0] + d->ox, rc[1] + d->oy, rc[2] + d->ox, rc[3] + d->oy, d->bk);
    return s ? TextOutA(hdc, x, y, s, (int)n) : 1;
}
static WINAPI BOOL ExtTextOutW(HANDLE hdc, int x, int y, unsigned opt, const LONG *rc, const WORD *s, unsigned n, const int *dx) {
    (void)dx;
    struct gdc *d = dc_of(hdc);
    struct gpic *g = d ? target(d) : 0;
    if (!g) return 0;
    if ((opt & ETO_OPAQUE) && rc) box(g, rc[0] + d->ox, rc[1] + d->oy, rc[2] + d->ox, rc[3] + d->oy, d->bk);
    return s ? TextOutW(hdc, x, y, s, (int)n) : 1;
}
static WINAPI BOOL GetTextExtentPoint32A(HANDLE hdc, const char *s, int n, LONG *size) {
    struct gdc *d = dc_of(hdc);
    if (!d || !size || n < 0) return 0;
    BYTE buf[1024];
    int k = s ? to_screen(s, n, buf, sizeof buf) : 0;
    size[0] = k * 8 * font_scale(d); size[1] = 16 * font_scale(d);
    return 1;
}
static WINAPI BOOL GetTextExtentPoint32W(HANDLE hdc, const WORD *s, int n, LONG *size) {
    struct gdc *d = dc_of(hdc);
    if (!d || !size || n < 0) return 0;
    (void)s;
    size[0] = n * 8 * font_scale(d); size[1] = 16 * font_scale(d);
    return 1;
}
static void metrics(struct gdc *d, LONG *tm) {
    int sc = d ? font_scale(d) : 1;
    tm[0] = 16 * sc; tm[1] = 12 * sc; tm[2] = 4 * sc; tm[3] = 0; tm[4] = 0;
    tm[5] = 8 * sc; tm[6] = 8 * sc; tm[7] = 400; tm[8] = 0; tm[9] = 96; tm[10] = 96;
}
static WINAPI BOOL GetTextMetricsA(HANDLE hdc, BYTE *tm) {
    struct gdc *d = dc_of(hdc);
    if (!tm) return 0;
    for (int i = 0; i < 56; i++) tm[i] = 0;
    metrics(d, (LONG *)tm);
    tm[44] = 32; tm[45] = 255; tm[46] = '?'; tm[47] = ' '; tm[51] = 0x31;   /* fixed pitch, modern */
    return 1;
}
static WINAPI BOOL GetTextMetricsW(HANDLE hdc, BYTE *tm) {
    struct gdc *d = dc_of(hdc);
    if (!tm) return 0;
    for (int i = 0; i < 60; i++) tm[i] = 0;
    metrics(d, (LONG *)tm);
    *(WORD *)(tm + 44) = 32; *(WORD *)(tm + 46) = 0xFFFF; *(WORD *)(tm + 48) = '?'; *(WORD *)(tm + 50) = ' ';
    tm[55] = 0x31;
    return 1;
}

/* ---------- user32's brush and text helpers ---------- */
/* For user32's background: fills rc on dc with a colour. */
int gdi_fill(HANDLE hdc, const LONG *rc, unsigned c) {
    struct gdc *d = dc_of(hdc);
    struct gpic *g = d ? target(d) : 0;
    if (!g || !rc) return 0;
    box(g, rc[0] + d->ox, rc[1] + d->oy, rc[2] + d->ox, rc[3] + d->oy, c);
    return 1;
}
static WINAPI int FillRect(HANDLE hdc, const LONG *rc, HANDLE brush) {
    struct gdc *d = dc_of(hdc);
    struct gpic *g = d ? target(d) : 0;
    unsigned c;
    if (!g || !rc || !gdi_brush_color(brush, &c)) return 0;
    box(g, rc[0] + d->ox, rc[1] + d->oy, rc[2] + d->ox, rc[3] + d->oy, c);
    return 1;
}
static WINAPI int FrameRect(HANDLE hdc, const LONG *rc, HANDLE brush) {
    struct gdc *d = dc_of(hdc);
    struct gpic *g = d ? target(d) : 0;
    unsigned c;
    if (!g || !rc || !gdi_brush_color(brush, &c)) return 0;
    int l = rc[0] + d->ox, t = rc[1] + d->oy, r = rc[2] + d->ox, b = rc[3] + d->oy;
    box(g, l, t, r, t + 1, c); box(g, l, b - 1, r, b, c); box(g, l, t, l + 1, b, c); box(g, r - 1, t, r, b, c);
    return 1;
}
#define DT_CENTER 0x1
#define DT_RIGHT 0x2
#define DT_VCENTER 0x4
#define DT_BOTTOM 0x8
#define DT_WORDBREAK 0x10
#define DT_SINGLELINE 0x20
#define DT_CALCRECT 0x400
/* DrawText: lines split at line breaks (and, with DT_WORDBREAK, at
   spaces to fit), each aligned in the rectangle. Returns the height. */
static int dt_draw(HANDLE hdc, const BYTE *s, int n, LONG *rc, unsigned fmt) {
    struct gdc *d = dc_of(hdc);
    if (!d || !rc) return 0;
    int sc = font_scale(d), cw = 8 * sc, lh = 16 * sc;
    int width = rc[2] - rc[0], per = width / cw;
    if (per < 1) per = 1;
    int starts[64], lens[64], nl = 0, widest = 0;
    for (int i = 0; i < n && nl < 64; ) {
        int j = i, last_space = -1;
        while (j < n && s[j] != '\n' && !(s[j] == '\r' && !(fmt & DT_SINGLELINE))) {
            if (s[j] == ' ') last_space = j;
            if ((fmt & DT_WORDBREAK) && !(fmt & DT_SINGLELINE) && j - i >= per) { if (last_space > i) j = last_space; break; }
            j++;
        }
        if (fmt & DT_SINGLELINE) { j = n; }
        int len = j - i;
        starts[nl] = i; lens[nl] = len; nl++;
        if (len * cw > widest) widest = len * cw;
        i = j;
        if (i < n && s[i] == '\r') i++;
        if (i < n && (s[i] == '\n' || s[i] == ' ')) i++;
        if (fmt & DT_SINGLELINE) break;
    }
    int total = nl * lh;
    if (fmt & DT_CALCRECT) { rc[2] = rc[0] + widest; rc[3] = rc[1] + total; return total; }
    int y = rc[1];
    if ((fmt & DT_SINGLELINE) && (fmt & DT_VCENTER)) y = rc[1] + (rc[3] - rc[1] - total) / 2;
    else if ((fmt & DT_SINGLELINE) && (fmt & DT_BOTTOM)) y = rc[3] - total;
    struct gpic *g = target(d);
    if (!g) return 0;
    for (int k = 0; k < nl; k++) {
        int w = lens[k] * cw, x = rc[0];
        if (fmt & DT_CENTER) x = rc[0] + (width - w) / 2;
        else if (fmt & DT_RIGHT) x = rc[2] - w;
        text_at(d, g, x + d->ox, y + d->oy, s + starts[k], lens[k]);
        y += lh;
    }
    return total;
}
static WINAPI int DrawTextA(HANDLE hdc, const char *s, int n, LONG *rc, unsigned fmt) {
    if (!s) return 0;
    if (n < 0) n = (int)slen(s);
    BYTE buf[2048];
    int k = to_screen(s, n, buf, sizeof buf);
    return dt_draw(hdc, buf, k, rc, fmt);
}
static WINAPI int DrawTextW(HANDLE hdc, const WORD *s, int n, LONG *rc, unsigned fmt) {
    if (!s) return 0;
    if (n < 0) { n = 0; while (s[n]) n++; }
    BYTE buf[2048];
    int k = wide_to_screen(s, n, buf, sizeof buf);
    return dt_draw(hdc, buf, k, rc, fmt);
}

/* ---------- Bitmaps ---------- */
static HANDLE new_bitmap(int w, int h, int bottom_up, unsigned **bits) {
    stock_init();
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    unsigned *px = malloc((long)w * h * 4);
    if (!px) { k32_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return 0; }
    for (long i = 0; i < (long)w * h; i++) px[i] = 0;
    struct gobj *o;
    HANDLE hb = new_obj(OBJ_BITMAP, &o);
    if (!hb) { free(px); return 0; }
    o->pic.w = w; o->pic.h = h; o->pic.px = px; o->pic.bottom_up = bottom_up; o->bpp = 32;
    if (bits) *bits = px;
    return hb;
}
static WINAPI HANDLE CreateCompatibleBitmap(HANDLE hdc, int w, int h) { (void)hdc; return new_bitmap(w, h, 0, 0); }
static WINAPI HANDLE CreateBitmap(int w, int h, unsigned planes, unsigned bpp, const void *bits) {
    (void)planes;
    unsigned *px;
    HANDLE hb = new_bitmap(w, h, 0, &px);
    if (hb && bits && bpp == 32) { const unsigned *s = bits; for (long i = 0; i < (long)w * h; i++) px[i] = s[i] & 0xFFFFFF; }
    return hb;
}
/* BITMAPINFOHEADER: size, width, height (positive: rows bottom first),
   planes, bits per pixel, compression... */
struct bmih { DWORD size; LONG w, h; WORD planes, bpp; DWORD compression, image_size; LONG xppm, yppm; DWORD used, important; };
static WINAPI HANDLE CreateDIBSection(HANDLE hdc, const struct bmih *bi, unsigned usage, void **bits, HANDLE section, DWORD offset) {
    (void)hdc; (void)usage; (void)section; (void)offset;
    if (bits) *bits = 0;
    if (!bi || bi->bpp != 32 || (bi->compression != 0 && bi->compression != 3)) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    unsigned *px;
    HANDLE hb = new_bitmap(bi->w, bi->h < 0 ? -bi->h : bi->h, bi->h > 0, &px);
    if (hb && bits) *bits = px;
    return hb;
}
static WINAPI int GetObjectA(HANDLE h, int size, void *out) {
    struct gobj *o = obj_of(h);
    if (!o) return 0;
    if (o->kind == OBJ_BITMAP) {
        if (!out) return 32;
        if (size < 24) return 0;
        BYTE *b = out;
        for (int i = 0; i < size && i < 32; i++) b[i] = 0;
        LONG *l = out;
        l[1] = o->pic.w; l[2] = o->pic.h; l[3] = o->pic.w * 4;
        *(WORD *)(b + 16) = 1; *(WORD *)(b + 18) = 32;
        if (size >= 32) *(void **)(b + 24) = o->pic.px;
        return size < 32 ? size : 32;
    }
    if (o->kind == OBJ_BRUSH || o->kind == OBJ_PEN) {
        if (!out) return 16;
        if (size >= 8) { DWORD *dw = out; dw[0] = o->none ? (o->kind == OBJ_PEN ? 5 : 1) : 0; dw[1] = colorref(o->color); }
        return 16;
    }
    return 0;
}
static WINAPI int GetObjectW(HANDLE h, int size, void *out) { return GetObjectA(h, size, out); }

/* Copying pixels: BitBlt and StretchBlt with the common raster operations. */
#define SRCCOPY 0x00CC0020
#define SRCPAINT 0x00EE0086
#define SRCAND 0x008800C6
#define SRCINVERT 0x00660046
#define NOTSRCCOPY 0x00330008
#define DSTINVERT 0x00550009
#define PATCOPY 0x00F00021
#define BLACKNESS 0x00000042
#define WHITENESS 0x00FF0062
static unsigned rop(DWORD op, unsigned dst, unsigned src, unsigned pat) {
    switch (op) {
        case SRCPAINT: return dst | src;
        case SRCAND: return dst & src;
        case SRCINVERT: return (dst ^ src) & 0xFFFFFF;
        case NOTSRCCOPY: return ~src & 0xFFFFFF;
        case DSTINVERT: return ~dst & 0xFFFFFF;
        case PATCOPY: return pat;
        case BLACKNESS: return 0;
        case WHITENESS: return 0xFFFFFF;
        default: return src;
    }
}
static int uses_src(DWORD op) { return op != PATCOPY && op != BLACKNESS && op != WHITENESS && op != DSTINVERT; }
static BOOL stretch(HANDLE dhdc, int dx, int dy, int dw, int dh, HANDLE shdc, int sx, int sy, int sw, int sh, DWORD op) {
    struct gdc *d = dc_of(dhdc), *s = dc_of(shdc);
    struct gpic *dg = d ? target(d) : 0, *sg = s ? target(s) : 0;
    if (!dg || !dg->px || (uses_src(op) && (!sg || !sg->px))) return 0;
    unsigned pat = 0;
    gdi_brush_color(d->brush, &pat);
    dx += d->ox; dy += d->oy;
    if (s) { sx += s->ox; sy += s->oy; }
    int fx = dw < 0, fy = dh < 0;
    if (fx) { dw = -dw; dx -= dw; }
    if (fy) { dh = -dh; dy -= dh; }
    if (dw == 0 || dh == 0) return 1;
    for (int y = 0; y < dh; y++) {
        int ty = dy + y;
        if (ty < 0 || ty >= dg->h) continue;
        int sy2 = sy + (int)((long)(fy ? dh - 1 - y : y) * sh / dh);
        for (int x = 0; x < dw; x++) {
            int tx = dx + x;
            if (tx < 0 || tx >= dg->w) continue;
            unsigned src = 0;
            if (uses_src(op)) {
                int sx2 = sx + (int)((long)(fx ? dw - 1 - x : x) * sw / dw);
                if (sx2 < 0 || sy2 < 0 || sx2 >= sg->w || sy2 >= sg->h) continue;
                src = *at(sg, sx2, sy2);
            }
            unsigned *p = at(dg, tx, ty);
            *p = rop(op, *p, src, pat);
        }
    }
    touched(dg, dx, dy, dx + dw, dy + dh);
    return 1;
}
static WINAPI BOOL BitBlt(HANDLE d, int x, int y, int w, int h, HANDLE s, int sx, int sy, DWORD op) {
    return stretch(d, x, y, w, h, s, sx, sy, w, h, op);
}
static WINAPI BOOL StretchBlt(HANDLE d, int x, int y, int w, int h, HANDLE s, int sx, int sy, int sw, int sh, DWORD op) {
    return stretch(d, x, y, w, h, s, sx, sy, sw, sh, op);
}
static WINAPI BOOL PatBlt(HANDLE d, int x, int y, int w, int h, DWORD op) { return stretch(d, x, y, w, h, 0, 0, 0, w, h, op); }
static WINAPI int SetStretchBltMode(HANDLE d, int m) { (void)d; (void)m; return 1; }

/* Pixels the program keeps itself (a DIB): 32, 24 or 8 bits (with a
   palette), rows bottom first unless the height is negative. */
static unsigned dib_pixel(const struct bmih *bi, const BYTE *bits, int x, int y) {
    int w = bi->w, h = bi->h < 0 ? -bi->h : bi->h;
    long stride = (((long)w * bi->bpp + 31) / 32) * 4;
    int row = bi->h > 0 ? h - 1 - y : y;
    const BYTE *r = bits + row * stride;
    if (bi->bpp == 32) return *(const unsigned *)(r + 4 * x) & 0xFFFFFF;
    if (bi->bpp == 24) return (unsigned)r[3 * x + 2] << 16 | (unsigned)r[3 * x + 1] << 8 | r[3 * x];
    if (bi->bpp == 8) { const BYTE *pal = (const BYTE *)bi + bi->size + 4 * r[x]; return (unsigned)pal[2] << 16 | (unsigned)pal[1] << 8 | pal[0]; }
    return 0;
}
static int dib_ok(const struct bmih *bi) {
    return bi && (bi->bpp == 32 || bi->bpp == 24 || bi->bpp == 8) && (bi->compression == 0 || bi->compression == 3) &&
           bi->w > 0 && bi->w <= 8192 && bi->h != 0 && bi->h >= -8192 && bi->h <= 8192;
}
static WINAPI int StretchDIBits(HANDLE hdc, int dx, int dy, int dw, int dh, int sx, int sy, int sw, int sh,
                                const void *bits, const struct bmih *bi, unsigned usage, DWORD op) {
    (void)usage;
    struct gdc *d = dc_of(hdc);
    struct gpic *g = d ? target(d) : 0;
    if (!g || !g->px || !bits || !dib_ok(bi) || dw == 0 || dh == 0 || sw <= 0 || sh <= 0) return 0;
    int h = bi->h < 0 ? -bi->h : bi->h;
    dx += d->ox; dy += d->oy;
    /* (Source rows count from the bottom for a bottom-up DIB, as Windows does.) */
    for (int y = 0; y < (dh < 0 ? -dh : dh); y++) {
        int ty = dy + y;
        if (ty < 0 || ty >= g->h) continue;
        int syy = sy + (int)((long)y * sh / (dh < 0 ? -dh : dh));
        int srow = bi->h > 0 ? (h - sy - sh) + (syy - sy) : syy;   /* (as a top-down row) */
        if (srow < 0 || srow >= h) continue;
        for (int x = 0; x < dw; x++) {
            int tx = dx + x;
            if (tx < 0 || tx >= g->w) continue;
            int sxx = sx + (int)((long)x * sw / dw);
            if (sxx < 0 || sxx >= bi->w) continue;
            unsigned *p = at(g, tx, ty);
            *p = rop(op, *p, dib_pixel(bi, bits, sxx, srow), 0);
        }
    }
    touched(g, dx, dy, dx + dw, dy + (dh < 0 ? -dh : dh));
    return dh < 0 ? -dh : dh;
}
static WINAPI int SetDIBitsToDevice(HANDLE hdc, int dx, int dy, DWORD w, DWORD h, int sx, int sy, unsigned start,
                                    unsigned lines, const void *bits, const struct bmih *bi, unsigned usage) {
    (void)start; (void)lines;
    if (!dib_ok(bi)) return 0;
    return StretchDIBits(hdc, dx, dy, (int)w, (int)h, sx, sy, (int)w, (int)h, bits, bi, usage, SRCCOPY) ? (int)h : 0;
}

static const struct win_export list[] = {
    { "gdi32",  "BitBlt",                 (void *)BitBlt },
    { "gdi32",  "CreateBitmap",           (void *)CreateBitmap },
    { "gdi32",  "CreateBrushIndirect",    (void *)CreateBrushIndirect },
    { "gdi32",  "CreateCompatibleBitmap", (void *)CreateCompatibleBitmap },
    { "gdi32",  "CreateCompatibleDC",     (void *)CreateCompatibleDC },
    { "gdi32",  "CreateDIBSection",       (void *)CreateDIBSection },
    { "gdi32",  "CreateFontA",            (void *)CreateFontA },
    { "gdi32",  "CreateFontIndirectA",    (void *)CreateFontIndirectA },
    { "gdi32",  "CreateFontIndirectW",    (void *)CreateFontIndirectW },
    { "gdi32",  "CreateFontW",            (void *)CreateFontW },
    { "gdi32",  "CreateHatchBrush",       (void *)CreateHatchBrush },
    { "gdi32",  "CreatePen",              (void *)CreatePen },
    { "gdi32",  "CreateSolidBrush",       (void *)CreateSolidBrush },
    { "gdi32",  "DeleteDC",               (void *)DeleteDC },
    { "gdi32",  "DeleteObject",           (void *)DeleteObject },
    { "gdi32",  "Ellipse",                (void *)Ellipse },
    { "gdi32",  "ExtTextOutA",            (void *)ExtTextOutA },
    { "gdi32",  "ExtTextOutW",            (void *)ExtTextOutW },
    { "gdi32",  "GetBkColor",             (void *)GetBkColor },
    { "gdi32",  "GetBkMode",              (void *)GetBkMode },
    { "gdi32",  "GetCurrentObject",       (void *)GetCurrentObject },
    { "gdi32",  "GetDeviceCaps",          (void *)GetDeviceCaps },
    { "gdi32",  "GetObjectA",             (void *)GetObjectA },
    { "gdi32",  "GetObjectW",             (void *)GetObjectW },
    { "gdi32",  "GetPixel",               (void *)GetPixel },
    { "gdi32",  "GetStockObject",         (void *)GetStockObject },
    { "gdi32",  "GetTextColor",           (void *)GetTextColor },
    { "gdi32",  "GetTextExtentPoint32A",  (void *)GetTextExtentPoint32A },
    { "gdi32",  "GetTextExtentPoint32W",  (void *)GetTextExtentPoint32W },
    { "gdi32",  "GetTextMetricsA",        (void *)GetTextMetricsA },
    { "gdi32",  "GetTextMetricsW",        (void *)GetTextMetricsW },
    { "gdi32",  "LineTo",                 (void *)LineTo },
    { "gdi32",  "MoveToEx",               (void *)MoveToEx },
    { "gdi32",  "PatBlt",                 (void *)PatBlt },
    { "gdi32",  "Polygon",                (void *)Polygon },
    { "gdi32",  "Polyline",               (void *)Polyline },
    { "gdi32",  "Rectangle",              (void *)Rectangle },
    { "gdi32",  "RoundRect",              (void *)RoundRect },
    { "gdi32",  "SelectObject",           (void *)SelectObject },
    { "gdi32",  "SetBkColor",             (void *)SetBkColor },
    { "gdi32",  "SetBkMode",              (void *)SetBkMode },
    { "gdi32",  "SetDCBrushColor",        (void *)SetDCBrushColor },
    { "gdi32",  "SetDCPenColor",          (void *)SetDCPenColor },
    { "gdi32",  "SetDIBitsToDevice",      (void *)SetDIBitsToDevice },
    { "gdi32",  "SetPixel",               (void *)SetPixel },
    { "gdi32",  "SetPixelV",              (void *)SetPixelV },
    { "gdi32",  "SetStretchBltMode",      (void *)SetStretchBltMode },
    { "gdi32",  "SetTextAlign",           (void *)SetTextAlign },
    { "gdi32",  "SetTextColor",           (void *)SetTextColor },
    { "gdi32",  "SetViewportOrgEx",       (void *)SetViewportOrgEx },
    { "gdi32",  "StretchBlt",             (void *)StretchBlt },
    { "gdi32",  "StretchDIBits",          (void *)StretchDIBits },
    { "gdi32",  "TextOutA",               (void *)TextOutA },
    { "gdi32",  "TextOutW",               (void *)TextOutW },
    { "user32", "DrawTextA",              (void *)DrawTextA },
    { "user32", "DrawTextW",              (void *)DrawTextW },
    { "user32", "FillRect",               (void *)FillRect },
    { "user32", "FrameRect",              (void *)FrameRect },
    { "user32", "GetSysColor",            (void *)GetSysColor },
    { "user32", "GetSysColorBrush",       (void *)GetSysColorBrush },
};
const struct win_module gdi_module = { list, sizeof list / sizeof *list };
