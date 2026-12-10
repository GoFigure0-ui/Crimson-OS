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
       side; list items get a bullet or a number.
   Letters are Crimson OS's 8x16 font, 1, 2 or 3 times over for bigger text. */
#include <string.h>
#include <stdlib.h>
#include "web.h"
#include "dom.h"
#include "css.h"
#include "image.h"
#include "layout.h"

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
        int size = n > 65536 ? n : 65536;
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
    return n->type == DOM_ELEMENT && (!strcmp(n->tag, "input") || !strcmp(n->tag, "button") || !strcmp(n->tag, "select") || !strcmp(n->tag, "textarea"));
}
static int block_level(int d) { return d == D_BLOCK || d == D_LIST_ITEM || d == D_TABLE || d == D_FLEX || d == D_ROW_GROUP || d == D_ROW || d == D_CELL; }

/* An inline element that holds blocks is laid out as a block (n->flags bit 1, worked out once). */
#define F_BLOCKISH 1
static void mark_blockish(struct dom_node *root) {
    /* children before parents: walk the tree in order, then fix up parents going back up */
    for (struct dom_node *n = root; n; n = dom_next(n, root)) n->flags &= ~F_BLOCKISH;
    for (struct dom_node *n = root; n; n = dom_next(n, root)) {
        const struct css_style *st = style(n);
        if (!st || st->display == D_NONE) continue;
        if (block_level(st->display) && !is_control(n)) {
            for (struct dom_node *p = n->parent; p && p->type == DOM_ELEMENT && p->style && p->style->display == D_INLINE && !(p->flags & F_BLOCKISH); p = p->parent)
                p->flags |= F_BLOCKISH;
        }
    }
}
static int is_block(struct dom_node *n) {
    const struct css_style *st = style(n);
    if (!st) return 0;
    if (st->display == D_NONE) return 0;
    if (is_control(n) || !strcmp(n->tag, "img")) return 0;
    return block_level(st->display) || (n->flags & F_BLOCKISH);
}
static int is_hidden(struct dom_node *n) { const struct css_style *st = style(n); return st && st->display == D_NONE; }

/* ---------- Sizes of pictures and controls ---------- */
static int attr_px(struct dom_node *n, const char *name) {
    const char *v = dom_attr(n, name);
    if (!v) return 0;
    int x = 0;
    while (*v >= '0' && *v <= '9') { if (x < 100000) x = x * 10 + (*v - '0'); v++; }
    return *v == '%' ? 0 : x;
}

static void image_size(struct dom_node *n, int avail, int *w, int *h) {
    const struct css_style *st = n->style;
    int aw = attr_px(n, "width"), ah = attr_px(n, "height");
    if (st && st->width.unit == 'p' && st->width.v > 0) aw = st->width.v;
    else if (st && st->width.unit == '%') aw = avail * st->width.v / 100;
    if (st && st->height.unit == 'p' && st->height.v > 0) ah = st->height.v;
    int nw = n->image ? n->image->width : 0, nh = n->image ? n->image->height : 0;
    if (!aw && !ah) { aw = nw; ah = nh; }
    else if (aw && !ah) ah = nw ? aw * nh / nw : aw * 3 / 4;
    else if (!aw && ah) aw = nh ? ah * nw / nh : ah * 4 / 3;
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
    else if (st && st->width.unit == '%') *w = avail * st->width.v / 100;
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
    if (st->pre) longest = total;
    if (longest > *mn) *mn = longest;
    *mx += total + c;                                               /* (and a space after) */
}

static void measure_children(struct dom_node *n, int *mn, int *mx, int depth) {
    int line_max = 0, best_max = 0;
    for (struct dom_node *c = n->first; c; c = c->next) {
        if (c->type == DOM_TEXT) { const struct css_style *st = n->style; if (st) measure_text(c->text, st, mn, &line_max); continue; }
        if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
        int a = 0, b = 0;
        measure(c, &a, &b, depth + 1);
        if (a > *mn) *mn = a;
        if (is_block(c)) {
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
    if (!strcmp(n->tag, "img")) { int w, h; image_size(n, 2000, &w, &h); *mn = *mx = w; return; }
    if (is_control(n)) { int w, h; control_size(n, 2000, &w, &h); *mn = *mx = w; return; }
    if (st->display == D_TABLE || st->display == D_ROW_GROUP) {      /* rows: the widest row, cells side by side */
        for (struct dom_node *r = n->first; r; r = r->next) {
            if (r->type != DOM_ELEMENT || is_hidden(r)) continue;
            int a = 0, b = 0;
            measure(r, &a, &b, depth + 1);
            if (a > *mn) *mn = a;
            if (b > *mx) *mx = b;
        }
    } else if (st->display == D_ROW || (st->display == D_FLEX && st->flex_row)) {
        for (struct dom_node *c = n->first; c; c = c->next) {
            if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
            int a = 0, b = 0;
            measure(c, &a, &b, depth + 1);
            *mn += a; *mx += b;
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

static void shift_range(int from, int to, int dx, int dy) {
    for (int i = from; i < to; i++) {
        L->items[i].x += dx;
        L->items[i].y += dy;
        if (L->items[i].y + L->items[i].h > L->height) L->height = L->items[i].y + L->items[i].h;
    }
}
static void shift_items(int from, int dx, int dy) { shift_range(from, L->n, dx, dy); }

static void borders(const struct css_style *st, int x, int y, int w, int h, struct dom_node *n) {
    if (dark) {                                                      /* dark: thin grey lines only */
        for (int i = 0; i < 4; i++) if (st->border[i]) {
            if (i == 0) item(LI_RECT, x, y, w, 1, 0x444444, n);
            if (i == 2) item(LI_RECT, x, y + h - 1, w, 1, 0x444444, n);
            if (i == 3) item(LI_RECT, x, y, 1, h, 0x444444, n);
            if (i == 1) item(LI_RECT, x + w - 1, y, 1, h, 0x444444, n);
        }
        return;
    }
    if (st->border[0]) item(LI_RECT, x, y, w, st->border[0], st->border_color[0], n);
    if (st->border[2]) item(LI_RECT, x, y + h - st->border[2], w, st->border[2], st->border_color[2], n);
    if (st->border[3]) item(LI_RECT, x, y, st->border[3], h, st->border_color[3], n);
    if (st->border[1]) item(LI_RECT, x + w - st->border[1], y, st->border[1], h, st->border_color[1], n);
}

/* The box's width (border edge) and where it starts, from the room there is. */
static void box_width(struct dom_node *n, int avail, int *bx, int *bw, int shrink) {
    const struct css_style *st = n->style;
    int ml = st->margin[3] * zoom, mr = st->margin[1] * zoom;
    int pad = (st->padding[1] + st->padding[3] + st->border[1] + st->border[3]) * zoom;
    int w;
    if (st->width.unit == 'p' && st->width.v > 0) w = st->width.v * zoom + pad;
    else if (st->width.unit == '%') w = avail * st->width.v / 100;
    else if (shrink) { int a, b; measure(n, &a, &b, 0); w = b - (st->margin[1] + st->margin[3]); if (w > avail - ml - mr) w = avail - ml - mr; if (w < a - ml - mr) w = a - ml - mr; }
    else w = avail - ml - mr;
    if (st->max_width.unit == 'p' && st->max_width.v > 0 && w > st->max_width.v * zoom + pad) w = st->max_width.v * zoom + pad;
    if (st->max_width.unit == '%' && w > avail * st->max_width.v / 100) w = avail * st->max_width.v / 100;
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

/* Lays out block n in the room [x, x+avail) from y. Returns its height
   without margins; *margin_top/bottom say what they are (for collapsing). */
static int layout_block(struct dom_node *n, int x, int y, int avail, int depth, int *margin_top, int *margin_bottom) {
    const struct css_style *st = n->style;
    *margin_top = st->margin[0] * zoom;
    *margin_bottom = st->margin[2] * zoom;
    if (depth > 120) return 0;
    int bx, bw;
    box_width(n, avail, &bx, &bw, st->display == D_TABLE || st->floating);
    x += bx;
    int bt = st->border[0] * zoom, bb = st->border[2] * zoom, bl = st->border[3] * zoom, br = st->border[1] * zoom;
    int pt = st->padding[0] * zoom, pb = st->padding[2] * zoom, pl = st->padding[3] * zoom, pr = st->padding[1] * zoom;
    int bg = -1;
    if (st->has_background && !dark) bg = item(LI_RECT, x, y, bw, 0, st->background, n);
    int cx = x + bl + pl, cy = y + bt + pt, cw2 = bw - bl - br - pl - pr;
    if (cw2 < 8) cw2 = 8;
    int h;
    if (st->display == D_TABLE) h = layout_table(n, cx, cy, cw2, depth);
    else if (st->display == D_FLEX && st->flex_row) h = layout_flex(n, cx, cy, cw2, depth);
    else h = layout_flow(n, cx, cy, cw2, depth);
    if (st->height.unit == 'p' && st->height.v * zoom > h && strcmp(n->tag, "body") && strcmp(n->tag, "html")) h = st->height.v * zoom;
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
    if (bt || bb || bl || br) borders(st, x, y, bw, total, n);
    return total;
}

/* ---------- Lines of text and inline things ---------- */
enum { A_WORD, A_SPACE, A_BREAK, A_BOX };
struct atom {
    unsigned char kind, flags, scale;
    struct dom_node *node;              /* element (text: its parent) */
    const struct css_style *st;
    const unsigned char *s; int len;    /* A_WORD: code page 437 */
    int w, h;
    int first_item, last_item;          /* A_BOX: what was laid out for it (moved into place later) */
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
    if (!strcmp(n->tag, "img")) {
        int w, h;
        image_size(n, avail, &w, &h);
        a = new_atom(A_BOX);
        if (!a) return;
        a->node = n; a->st = st; a->w = w; a->h = h;
        a->first_item = L->n;
        if (!st->hidden) item(LI_IMAGE, 0, 0, w, h, 0, n);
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

static void inline_atoms(struct dom_node *n, int avail, int depth) {
    if (depth > 200) return;
    for (struct dom_node *c = n->first; c; c = c->next) {
        if (c->type == DOM_TEXT) { text_atoms(c); continue; }
        if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
        if (!strcmp(c->tag, "br")) { struct atom *a = new_atom(A_BREAK); if (a) { a->st = c->style; a->node = c; a->h = line_h(n->style ? n->style : c->style); } continue; }
        int d = c->style->display;
        if (!strcmp(c->tag, "img") || is_control(c) || d == D_INLINE_BLOCK || (block_level(d) && !(c->flags & F_BLOCKISH))) { box_atom(c, avail, depth); continue; }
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

/* Places atoms [from, to) as lines from y; returns the height used. */
static int place_lines(int from, int to, int x, int y, int w, int align) {
    int top = y, i = from;
    while (i < to) {
        while (i < to && atoms[i].kind == A_SPACE && !(atoms[i].flags & 1)) i++;   /* no space at a line's start */
        if (i >= to) break;
        int used = 0, j = i, lh = 0;
        while (j < to) {
            struct atom *a = &atoms[j];
            if (a->kind == A_BREAK) { if (!lh) lh = a->h; j++; break; }
            if (a->kind != A_SPACE && used + a->w > w && used > 0) break;
            if (a->kind == A_WORD && a->w > w && used == 0) {       /* a word longer than the line: cut it */
                int c8 = a->w / (a->len ? a->len : 1), fit = w / (c8 ? c8 : 1);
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
        while (k > i && atoms[k - 1].kind == A_SPACE && !(atoms[k - 1].flags & 1)) { trimmed -= atoms[k - 1].w; k--; }
        int dx = align == TA_CENTER ? (w - trimmed) / 2 : align == TA_RIGHT ? w - trimmed : 0;
        if (dx < 0) dx = 0;
        int cx = x + dx;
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
        i = j;
    }
    return top - y;
}

/* Inline content: everything from child `first` up to the next block (or the end). */
static int layout_inline_run(struct dom_node *parent, struct dom_node *first, struct dom_node *stop, int x, int y, int w, int depth) {
    int from = natoms;
    for (struct dom_node *c = first; c && c != stop; c = c->next) {
        if (c->type == DOM_TEXT) { text_atoms(c); continue; }
        if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
        if (!strcmp(c->tag, "br")) { struct atom *a = new_atom(A_BREAK); if (a) { a->st = c->style; a->node = c; a->h = line_h(parent->style); } continue; }
        int d = c->style->display;
        if (!strcmp(c->tag, "img") || is_control(c) || d == D_INLINE_BLOCK) { box_atom(c, w, depth); continue; }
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

static int layout_flow(struct dom_node *n, int x, int y, int w, int depth) {
    int cy = y, pending = 0, first = 1;
    struct dom_node *c = n->first;
    while (c) {
        if (c->type == DOM_ELEMENT && is_hidden(c)) { c = c->next; continue; }
        if (c->type == DOM_ELEMENT && is_block(c)) {
            int mt, mb, start = L->n;
            int h = layout_block(c, x, 0, w, depth + 1, &mt, &mb);
            int gap = first ? mt : (mt > pending ? mt : pending);
            if (first && !strcmp(n->tag, "body")) gap = mt;
            shift_items(start, 0, cy + gap);
            cy += gap + h;
            pending = mb;
            first = 0;
            c = c->next;
            continue;
        }
        struct dom_node *stop = c;
        while (stop && !(stop->type == DOM_ELEMENT && !is_hidden(stop) && is_block(stop))) stop = stop->next;
        int h = layout_inline_run(n, c, stop, x, cy + (first ? 0 : pending), w, depth);
        if (h) { cy += (first ? 0 : pending) + h; pending = 0; first = 0; }
        c = stop;
    }
    return cy - y + pending;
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
            int h = layout_flow(c, cx + pl + st->border[3], cy + pt + st->border[0], cwid - pl - pr - st->border[1] - st->border[3], depth + 1);
            h += pt + pb + st->border[0] + st->border[2];
            if (st->height.unit == 'p' && st->height.v * zoom > h) h = st->height.v * zoom;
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
static int layout_flex_in(struct dom_node *n, int x, int y, int w, int depth, struct dom_node **kids, int *mins, int *maxs, int *widths);
static int layout_flex(struct dom_node *n, int x, int y, int w, int depth) {
    if (depth > 40) return layout_flow(n, x, y, w, depth);
    struct dom_node **kids = malloc(64 * sizeof *kids);
    int *nums = malloc(3 * 64 * sizeof *nums);
    int h = kids && nums ? layout_flex_in(n, x, y, w, depth, kids, nums, nums + 64, nums + 128) : layout_flow(n, x, y, w, depth);
    free(kids); free(nums);
    return h;
}
static int layout_flex_in(struct dom_node *n, int x, int y, int w, int depth, struct dom_node **kids, int *mins, int *maxs, int *widths) {
    int nk = 0;
    for (struct dom_node *c = n->first; c && nk < 64; c = c->next) {
        if (c->type == DOM_TEXT) { const char *t = c->text; while (*t == ' ' || *t == '\n' || *t == '\t' || *t == '\r') t++; if (*t) return layout_flow(n, x, y, w, depth); continue; }
        if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
        kids[nk] = c;
        measure(c, &mins[nk], &maxs[nk], 0);
        nk++;
    }
    if (!nk) return 0;
    int summax = 0, summin = 0;
    for (int i = 0; i < nk; i++) { summax += maxs[i]; summin += mins[i]; }
    if (summin > w) return layout_flow(n, x, y, w, depth);       /* won't fit side by side: one under another */
    for (int i = 0; i < nk; i++) {
        if (summax <= w) widths[i] = maxs[i];
        else widths[i] = mins[i] + (summax > summin ? (w - summin) * (maxs[i] - mins[i]) / (summax - summin) : 0);
    }
    int align = n->style->align;
    int used = 0;
    for (int i = 0; i < nk; i++) used += widths[i];
    int cx = x + (align == TA_CENTER ? (w - used) / 2 : align == TA_RIGHT ? w - used : 0), maxh = 0;
    for (int i = 0; i < nk; i++) {
        int first = L->n, mt, mb, h;
        if (is_block(kids[i]) || kids[i]->style->display == D_INLINE_BLOCK) {
            h = layout_block(kids[i], 0, 0, widths[i], depth + 1, &mt, &mb);
            shift_items(first, cx, y + mt);
            h += mt + mb;
        } else {
            h = layout_inline_run(n, kids[i], kids[i]->next, cx, y, widths[i], depth + 1);
        }
        if (h > maxh) maxh = h;
        cx += widths[i];
    }
    return maxh;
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
    if (!root->style) {                                    /* (a page with no <html>: lay out what's there) */
        layout_flow(doc, 8 * zoom, 8 * zoom, width - 16 * zoom, 0);
        return;
    }
    int mt, mb;
    int h = layout_block(root, 0, 0, width, 0, &mt, &mb);
    if (h + mt + mb > L->height) L->height = h + mt + mb;
}
