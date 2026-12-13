/* layout.c — placing a styled page tree (Edition 8 V8); see layout.h.

   A simplified version of CSS's "normal flow":
     - blocks stack downwards, with margins (neighbouring ones collapse),
       borders, padding and backgrounds; a width, max-width and auto
       margins centre them;
     - inside a block, text and inline things form lines: words wrap, a line
       is as tall as its tallest thing, and text-align moves it;
     - an inline element holding blocks (a link around a whole card, say)
       is treated as a block;
     - tables size their columns from what's in them; flex rows sit side by
       side; list items get a bullet or a number;
     - floats go to the left or right, and lines beside them (in the same
       formatting context, see "Floats" below) are shortened; clear moves
       a box below them;
     - grids put their items in columns from grid-template-columns.
   Letters are Crimson OS's 8x16 font, 1, 2 or 3 times over for bigger text. */
#include <string.h>
#include <stdlib.h>
#include "web.h"
#include "dom.h"
#include "css.h"
#include "image.h"
#include "layout.h"
#include "svg.h"
static int is_picture(struct dom_node *n);

struct layout_block { struct layout_block *next; int used, size; unsigned char data[]; };

static struct layout *L;
static int dark, zoom, gen = 1;

/* ---------- Output ---------- */
static int item(int kind, int x, int y, int w, int h, unsigned color, struct dom_node *node) {
    if (L->n == L->room) {
        int room = L->room ? L->room * 2 : 1024;
        struct layout_item *m = realloc(L->items, (size_t)room * sizeof *m);
        if (!m) return -1;
        L->items = m; L->room = room;
    }
    struct layout_item *it = &L->items[L->n];
    memset(it, 0, sizeof *it);
    it->kind = (unsigned char)kind; it->x = x; it->y = y; it->w = w; it->h = h; it->color = color; it->node = node;
    if (y + h > L->height) L->height = y + h;
    return L->n++;
}

static unsigned char *store(int n) {
    if (!L->mem || L->mem->used + n > L->mem->size) {
        int room = 65536 - (int)sizeof(struct layout_block);      /* (Ed10 V5: header and all in 64 KB, not a 128 KB block) */
        int size = n > room ? n : room;
        struct layout_block *b = malloc(sizeof *b + (size_t)size);
        if (!b) return 0;
        b->next = L->mem; b->used = 0; b->size = size;
        L->mem = b;
    }
    unsigned char *p = L->mem->data + L->mem->used;
    L->mem->used += n;
    return p;
}

void layout_free(struct layout *l) {
    for (struct layout_block *b = l->mem, *n; b; b = n) { n = b->next; free(b); }
    free(l->items);
    memset(l, 0, sizeof *l);
}

/* ---------- Text sizes ---------- */
static int scale_of(const struct css_style *st) {
    int s = st->size >= 40 ? 3 : st->size >= 23 ? 2 : 1;
    return s * zoom;
}
static int cw(const struct css_style *st) { return 8 * scale_of(st); }
static int line_h(const struct css_style *st) { return 18 * scale_of(st); }

static unsigned text_colour(const struct css_style *st, struct dom_node *n) {
    if (!dark) return st->color;
    return dom_ancestor(n, "a") && dom_attr(dom_ancestor(n, "a"), "href") ? LAYOUT_DARK_LINK : LAYOUT_DARK_TEXT;
}

static int flags_of(const struct css_style *st, struct dom_node *n) {
    int f = (st->bold ? LF_BOLD : 0) | (st->italic ? LF_ITALIC : 0) | (st->strike ? LF_STRIKE : 0);
    if (st->underline && !(dark && 0)) f |= LF_UNDERLINE;
    if (dark && dom_ancestor(n, "a") && dom_attr(dom_ancestor(n, "a"), "href")) f |= LF_UNDERLINE;
    return f;
}

/* UTF-8 into code page 437 (out: room for 3 per character). */
static int to_cp437(const char *s, int len, unsigned char *out) {
    const unsigned char *p = (const unsigned char *)s, *end = p + len;
    int n = 0;
    while (p < end) {
        unsigned cp = web_next_char(&p, end);
        char one[2];
        const char *sp = web_spell(cp, one);
        while (*sp) out[n++] = (unsigned char)*sp++;
    }
    return n;
}

/* ---------- What kind of box ---------- */
static const struct css_style *style(struct dom_node *n) { return n->type == DOM_ELEMENT ? n->style : 0; }
static int is_control(struct dom_node *n) {
    /* (Ed10 V6) not <button>: it's laid out like an inline-block, with what's in it and the page's CSS */
    return n->type == DOM_ELEMENT && (!strcmp(n->tag, "input") || !strcmp(n->tag, "select") || !strcmp(n->tag, "textarea"));
}
static int block_level(int d) { return d == D_BLOCK || d == D_LIST_ITEM || d == D_TABLE || d == D_FLEX || d == D_ROW_GROUP || d == D_ROW || d == D_CELL; }

/* An inline element that holds blocks is laid out as a block (n->flags bit 1, worked out once). */
#define F_BLOCKISH 1
static void mark_blockish(struct dom_node *root) {
    /* children before parents: walk the tree in order, then fix up parents going back up */
    for (struct dom_node *n = root; n; n = dom_next(n, root)) { n->flags &= ~F_BLOCKISH; n->static_item = 0; }
    for (struct dom_node *n = root; n; n = dom_next(n, root)) {
        const struct css_style *st = style(n);
        if (!st || st->display == D_NONE) continue;
        if (block_level(st->display) && !is_control(n) && !st->floating) {   /* (a float inside a line stays a float) */
            for (struct dom_node *p = n->parent; p && p->type == DOM_ELEMENT && p->style && p->style->display == D_INLINE && !(p->flags & F_BLOCKISH); p = p->parent)
                p->flags |= F_BLOCKISH;
        }
    }
}
static int is_block(struct dom_node *n) {
    const struct css_style *st = style(n);
    if (!st) return 0;
    if (st->display == D_NONE) return 0;
    if (is_control(n) || is_picture(n)) return 0;
    return block_level(st->display) || (n->flags & F_BLOCKISH);
}
/* (Ed9 V3.3) Absolute and fixed boxes are out of the flow: everything
   that lays out a box's children skips them; place_out() puts them in
   once their containing box is done. */
static int out_of_flow(const struct css_style *st) { return st && (st->pos == POS_ABSOLUTE || st->pos == POS_FIXED); }
/* (Ed9 V3.3) Pictures: <img>, and <svg> drawn into one (svg.c). */
static int is_picture(struct dom_node *n) { return !strcmp(n->tag, "img") || !strcmp(n->tag, "svg"); }
/* (Absolute pictures stay in the flow, as before V3.3: news sites pin their
   photos inside boxes of a set shape, which aspect-ratio and object-fit
   already handle, and a photo pinned against the wrong box covers the page.) */
static int pinned(struct dom_node *n, const struct css_style *st) {
    return out_of_flow(st) && !(st->pos == POS_ABSOLUTE && is_picture(n));
}
static int is_hidden(struct dom_node *n) { const struct css_style *st = style(n); return st && (st->display == D_NONE || pinned(n, st)); }

/* ---------- Sizes of pictures and controls ---------- */
static int attr_px(struct dom_node *n, const char *name) {
    const char *v = dom_attr(n, name);
    if (!v) return 0;
    int x = 0;
    while (*v >= '0' && *v <= '9') { if (x < 100000) x = x * 10 + (*v - '0'); v++; }
    return *v == '%' ? 0 : x;
}

/* A picture's shape (width/height x 1000): its own once loaded, else what the
   page says (aspect-ratio, then width and height attributes), else 0. */
static long image_ratio(struct dom_node *n) {
    if (!strcmp(n->tag, "svg")) { int w, h; svg_natural_size(n, &w, &h); return (long)w * 1000 / h; }   /* (its own shape, not a drawing's) */
    if (n->image && n->image->width > 0 && n->image->height > 0) return (long)n->image->width * 1000 / n->image->height;
    if (n->style && n->style->aspect) return n->style->aspect;
    int aw = attr_px(n, "width"), ah = attr_px(n, "height");
    return aw > 0 && ah > 0 ? (long)aw * 1000 / ah : 0;
}

static void image_size(struct dom_node *n, int avail, int *w, int *h) {
    const struct css_style *st = n->style;
    int aw = attr_px(n, "width"), ah = attr_px(n, "height");
    int svg = !strcmp(n->tag, "svg");
    if (svg) svg_natural_size(n, &aw, &ah);                       /* (width/height, else its viewBox) */
    int css_w = 0, css_h = 0;                                     /* (sizes from the styles win over the attributes) */
    if (st && st->width.unit == 'p' && st->width.v > 0) css_w = st->width.v;
    else if (st && st->width.unit == '%') css_w = avail * st->width.v / 100 / (zoom ? zoom : 1) + st->width.add;
    if (st && st->height.unit == 'p' && st->height.v > 0) css_h = st->height.v;
    else if (st && st->height.unit == '%' && n->parent && n->parent->style && n->parent->style->aspect && css_w)
        css_h = (int)((long)css_w * 1000 / n->parent->style->aspect);   /* (filling a box of a set shape) */
    long ratio = image_ratio(n);
    int nw = n->image ? n->image->width : 0, nh = n->image ? n->image->height : 0;
    if (svg) { nw = aw; nh = ah; }
    if (css_w || css_h) {                                         /* one or both sizes from the styles; the other keeps the shape */
        aw = css_w; ah = css_h;
        if (aw && !ah) ah = ratio ? (int)((long)aw * 1000 / ratio) : aw * 3 / 4;
        else if (!aw && ah) aw = ratio ? (int)((long)ah * ratio / 1000) : ah * 4 / 3;
    }
    else if (!aw && !ah) { aw = nw; ah = nh; }
    else if (aw && !ah) ah = ratio ? (int)((long)aw * 1000 / ratio) : aw * 3 / 4;
    else if (!aw && ah) aw = ratio ? (int)((long)ah * ratio / 1000) : ah * 4 / 3;
    if (!aw || !ah) { aw = 24; ah = 24; }                         /* not loaded yet, no size given */
    aw *= zoom; ah *= zoom;
    int maxw = st && st->max_width.unit == 'p' && st->max_width.v ? st->max_width.v * zoom : avail;
    if (maxw > avail) maxw = avail;
    if (aw > maxw && maxw > 0) { ah = ah * maxw / aw; aw = maxw; }
    if (aw > 4000) aw = 4000;
    if (ah > 4000) ah = 4000;
    *w = aw; *h = ah;
}

static const char *button_label(struct dom_node *n, char *buf, int max) {
    const char *v = dom_attr(n, "value");
    if (!strcmp(n->tag, "button")) {
        char *t = dom_text_content(n);
        int k = 0;
        if (t) { for (char *c = t; *c && k < max - 1; c++) if (*c != '\n' && *c != '\r' && *c != '\t') buf[k++] = *c; else if (k && buf[k - 1] != ' ') buf[k++] = ' '; free(t); }
        while (k && buf[k - 1] == ' ') k--;
        buf[k] = 0;
        return k ? buf : "Button";
    }
    const char *type = dom_attr(n, "type");
    if (v && *v) return v;
    return type && !strcmp(type, "reset") ? "Reset" : "Submit";
}

static void control_size(struct dom_node *n, int avail, int *w, int *h) {
    const char *type = dom_attr(n, "type");
    int z = zoom;
    *h = 22 * z;
    if (!strcmp(n->tag, "input") && type && (!strcmp(type, "checkbox") || !strcmp(type, "radio"))) { *w = 16 * z; *h = 16 * z; return; }
    if (!strcmp(n->tag, "input") && type && (!strcmp(type, "hidden"))) { *w = 0; *h = 0; return; }
    if (!strcmp(n->tag, "button") || (!strcmp(n->tag, "input") && type && (!strcmp(type, "submit") || !strcmp(type, "button") || !strcmp(type, "reset") || !strcmp(type, "image")))) {
        char b[80];
        const char *l = button_label(n, b, sizeof b);
        int chars = 0;
        const unsigned char *p = (const unsigned char *)l, *e = p + strlen(l);
        while (p < e && chars < 200) { char one[2]; chars += (int)strlen(web_spell(web_next_char(&p, e), one)); }
        *w = (chars * 8 + 16) * z;
    } else if (!strcmp(n->tag, "select")) {
        int longest = 4;
        for (struct dom_node *o = n->first; o; o = o->next) {
            if (o->type != DOM_ELEMENT || strcmp(o->tag, "option")) continue;
            char *t = dom_text_content(o);
            if (t) { int l = (int)strlen(t); if (l > longest) longest = l; free(t); }
        }
        if (longest > 40) longest = 40;
        *w = (longest * 8 + 28) * z;
    } else if (!strcmp(n->tag, "textarea")) {
        int cols = attr_px(n, "cols"), rows = attr_px(n, "rows");
        *w = ((cols ? cols : 30) * 8 + 8) * z;
        *h = ((rows ? rows : 3) * 18 + 4) * z;
    } else {
        int size = attr_px(n, "size");
        *w = ((size ? size : 22) * 8 + 8) * z;
    }
    const struct css_style *st = n->style;
    if (st && st->width.unit == 'p' && st->width.v > 0) *w = st->width.v * z;
    else if (st && st->width.unit == '%') *w = avail * st->width.v / 100 + st->width.add * z;
    if (*w > avail) *w = avail;
    if (*w < 8) *w = 8;
}

/* ---------- Widths a box would like (for tables, flex rows, inline-blocks) ---------- */
struct measure { int min, max; unsigned gen; };
static struct measure *measures;               /* (indexed through n->style: kept beside it) */

static int box_extra(const struct css_style *st) {                /* margins + borders + padding, left and right */
    return st->margin[1] + st->margin[3] + st->border[1] + st->border[3] + st->padding[1] + st->padding[3];
}

static void measure(struct dom_node *n, int *mn, int *mx, int depth);

/* (Ed9 V3.3) Loose text in a flex box: it's laid out as ordinary lines. */
static int has_text(struct dom_node *n) {
    for (struct dom_node *c = n->first; c; c = c->next)
        if (c->type == DOM_TEXT && c->text)
            for (const char *t = c->text; *t; t++) if (*t != ' ' && *t != '\n' && *t != '\t' && *t != '\r') return 1;
    return 0;
}

static void measure_text(const char *s, const struct css_style *st, int *mn, int *mx) {
    int c = cw(st), word = 0, total = 0, sp = 0, longest = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r') {
            if (word) { if (word > longest) longest = word; total += word; word = 0; sp = 1; }
            continue;
        }
        if ((*p & 0xC0) == 0x80) continue;                          /* (one per character) */
        if (sp && total) total += c;
        sp = 0;
        word += c;
    }
    if (word) { if (word > longest) longest = word; total += word; }
    if (st->pre || st->nowrap) longest = total;               /* (nowrap: one line, Ed9 V3.3) */
    if (longest > *mn) *mn = longest;
    *mx += total + c;                                               /* (and a space after) */
}

static void measure_children(struct dom_node *n, int *mn, int *mx, int depth) {
    int line_max = 0, best_max = 0;
    for (struct dom_node *c = n->first; c; c = c->next) {
        if (c->type == DOM_TEXT) { const struct css_style *st = n->style; if (st && !st->closed_details) measure_text(c->text, st, mn, &line_max); continue; }
        if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
        int a = 0, b = 0;
        measure(c, &a, &b, depth + 1);
        if (a > *mn) *mn = a;
        if (is_block(c) && !c->style->floating) {                   /* (floats sit beside what follows) */
            if (line_max > best_max) best_max = line_max;
            line_max = 0;
            if (b > best_max) best_max = b;
        } else line_max += b;
    }
    if (line_max > best_max) best_max = line_max;
    if (best_max > *mx) *mx = best_max;
}

static void measure_now(struct dom_node *n, int *mn, int *mx, int depth);
static void measure(struct dom_node *n, int *mn, int *mx, int depth) {
    if (n->mgen == (unsigned)gen) { *mn = n->mmin; *mx = n->mmax; return; }
    measure_now(n, mn, mx, depth);
    n->mmin = *mn; n->mmax = *mx; n->mgen = (unsigned)gen;
}
static void measure_now(struct dom_node *n, int *mn, int *mx, int depth) {
    const struct css_style *st = n->style;
    *mn = *mx = 0;
    if (!st || st->display == D_NONE || depth > 60) return;
    if (is_picture(n)) { int w, h; image_size(n, 2000, &w, &h); *mn = *mx = w; return; }
    if (is_control(n)) { int w, h; control_size(n, 2000, &w, &h); *mn = *mx = w; return; }
    if (st->display == D_TABLE || st->display == D_ROW_GROUP) {      /* rows: the widest row, cells side by side */
        for (struct dom_node *r = n->first; r; r = r->next) {
            if (r->type != DOM_ELEMENT || is_hidden(r)) continue;
            int a = 0, b = 0;
            measure(r, &a, &b, depth + 1);
            if (a > *mn) *mn = a;
            if (b > *mx) *mx = b;
        }
    } else if (st->grid && (st->grid_n || st->grid_min > 0) && st->display != D_TABLE) {
        /* a grid: its columns side by side (fixed ones as given, the rest as wide as the widest item) */
        int imn = 0, imx = 0;
        for (struct dom_node *c = n->first; c; c = c->next) {
            if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
            int a = 0, b = 0;
            measure(c, &a, &b, depth + 1);
            if (a > imn) imn = a;
            if (b > imx) imx = b;
        }
        int k = st->grid_n ? st->grid_n : 1, gap = st->col_gap * zoom * (k - 1);
        for (int i = 0; i < k; i++) {
            const struct css_len *t = st->grid_n ? &st->grid_cols[i] : 0;
            if (t && t->unit == 'p') { *mn += t->v * zoom; *mx += t->v * zoom; }
            else if (!t) { int g = st->grid_min * zoom; *mn += imn > g ? imn : g; *mx += imx > g ? imx : g; }
            else { *mn += imn; *mx += imx; }
        }
        *mn += gap; *mx += gap;
    } else if (st->display == D_ROW || (st->display == D_FLEX && st->flex_row && !has_text(n))) {
        for (struct dom_node *c = n->first; c; c = c->next) {
            if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
            int a = 0, b = 0;
            measure(c, &a, &b, depth + 1);
            if (st->fwrap) { if (a > *mn) *mn = a; } else *mn += a;   /* (Ed10 V4) a wrapping row is as narrow as its widest item */
            *mx += b;
        }
    } else measure_children(n, mn, mx, depth);
    int extra = box_extra(st);
    if (st->width.unit == 'p' && st->width.v > 0) { *mn = *mx = st->width.v * zoom; }
    if (st->min_width.unit == 'p' && st->min_width.v > *mn) *mn = st->min_width.v;
    if (st->max_width.unit == 'p' && st->max_width.v > 0 && *mx > st->max_width.v * zoom) *mx = st->max_width.v * zoom;
    if (*mx < *mn) *mx = *mn;
    *mn += extra; *mx += extra;
    (void)measures;
}

/* ---------- Blocks ---------- */
static int layout_block(struct dom_node *n, int x, int y, int avail, int depth, int *margin_top, int *margin_bottom);
static int layout_flow(struct dom_node *n, int x, int y, int w, int depth);
static void place_out(struct dom_node *cb, int x0, int y0, int w0, int h0, int depth);
static void place_fixed(struct dom_node *n, int depth);

static void shift_range(int from, int to, int dx, int dy) {
    for (int i = from; i < to; i++) {
        L->items[i].x += dx;
        L->items[i].y += dy;
        if (L->items[i].y + L->items[i].h > L->height) L->height = L->items[i].y + L->items[i].h;
    }
}
static void shift_items(int from, int dx, int dy) { shift_range(from, L->n, dx, dy); }

/* ---------- Floats ----------
   Floats live in a "formatting context": the page, and every box that keeps
   its floats to itself (a float, an inline-block, a table cell, a flex or
   grid item, overflow:hidden, a box with a background or border...). Inside
   one, everything is laid out where it will stay (no laying out at y=0 and
   moving later), so the floats' places are real page coordinates and lines
   further down, even in other blocks, can be shortened beside them. */
#define FAR 1000000000
struct flt { int x0, x1, top, bottom; unsigned char side; };
struct fctx { struct flt *f; int n, room, min_top, low[3]; };
#define FC_MAX 256
static struct fctx fc_stack[FC_MAX];            /* contexts inside contexts (laid out depth first) */
static int fc_depth;
static struct fctx *FC;                         /* the context being laid out (never 0 inside layout_page) */
static int want_bfc;                            /* (set just before layout_block: "this box is its own context") */

/* Starts a context; returns what to give fc_end (0: too deep, the one around it goes on). */
static int fc_begin(void) {
    if (fc_depth >= FC_MAX) return 0;
    struct fctx *fc = &fc_stack[fc_depth++];
    memset(fc, 0, sizeof *fc);
    fc->min_top = fc->low[1] = fc->low[2] = -FAR;
    FC = fc;
    return 1;
}
/* Ends it; returns where its lowest float ends (-FAR: none). */
static int fc_end(int began) {
    if (!began || !FC) return -FAR;
    int b = FC->low[1] > FC->low[2] ? FC->low[1] : FC->low[2];
    free(FC->f);
    FC->f = 0;
    fc_depth--;
    FC = fc_depth ? &fc_stack[fc_depth - 1] : 0;
    return b;
}

/* The room beside the floats for something at [y, y+h) in [x, x+w): *lx..*rx.
   Returns where the first of the floats in the way ends (FAR: none in the way). */
static int fc_edges(int y, int h, int x, int w, int *lx, int *rx) {
    int l = x, r = x + w, next = FAR;
    if (h < 1) h = 1;
    if (FC) for (int i = 0; i < FC->n; i++) {
        struct flt *f = &FC->f[i];
        if (f->top >= y + h || f->bottom <= y) continue;
        if (f->side == 1) { if (f->x1 > l) l = f->x1; }
        else if (f->x0 < r) r = f->x0;
        if (f->bottom < next) next = f->bottom;
    }
    if (r < l) r = l;
    *lx = l; *rx = r;
    return next;
}

/* Below the floats on that side (1 left, 2 right, 3 both); -FAR if there are none. */
static int clear_y(int side) {
    if (!FC) return -FAR;
    int y = -FAR;
    if ((side & 1) && FC->low[1] > y) y = FC->low[1];
    if ((side & 2) && FC->low[2] > y) y = FC->low[2];
    return y;
}

static void fc_add(int x0, int x1, int top, int bottom, int side) {
    if (!FC) return;
    int k = 0;                                   /* floats ending above this one can't be in anything's way any more */
    for (int i = 0; i < FC->n; i++) if (FC->f[i].bottom > top) FC->f[k++] = FC->f[i];
    FC->n = k;
    if (FC->n == FC->room) {
        if (FC->room >= 4096) return;
        int room = FC->room ? FC->room * 2 : 16;
        struct flt *m = realloc(FC->f, (size_t)room * sizeof *m);
        if (!m) return;
        FC->f = m; FC->room = room;
    }
    FC->f[FC->n++] = (struct flt){ x0, x1, top, bottom, (unsigned char)side };
    FC->min_top = top;
    if (bottom > FC->low[side]) FC->low[side] = bottom;
}

/* A box that keeps its floats inside it (and moves aside for floats around it). */
static int only_floats(struct dom_node *n) {
    int any = 0;
    for (struct dom_node *c = n->first; c; c = c->next) {
        if (c->type == DOM_TEXT) { for (const char *t = c->text; t && *t; t++) if (*t != ' ' && *t != '\n' && *t != '\t' && *t != '\r') return 0; continue; }
        if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
        if (!c->style->floating || is_picture(c)) return 0;
        any = 1;
    }
    return any;
}
static int makes_bfc(struct dom_node *n) {
    const struct css_style *st = n->style;
    if (st->floating || st->bfc || st->grid || st->display == D_INLINE_BLOCK || st->display == D_TABLE || st->display == D_CELL || st->display == D_FLEX) return 1;
    /* (a box with a background or border is meant to hold what's in it: as if it had a clearfix) */
    if (st->has_background || st->bg_url || st->border[0] || st->border[1] || st->border[2] || st->border[3]) return 1;
    if (!n->parent || n->parent->type != DOM_ELEMENT || !strcmp(n->tag, "html")) return 1;
    return only_floats(n);                      /* (a row of floated boxes: what clearfixes are for) */
}

static void borders(const struct css_style *st, int x, int y, int w, int h, struct dom_node *n) {
    if (dark) {                                                      /* dark: thin grey lines only */
        for (int i = 0; i < 4; i++) if (st->border[i] && !(st->border_clear >> i & 1)) {
            if (i == 0) item(LI_RECT, x, y, w, 1, 0x444444, n);
            if (i == 2) item(LI_RECT, x, y + h - 1, w, 1, 0x444444, n);
            if (i == 3) item(LI_RECT, x, y, 1, h, 0x444444, n);
            if (i == 1) item(LI_RECT, x + w - 1, y, 1, h, 0x444444, n);
        }
        return;
    }
    int cl = st->border_clear;                                        /* (Ed10 V6: transparent sides aren't drawn) */
    if (st->border[0] && !(cl & 1)) item(LI_RECT, x, y, w, st->border[0], st->border_color[0], n);
    if (st->border[2] && !(cl & 4)) item(LI_RECT, x, y + h - st->border[2], w, st->border[2], st->border_color[2], n);
    if (st->border[3] && !(cl & 8)) item(LI_RECT, x, y, st->border[3], h, st->border_color[3], n);
    if (st->border[1] && !(cl & 2)) item(LI_RECT, x + w - st->border[1], y, st->border[1], h, st->border_color[1], n);
}

/* The box's width (border edge) and where it starts, from the room there is. */
/* (Ed10 V4) A flex item's width is the flex layout's: box_width takes it
   (the whole room it's given, less margins) instead of width/max-width. */
static struct dom_node *force_node;
static void box_width(struct dom_node *n, int avail, int *bx, int *bw, int shrink) {
    const struct css_style *st = n->style;
    int ml = st->margin[3] * zoom, mr = st->margin[1] * zoom;
    int pad = (st->padding[1] + st->padding[3] + st->border[1] + st->border[3]) * zoom;
    int w;
    if (n == force_node) {
        force_node = 0;
        w = avail - ml - mr;
        *bx = ml; *bw = w < 0 ? 0 : w;
        return;
    }
    if (st->width.unit == 'p' && st->width.v > 0) w = st->width.v * zoom + pad;
    else if (st->width.unit == '%') w = avail * st->width.v / 100 + st->width.add * zoom;
    else if (shrink) { int a, b; measure(n, &a, &b, 0); w = b - (st->margin[1] + st->margin[3]); if (w > avail - ml - mr) w = avail - ml - mr; if (w < a - ml - mr) w = a - ml - mr; }
    else w = avail - ml - mr;
    if (st->max_width.unit == 'p' && st->max_width.v > 0 && w > st->max_width.v * zoom + pad) w = st->max_width.v * zoom + pad;
    if (st->max_width.unit == '%' && w > avail * st->max_width.v / 100 + st->max_width.add * zoom) w = avail * st->max_width.v / 100 + st->max_width.add * zoom;
    if (st->min_width.unit == 'p' && w < st->min_width.v * zoom) w = st->min_width.v * zoom;
    if (w > avail - ml - mr && !(st->width.unit == 'p')) w = avail - ml - mr;
    if (w < 0) w = 0;
    int left = ml;
    if ((st->margin_auto & 3) == 3) left = (avail - w) / 2;
    else if (st->margin_auto & 1) left = avail - w - mr;
    if (left < 0) left = 0;
    *bx = left; *bw = w;
}

static int list_number(struct dom_node *li) {
    int k = 1;
    struct dom_node *list = li->parent;
    const char *start = list ? dom_attr(list, "start") : 0;
    if (start) k = atoi(start);
    for (struct dom_node *p = li->prev; p; p = p->prev)
        if (p->type == DOM_ELEMENT && p->style && p->style->display == D_LIST_ITEM) k++;
    return k;
}

static int layout_table(struct dom_node *n, int x, int y, int w, int depth);
static int layout_flex(struct dom_node *n, int x, int y, int w, int depth);
static int layout_grid(struct dom_node *n, int x, int y, int w, int depth);
static int is_grid(const struct css_style *st) { return st->grid && (st->grid_n || st->grid_min > 0); }

/* Lays out block n in the room [x, x+avail) from y. Returns its height
   without margins; *margin_top/bottom say what they are (for collapsing). */
static int layout_block(struct dom_node *n, int x, int y, int avail, int depth, int *margin_top, int *margin_bottom) {
    const struct css_style *st = n->style;
    int bfc = want_bfc || makes_bfc(n);
    want_bfc = 0;
    *margin_top = st->margin[0] * zoom;
    *margin_bottom = st->margin[2] * zoom;
    if (depth > 120) return 0;
    int bx, bw;
    box_width(n, avail, &bx, &bw, st->display == D_TABLE || st->floating);
    x += bx;
    int bt = st->border[0] * zoom, bb = st->border[2] * zoom, bl = st->border[3] * zoom, br = st->border[1] * zoom;
    int pt = st->padding[0] * zoom, pb = st->padding[2] * zoom, pl = st->padding[3] * zoom, pr = st->padding[1] * zoom;
    int bg = -1;
    int bgi = -1;
    if (st->mask_url && !st->hidden && !is_picture(n)) {                /* (Ed10 V6) a masked box (an icon): its colour through the mask */
        if (st->has_background) { bgi = item(LI_BGIMAGE, x, y, bw, 0, dark ? 0xE0E0E0 : st->background, n); if (bgi >= 0) L->items[bgi].flags |= LF_MASK; }
    } else {
        if (st->has_background && !dark && !st->hidden) bg = item(LI_RECT, x, y, bw, 0, st->background, n);   /* (visibility: hidden: not drawn, Ed9 V3.3) */
        /* (Ed10 V6) its background picture, over the colour */
        if (st->bg_url && !dark && !st->hidden && !is_picture(n)) bgi = item(LI_BGIMAGE, x, y, bw, 0, 0, n);
    }
    int cx = x + bl + pl, cy = y + bt + pt, cw2 = bw - bl - br - pl - pr;
    if (cw2 < 8) cw2 = 8;
    /* (Ed9 V3.3) Its absolute children: marked at its start for now (in a
       flex row, a grid, a line...); block flow marks the exact place. */
    for (struct dom_node *c = n->first; c; c = c->next)
        if (c->type == DOM_ELEMENT && c->style && c->style->pos == POS_ABSOLUTE && c->style->display != D_NONE && !is_picture(c)) {
            int k = item(LI_RECT, cx, cy, 0, 0, 0, c);
            if (k >= 0) c->static_item = k + 1;
        }
    int h;
    int began = 0;
    if (bfc) began = fc_begin();
    if (st->display == D_TABLE) h = layout_table(n, cx, cy, cw2, depth);
    else if (is_grid(st)) h = layout_grid(n, cx, cy, cw2, depth);
    else if (st->display == D_FLEX) h = layout_flex(n, cx, cy, cw2, depth);   /* (Ed10 V4: rows and columns) */
    else h = layout_flow(n, cx, cy, cw2, depth);
    if (bfc) { int fb = fc_end(began); if (fb - cy > h) h = fb - cy; }       /* (taller, to hold its floats) */
    if (st->height.unit == 'p' && st->height.v * zoom > h && strcmp(n->tag, "body") && strcmp(n->tag, "html")) h = st->height.v * zoom;
    else if (st->min_height.unit == 'p' && st->min_height.v * zoom - bt - bb - (st->padding[0] + st->padding[2]) * zoom > h)   /* (Ed10 V6) min-height (taken as the whole box's) */
        h = st->min_height.v * zoom - bt - bb - (st->padding[0] + st->padding[2]) * zoom;
    else if (st->aspect && !st->height.unit) {                   /* aspect-ratio: at least as tall as its shape says */
        int ah = (int)((long)(bw - bl - br) * 1000 / st->aspect) - bt - bb;
        if (ah > h && ah < 8000) h = ah;
    }
    if (st->display == D_LIST_ITEM && st->list != LS_NONE && !st->hidden) {
        unsigned char *t = store(12);
        int len = 0;
        if (t) {
            if (st->list == LS_DECIMAL) {
                int k = list_number(n), d[8], m = 0;
                if (k < 0) k = 0;
                do { d[m++] = k % 10; k /= 10; } while (k && m < 8);
                while (m) t[len++] = (unsigned char)('0' + d[--m]);
                t[len++] = '.';
            } else t[len++] = st->list == LS_SQUARE ? 0xFE : st->list == LS_CIRCLE ? 0x09 : 0x07;
            int c8 = cw(st);
            int mi = item(LI_MARKER, cx - (len + 1) * c8, cy, len * c8, line_h(st), dark ? LAYOUT_DARK_TEXT : st->color, n);
            if (mi >= 0) { L->items[mi].text = t; L->items[mi].len = len; L->items[mi].scale = (unsigned char)scale_of(st); }
        }
    }
    int total = bt + pt + h + pb + bb;
    if (bg >= 0) L->items[bg].h = total;
    if (bgi >= 0) L->items[bgi].h = total;
    if ((bt || bb || bl || br) && !st->hidden) borders(st, x, y, bw, total, n);
    /* (Ed9 V3.3) A positioned box holds its absolute descendants. */
    if (st->pos != POS_STATIC && depth < 100) place_out(n, x + bl, y + bt, bw - bl - br, total - bt - bb, depth);
    return total;
}

/* ---------- Absolute and fixed boxes (Ed9 V3.3) ---------- */
static int view_height = 600;
/* (placing boxes with no positioned ancestor at all: on real pages that's
   nearly always a container Crimson didn't see as positioned, so such a
   box stays where it would have been in the flow) */
static int placing_initial;
/* Its mark is still its own (a trial layout that was thrown away may have
   handed that item number to something else). */
static int has_mark(struct dom_node *c) {
    if (!c->static_item || c->static_item > L->n) return 0;
    const struct layout_item *m = &L->items[c->static_item - 1];
    return m->node == c && m->kind == LI_RECT && m->w == 0 && m->h == 0;
}
void layout_set_view_height(int h) { view_height = h > 50 ? h : 50; }

static int off_px(const struct css_len *l, int base) {
    return l->unit == 'p' ? l->v * zoom : l->unit == '%' ? base * l->v / 100 + l->add * zoom : 0;
}

/* One absolute (or fixed) box, against the box (x0, y0, w0, h0). */
static void place_one(struct dom_node *c, int x0, int y0, int w0, int h0, int depth) {
    const struct css_style *st = c->style;
    /* No positioned container, and no known place in the flow: on real
       pages that's an overlay Crimson can't tell is closed. Left out,
       rather than covering the page. */
    if (placing_initial && !has_mark(c)) return;
    int has_t = st->off[0].unit, has_r = st->off[1].unit, has_b = st->off[2].unit, has_l = st->off[3].unit;
    int t = off_px(&st->off[0], h0), r = off_px(&st->off[1], w0), b = off_px(&st->off[2], h0), l = off_px(&st->off[3], w0);
    if (is_picture(c) || is_control(c)) {
        /* A picture (or a control): its own size, or stretched between its
           sides (CNN's photos: inset 0, width and height 100%, filling a
           16:9 box). */
        int w, h;
        if (is_picture(c)) image_size(c, w0, &w, &h); else control_size(c, w0, &w, &h);
        if (st->width.unit == '%') w = w0 * st->width.v / 100 + st->width.add * zoom;
        else if (!st->width.unit && has_l && has_r) w = w0 - l - r;
        if (st->height.unit == '%') h = h0 * st->height.v / 100 + st->height.add * zoom;
        else if (!st->height.unit && has_t && has_b) h = h0 - t - b;
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        int x = has_l ? x0 + l : has_r ? x0 + w0 - r - w : x0;
        int y = has_t ? y0 + t : has_b ? y0 + h0 - b - h : y0;
        if (has_mark(c)) {                                       /* (no offsets: where it would have been) */
            if ((!has_l && !has_r) || placing_initial) x = L->items[c->static_item - 1].x;
            if ((!has_t && !has_b) || placing_initial) y = L->items[c->static_item - 1].y;
        }
        if (!st->hidden) item(is_picture(c) ? LI_IMAGE : LI_CONTROL, x, y, w, h, 0, c);
        return;
    }
    int avail;
    if (st->width.unit) avail = w0;                           /* (its width is given) */
    else if (has_l && has_r) avail = w0 - l - r;               /* stretched between left and right */
    else {                                                     /* as wide as it needs, up to the box */
        int mn = 0, mx = 0;
        measure(c, &mn, &mx, depth + 1);
        avail = mx < w0 ? mx : w0;
        if (avail < mn) avail = mn;
    }
    if (avail < 8) avail = 8;
    int first = L->n, mt, mb;
    want_bfc = 1;
    int h = layout_block(c, 0, 0, avail, depth + 1, &mt, &mb) + mt + mb;
    int bx, bw;
    box_width(c, avail, &bx, &bw, 0);
    int boxw = bx + bw + st->margin[1] * zoom;
    int x = has_l ? x0 + l : has_r ? x0 + w0 - r - boxw : x0;
    int y = has_t ? y0 + t : has_b ? y0 + h0 - b - h : y0;
    if (has_mark(c) && c->static_item <= first) {              /* (no offsets: where it would have been) */
        if ((!has_l && !has_r) || placing_initial) x = L->items[c->static_item - 1].x;
        if ((!has_t && !has_b) || placing_initial) y = L->items[c->static_item - 1].y;
    }
    shift_items(first, x, y + mt);
}

/* The absolute boxes whose nearest positioned ancestor is `cb`. */
static void place_in(struct dom_node *n, int x0, int y0, int w0, int h0, int depth) {
    if (depth > 200) return;
    for (struct dom_node *c = n->first; c; c = c->next) {
        if (c->type != DOM_ELEMENT || !c->style || c->style->display == D_NONE) continue;
        if (c->style->pos == POS_ABSOLUTE && !is_picture(c)) { place_one(c, x0, y0, w0, h0, depth); continue; }
        if (c->style->pos != POS_STATIC) continue;             /* (it holds its own; fixed ones: place_fixed) */
        place_in(c, x0, y0, w0, h0, depth + 1);
    }
}
static void place_out(struct dom_node *cb, int x0, int y0, int w0, int h0, int depth) {
    if (h0 < 0) h0 = 0;
    place_in(cb, x0, y0, w0, h0, depth);
}

/* Fixed boxes, against the window: marked so they don't scroll. */
static void place_fixed(struct dom_node *n, int depth) {
    if (depth > 200) return;
    for (struct dom_node *c = n->first; c; c = c->next) {
        if (c->type != DOM_ELEMENT || !c->style || c->style->display == D_NONE) continue;
        if (c->style->pos == POS_FIXED) {
            int first = L->n, save = L->height;
            place_one(c, 0, 0, L->width, view_height, depth);
            for (int i = first; i < L->n; i++) L->items[i].flags |= LF_FIXED;
            L->height = save;                                  /* (it doesn't make the page longer) */
            continue;
        }
        place_fixed(c, depth + 1);
    }
}

/* ---------- Lines of text and inline things ---------- */
enum { A_WORD, A_SPACE, A_BREAK, A_BOX, A_FLOAT };
struct atom {
    unsigned char kind, flags, scale;
    struct dom_node *node;              /* element (text: its parent) */
    const struct css_style *st;
    const unsigned char *s; int len;    /* A_WORD: code page 437 */
    int w, h;
    int first_item, last_item;          /* A_BOX, A_FLOAT: what was laid out for it (moved into place later) */
    int fw, fh; unsigned char side;     /* A_FLOAT: its size with margins (w and h stay 0), 1 left 2 right */
};
static struct atom *atoms;
static int natoms, atoms_room;

static struct atom *new_atom(int kind) {
    if (natoms == atoms_room) {
        int room = atoms_room ? atoms_room * 2 : 256;
        struct atom *m = realloc(atoms, (size_t)room * sizeof *m);
        if (!m) return 0;
        atoms = m; atoms_room = room;
    }
    struct atom *a = &atoms[natoms++];
    memset(a, 0, sizeof *a);
    a->kind = (unsigned char)kind;
    return a;
}

static void text_atoms(struct dom_node *t) {
    struct dom_node *el = t->parent;
    const struct css_style *st = el ? el->style : 0;
    if (!st || !t->text) return;
    int sc = scale_of(st), c8 = 8 * sc;
    const char *s = t->text;
    while (*s) {
        if (st->pre && (*s == '\n')) { struct atom *a = new_atom(A_BREAK); if (a) { a->st = st; a->node = el; } s++; continue; }
        if (*s == ' ' || *s == '\n' || *s == '\t' || *s == '\r' || *s == '\f') {
            if (st->pre) {
                int n = *s == '\t' ? 4 : 1;
                for (int i = 0; i < n; i++) { struct atom *a = new_atom(A_SPACE); if (a) { a->st = st; a->node = el; a->w = c8; a->h = line_h(st); a->flags = 1; } }
                s++;
                continue;
            }
            while (*s == ' ' || *s == '\n' || *s == '\t' || *s == '\r' || *s == '\f') s++;
            if (natoms && atoms[natoms - 1].kind == A_SPACE) continue;
            struct atom *a = new_atom(A_SPACE);
            if (a) { a->st = st; a->node = el; a->w = c8; a->h = line_h(st); }
            continue;
        }
        const char *w = s;
        while (*s && *s != ' ' && *s != '\n' && *s != '\t' && *s != '\r' && *s != '\f') s++;
        unsigned char *c = store((int)(s - w) * 3 + 1);
        if (!c) return;
        int len = to_cp437(w, (int)(s - w), c);
        if (!len) continue;
        struct atom *a = new_atom(A_WORD);
        if (!a) return;
        a->st = st; a->node = el; a->s = c; a->len = len; a->scale = (unsigned char)sc;
        a->w = len * c8; a->h = line_h(st);
        a->flags = (unsigned char)flags_of(st, el);
    }
}

static void inline_atoms(struct dom_node *n, int avail, int depth);

static void box_atom(struct dom_node *n, int avail, int depth) {
    const struct css_style *st = n->style;
    struct atom *a;
    if (is_picture(n)) {
        int w, h;
        image_size(n, avail, &w, &h);
        a = new_atom(A_BOX);
        if (!a) return;
        /* (Ed10 V6) its border and padding around it (a captcha marks a chosen picture with a border) */
        int bt = st->border[0] * zoom, br = st->border[1] * zoom, bb = st->border[2] * zoom, bl = st->border[3] * zoom;
        int pt = st->padding[0] * zoom, pr = st->padding[1] * zoom, pb = st->padding[2] * zoom, pl = st->padding[3] * zoom;
        a->node = n; a->st = st; a->w = w + bl + pl + pr + br; a->h = h + bt + pt + pb + bb;
        a->first_item = L->n;
        if (!st->hidden) {
            item(LI_IMAGE, bl + pl, bt + pt, w, h, 0, n);              /* (first: the picture's own item) */
            if (bt || br || bb || bl) borders(st, 0, 0, a->w, a->h, n);
        }
        a->last_item = L->n;
        return;
    }
    if (is_control(n)) {
        int w, h;
        control_size(n, avail, &w, &h);
        if (!w) return;
        a = new_atom(A_BOX);
        if (!a) return;
        a->node = n; a->st = st; a->w = w + 2 * zoom; a->h = h + 2 * zoom;
        a->first_item = L->n;
        if (!st->hidden) item(LI_CONTROL, zoom, zoom, w, h, 0, n);
        a->last_item = L->n;
        return;
    }
    /* An inline-block: laid out by itself at (0,0), moved into the line later. */
    int first = L->n, mt, mb;
    int save_h = L->height;
    want_bfc = 1;
    int h = layout_block(n, 0, 0, avail, depth + 1, &mt, &mb);
    int w = 0;
    for (int i = first; i < L->n; i++) if (L->items[i].x + L->items[i].w > w) w = L->items[i].x + L->items[i].w;
    int bx, bw;
    box_width(n, avail, &bx, &bw, 1);
    if (bx + bw > w) w = bx + bw;
    w += st->margin[1] * zoom;
    L->height = save_h;
    a = new_atom(A_BOX);
    if (!a) return;
    a->node = n; a->st = st; a->w = w > avail ? avail : w; a->h = h + mt + mb;
    if (mt) shift_range(first, L->n, 0, mt);
    L->height = save_h;
    a->first_item = first; a->last_item = L->n;
}

/* A float: laid out like an inline-block, placed by place_lines when its line comes. */
static void float_atom(struct dom_node *n, int avail, int depth) {
    int before = natoms, save_h = L->height;
    box_atom(n, avail, depth);
    if (natoms == before) return;
    struct atom *a = &atoms[natoms - 1];
    const struct css_style *st = n->style;
    if (is_picture(n) || is_control(n)) {                  /* (box_atom leaves out their margins) */
        int ml = st->margin[3] * zoom, mt = st->margin[0] * zoom;
        shift_range(a->first_item, a->last_item, ml, mt);
        a->w += ml + st->margin[1] * zoom; a->h += mt + st->margin[2] * zoom;
    }
    L->height = save_h;
    a->kind = A_FLOAT;
    a->fw = a->w < 0 ? 0 : a->w; a->fh = a->h < 0 ? 0 : a->h; a->w = a->h = 0;
    a->side = st->floating == 2 ? 2 : 1;
}

static void inline_atoms(struct dom_node *n, int avail, int depth) {
    if (depth > 200) return;
    for (struct dom_node *c = n->first; c; c = c->next) {
        if (c->type == DOM_TEXT) { if (!(n->style && n->style->closed_details)) text_atoms(c); continue; }   /* (Ed10 V3: not in a closed <details>) */
        if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
        if (!strcmp(c->tag, "br")) { struct atom *a = new_atom(A_BREAK); if (a) { a->st = c->style; a->node = c; a->h = line_h(n->style ? n->style : c->style); } continue; }
        if (c->style->floating) { float_atom(c, avail, depth); continue; }
        int d = c->style->display;
        if (is_picture(c) || is_control(c) || d == D_INLINE_BLOCK || (block_level(d) && !(c->flags & F_BLOCKISH))) { box_atom(c, avail, depth); continue; }
        int pl = c->style->padding[3] * zoom + c->style->margin[3] * zoom, pr = c->style->padding[1] * zoom + c->style->margin[1] * zoom;
        if (pl > 0) { struct atom *a = new_atom(A_SPACE); if (a) { a->st = c->style; a->node = c; a->w = pl; a->h = 0; a->flags = 1; } }
        inline_atoms(c, avail, depth + 1);
        if (pr > 0) { struct atom *a = new_atom(A_SPACE); if (a) { a->st = c->style; a->node = c; a->w = pr; a->h = 0; a->flags = 1; } }
    }
}

/* Inline backgrounds (a highlighted word, a button-styled link): drawn behind the words. */
static void emit_text(struct atom *a, int x, int y, int lh) {
    int top = y + lh - a->h;
    const struct css_style *st = a->st;
    if (st->has_background && !dark && a->node && a->node->style == st && st->display == D_INLINE)
        item(LI_RECT, x, top, a->w, a->h, st->background, a->node);
    if (st->hidden) return;
    int i = item(LI_TEXT, x, top, a->w, a->h, text_colour(st, a->node), a->node);
    if (i < 0) return;
    L->items[i].text = a->s; L->items[i].len = a->len; L->items[i].scale = a->scale; L->items[i].flags = a->flags;
}

/* Puts a float laid out at (0,0) at the left or right of [x, x+w), as high as
   it can go from y: beside the floats already there if there's room, else below them. */
static void place_float(struct atom *a, int y, int x, int w) {
    if (FC) {
        if (y < FC->min_top) y = FC->min_top;                       /* (never above an earlier float) */
        if (a->node && a->node->style && a->node->style->clear) { int c = clear_y(a->node->style->clear); if (c > y) y = c; }
    }
    int lx = x, rx = x + w;
    for (int guard = 0; guard < 10000; guard++) {
        int next = fc_edges(y, a->fh, x, w, &lx, &rx);
        if (rx - lx >= a->fw || next >= FAR) break;
        y = next;
    }
    int fx = a->side == 2 ? rx - a->fw : lx;
    if (fx < lx) fx = lx;
    shift_range(a->first_item, a->last_item, fx, y);
    fc_add(fx, fx + a->fw, y, y + a->fh, a->side);
}

/* Places atoms [from, to) as lines from y; returns the height used.
   Lines beside floats are shorter (or move down below them if even the
   first word won't fit); a float's turn comes at the start of a line, or
   just under the line it was in. */
static int place_lines(int from, int to, int x, int y, int w, int align) {
    int top = y, i = from;
    while (i < to) {
        for (;;) {
            while (i < to && atoms[i].kind == A_SPACE && !(atoms[i].flags & 1)) i++;   /* no space at a line's start */
            if (i < to && atoms[i].kind == A_FLOAT) { place_float(&atoms[i], top, x, w); i++; continue; }
            break;
        }
        if (i >= to) break;
        int lx = x, lw = w;
        if (FC && FC->n) {
            int est = atoms[i].h > 0 ? atoms[i].h : 18 * zoom, need = atoms[i].w;
            for (int guard = 0; guard < 10000; guard++) {
                int l, r, next = fc_edges(top, est, x, w, &l, &r);
                lx = l; lw = r - l;
                if (lw >= need || next >= FAR) break;
                top = next;
            }
            if (lw < 1) lw = 1;
        }
        int used = 0, j = i, lh = 0, floats = 0;
        while (j < to) {
            struct atom *a = &atoms[j];
            if (a->kind == A_FLOAT) { floats = 1; j++; continue; }
            if (a->kind == A_BREAK) { if (!lh) lh = a->h; j++; break; }
            if (a->kind != A_SPACE && used + a->w > lw && used > 0) break;
            if (a->kind == A_WORD && a->w > lw && used == 0) {      /* a word longer than the line: cut it */
                int c8 = a->w / (a->len ? a->len : 1), fit = lw / (c8 ? c8 : 1);
                if (fit < 1) fit = 1;
                if (fit < a->len) {
                    struct atom rest = *a;
                    rest.s += fit; rest.len -= fit; rest.w = rest.len * c8;
                    a->len = fit; a->w = fit * c8;
                    /* put the rest back as the next atom */
                    if (new_atom(A_WORD)) {
                        a = &atoms[j];
                        memmove(&atoms[j + 2], &atoms[j + 1], (size_t)(natoms - 1 - (j + 1)) * sizeof *atoms);
                        atoms[j + 1] = rest;
                        to++;
                    }
                }
            }
            used += a->w;
            if (a->h > lh) lh = a->h;
            j++;
        }
        /* trailing spaces don't count for alignment */
        int k = j;
        int trimmed = used;
        while (k > i && ((atoms[k - 1].kind == A_SPACE && !(atoms[k - 1].flags & 1)) || atoms[k - 1].kind == A_FLOAT)) { trimmed -= atoms[k - 1].w; k--; }
        int dx = align == TA_CENTER ? (lw - trimmed) / 2 : align == TA_RIGHT ? lw - trimmed : 0;
        if (dx < 0) dx = 0;
        int cx = lx + dx;
        for (int m = i; m < k; m++) {
            struct atom *a = &atoms[m];
            if (a->kind == A_WORD) emit_text(a, cx, top, lh);
            else if (a->kind == A_SPACE && a->h && m > i && m + 1 < k && atoms[m - 1].kind == A_WORD && atoms[m + 1].kind == A_WORD &&
                     atoms[m - 1].node == a->node && atoms[m + 1].node == a->node && (a->flags & 0) == 0) {
                /* a space between two words of the same link: underline it too */
                if (atoms[m - 1].flags & LF_UNDERLINE) {
                    int it = item(LI_TEXT, cx, top + lh - a->h, a->w, a->h, text_colour(a->st, a->node), a->node);
                    static const unsigned char space = ' ';
                    if (it >= 0) { L->items[it].text = &space; L->items[it].len = 1; L->items[it].scale = atoms[m - 1].scale; L->items[it].flags = atoms[m - 1].flags; }
                }
            } else if (a->kind == A_BOX) shift_range(a->first_item, a->last_item, cx, top + lh - a->h);
            cx += a->w;
        }
        if (!lh) lh = 18 * zoom;
        top += lh;
        if (floats) for (int m = i; m < j; m++) if (atoms[m].kind == A_FLOAT) place_float(&atoms[m], top, x, w);
        struct atom *e = &atoms[j - 1];                              /* <br clear=all> */
        if (e->kind == A_BREAK && e->st && e->st->clear && e->node && e->node->type == DOM_ELEMENT && !strcmp(e->node->tag, "br")) {
            int c = clear_y(e->st->clear);
            if (c > top) top = c;
        }
        i = j;
    }
    return top - y;
}

/* Inline content: everything from child `first` up to the next block (or the end). */
static int layout_inline_run(struct dom_node *parent, struct dom_node *first, struct dom_node *stop, int x, int y, int w, int depth) {
    int from = natoms;
    for (struct dom_node *c = first; c && c != stop; c = c->next) {
        if (c->type == DOM_TEXT) { if (!(parent->style && parent->style->closed_details)) text_atoms(c); continue; }   /* (Ed10 V3) */
        if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
        if (!strcmp(c->tag, "br")) { struct atom *a = new_atom(A_BREAK); if (a) { a->st = c->style; a->node = c; a->h = line_h(parent->style); } continue; }
        if (c->style->floating) { float_atom(c, w, depth); continue; }
        int d = c->style->display;
        if (is_picture(c) || is_control(c) || d == D_INLINE_BLOCK) { box_atom(c, w, depth); continue; }
        int pl = c->style->padding[3] * zoom + c->style->margin[3] * zoom, pr = c->style->padding[1] * zoom + c->style->margin[1] * zoom;
        if (pl > 0) { struct atom *a = new_atom(A_SPACE); if (a) { a->st = c->style; a->node = c; a->w = pl; a->flags = 1; } }
        inline_atoms(c, w, depth + 1);
        if (pr > 0) { struct atom *a = new_atom(A_SPACE); if (a) { a->st = c->style; a->node = c; a->w = pr; a->flags = 1; } }
    }
    /* Nothing but spaces: no line at all. */
    int any = 0;
    for (int i = from; i < natoms; i++) if (atoms[i].kind != A_SPACE) { any = 1; break; }
    int h = any ? place_lines(from, natoms, x, y, w, parent->style->align) : 0;
    natoms = from;
    return h;
}

/* A block that's in the flow (not a float). */
static int flow_block(struct dom_node *c) { return c->type == DOM_ELEMENT && !is_hidden(c) && is_block(c) && !c->style->floating; }

static int layout_flow(struct dom_node *n, int x, int y, int w, int depth) {
    int cy = y, pending = 0, first = 1;
    struct dom_node *c = n->first;
    while (c) {
        if (c->type == DOM_ELEMENT && is_hidden(c)) {
            /* (Ed9 V3.3) An absolute box leaves a mark where it would have
               been: with no top/left of its own, that's where it goes. */
            if (c->style && c->style->pos == POS_ABSOLUTE && c->style->display != D_NONE) {
                int k = item(LI_RECT, x, cy, 0, 0, 0, c);
                if (k >= 0) c->static_item = k + 1;
            }
            c = c->next;
            continue;
        }
        if (flow_block(c)) {
            /* (laid out where it stays, so floats' places mean the same inside it) */
            const struct css_style *cs = c->style;
            int mt = cs->margin[0] * zoom, mb;
            int gap = first ? mt : (mt > pending ? mt : pending);
            if (first && !strcmp(n->tag, "body")) gap = mt;
            int by = cy + gap, bx = x, bw = w;
            if (cs->clear) { int cl = clear_y(cs->clear); if (cl > by) by = cl; }
            if (FC && FC->n && makes_bfc(c)) {                      /* a box of its own: beside the floats, or below them */
                int mn, mx;
                measure(c, &mn, &mx, 0);
                for (int guard = 0; guard < 10000; guard++) {
                    int l, r, next = fc_edges(by, 1, x, w, &l, &r);
                    bx = l; bw = r - l;
                    if (bw >= mn || next >= FAR) break;
                    by = next;
                }
            }
            int h = layout_block(c, bx, by, bw, depth + 1, &mt, &mb);
            cy = by + h;
            pending = mb;
            first = 0;
            c = c->next;
            continue;
        }
        struct dom_node *stop = c;
        while (stop && !flow_block(stop)) stop = stop->next;
        int h = layout_inline_run(n, c, stop, x, cy + (first ? 0 : pending), w, depth);
        if (h) { cy += (first ? 0 : pending) + h; pending = 0; first = 0; }
        c = stop;
    }
    return cy - y + pending;
}

/* The same, as a formatting context of its own (a table cell, a flex or grid item). */
static int flow_bfc(struct dom_node *n, int x, int y, int w, int depth) {
    int began = fc_begin();
    int h = layout_flow(n, x, y, w, depth);
    int fb = fc_end(began);
    return fb - y > h ? fb - y : h;
}
static int run_bfc(struct dom_node *parent, struct dom_node *first, struct dom_node *stop, int x, int y, int w, int depth) {
    int began = fc_begin();
    int h = layout_inline_run(parent, first, stop, x, y, w, depth);
    int fb = fc_end(began);
    return fb - y > h ? fb - y : h;
}

/* ---------- Tables ---------- */
#define MAXCOLS 32
struct cell { struct dom_node *n; int col, span; };

static int layout_table_in(struct dom_node *t, int x, int y, int w, int depth, struct dom_node **rows);
static int layout_table(struct dom_node *t, int x, int y, int w, int depth) {
    if (depth > 40) return layout_flow(t, x, y, w, depth);           /* (tables in tables in tables...: just stacked) */
    struct dom_node **rows = malloc(512 * sizeof *rows);
    if (!rows) return layout_flow(t, x, y, w, depth);
    int h = layout_table_in(t, x, y, w, depth, rows);
    free(rows);
    return h;
}
static int layout_table_in(struct dom_node *t, int x, int y, int w, int depth, struct dom_node **rows) {
    /* Rows: <tr>s directly inside, or inside <tbody>/<thead>/<tfoot>. */
    int nrows = 0;
    for (struct dom_node *c = t->first; c && nrows < 512; c = c->next) {
        if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
        if (c->style->display == D_ROW) rows[nrows++] = c;
        else if (c->style->display == D_ROW_GROUP)
            for (struct dom_node *r = c->first; r && nrows < 512; r = r->next)
                if (r->type == DOM_ELEMENT && !is_hidden(r) && r->style->display == D_ROW) rows[nrows++] = r;
    }
    if (!nrows) return layout_flow(t, x, y, w, depth);
    int spacing = 2 * zoom;
    const char *cs = dom_attr(t, "cellspacing");
    if (cs) spacing = atoi(cs) * zoom;
    int cpad = -1;
    const char *cp = dom_attr(t, "cellpadding");
    if (cp) cpad = atoi(cp) * zoom;
    int ncols = 0, colmin[MAXCOLS] = { 0 }, colmax[MAXCOLS] = { 0 };
    for (int r = 0; r < nrows; r++) {
        int col = 0;
        for (struct dom_node *c = rows[r]->first; c; c = c->next) {
            if (c->type != DOM_ELEMENT || is_hidden(c) || col >= MAXCOLS) continue;
            int span = 1;
            const char *sa = dom_attr(c, "colspan");
            if (sa) { span = atoi(sa); if (span < 1) span = 1; if (span > MAXCOLS - col) span = MAXCOLS - col; }
            int mn, mx;
            measure(c, &mn, &mx, 0);
            if (cpad >= 0) { mn += 2 * cpad; mx += 2 * cpad; }
            if (span == 1) {
                if (mn > colmin[col]) colmin[col] = mn;
                if (mx > colmax[col]) colmax[col] = mx;
            } else {
                for (int k = 0; k < span; k++) {
                    if (mn / span > colmin[col + k]) colmin[col + k] = mn / span;
                    if (mx / span > colmax[col + k]) colmax[col + k] = mx / span;
                }
            }
            col += span;
        }
        if (col > ncols) ncols = col;
    }
    if (!ncols) return layout_flow(t, x, y, w, depth);
    int summin = 0, summax = 0;
    for (int i = 0; i < ncols; i++) { if (colmax[i] < colmin[i]) colmax[i] = colmin[i]; summin += colmin[i]; summax += colmax[i]; }
    int room = w - spacing * (ncols + 1);
    if (room < ncols * 8) room = ncols * 8;
    int want = t->style->width.unit ? room : (summax < room ? summax : room);
    int colw[MAXCOLS];
    if (summax <= want) {
        int extra = want - summax;
        for (int i = 0; i < ncols; i++) colw[i] = colmax[i] + (summax ? extra * colmax[i] / summax : extra / ncols);
    } else if (summin >= want) {
        for (int i = 0; i < ncols; i++) colw[i] = summin ? colmin[i] * want / summin : want / ncols;
    } else {
        int extra = want - summin, span = summax - summin;
        for (int i = 0; i < ncols; i++) colw[i] = colmin[i] + (span ? extra * (colmax[i] - colmin[i]) / span : 0);
    }
    int cy = y + spacing;
    for (int r = 0; r < nrows; r++) {
        struct dom_node *row = rows[r];
        int row_bg = -1;
        if (row->style->has_background && !dark) row_bg = item(LI_RECT, x, cy, w, 0, row->style->background, row);
        int col = 0, cx = x + spacing, rowh = 0;
        struct { int bg, first, last, h; struct dom_node *n; } cells[MAXCOLS];
        int nc = 0;
        for (struct dom_node *c = row->first; c && nc < MAXCOLS; c = c->next) {
            if (c->type != DOM_ELEMENT || is_hidden(c) || col >= ncols) continue;
            int span = 1;
            const char *sa = dom_attr(c, "colspan");
            if (sa) { span = atoi(sa); if (span < 1) span = 1; if (span > ncols - col) span = ncols - col; }
            int cwid = 0;
            for (int k = 0; k < span; k++) cwid += colw[col + k] + (k ? spacing : 0);
            const struct css_style *st = c->style;
            int bg = st->has_background && !dark ? item(LI_RECT, cx, cy, cwid, 0, st->background, c) : -1;
            int pad = cpad >= 0 ? cpad : 0;
            int first = L->n;
            int pl = st->padding[3] * zoom + pad, pt = st->padding[0] * zoom + pad, pr = st->padding[1] * zoom + pad, pb = st->padding[2] * zoom + pad;
            int h = flow_bfc(c, cx + pl + st->border[3], cy + pt + st->border[0], cwid - pl - pr - st->border[1] - st->border[3], depth + 1);
            h += pt + pb + st->border[0] + st->border[2];
            if (st->height.unit == 'p' && st->height.v * zoom > h) h = st->height.v * zoom;
            if (st->min_height.unit == 'p' && st->min_height.v * zoom > h) h = st->min_height.v * zoom;
            cells[nc].bg = bg; cells[nc].first = first; cells[nc].last = L->n; cells[nc].h = h; cells[nc].n = c;
            nc++;
            if (h > rowh) rowh = h;
            cx += cwid + spacing;
            col += span;
        }
        for (int k = 0; k < nc; k++) {
            if (cells[k].bg >= 0) L->items[cells[k].bg].h = rowh;
            const struct css_style *st = cells[k].n->style;
            if (st->border[0] || st->border[1] || st->border[2] || st->border[3]) {
                /* (cell borders: around the whole cell height) */
            }
        }
        if (row_bg >= 0) L->items[row_bg].h = rowh;
        cy += rowh + spacing;
    }
    return cy - y;
}

/* ---------- Flex rows ---------- */
/* ---------- (Ed10 V4) Flexbox ----------
   Items in order (order:), each starting from its basis (flex-basis, else
   width, else its content's width); rows wrap into lines if flex-wrap
   says so; each line's room left over goes to the items that grow, or
   room missing is taken from those that shrink (no smaller than their
   content, unless min-width says so); then justify-content places them
   and align-items stretches or centres them in the line. A column stacks
   them, as wide as it is (or centred), and shares out a set height. */
static void stretch_box(int first, int last, struct dom_node *n, int top, int oldh, int newh);
#define FLEX_MAX 256
struct flex_work {
    struct dom_node *kids[FLEX_MAX];
    int mins[FLEX_MAX], maxs[FLEX_MAX], base[FLEX_MAX], size[FLEX_MAX], lo[FLEX_MAX], hi[FLEX_MAX];
    int first[FLEX_MAX], last[FLEX_MAX], top[FLEX_MAX], h[FLEX_MAX], mt[FLEX_MAX], mb[FLEX_MAX];
};
static int layout_flex_in(struct dom_node *n, int x, int y, int w, int depth, struct flex_work *fw);
static int layout_flex(struct dom_node *n, int x, int y, int w, int depth) {
    if (depth > 40) return layout_flow(n, x, y, w, depth);
    struct flex_work *fw = malloc(sizeof *fw);
    int h = fw ? layout_flex_in(n, x, y, w, depth, fw) : layout_flow(n, x, y, w, depth);
    free(fw);
    return h;
}
static int flex_align(const struct css_style *box, const struct css_style *item) {
    return item->align_self != FA_AUTO ? item->align_self : box->align_items;
}
/* Lays out one item (its outer width `ow`) at (x, y); its height (margins in). */
static int flex_item(struct flex_work *fw, int i, struct dom_node *box, int x, int y, int ow, int depth) {
    struct dom_node *c = fw->kids[i];
    int first = L->n, mt = 0, mb = 0, h;
    if (is_block(c) || c->style->display == D_INLINE_BLOCK || is_picture(c) || is_control(c)) {
        want_bfc = 1;
        force_node = c;
        h = layout_block(c, 0, 0, ow, depth + 1, &mt, &mb);
        force_node = 0;
        shift_items(first, x, y + mt);
    } else h = run_bfc(box, c, c->next, x, y, ow, depth + 1);
    fw->first[i] = first; fw->last[i] = L->n; fw->top[i] = y + mt; fw->h[i] = h; fw->mt[i] = mt; fw->mb[i] = mb;
    return h + mt + mb;
}
static void flex_stretch(struct flex_work *fw, int i, int newh) {
    if (newh <= fw->h[i]) return;
    stretch_box(fw->first[i], fw->last[i], fw->kids[i], fw->top[i], fw->h[i], newh);
    fw->h[i] = newh;
}
static int layout_flex_in(struct dom_node *n, int x, int y, int w, int depth, struct flex_work *fw) {
    const struct css_style *st = n->style;
    int nk = 0;
    for (struct dom_node *c = n->first; c; c = c->next) {
        if (c->type == DOM_TEXT) { const char *t = c->text; while (*t == ' ' || *t == '\n' || *t == '\t' || *t == '\r') t++; if (*t) return layout_flow(n, x, y, w, depth); continue; }
        if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
        if (nk == FLEX_MAX) return layout_flow(n, x, y, w, depth);
        fw->kids[nk++] = c;
    }
    if (!nk) return 0;
    for (int i = 1; i < nk; i++) {                                    /* order: (a stable sort) */
        struct dom_node *k = fw->kids[i];
        int j = i;
        while (j > 0 && fw->kids[j - 1]->style->order > k->style->order) { fw->kids[j] = fw->kids[j - 1]; j--; }
        fw->kids[j] = k;
    }
    if (st->freverse) for (int i = 0; i < nk / 2; i++) { struct dom_node *t = fw->kids[i]; fw->kids[i] = fw->kids[nk - 1 - i]; fw->kids[nk - 1 - i] = t; }
    int cg = st->col_gap * zoom, rg = st->row_gap * zoom;
    int fixed_h = st->height.unit == 'p' && st->height.v > 0 ? st->height.v * zoom : 0;
    int justify = st->justify;
    if (st->freverse && st->flex_row) justify = justify == FJ_START ? FJ_END : justify == FJ_END ? FJ_START : justify;

    if (!st->flex_row) {                                              /* ---- a column ---- */
        int cy = y, total = 0;
        for (int i = 0; i < nk; i++) {
            struct dom_node *c = fw->kids[i];
            const struct css_style *cs = c->style;
            int a = flex_align(st, cs), ow = w, cx = x;
            if (a != FA_STRETCH || cs->width.unit || is_picture(c) || is_control(c)) {   /* as wide as its content, placed across */
                int mn, mx;
                measure(c, &mn, &mx, 0);
                if (cs->width.unit == 'p') mx = cs->width.v * zoom + (cs->padding[1] + cs->padding[3] + cs->border[1] + cs->border[3] + cs->margin[1] + cs->margin[3]) * zoom;
                else if (cs->width.unit == '%') mx = w * cs->width.v / 100 + cs->width.add * zoom;
                ow = mx < w ? mx : w;
                if (ow < mn && mn < w) ow = mn;
                cx = x + (a == FA_CENTER ? (w - ow) / 2 : a == FA_END ? w - ow : 0);
            }
            int hh = flex_item(fw, i, n, cx, cy, ow, depth);
            cy += hh + (i + 1 < nk ? rg : 0);
            total = cy - y;
        }
        if (fixed_h > total) {                                        /* a set height: shared out, or placed */
            int extra = fixed_h - total, grow = 0;
            for (int i = 0; i < nk; i++) grow += fw->kids[i]->style->fgrow;
            int shift = 0;
            for (int i = 0; i < nk; i++) {
                if (shift) shift_range(fw->first[i], fw->last[i], 0, shift);
                fw->top[i] += shift;
                if (grow) {
                    int add = (int)((long)extra * fw->kids[i]->style->fgrow / grow);
                    if (add) { flex_stretch(fw, i, fw->h[i] + add); shift += add; }
                }
            }
            if (!grow && (justify == FJ_CENTER || justify == FJ_END)) {
                int d = justify == FJ_CENTER ? extra / 2 : extra;
                shift_range(fw->first[0], fw->last[nk - 1], 0, d);
            }
            total = fixed_h;
        }
        return total;
    }

    /* ---- a row ---- */
    long summin = 0;
    for (int i = 0; i < nk; i++) {
        struct dom_node *c = fw->kids[i];
        const struct css_style *cs = c->style;
        measure(c, &fw->mins[i], &fw->maxs[i], 0);
        int edge = (cs->padding[1] + cs->padding[3] + cs->border[1] + cs->border[3] + cs->margin[1] + cs->margin[3]) * zoom;
        int b;
        if (cs->basis.unit == 'p') b = cs->basis.v * zoom + edge;
        else if (cs->basis.unit == '%') b = w * cs->basis.v / 100 + cs->basis.add * zoom + edge;
        else if (cs->width.unit == 'p' && !is_picture(c)) b = cs->width.v * zoom + edge;
        else if (cs->width.unit == '%' && !is_picture(c)) b = w * cs->width.v / 100 + cs->width.add * zoom + edge;
        else b = fw->maxs[i];
        /* No smaller than its content (min-width: auto), unless min-width
           (or overflow) says it may be; no larger than max-width. */
        int lo = cs->min_width.unit == 'p' ? cs->min_width.v * zoom + edge : cs->bfc == 1 ? edge : fw->mins[i];
        int hi = cs->max_width.unit == 'p' && cs->max_width.v > 0 ? cs->max_width.v * zoom + edge : 1 << 28;
        if (cs->width.unit == 'p' && cs->basis.unit && cs->fgrow == 0 && cs->fshrink == 0) lo = hi = b;
        /* (Crimson can't cut text off with "...", so text is never squeezed
           below its longest word, whatever min-width says; pictures may be.) */
        if (!is_picture(c) && lo < fw->mins[i]) lo = fw->mins[i];
        if (lo > hi) lo = hi;
        if (b < lo) b = lo;
        if (b > hi) b = hi;
        fw->base[i] = b; fw->lo[i] = lo; fw->hi[i] = hi;
        summin += lo;
    }
    int wrap = st->fwrap || summin + (long)cg * (nk - 1) > w;          /* (too wide even at their smallest: wrapped, one under another) */
    int cy = y, height = 0;
    for (int start = 0; start < nk; ) {
        /* The line: as many as fit (at least one). */
        int end = start, used = 0;
        while (end < nk) {
            int add = fw->base[end] + (end > start ? cg : 0);
            if (wrap && end > start && used + add > w) break;
            used += add;
            end++;
        }
        /* Grow or shrink. */
        int free_ = w - used;
        for (int i = start; i < end; i++) fw->size[i] = fw->base[i];
        if (free_ > 0) {
            long grow = 0;
            for (int i = start; i < end; i++) grow += fw->kids[i]->style->fgrow;
            if (grow) for (int i = start; i < end; i++) {
                int add = (int)((long)free_ * fw->kids[i]->style->fgrow / grow);
                fw->size[i] += add;
                if (fw->size[i] > fw->hi[i]) fw->size[i] = fw->hi[i];
            }
        } else if (free_ < 0) {
            long weight = 0;
            for (int i = start; i < end; i++) weight += (long)fw->kids[i]->style->fshrink * fw->base[i];
            if (weight) for (int i = start; i < end; i++) {
                long cut = (long)(-free_) * fw->kids[i]->style->fshrink * fw->base[i] / weight;
                fw->size[i] -= (int)cut;
                if (fw->size[i] < fw->lo[i]) fw->size[i] = fw->lo[i];
            }
        }
        for (int i = start; i < end; i++) if (fw->size[i] > w) fw->size[i] = w;   /* (never wider than the line: what doesn't fit wraps inside it) */
        int sum = 0;
        for (int i = start; i < end; i++) sum += fw->size[i] + (i > start ? cg : 0);
        int left = w - sum, cnt = end - start, gap0 = 0, gapi = 0;
        if (left > 0) switch (justify) {
            case FJ_END: gap0 = left; break;
            case FJ_CENTER: gap0 = left / 2; break;
            case FJ_BETWEEN: if (cnt > 1) gapi = left / (cnt - 1); else gap0 = 0; break;
            case FJ_AROUND: gapi = left / cnt; gap0 = gapi / 2; break;
            case FJ_EVENLY: gapi = left / (cnt + 1); gap0 = gapi; break;
        }
        /* Lay them out, then make them the line's height. */
        int cx = x + gap0, lineh = 0;
        for (int i = start; i < end; i++) {
            int hh = flex_item(fw, i, n, cx, cy, fw->size[i], depth);
            if (hh > lineh) lineh = hh;
            cx += fw->size[i] + cg + gapi;
        }
        if (fixed_h && !wrap && cy == y && fixed_h > lineh) lineh = fixed_h;   /* (one line in a box of set height: the line is that tall) */
        for (int i = start; i < end; i++) {
            const struct css_style *cs = fw->kids[i]->style;
            int a = flex_align(st, cs), outer = fw->h[i] + fw->mt[i] + fw->mb[i];
            if (a == FA_STRETCH && !(cs->height.unit == 'p' && cs->height.v > 0) && !is_picture(fw->kids[i]) && !is_control(fw->kids[i]))
                flex_stretch(fw, i, lineh - fw->mt[i] - fw->mb[i]);
            else if ((a == FA_CENTER || a == FA_END) && outer < lineh) {
                int d = a == FA_CENTER ? (lineh - outer) / 2 : lineh - outer;
                shift_range(fw->first[i], fw->last[i], 0, d);
            }
        }
        cy += lineh + (end < nk ? rg : 0);
        height = cy - y;
        start = end;
    }
    return height;
}

/* ---------- Grids ----------
   grid-template-columns gives the columns; items fill them in order, row by
   row (grid-column: span N takes N); a row is as tall as its tallest item,
   and the items in it are stretched to that height (their backgrounds and
   borders, that is). */
#define GRID_COLS 32

/* Makes a box laid out `oldh` tall from `top` `newh` tall: its background and side borders longer, its bottom border lower. */
static void stretch_box(int first, int last, struct dom_node *n, int top, int oldh, int newh) {
    for (int i = first; i < last; i++) {
        struct layout_item *it = &L->items[i];
        if (it->node != n || it->kind != LI_RECT) continue;
        if (it->y == top && it->h == oldh) it->h = newh;
        else if (it->y > top && it->y + it->h == top + oldh) it->y += newh - oldh;
        if (it->y + it->h > L->height) L->height = it->y + it->h;
    }
}

static int grid_span_of(struct dom_node *c, int ncols) {
    int s = c->style->grid_span;
    if (s == 255 || s > ncols) s = ncols;
    return s < 1 ? 1 : s;
}

/* (kept off the stack: grids in grids in grids...) */
struct grid_work {
    int colw[GRID_COLS], colx[GRID_COLS], amin[GRID_COLS], amax[GRID_COLS];
    struct grid_cell { int first, last, top, h, mt, mb, block; struct dom_node *n; } cells[GRID_COLS];
};
static int layout_grid_in(struct dom_node *n, int x, int y, int w, int depth, struct dom_node **kids, int *pos, int nk, struct grid_work *gw);
static int layout_grid(struct dom_node *n, int x, int y, int w, int depth) {
    if (depth > 40) return layout_flow(n, x, y, w, depth);
    int nk = 0;
    for (struct dom_node *c = n->first; c; c = c->next) {
        if (c->type == DOM_TEXT) {                                   /* (loose text in a grid: just a block) */
            for (const char *t = c->text; t && *t; t++) if (*t != ' ' && *t != '\n' && *t != '\t' && *t != '\r') return layout_flow(n, x, y, w, depth);
            continue;
        }
        if (c->type == DOM_ELEMENT && !is_hidden(c)) nk++;
    }
    if (!nk) return 0;
    struct dom_node **kids = malloc((size_t)nk * sizeof *kids);
    int *pos = malloc((size_t)nk * 3 * sizeof *pos);
    struct grid_work *gw = calloc(1, sizeof *gw);
    int h = kids && pos && gw ? layout_grid_in(n, x, y, w, depth, kids, pos, nk, gw) : layout_flow(n, x, y, w, depth);
    free(kids); free(pos); free(gw);
    return h;
}

static int layout_grid_in(struct dom_node *n, int x, int y, int w, int depth, struct dom_node **kids, int *pos, int nk, struct grid_work *gw) {
    const struct css_style *st = n->style;
    int cg = st->col_gap * zoom, rg = st->row_gap * zoom;
    int k = 0;
    for (struct dom_node *c = n->first; c && k < nk; c = c->next) if (c->type == DOM_ELEMENT && !is_hidden(c)) kids[k++] = c;
    nk = k;
    int *pcol = pos, *prow = pos + nk, *pspan = pos + 2 * nk;
    /* How many columns. */
    int ncols;
    if (st->grid_min > 0) {
        int mw = st->grid_min * zoom;
        ncols = (w + cg) / (mw + cg);
        if (ncols < 1) ncols = 1;
        if (ncols > GRID_COLS) ncols = GRID_COLS;
        if (st->grid_fit) {                                          /* auto-fit: no empty columns */
            int total = 0;
            for (int i = 0; i < nk && total < ncols; i++) { int s = kids[i]->style->grid_span; total += s == 255 ? ncols : s > 1 ? s : 1; }
            if (total < ncols) ncols = total;
        }
    } else ncols = st->grid_n > GRID_COLS ? GRID_COLS : st->grid_n;
    if (ncols < 1) ncols = 1;
    /* Where each item goes: in order, row by row. */
    int col = 0, row = 0;
    for (int i = 0; i < nk; i++) {
        int s = grid_span_of(kids[i], ncols);
        if (col + s > ncols) { col = 0; row++; }
        pcol[i] = col; prow[i] = row; pspan[i] = s;
        col += s;
        if (col >= ncols) { col = 0; row++; }
    }
    /* How wide each column is. */
    int *colw = gw->colw, *colx = gw->colx;
    int room = w - cg * (ncols - 1);
    if (room < ncols) room = ncols;
    if (st->grid_min > 0) {
        for (int c = 0; c < ncols; c++) colw[c] = room / ncols;
    } else {
        int *amin = gw->amin, *amax = gw->amax;                    /* (zeroed by calloc) */
        int fixed = 0, frsum = 0, autosum = 0, autominsum = 0, nauto = 0;
        for (int c = 0; c < ncols; c++) if (st->grid_cols[c].unit == 'a')
            for (int i = 0; i < nk; i++) if (pcol[i] == c && pspan[i] == 1) {
                int a, b;
                measure(kids[i], &a, &b, 0);
                if (a > amin[c]) amin[c] = a;
                if (b > amax[c]) amax[c] = b;
            }
        for (int c = 0; c < ncols; c++) {
            const struct css_len *t = &st->grid_cols[c];
            colw[c] = 0;
            if (t->unit == 'p') { colw[c] = t->v * zoom; fixed += colw[c]; }
            else if (t->unit == '%') { colw[c] = w * t->v / 100 + t->add * zoom; fixed += colw[c]; }
            else if (t->unit == 'f') frsum += t->v;
            else { colw[c] = amax[c]; autosum += amax[c]; autominsum += amin[c]; nauto++; }
        }
        int left = room - fixed - autosum;
        if (left < 0 && nauto) {                                     /* not enough room: auto columns give way, down to their narrowest */
            int target = autosum + left;
            if (target < autominsum) target = autominsum;
            int span = autosum - autominsum;
            autosum = 0;
            for (int c = 0; c < ncols; c++) if (st->grid_cols[c].unit == 'a') {
                colw[c] = amin[c] + (span > 0 ? (int)((long)(amax[c] - amin[c]) * (target - autominsum) / span) : 0);
                autosum += colw[c];
            }
            left = room - fixed - autosum;
        }
        if (frsum) {
            if (left < 0) left = 0;
            for (int c = 0; c < ncols; c++) if (st->grid_cols[c].unit == 'f') colw[c] = (int)((long)left * st->grid_cols[c].v / frsum);
        } else if (nauto && left > 0) {
            for (int c = 0; c < ncols; c++) if (st->grid_cols[c].unit == 'a') colw[c] += left / nauto;
        }
    }
    for (int c = 0; c < ncols; c++) {
        if (colw[c] < 1) colw[c] = 1;
        colx[c] = c ? colx[c - 1] + colw[c - 1] + cg : x;
    }
    /* The rows. */
    int cy = y;
    struct grid_cell *cells = gw->cells;
    for (int i = 0; i < nk; ) {
        int r = prow[i], nc = 0, rowh = 0;
        for (; i < nk && prow[i] == r && nc < GRID_COLS; i++) {
            struct dom_node *c = kids[i];
            int c0 = pcol[i], s = pspan[i];
            int cx = colx[c0], cwid = colx[c0 + s - 1] + colw[c0 + s - 1] - cx;
            int first = L->n, h, mt = 0, mb = 0;
            int block = !is_picture(c) && !is_control(c);   /* (grid items are blocks, a <span> or <a> too) */
            if (block) {
                mt = c->style->margin[0] * zoom;
                want_bfc = 1;
                h = layout_block(c, cx, cy + mt, cwid, depth + 1, &mt, &mb);
            } else h = run_bfc(n, c, c->next, cx, cy, cwid, depth + 1);
            cells[nc].first = first; cells[nc].last = L->n; cells[nc].top = cy + mt; cells[nc].h = h;
            cells[nc].mt = mt; cells[nc].mb = mb; cells[nc].block = block; cells[nc].n = c;
            nc++;
            if (h + mt + mb > rowh) rowh = h + mt + mb;
        }
        for (int m = 0; m < nc; m++) {
            int newh = rowh - cells[m].mt - cells[m].mb;
            if (cells[m].block && !cells[m].n->style->height.unit && newh > cells[m].h)
                stretch_box(cells[m].first, cells[m].last, cells[m].n, cells[m].top, cells[m].h, newh);
        }
        cy += rowh;
        if (i < nk) cy += rg;
    }
    return cy - y;
}

/* ---------- The page ---------- */
void layout_page(struct layout *l, struct dom_node *doc, int width, int dk, int zm) {
    layout_free(l);
    L = l;
    dark = dk;
    zoom = zm < 1 ? 1 : zm;
    gen++;
    natoms = 0;
    L->width = width;
    L->background = dark ? 0x000000 : 0xFFFFFF;
    struct dom_node *html = dom_find(doc, "html"), *body = dom_find(doc, "body");
    if (!dark) {
        if (body && body->style && body->style->has_background) L->background = body->style->background;
        else if (html && html->style && html->style->has_background) L->background = html->style->background;
    }
    mark_blockish(doc);
    struct dom_node *root = html ? html : doc;
    FC = 0; fc_depth = 0;
    want_bfc = 0;
    if (!root->style) {                                    /* (a page with no <html>: lay out what's there) */
        flow_bfc(doc, 8 * zoom, 8 * zoom, width - 16 * zoom, 0);
        return;
    }
    int began = fc_begin();
    int mt, mb;
    int h = layout_block(root, 0, 0, width, 0, &mt, &mb);
    fc_end(began);
    if (h + mt + mb > L->height) L->height = h + mt + mb;
    /* (Ed9 V3.3) Absolute boxes with no positioned ancestor sit against the
       first screen; fixed ones against the window, wherever it scrolls. */
    if (!out_of_flow(root->style) && root->style->pos == POS_STATIC) {
        placing_initial = 1;
        place_out(doc, 0, 0, width, view_height, 0);
        placing_initial = 0;
    }
    place_fixed(doc, 0);
}
