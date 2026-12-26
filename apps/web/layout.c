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
static int out_of_flow(const struct css_style *st);
/* Is it what its absolute descendants are placed against? (a positioned box, or one moved by transform) */
static int holds(const struct css_style *st) { return st->pos != POS_STATIC || st->tx.unit || st->ty.unit; }

struct layout_block { struct layout_block *next; int used, size; unsigned char data[]; };

static struct layout *L;
static int dark, zoom, gen = 1;

/* ---------- (Ed10 V9) Layers ----------
   Every positioned box (and one with a z-index, or moved by transform) is
   a layer: what's in it is drawn together, over the ordinary flow or, with
   a negative z-index, under it. One with a z-index (or a transform, or
   fixed) is a "context": layers in it are ordered among themselves only.
   Items note their layer as they're made; layers_order() puts them in
   drawing order at the end. The first layer is the page. */
struct layer { struct dom_node *n; int parent; short z; unsigned char ctx; };
static struct layer *layers;
static int nlayers, layers_room, cur_layer, cur_ctx;
static int cur_clip;                            /* the LI_CLIP item (+ 1) around what's being laid out; 0 = none */

static int layer_new(struct dom_node *n, int z, int ctx) {
    if (nlayers >= 65535) return cur_layer;
    if (nlayers == layers_room) {
        int room = layers_room ? layers_room * 2 : 256;
        struct layer *m = realloc(layers, (size_t)room * sizeof *m);
        if (!m) return cur_layer;
        layers = m; layers_room = room;
    }
    layers[nlayers] = (struct layer){ n, cur_ctx, (short)z, (unsigned char)ctx };
    return nlayers++;
}

/* ---------- Output ---------- */
static int item(int kind, int x, int y, int w, int h, unsigned color, struct dom_node *node) {
    if (!(L->n & 127) && css_breathe) css_breathe();            /* (Ed10 V9: the page can be scrolled meanwhile, as it was laid out before) */
    if (L->n == L->room) {
        int room = L->room ? L->room * 2 : 1024;
        struct layout_item *m = realloc(L->items, (size_t)room * sizeof *m);
        if (!m) return -1;
        L->items = m; L->room = room;
    }
    struct layout_item *it = &L->items[L->n];
    memset(it, 0, sizeof *it);
    it->layer = (unsigned short)cur_layer; it->clip = cur_clip;
    it->kind = (unsigned char)kind; it->x = x; it->y = y; it->w = w; it->h = h; it->color = color; it->node = node;
    it->unseen = kind == LI_IMAGE && node && node->style && node->style->transparent;   /* (loaded all the same: many a page waits for that to fade it in) */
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
    free(l->clips);
    memset(l, 0, sizeof *l);
}

/* ---------- Text sizes ---------- */
static int scale_of(const struct css_style *st) {
    int s = st->size >= 40 ? 3 : st->size >= 23 ? 2 : 1;
    return s * zoom;
}
static int cw(const struct css_style *st) { return 8 * scale_of(st); }
static int text_h(const struct css_style *st) { return 18 * scale_of(st); }
static int line_h(const struct css_style *st) { int h = text_h(st); return st->line * zoom > h ? st->line * zoom : h; }   /* (Ed10 V9: line-height, when it's a tall one) */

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
/* (Ed10 V9) An absolute picture that shares its box with one in the flow (an icon over a photo, a grey
   stand-in under it): it's put where it says. F_UNDER: the stand-in, as wide as the box and before the
   photo: under it, so it never hides it. */
#define F_PINPIC 2
#define F_UNDER 4
/* A box whose shape comes from padding in % (its own, or its ::before's or ::after's): "56.25%" is 16:9. */
static int shaped(const struct dom_node *b) {
    if (b->style->pad_pct[0] || b->style->pad_pct[2]) return 1;
    for (int i = 0; i < 2; i++) if (b->gen[i] && b->gen_on[i] && (b->gen[i]->style->pad_pct[0] || b->gen[i]->style->pad_pct[2])) return 1;
    return 0;
}
static void pin_picture(struct dom_node *n) {
    struct dom_node *cb = n->parent;
    for (int up = 0; cb && cb->type == DOM_ELEMENT && cb->style && cb->style->pos == POS_STATIC && up < 3; up++) cb = cb->parent;
    if (!cb || cb->type != DOM_ELEMENT || !cb->style || cb->style->pos == POS_STATIC) return;
    if (shaped(cb)) { n->flags |= F_PINPIC; return; }
    int seen = 0, after = 0;
    for (struct dom_node *k = dom_next(cb, cb); k && seen < 40; k = dom_next(k, cb), seen++) {
        if (k == n) { after = 1; continue; }
        if (k->type != DOM_ELEMENT || !k->style || k->style->display == D_NONE || strcmp(k->tag, "img") || out_of_flow(k->style)) continue;
        n->flags |= F_PINPIC;
        const struct css_style *st = n->style;
        if (after && !st->zset && st->width.unit == '%' && st->width.v >= 100 && !strcmp(n->tag, "img")) n->flags |= F_UNDER;
        return;
    }
}
static void mark_blockish(struct dom_node *root) {
    /* children before parents: walk the tree in order, then fix up parents going back up */
    int ord = 0;
    for (struct dom_node *n = root; n; n = dom_next(n, root)) { n->flags &= ~(F_BLOCKISH | F_PINPIC | F_UNDER); n->static_item = 0; n->ord = ord++; n->box_w = n->box_h = 0; if (n->type == DOM_ELEMENT && n->style) for (int i = 0; i < 4; i++) if (n->style->pad_pct[i]) n->style->padding[i] = 0; }
    for (struct dom_node *n = root; n; n = dom_next(n, root)) {
        const struct css_style *st = style(n);
        if (!st || st->display == D_NONE) continue;
        if (st->pos == POS_ABSOLUTE && is_picture(n)) pin_picture(n);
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
/* (Ed10 V9) A <video> too: its poster, or a box that says what it is. */
static int is_picture(struct dom_node *n) { return !strcmp(n->tag, "img") || !strcmp(n->tag, "svg") || !strcmp(n->tag, "video"); }
/* (Absolute pictures stay in the flow, as before V3.3: news sites pin their
   photos inside boxes of a set shape, which aspect-ratio and object-fit
   already handle, and a photo pinned against the wrong box covers the page.) */
static int pinned(struct dom_node *n, const struct css_style *st) {
    return out_of_flow(st) && !(st->pos == POS_ABSOLUTE && is_picture(n) && !(n->flags & F_PINPIC));
}
static int is_hidden(struct dom_node *n) { const struct css_style *st = style(n); return st && (st->display == D_NONE || pinned(n, st)); }

/* (Ed10 V9) The children a flex box or a grid lays out: those of one with display: contents count as its own. */
static struct dom_node *kid_after(struct dom_node *n, struct dom_node *c) {
    while (c && !c->next && c->parent && c->parent != n) c = c->parent;
    return c ? c->next : 0;
}
static int no_box(const struct dom_node *c) { return c->type == DOM_ELEMENT && c->style && c->style->contents && c->style->display == D_INLINE; }
static struct dom_node *kid_at(struct dom_node *n, struct dom_node *c) {
    while (c && no_box(c)) c = c->first ? c->first : kid_after(n, c);
    return c;
}
static struct dom_node *kid_first(struct dom_node *n) { return kid_at(n, n->first); }
static struct dom_node *kid_next(struct dom_node *n, struct dom_node *c) { return kid_at(n, kid_after(n, c)); }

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
    return aw > 0 && ah > 0 ? (long)aw * 1000 / ah : !strcmp(n->tag, "video") ? 1778 : 0;
}

static int measuring;                           /* (Ed10 V9: no width to take a % of yet, so sizes in % don't count) */
static void image_size(struct dom_node *n, int avail, int *w, int *h) {
    const struct css_style *st = n->style;
    int aw = attr_px(n, "width"), ah = attr_px(n, "height");
    int svg = !strcmp(n->tag, "svg");
    if (svg) svg_natural_size(n, &aw, &ah);                       /* (width/height, else its viewBox) */
    int css_w = 0, css_h = 0;                                     /* (sizes from the styles win over the attributes) */
    if (st && st->width.unit == 'p' && st->width.v > 0) css_w = st->width.v;
    else if (st && st->width.unit == '%' && !measuring) css_w = css_pct(&st->width, avail, zoom ? zoom : 1) / (zoom ? zoom : 1);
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
    if ((!aw || !ah) && !strcmp(n->tag, "video")) { aw = 300; ah = 169; }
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
    else if (st && st->width.unit == '%' && !measuring) *w = css_pct(&st->width, avail, z);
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
static void pad_px(struct dom_node *n, int base);

/* (Ed9 V3.3) Loose text in a flex box: it's laid out as ordinary lines. */
static int has_text(struct dom_node *n) {
    for (struct dom_node *c = n->first; c; c = c->next)
        if (c->type == DOM_TEXT && c->text)
            for (const char *t = c->text; *t; t++) if (*t != ' ' && *t != '\n' && *t != '\t' && *t != '\r') return 1;
    return 0;
}

static int solo_edge(struct dom_node *c);                       /* solo_edge fwd */
static int blank(struct dom_node *t) { const char *s = t->text; if (t->type != DOM_TEXT || !s) return 1; while (*s == ' ' || *s == '\n' || *s == '\t' || *s == '\r' || *s == '\f') s++; return !*s; }
static void measure_text(const char *s, const struct css_style *st, int *mn, int *mx) {
    int c = cw(st), word = 0, total = 0, sp = 0, longest = 0;
    for (const unsigned char *p = (const unsigned char *)s, *e = p + strlen(s); p < e; ) {
        if (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r') {
            p++;
            if (word) { if (word > longest) longest = word; total += word; word = 0; sp = 1; }
            continue;
        }
        char one[2];
        int k = (int)strlen(web_spell(web_next_char(&p, e), one));
        if (!k) continue;
        if (sp && total) total += c;
        sp = 0;
        word += c * k;
    }
    if (word) { if (word > longest) longest = word; total += word; }
    if (st->pre || st->nowrap) longest = total;               /* (nowrap: one line, Ed9 V3.3) */
    if (longest > *mn) *mn = longest;
    *mx += total + c;                                               /* (and a space after) */
}

static struct dom_node *run_last(struct dom_node *c) {
    struct dom_node *l = c;
    for (; c && (c->type == DOM_TEXT || c->type == DOM_COMMENT); c = c->next) if (c->type == DOM_TEXT) l = c;
    return l;
}
static void measure_run(struct dom_node *c, const struct css_style *st, int *mn, int *mx) {
    struct dom_node *e = run_last(c)->next;
    size_t len = 0;
    for (struct dom_node *t = c; t != e; t = t->next) if (t->type == DOM_TEXT && t->text) len += strlen(t->text);
    char *b = run_last(c) != c ? malloc(len + 1) : 0;
    if (!b) { measure_text(c->text, st, mn, mx); return; }
    len = 0;
    for (struct dom_node *t = c; t != e; t = t->next) if (t->type == DOM_TEXT && t->text) { size_t k = strlen(t->text); memcpy(b + len, t->text, k); len += k; }
    b[len] = 0;
    measure_text(b, st, mn, mx);
    free(b);
}
static void measure_children(struct dom_node *n, int *mn, int *mx, int depth) {
    int line_max = 0, best_max = 0;
    for (struct dom_node *c = n->first; c; c = c->next) {
        if (c->type == DOM_TEXT) { const struct css_style *st = n->style; if (st && !st->closed_details) measure_text(c->text, st, mn, &line_max); continue; }
        if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
        int a = 0, b = 0;
        measure(c, &a, &b, depth + 1);
        if (is_control(c) && b) { a += 2 * zoom; b += 2 * zoom; }   /* (Ed10 V9: what box_atom puts around these) */
        else if (is_picture(c) && b) { int e = (c->style->border[1] + c->style->border[3] + c->style->padding[1] + c->style->padding[3]) * zoom; if (a) a += e; b += e; }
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

/* ---------- (Ed10 V9) What a grid or flex box is ---------- */
static int is_flex(const struct css_style *st) { return st->display == D_FLEX || (st->display == D_INLINE_BLOCK && st->inline_flex); }
/* The columns grid-template-areas names (its first row's words), and its rows. */
static int areas_size(const char *a, int *rows) {
    int cols = 0, r = 0;
    while (a && *a) {
        while (*a && *a != '"' && *a != '\'') a++;
        if (!*a) break;
        char q = *a++;
        int k = 0;
        while (*a && *a != q) {
            while (*a == ' ' || *a == '\t' || *a == '\n' || *a == '\r') a++;
            if (!*a || *a == q) break;
            k++;
            while (*a && *a != q && *a != ' ' && *a != '\t' && *a != '\n' && *a != '\r') a++;
        }
        if (*a) a++;
        r++;
        if (k > cols) cols = k;
    }
    *rows = r;
    return cols;
}
/* Where area `name` is: its first and last lines (from 1). 0 = there's none by that name. */
static int area_find(const char *a, unsigned name, int *c0, int *c1, int *r0, int *r1) {
    int r = 0, found = 0;
    while (a && *a) {
        while (*a && *a != '"' && *a != '\'') a++;
        if (!*a) break;
        char q = *a++;
        int k = 0;
        while (*a && *a != q) {
            while (*a == ' ' || *a == '\t' || *a == '\n' || *a == '\r') a++;
            if (!*a || *a == q) break;
            const char *w = a;
            while (*a && *a != q && *a != ' ' && *a != '\t' && *a != '\n' && *a != '\r') a++;
            if (css_name_hash(w, (int)(a - w)) == name) {
                if (!found) { *c0 = k + 1; *c1 = k + 2; *r0 = r + 1; *r1 = r + 2; found = 1; }
                if (k + 1 < *c0) *c0 = k + 1;
                if (k + 2 > *c1) *c1 = k + 2;
                if (r + 2 > *r1) *r1 = r + 2;
            }
            k++;
        }
        if (*a) a++;
        r++;
    }
    return found;
}
/* Is n laid out as a grid? (One with no columns, and nothing placed in it, is a stack of blocks: the ordinary flow.) */
static int is_grid(struct dom_node *n) {
    const struct css_style *st = n->style;
    if (!st->grid || st->display == D_TABLE) return 0;
    if (st->grid_n || st->grid_min > 0 || st->grid_areas || st->grid_flow_col) return 1;
    for (struct dom_node *c = kid_first(n); c; c = kid_next(n, c))
        if (c->type == DOM_ELEMENT && c->style && !is_hidden(c) && (c->style->gcs || c->style->grs || c->style->gce || c->style->gre)) return 1;
    return 0;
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
    if (n->type == DOM_TEXT) { measure_run(n, n->parent->style, mn, mx); if (*mx > *mn) *mx -= cw(n->parent->style); return; }   /* (loose text in a flex box: an item) */
    if (is_picture(n) || is_control(n)) {
        int w, h;
        measuring = 1;
        if (is_picture(n)) image_size(n, 2000, &w, &h); else control_size(n, 2000, &w, &h);
        measuring = 0;
        *mx = w;
        *mn = st->width.unit == '%' || st->max_width.unit == '%' ? 0 : w;      /* (one sized by its box can be as narrow as the box) */
        return;
    }
    if (st->display == D_TABLE || st->display == D_ROW_GROUP) {      /* rows: the widest row, cells side by side */
        for (struct dom_node *r = n->first; r; r = r->next) {
            if (r->type != DOM_ELEMENT || is_hidden(r)) continue;
            int a = 0, b = 0;
            measure(r, &a, &b, depth + 1);
            if (a > *mn) *mn = a;
            if (b > *mx) *mx = b;
        }
    } else if (st->grid && (st->grid_n || st->grid_min > 0 || st->grid_areas) && st->display != D_TABLE) {
        /* a grid: its columns side by side (fixed ones as given, the rest as wide as the widest item) */
        int imn = 0, imx = 0, arows = 0;
        int k = st->grid_n ? st->grid_n : st->grid_areas ? areas_size(st->grid_areas, &arows) : 1;
        if (st->grid_min > 0) {                                      /* (Ed10 V9) as many as fit in its width, or max-width; else one, as CSS says */
            int kids = 0, given = st->width.unit == 'p' ? st->width.v : st->max_width.unit == 'p' ? st->max_width.v : 0;
            for (struct dom_node *c = kid_first(n); c; c = kid_next(n, c)) if (c->type == DOM_ELEMENT && !is_hidden(c)) { const struct css_style *cs = c->style; kids += cs->gcs && cs->gce < 0 ? 32 : cs->gcs > 0 && cs->gce > cs->gcs ? cs->gce - cs->gcs : cs->grid_span > 1 ? cs->grid_span : 1; }
            k = given && !st->grid_minp ? (given + st->col_gap) / (st->grid_min + st->col_gap) : 1;
            if (st->grid_fit && k > kids) k = kids;
            if (k > 32) k = 32;
        }
        if (k < 1) k = 1;
        for (struct dom_node *c = kid_first(n); c; c = kid_next(n, c)) {
            if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
            int a = 0, b = 0;
            measure(c, &a, &b, depth + 1);
            /* (Ed10 V9) one over several columns needs only its share from each */
            const struct css_style *cs = c->style;
            int span = cs->grid_span ? cs->grid_span : cs->gcs > 0 && cs->gce > cs->gcs ? cs->gce - cs->gcs : cs->gcs && cs->gce < 0 ? k : 1, c0, c1, r0, r1;
            if (cs->area && st->grid_areas && area_find(st->grid_areas, cs->area, &c0, &c1, &r0, &r1)) span = c1 - c0;
            if (span > k) span = k;
            if (span > 1) { a = (a + span - 1) / span; b = (b + span - 1) / span; }
            if (a > imn) imn = a;
            if (b > imx) imx = b;
        }
        int gap = st->col_gap * zoom * (k - 1);
        for (int i = 0; i < k; i++) {
            const struct css_len *t = st->grid_n ? &st->grid_cols[i] : 0;
            if (t && t->unit == 'p') { *mn += t->v * zoom; *mx += t->v * zoom; }
            else if (t && t->unit == 'm') { *mn += t->add * zoom; *mx += t->v * zoom; }
            else if (t && t->unit == 'i') { *mn += imn; *mx += imn; }
            else if (t && t->unit == 'x') { *mn += imx; *mx += imx; }
            else if (t && t->unit == 'F') { int f = t->v * zoom; *mn += imn; *mx += imx < f ? imx : imn > f ? imn : f; }
            else if (t && t->unit != '%' && t->add > 1) { int g = (t->add - 1) * zoom; *mn += g; *mx += imx > g ? imx : g; }
            else if (!t && st->grid_min > 0) { int g = st->grid_min * zoom; *mn += imn > g ? imn : g; *mx += imx > g ? imx : g; }
            else { *mn += imn; *mx += imx; }
        }
        if (st->grid_min > 0) { *mn /= k; gap = 0; *mx += st->col_gap * zoom * (k - 1); }   /* (its least: one column) */
        *mn += gap; *mx += gap;
    } else if (st->display == D_ROW || (is_flex(st) && st->flex_row) || (st->grid && st->grid_flow_col && !has_text(n))) {
        for (struct dom_node *c = kid_first(n); c; c = kid_next(n, c)) {
            int a = 0, b = 0;
            if (c->type == DOM_TEXT && is_flex(st) && !blank(c)) { const struct css_style *ts = c->parent->style; measure_run(c, ts, &a, &b); if (b > a) b -= cw(ts); c = run_last(c); }
            else {
                if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
                measure(c, &a, &b, depth + 1);
                if (is_flex(st) && (is_picture(c) || is_control(c))) { int e = solo_edge(c); a += e; b += e; }   /* (measure() leaves out what's around these) */
            }
            if (st->fwrap) { if (a > *mn) *mn = a; } else *mn += a;   /* (Ed10 V4) a wrapping row is as narrow as its widest item */
            *mx += b;
        }
        if (st->display != D_ROW && st->col_gap) {                   /* (Ed10 V9) and the gaps between them */
            int k = -1;
            for (struct dom_node *c = kid_first(n); c; c = kid_next(n, c)) if (c->type == DOM_ELEMENT ? !is_hidden(c) : is_flex(st) && !blank(c)) { k++; if (c->type == DOM_TEXT) c = run_last(c); }
            if (k > 0) { *mx += k * st->col_gap * zoom; if (!st->fwrap) *mn += k * st->col_gap * zoom; }
        }
    } else measure_children(n, mn, mx, depth);
    if (st->width_fit == 3) *mx = *mn;                             /* (Ed10 V9: width: min-content) */
    if (st->container) *mn = *mx = 0;                              /* (size containment: as if it were empty, or @container would chase its own tail) */
    int extra = box_extra(st) * zoom, in = 0;                    /* (Ed10 V9: x zoom) */
    if (st->border_box) for (int k = 1; k < 4; k += 2) if (st->pad_pct[k]) in += st->padding[k] * zoom;
    if (st->width.unit == 'p' && st->width.v > 0) { *mn = *mx = st->width.v * zoom > in ? st->width.v * zoom - in : 0; }
    if (st->min_width.unit == 'p' && st->min_width.v * zoom > *mn) *mn = st->min_width.v * zoom;
    if (st->max_width.unit == 'p' && st->max_width.v > 0 && *mx > st->max_width.v * zoom - in) *mx = st->max_width.v * zoom > in ? st->max_width.v * zoom - in : 0;
    /* (Ed10 V9) the px part of a min(100%, 640px) or max(50%, 200px) counts, whatever the box turns out to be */
    if (st->width.unit == '%' && (st->width.lim & 1) && *mn < st->width.lo * zoom - extra) *mn = st->width.lo * zoom - extra;
    if (st->width.unit == '%' && (st->width.lim & 2) && *mx > st->width.hi * zoom - extra) *mx = st->width.hi * zoom - extra;
    if (st->max_width.unit == '%' && (st->max_width.lim & 2) && *mx > st->max_width.hi * zoom - extra) *mx = st->max_width.hi * zoom - extra;
    if (*mx < *mn) *mx = *mn;
    *mn += extra; *mx += extra;
    if (*mn < 0) *mn = 0;
    if (*mx < 0) *mx = 0;
    (void)measures;
}

/* ---------- Blocks ---------- */
static int off_px(const struct css_len *l, int base);
static int want_shrink;                         /* (Ed10 V9: set just before layout_block: "as wide as its content", an inline-block) */
static int layout_block(struct dom_node *n, int x, int y, int avail, int depth, int *margin_top, int *margin_bottom);
static int layout_flow(struct dom_node *n, int x, int y, int w, int depth);
static void place_out(struct dom_node *cb, int x0, int y0, int w0, int h0, int depth);
static int run_bfc(struct dom_node *parent, struct dom_node *first, struct dom_node *stop, int x, int y, int w, int depth);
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
static int only_container(struct dom_node *n);
/* (Ed10 V9) A box pinned top and bottom: this tall (its whole box). flex_tall: the same, for a flex box's inside. */
static struct dom_node *tall_node;
static int tall_h, flex_tall;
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
    if (st->border_box) for (int i = 1; i < 4; i += 2) if (st->pad_pct[i]) pad -= st->padding[i] * zoom;   /* (px widths: settle() took the px padding off, but couldn't know this) */
    if (st->width.unit == 'p' && st->width.v > 0) w = st->width.v * zoom + pad;
    else if (st->width.unit == '%') w = css_pct(&st->width, avail, zoom);
    else if (st->width_fit == 1 || st->width_fit == 3) { int a, b; measure(n, &a, &b, 0); w = (st->width_fit == 1 ? b : a) - ml - mr; }
    else if (shrink || st->width_fit == 2) { int a, b; measure(n, &a, &b, 0); w = b - ml - mr; if (w > avail - ml - mr) w = avail - ml - mr; if (w < a - ml - mr) w = a - ml - mr; if (w - pad < 8 * zoom && only_container(n)) w = avail - ml - mr; }
    else w = avail - ml - mr;
    if (st->max_width.unit == 'p' && st->max_width.v > 0 && w > st->max_width.v * zoom + pad) w = st->max_width.v * zoom + pad;
    if (st->max_width.unit == '%') { int hi = css_pct(&st->max_width, avail, zoom) + (st->border_box ? 0 : pad); if (w > hi) w = hi; }   /* (Ed10 V9: without border-box it's of what's inside the padding: BBC's columns) */
    if (st->min_width.unit == 'p' && w < st->min_width.v * zoom) w = st->min_width.v * zoom;
    if (st->min_width.unit == '%') { int lo = css_pct(&st->min_width, avail, zoom); if (w < lo) w = lo; }   /* (Ed10 V9) */
    if (st->min_fit && w < avail - ml - mr) {                        /* (Ed10 V9) min-width: fit-content: no narrower than what's in it, as far as there's room (BBC's columns) */
        int a, b;
        measure(n, &a, &b, 0);
        int lo = (st->min_fit == 3 ? a : b) - ml - mr;
        if (w < lo) w = lo;                                       /* (never wider than the room: below) */
    }
    if (w > avail - ml - mr && !(st->width.unit == 'p') && st->width_fit != 1 && st->width_fit != 3) w = avail - ml - mr;
    if (w < 0) w = 0;
    int left = ml;
    if ((st->margin_auto & 3) == 3) left = (avail - w) / 2;
    else if (st->margin_auto & 1) left = avail - w - mr;
    if (left < 0 && ml >= 0) left = 0;
    *bx = left; *bw = w;
}

/* (Ed10 V9) A box that's as wide as what's in it, and what's in it is a container (container-type:
   inline-size, which measures as empty): nobody means a box of no width, so it takes the room there is. */
static int only_container(struct dom_node *n) {
    int left = 60;
    for (struct dom_node *k = n; k && left--; k = dom_next(k, n))
        if (k->type == DOM_ELEMENT && k->style && k->style->container && k->style->display != D_NONE && k->first) return 1;
    return 0;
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

/* Lays out block n in the room [x, x+avail) from y. Returns its height
   without margins; *margin_top/bottom say what they are (for collapsing). */
static int pct_base; /* (set just before layout_block: what a % of padding is of, if not `avail`) */
static void pad_px(struct dom_node *n, int base) {
    struct css_style *st = n->style;
    for (int i = 0; i < 4; i++) if (st->pad_pct[i]) {
        short p = (short)((long)base * st->pad_pct[i] / 10000 / zoom);
        if (p != st->padding[i]) { st->padding[i] = p; n->mgen = 0; }
    }
}
/* (Ed10 V9) How tall the inside of a box is, if its styles say (0: as tall as what's in it): in px, a % of one
   that's known, or stretched in a row that is. */
static int known_h(const struct dom_node *n, int deep) {
    if (deep > 8 || !n || n->type != DOM_ELEMENT || !n->style || !strcmp(n->tag, "body") || !strcmp(n->tag, "html")) return 0;
    const struct css_style *st = n->style;
    if (no_box(n)) return known_h(n->parent, deep + 1);
    if (st->height.unit == 'p') return st->height.v * zoom;
    int edge = (st->padding[0] + st->padding[2] + st->border[0] + st->border[2]) * zoom, h = 0;
    const struct dom_node *up = n->parent;
    while (up && no_box(up)) up = up->parent;
    if (st->pos == POS_ABSOLUTE || st->pos == POS_FIXED || !up || up->type != DOM_ELEMENT || !up->style) return 0;
    if (st->height.unit == '%') { h = known_h(up, deep + 1); return h ? css_pct(&st->height, h, zoom) - (st->border_box ? edge : 0) : 0; }
    if (is_flex(up->style) && up->style->flex_row && !up->style->fwrap && (st->align_self ? st->align_self : up->style->align_items) == FA_STRETCH) {
        h = known_h(up, deep + 1);
        return h > edge ? h - edge - (st->margin[0] + st->margin[2]) * zoom : 0;
    }
    return 0;
}
/* (Ed10 V9) -webkit-line-clamp: of the text laid out since item `from`, in the box at x, y (w wide), only so
   many lines; the last ends in "...". The box's height then (h: as it is). */
static int clamp_lines(int from, int lines, int x, int y, int w, int h) {
    int n = 0, top = 0, bottom = -(1 << 30), last = -1;
    for (int i = from; i < L->n; i++) {
        struct layout_item *it = &L->items[i];
        if (it->kind != LI_TEXT || it->len < 1) continue;
        if (it->y >= bottom - it->h / 3) { n++; if (n <= lines) { top = it->y; bottom = top + it->h; } }     /* (a new line) */
        else if (it->y + it->h > bottom && n <= lines) bottom = it->y + it->h;
        if (n <= lines) last = i;
        else { it->len = 0; it->w = it->h = 0; }
    }
    if (n <= lines || last < 0) return h;
    struct layout_item *it = &L->items[last];
    int c8 = 8 * (it->scale ? it->scale : 1), room = (x + w - it->x) / c8 - 3;
    for (int i = last - 1; room < 0 && i >= from; i--) {                /* (no room for it after this word, nor in its place: the one before) */
        struct layout_item *b = &L->items[i];
        if (b->kind != LI_TEXT || b->len < 1) continue;
        if (b->y + b->h <= top) break;
        it->len = 0; it->w = it->h = 0;
        it = b;
        c8 = 8 * (it->scale ? it->scale : 1); room = (x + w - it->x) / c8 - 3;
    }
    int keep = it->len;
    if (keep > room) keep = room > 0 ? room : 0;
    while (keep > 0 && it->text[keep - 1] == ' ') keep--;
    unsigned char *t = store(keep + 3);
    if (t) { memcpy(t, it->text, (size_t)keep); memcpy(t + keep, "...", 3); it->text = t; it->len = keep + 3; it->w = it->len * c8; }
    return bottom - y < h ? bottom - y : h;
}
static int layout_block(struct dom_node *n, int x, int y, int avail, int depth, int *margin_top, int *margin_bottom) {
    const struct css_style *st = n->style;
    pad_px(n, pct_base ? pct_base : avail);
    pct_base = 0;
    int bfc = want_bfc || makes_bfc(n);
    int shrink = want_shrink;
    want_bfc = want_shrink = 0;
    *margin_top = st->margin[0] * zoom;
    *margin_bottom = st->margin[2] * zoom;
    if (depth > 120) return 0;
    int tall = n == tall_node ? tall_h : 0;
    tall_node = 0;
    if (!tall && st->height.unit == '%' && st->pos != POS_ABSOLUTE && st->pos != POS_FIXED) {
        int in = known_h(n, 0);
        if (in > 0) tall = in + (st->padding[0] + st->padding[2] + st->border[0] + st->border[2]) * zoom;
    }
    int bx, bw;
    box_width(n, avail, &bx, &bw, st->display == D_TABLE || st->floating || shrink);
    x += bx;
    /* (Ed10 V9) Its layer, and what it cuts off */
    int was_layer = cur_layer, was_ctx = cur_ctx, was_clip = cur_clip, first_item = L->n, inner_clip = 0;
    {
        const struct dom_node *up = n->parent;
        while (up && no_box(up)) up = up->parent;
        const struct css_style *ps = up && up->type == DOM_ELEMENT ? up->style : 0;
        int z = st->zset && (st->pos != POS_STATIC || (ps && (ps->grid || is_flex(ps)))), moved = st->tx.unit || st->ty.unit;
        int ctx = z || moved || st->pos == POS_FIXED || st->pos == POS_STICKY;
        if (ctx || st->pos != POS_STATIC) { cur_layer = layer_new(n, z ? st->z : 0, ctx); if (ctx && cur_layer != was_layer) cur_ctx = cur_layer; }
    }
    int bt = st->border[0] * zoom, bb = st->border[2] * zoom, bl = st->border[3] * zoom, br = st->border[1] * zoom;
    int pt = st->padding[0] * zoom, pb = st->padding[2] * zoom, pl = st->padding[3] * zoom, pr = st->padding[1] * zoom;
    int bg = -1;
    int bgi = -1;
    if (st->mask_url && !st->hidden && !is_picture(n)) {                /* (Ed10 V6) a masked box (an icon): its colour through the mask */
        if (st->has_background) { bgi = item(LI_BGIMAGE, x, y, bw, 0, dark ? 0xE0E0E0 : st->background, n); if (bgi >= 0) L->items[bgi].flags |= LF_MASK; }
    } else {
        if (st->has_background && !dark && !st->hidden) bg = item(LI_RECT, x, y, bw, 0, st->background | (unsigned)st->bg_see << 24, n);   /* (visibility: hidden: not drawn, Ed9 V3.3) */
        /* (Ed10 V6) its background picture, over the colour */
        if (st->bg_url && !dark && !st->hidden && !is_picture(n)) bgi = item(LI_BGIMAGE, x, y, bw, 0, 0, n);
    }
    { int k = bg >= 0 ? bg : bgi >= 0 ? bgi : item(LI_RECT, x, y, 0, 0, 0, n); if (k >= 0) L->items[k].flags |= LF_CORNER; }
    int cx = x + bl + pl, cy = y + bt + pt, cw2 = bw - bl - br - pl - pr;
    if (cw2 < 8) cw2 = 8;
    if (st->container) n->cq_w = cw2 / zoom;                      /* (Ed10 V9) for @container */
    if (st->cut) { int k = item(LI_CLIP, x, y, bw, 0, st->cut, n); if (k >= 0) cur_clip = inner_clip = k + 1; }
    /* (Ed9 V3.3) Its absolute children: marked at its start for now (in a
       flex row, a grid, a line...); block flow marks the exact place. */
    for (struct dom_node *c = kid_first(n); c; c = kid_next(n, c))
        if (c->type == DOM_ELEMENT && c->style && c->style->pos == POS_ABSOLUTE && c->style->display != D_NONE && (!is_picture(c) || (c->flags & F_PINPIC))) {
            int k = item(LI_RECT, cx, cy, 0, 0, 0, c);
            if (k >= 0) c->static_item = k + 1;
        }
    int h, content_first = L->n;
    int began = 0;
    if (bfc) began = fc_begin();
    if (st->display == D_TABLE) h = layout_table(n, cx, cy, cw2, depth);
    else if (is_grid(n)) h = layout_grid(n, cx, cy, cw2, depth);
    else if (is_flex(st)) { flex_tall = tall - bt - bb - pt - pb; h = layout_flex(n, cx, cy, cw2, depth); }   /* (Ed10 V4: rows and columns) */
    else h = layout_flow(n, cx, cy, cw2, depth);
    if (bfc) { int fb = fc_end(began); if (fb - cy > h) h = fb - cy; }       /* (taller, to hold its floats) */
    if (st->lines && (st->cut & 2)) h = clamp_lines(content_first, st->lines, cx, cy, cw2, h);
    int content_h = h;
    if (st->height.unit == 'p' && st->height.v * zoom > h && strcmp(n->tag, "body") && strcmp(n->tag, "html")) h = st->height.v * zoom;
    else if (st->min_height.unit == 'p' && st->min_height.v * zoom - bt - bb - (st->padding[0] + st->padding[2]) * zoom > h)   /* (Ed10 V6) min-height (taken as the whole box's) */
        h = st->min_height.v * zoom - bt - bb - (st->padding[0] + st->padding[2]) * zoom;
    else if (st->aspect && !st->height.unit) {                   /* aspect-ratio: at least as tall as its shape says */
        int ah = (int)((long)(bw - bl - br) * 1000 / st->aspect) - bt - bb;
        if (ah > h && ah < 8000) h = ah;
    }
    if (n->generated && st->height.unit == 'p') h = st->height.v * zoom;
    /* (Ed10 V9) height: 0 with nothing cut off: takes no room, what's in it lies over what follows (labels on a picture's corner) */
    if (st->height.unit == 'p' && !st->height.v && !st->cut && !st->min_height.unit && !tall && !is_picture(n)) h = 0;
    if (tall - bt - bb - pt - pb > h) h = tall - bt - bb - pt - pb;
    if (st->cut & 2) {                                               /* (Ed10 V9) overflow: hidden: no taller than it says (a line's bottom may stick out: our lines are taller) */
        int most = st->height.unit == 'p' ? st->height.v * zoom : 1 << 28;
        if (st->max_height.unit == 'p' && st->max_height.v * zoom < most) most = st->max_height.v * zoom;
        if (h > most + 9 * zoom) h = most;
    }
    if (h > content_h && !strcmp(n->tag, "button") && !is_flex(st) && !is_grid(n)) shift_range(content_first, L->n, 0, (h - content_h) / 2);   /* (a button's contents sit in its middle) */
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
            int mi = item(LI_MARKER, cx - (len + 1) * c8, cy + (line_h(st) - text_h(st)) / 2, len * c8, text_h(st), dark ? LAYOUT_DARK_TEXT : st->color, n);
            if (mi >= 0) { L->items[mi].text = t; L->items[mi].len = len; L->items[mi].scale = (unsigned char)scale_of(st); }
        }
    }
    int total = bt + pt + h + pb + bb;
    n->box_w = bw; n->box_h = total;
    if (bg >= 0) L->items[bg].h = total;
    if (bgi >= 0) L->items[bgi].h = total;
    if (inner_clip) L->items[inner_clip - 1].h = total;
    cur_clip = was_clip;
    if ((bt || bb || bl || br) && !st->hidden) borders(st, x, y, bw, total, n);
    if (inner_clip) cur_clip = inner_clip;
    /* (Ed9 V3.3) A positioned box holds its absolute descendants. */
    if (holds(st) && depth < 100) place_out(n, x + bl, y + bt, bw - bl - br, total - bt - bb, depth);
    cur_clip = was_clip; cur_layer = was_layer; cur_ctx = was_ctx;
    if (st->pos == POS_RELATIVE && (st->off[0].unit || st->off[1].unit || st->off[2].unit || st->off[3].unit)) {   /* (Ed10 V9) position: relative; top: ...: the same */
        int up = st->off[0].unit == '%' || st->off[2].unit == '%' ? known_h(n->parent, 0) : 0;
        int dx = st->off[3].unit ? off_px(&st->off[3], avail) : -off_px(&st->off[1], avail);
        int dy = st->off[0].unit ? off_px(&st->off[0], up) : -off_px(&st->off[2], up), save = L->height;
        if (dx || dy) { shift_range(first_item, L->n, dx, dy); if (dy <= 0) L->height = save; }
    }
    if (st->tx.unit || st->ty.unit) {                                /* (Ed10 V9) transform: translate(): drawn there; the rest of the page doesn't notice */
        int dx = off_px(&st->tx, bw), dy = off_px(&st->ty, total), save = L->height;
        shift_range(first_item, L->n, dx, dy);
        if (st->pos == POS_ABSOLUTE || dy <= 0) L->height = save;
    }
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

static int off_px(const struct css_len *l, int base) {   /* (declared above) */
    return l->unit == 'p' ? l->v * zoom : l->unit == '%' ? css_pct(l, base, zoom) : 0;
}

static int nothing_in(struct dom_node *c) {
    for (struct dom_node *k = c->first; k; k = k->next) if (k->type != DOM_COMMENT && (!k->generated || (k->first && k->first->text && k->first->text[0]))) return 0;
    return 1;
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
        if (st->width.unit == '%') w = css_pct(&st->width, w0, zoom);
        else if (!st->width.unit && has_l && has_r) w = w0 - l - r;
        if (st->height.unit == '%') h = css_pct(&st->height, h0, zoom);
        else if (!st->height.unit && has_t && has_b) h = h0 - t - b;
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        int x = has_l ? x0 + l : has_r ? x0 + w0 - r - w : x0;
        int y = has_t ? y0 + t : has_b ? y0 + h0 - b - h : y0;
        if (has_mark(c)) {                                       /* (no offsets: where it would have been) */
            if ((!has_l && !has_r) || placing_initial) x = L->items[c->static_item - 1].x;
            if ((!has_t && !has_b) || placing_initial) y = L->items[c->static_item - 1].y;
        }
        int was = cur_layer;                                     /* (Ed10 V9) */
        cur_layer = layer_new(c, c->flags & F_UNDER ? -1 : st->zset ? st->z : 0, 0);
        if (!st->hidden || (st->transparent && is_picture(c))) item(is_picture(c) ? LI_IMAGE : LI_CONTROL, x, y, w, h, 0, c);
        cur_layer = was;
        return;
    }
    int avail;
    if (st->width.unit) avail = w0;                           /* (its width is given) */
    else if (has_l && has_r) avail = w0 - l - r;               /* stretched between left and right */
    else if (st->aspect && ((has_t && has_b && !st->height.unit) || st->height.unit) && (st->height.unit != 'p' || st->height.v > 0)) {   /* (Ed10 V9) as its shape says, from its height */
        int hh = !st->height.unit ? h0 - t - b : st->height.unit == '%' ? css_pct(&st->height, h0, zoom) : st->height.v * zoom;
        avail = (int)((long)hh * st->aspect / 1000) + (st->margin[1] + st->margin[3]) * zoom;
    }
    else {                                                     /* as wide as it needs, up to the box */
        int mn = 0, mx = 0;
        pad_px(c, w0);
        measure(c, &mn, &mx, depth + 1);
        avail = mx < w0 ? mx : w0;
        if (avail < mn) avail = mn;
        if (avail - box_extra(st) * zoom < 8 * zoom && only_container(c)) avail = w0;
    }
    if (avail < 8) avail = 8;
    int first = L->n, mt, mb;
    want_bfc = 1;
    if (has_t && has_b && !st->height.unit) { tall_node = c; tall_h = h0 - t - b - (st->margin[0] + st->margin[2]) * zoom; }   /* (Ed10 V9) */
    else if (st->height.unit == '%') { tall_node = c; tall_h = css_pct(&st->height, h0, zoom); }
    int own = nlayers;                                            /* (the layer layout_block makes for it) */
    pct_base = w0;
    int h = layout_block(c, 0, 0, avail, depth + 1, &mt, &mb) + mt + mb;
    tall_node = 0;
    int was_l = cur_layer;
    if (nlayers > own) cur_layer = own;
    if (((!strcmp(c->tag, "a") && nothing_in(c)) || (c->generated && !*c->first->text && dom_ancestor(c->parent, "a"))) && h > 0) item(LI_RECT, 0, 0, avail, h - mt - mb, 0xFF000000u, c);   /* (a link laid over a whole card: nothing to see, but it can be clicked) */
    cur_layer = was_l;
    int bx, bw;
    box_width(c, avail, &bx, &bw, 0);
    int boxw = bx + bw + st->margin[1] * zoom;
    int x = has_l ? x0 + l : has_r ? x0 + w0 - r - boxw : x0;
    int y = has_t ? y0 + t : has_b ? y0 + h0 - b - h : y0;
    if (has_mark(c) && c->static_item <= first) {              /* (no offsets: where it would have been) */
        if ((!has_l && !has_r) || (placing_initial && !(has_l && boxw >= w0))) x = L->items[c->static_item - 1].x;   /* (one as wide as the page: at its left) */
        if ((!has_t && !has_b) || placing_initial) y = L->items[c->static_item - 1].y;
    }
    shift_items(first, x, y + mt);
}

/* The absolute boxes whose nearest positioned ancestor is `cb`. (Ed10 V9) moves: cb is moved by transform, so
   what's fixed in it is its too, whatever positioned box is between them; only: looking for just those. */
static int moved(const struct css_style *st) { return st->tx.unit || st->ty.unit; }
static void place_in(struct dom_node *n, int x0, int y0, int w0, int h0, int depth, int moves, int only) {
    if (depth > 200) return;
    for (struct dom_node *c = n->first; c; c = c->next) {
        if (c->type != DOM_ELEMENT || !c->style || c->style->display == D_NONE) continue;
        int out = c->style->pos == POS_ABSOLUTE && (!is_picture(c) || (c->flags & F_PINPIC));
        if (out && (c->style->in_moved ? moves : !only)) place_one(c, x0, y0, w0, h0, depth);
        if (out || holds(c->style)) {                          /* (it holds its own; fixed ones: place_fixed) */
            if (moves && !moved(c->style)) place_in(c, x0, y0, w0, h0, depth + 1, moves, 1);
            continue;
        }
        place_in(c, x0, y0, w0, h0, depth + 1, moves, only);
    }
}
static void place_out(struct dom_node *cb, int x0, int y0, int w0, int h0, int depth) {
    if (h0 < 0) h0 = 0;
    place_in(cb, x0, y0, w0, h0, depth, cb->style && moved(cb->style), 0);
}

/* Fixed boxes, against the window: marked so they don't scroll. */
static void place_fixed(struct dom_node *n, int depth) {
    if (depth > 200) return;
    for (struct dom_node *c = n->first; c; c = c->next) {
        if (c->type != DOM_ELEMENT || !c->style || c->style->display == D_NONE) continue;
        if (c->style->pos == POS_FIXED) {
            int first = L->n, save = L->height;
            place_one(c, 0, 0, L->width, view_height, depth);
            for (int i = first; i < L->n; i++) L->items[i].flags |= LF_FIXED | (c->style->zset && c->style->z < 0 ? LF_BEHIND : 0);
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
            if (natoms && atoms[natoms - 1].kind == A_SPACE && atoms[natoms - 1].flags != 2) continue;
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
        pad_px(n, avail);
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
        } else if (st->transparent) item(LI_IMAGE, bl + pl, bt + pt, w, h, 0, n);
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
    want_shrink = st->display == D_INLINE_BLOCK;           /* (Ed10 V9: it was laid out as wide as the line, so centred text sat in the line's middle) */
    int h = layout_block(n, 0, 0, avail, depth + 1, &mt, &mb);
    int w = 0;
    for (int i = first; i < L->n; i++) if (L->items[i].x + L->items[i].w > w) w = L->items[i].x + L->items[i].w;
    int bx, bw;
    box_width(n, avail, &bx, &bw, 1);
    if (bx + bw > w) w = bx + bw;
    w += st->margin[1] * zoom;
    if (w < 0) w = 0;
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
        if (!strcmp(c->tag, "wbr")) { struct atom *a = new_atom(A_SPACE); if (a) { a->st = c->style; a->node = c; a->flags = 2; } continue; }   /* (a place to break, no wider than nothing) */
        if (!strcmp(c->tag, "br")) { struct atom *a = new_atom(A_BREAK); if (a) { a->st = c->style; a->node = c; a->h = line_h(n->style ? n->style : c->style); } continue; }
        if (c->style->floating) { float_atom(c, avail, depth); continue; }
        int d = c->style->display;
        if (is_picture(c) || is_control(c) || d == D_INLINE_BLOCK || (block_level(d) && !(c->flags & F_BLOCKISH))) { box_atom(c, avail, depth); continue; }
        pad_px(c, avail);
        int pl = c->style->padding[3] * zoom + c->style->margin[3] * zoom, pr = c->style->padding[1] * zoom + c->style->margin[1] * zoom;
        if (pl > 0) { struct atom *a = new_atom(A_SPACE); if (a) { a->st = c->style; a->node = c; a->w = pl; a->h = 0; a->flags = 1; } }
        inline_atoms(c, avail, depth + 1);
        if (pr > 0) { struct atom *a = new_atom(A_SPACE); if (a) { a->st = c->style; a->node = c; a->w = pr; a->h = 0; a->flags = 1; } }
    }
}

/* Inline backgrounds (a highlighted word, a button-styled link): drawn behind the words. */
static void emit_text(struct atom *a, int x, int y, int lh) {
    const struct css_style *st = a->st;
    int high = text_h(st), top = y + lh - a->h + (a->h - high) / 2;  /* (in the middle of a tall line) */
    if (high > a->h) high = a->h;
    if (st->has_background && !dark && !st->hidden && a->node && a->node->style == st && st->display == D_INLINE)
        item(LI_RECT, x, top, a->w, high, st->background | (unsigned)st->bg_see << 24, a->node);
    if (st->hidden) return;
    int i = item(LI_TEXT, x, top, a->w, high, text_colour(st, a->node), a->node);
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
static int squeezed;                             /* in a table column that had to be narrower than its words: they're cut (its neighbour is right there) */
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
            if (a->kind != A_SPACE && used + a->w > lw && used > 0) {
                /* Words that touch (one<b>two</b>) have no place to break between them: the whole run goes
                   to the next line, unless it's all this line has. */
                int b = j;
                while (b > i && atoms[b].kind == A_WORD && atoms[b - 1].kind == A_WORD && atoms[b - 1].s[atoms[b - 1].len - 1] != '-') b--;
                int bu = 0, bh = 0;
                for (int m = i; m < b; m++) if (atoms[m].kind != A_FLOAT) { bu += atoms[m].w; if (atoms[m].h > bh) bh = atoms[m].h; }
                if (b < j && bu > 0) { j = b; used = bu; lh = bh; }
                break;
            }
            /* A word longer than the line: cut (a long address, say), but not in a box too narrow for any
               word: there it sticks out, as everywhere else (one letter a line can't be read). */
            if (a->kind == A_WORD && a->w > lw && used == 0 && (squeezed || lw >= 10 * (a->w / (a->len ? a->len : 1)) || (a->w > L->width - lx && L->width - lx >= 10 * (a->w / (a->len ? a->len : 1))))) {
                int c8 = a->w / (a->len ? a->len : 1), fit = lw / (c8 ? c8 : 1);
                if (fit < 10 && !squeezed) fit = 10;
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
        if (!strcmp(c->tag, "wbr")) { struct atom *a = new_atom(A_SPACE); if (a) { a->st = c->style; a->node = c; a->flags = 2; } continue; }   /* (a place to break, no wider than nothing) */
        if (!strcmp(c->tag, "br")) { struct atom *a = new_atom(A_BREAK); if (a) { a->st = c->style; a->node = c; a->h = line_h(parent->style); } continue; }
        if (c->style->floating) { float_atom(c, w, depth); continue; }
        int d = c->style->display;
        if (is_picture(c) || is_control(c) || d == D_INLINE_BLOCK) { box_atom(c, w, depth); continue; }
        if (no_box(c)) for (struct dom_node *k = kid_first(c); k; k = kid_next(c, k))   /* (Ed10 V9) absolute boxes in it: where this line is */
            if (k->type == DOM_ELEMENT && k->style && k->style->pos == POS_ABSOLUTE && k->style->display != D_NONE) { int m = item(LI_RECT, x, y, 0, 0, 0, k); if (m >= 0) k->static_item = m + 1; }
        pad_px(c, w);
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
            int up = (mt > pending ? mt : pending), dn = (mt < pending ? mt : pending);   /* (Ed10 V9: the biggest, less the most negative) */
            int gap = first ? mt : (up > 0 ? up : 0) + (dn < 0 ? dn : 0);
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
    return cy - y + pending > 0 ? cy - y + pending : 0;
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
            pad_px(c, w);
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
        if (row->style->has_background && !dark) row_bg = item(LI_RECT, x, cy, w, 0, row->style->background | (unsigned)row->style->bg_see << 24, row);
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
            pad_px(c, w);
            const struct css_style *st = c->style;
            int bg = st->has_background && !dark ? item(LI_RECT, cx, cy, cwid, 0, st->background | (unsigned)st->bg_see << 24, c) : -1;
            int pad = cpad >= 0 ? cpad : 0;
            int first = L->n;
            int pl = st->padding[3] * zoom + pad, pt = st->padding[0] * zoom + pad, pr = st->padding[1] * zoom + pad, pb = st->padding[2] * zoom + pad;
            int was_squeezed = squeezed, need = 0;
            for (int k = 0; k < span; k++) need += colmin[col + k];
            if (cwid < need) squeezed = 1;
            int h = flow_bfc(c, cx + pl + st->border[3], cy + pt + st->border[0], cwid - pl - pr - st->border[1] - st->border[3], depth + 1);
            squeezed = was_squeezed;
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
    int raw[FLEX_MAX]; unsigned char done[FLEX_MAX];      /* (Ed10 V9) the size it starts from, before lo and hi; settled */
    int first[FLEX_MAX], last[FLEX_MAX], top[FLEX_MAX], h[FLEX_MAX], mt[FLEX_MAX], mb[FLEX_MAX];
};
static int longest_word(struct dom_node *n);
/* (Ed10 V9) How wide the items of a line are, as CSS says it: what's left (or missing) is shared out; those
   that would pass their least or most size stop there, and the rest share again. */
static void flex_share(struct flex_work *fw, int start, int end, int w) {
    long room = w, sum = 0, first = 0;
    for (int i = start; i < end; i++) sum += fw->base[i];
    int up = sum < room;
    for (int i = start; i < end; i++) {
        int f = up ? fw->kids[i]->style->fgrow : fw->kids[i]->style->fshrink;
        fw->size[i] = fw->base[i];
        fw->done[i] = !f || (up ? fw->raw[i] > fw->base[i] : fw->raw[i] < fw->base[i]);
        first += fw->done[i] ? fw->size[i] : fw->raw[i];
    }
    first = room - first;
    for (int turn = 0; turn <= end - start; turn++) {
        long left = room, fs = 0, weight = 0, over = 0;
        int open = 0;
        for (int i = start; i < end; i++) {
            left -= fw->done[i] ? fw->size[i] : fw->raw[i];
            if (fw->done[i]) continue;
            open++;
            fs += up ? fw->kids[i]->style->fgrow : fw->kids[i]->style->fshrink;
            weight += (long)fw->kids[i]->style->fshrink * fw->raw[i];
        }
        if (!open) return;
        if (fs < 100) { long part = first * fs / 100; if ((part < 0 ? -part : part) < (left < 0 ? -left : left)) left = part; }
        for (int i = start; i < end; i++) if (!fw->done[i]) {
            const struct css_style *cs = fw->kids[i]->style;
            long s = fw->raw[i];
            if (up && fs) s += left * cs->fgrow / fs;
            else if (!up && weight) s += left * cs->fshrink * fw->raw[i] / weight;
            long c = s < fw->lo[i] ? fw->lo[i] : s > fw->hi[i] ? fw->hi[i] : s;
            over += c - s;
            fw->size[i] = (int)c;
            fw->done[i] = c > s ? 2 : c < s ? 3 : 0;                /* (2: stopped at its least, 3: at its most) */
        }
        for (int i = start; i < end; i++) if (fw->done[i] != 1) fw->done[i] = !over || (over > 0 ? fw->done[i] == 2 : fw->done[i] == 3);
    }
}
static int layout_flex_in(struct dom_node *n, int x, int y, int w, int depth, struct flex_work *fw);
static int layout_flex(struct dom_node *n, int x, int y, int w, int depth) {
    if (depth > 40) return layout_flow(n, x, y, w, depth);
    struct flex_work *fw = malloc(sizeof *fw);
    int h = fw ? layout_flex_in(n, x, y, w, depth, fw) : layout_flow(n, x, y, w, depth);
    for (struct dom_node *c = kid_first(n); c; c = kid_next(n, c)) if (c->type == DOM_TEXT) c->style = 0;
    free(fw);
    return h;
}
static int flex_align(const struct css_style *box, const struct css_style *item) {
    return item->align_self != FA_AUTO ? item->align_self : box->align_items;
}
/* (Ed10 V9) A picture or a form control as an item: what's around it, left and right. (measure() gives
   only its own size; a control's padding and border are part of that.) */
static int is_solo(struct dom_node *c) { return is_picture(c) || is_control(c); }
static int solo_edge(struct dom_node *c) {
    const struct css_style *st = c->style;
    return (st->margin[1] + st->margin[3] + (is_picture(c) ? st->padding[1] + st->padding[3] + st->border[1] + st->border[3] : 0)) * zoom;
}
/* Draws it (they were laid out as empty blocks, so nothing showed: every logo and search box right inside a flex box). */
static int solo_item(struct dom_node *c, int x, int y, int ow, int *mt, int *mb) {
    const struct css_style *st = c->style;
    int iw = ow - solo_edge(c), w, h, pic = is_picture(c);
    if (iw < 1) iw = 1;
    if (pic) image_size(c, iw, &w, &h); else control_size(c, iw, &w, &h);
    *mt = st->margin[0] * zoom; *mb = st->margin[2] * zoom;
    if (!w || !h) return 0;                                           /* (a hidden input) */
    if (st->fgrow && w < iw) { if (pic) h = (int)((long)h * iw / w); w = iw; }
    int bl = pic ? st->border[3] * zoom : 0, bt = pic ? st->border[0] * zoom : 0, br = pic ? st->border[1] * zoom : 0, bb = pic ? st->border[2] * zoom : 0;
    int pl = pic ? st->padding[3] * zoom : 0, pt = pic ? st->padding[0] * zoom : 0, pr = pic ? st->padding[1] * zoom : 0, pb = pic ? st->padding[2] * zoom : 0;
    int bx = x + st->margin[3] * zoom, by = y + *mt;
    if (!st->hidden) {
        item(pic ? LI_IMAGE : LI_CONTROL, bx + bl + pl, by + bt + pt, w, h, 0, c);
        if (bt || br || bb || bl) borders(st, bx, by, w + bl + pl + pr + br, h + bt + pt + pb + bb, c);
    } else if (st->transparent && pic) item(LI_IMAGE, bx + bl + pl, by + bt + pt, w, h, 0, c);
    return h + bt + pt + pb + bb;
}
/* Lays out one item (its outer width `ow`) at (x, y); its height (margins in). */
static int flex_item(struct flex_work *fw, int i, struct dom_node *box, int x, int y, int ow, int depth) {
    struct dom_node *c = fw->kids[i];
    int first = L->n, mt = 0, mb = 0, h;
    (void)box;
    if (is_solo(c)) { pct_base = 0; h = solo_item(c, x, y, ow, &mt, &mb); }
    else if (c->type == DOM_TEXT) { pct_base = 0; h = run_bfc(box, c, run_last(c)->next, x, y, ow, depth); }
    else {                                                            /* (Ed10 V9: an item is a block, a <span> or <a> too) */
        want_bfc = 1;
        force_node = c;
        h = layout_block(c, 0, 0, ow, depth + 1, &mt, &mb);
        force_node = 0;
        shift_items(first, x, y + mt);
    }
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
    int nk = 0, tall = flex_tall;
    flex_tall = 0;
    for (struct dom_node *c = kid_first(n); c; c = kid_next(n, c)) {
        if (c->type == DOM_TEXT) {                                   /* loose text: an item of its own, with a plain style while the box is laid out */
            static struct css_style plain;
            if (blank(c)) continue;
            if (nk == FLEX_MAX) return layout_flow(n, x, y, w, depth);
            plain.display = D_BLOCK; plain.fshrink = 100; plain.flex_row = 1; plain.size = 16;
            c->style = &plain;
            fw->kids[nk++] = c;
            c = run_last(c);
            continue;
        }
        if (c->type != DOM_ELEMENT || is_hidden(c)) continue;
        if (nk == FLEX_MAX) return layout_flow(n, x, y, w, depth);
        pad_px(c, w);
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
    if (tall > fixed_h) fixed_h = tall;
    if (st->min_height.unit == 'p') {                                 /* (Ed10 V9) at least min-height (taken as the whole box's: see layout_block) */
        int mh = (st->min_height.v - st->padding[0] - st->padding[2] - st->border[0] - st->border[2]) * zoom;
        if (mh > fixed_h) fixed_h = mh;
    }
    int justify = st->justify;
    if (st->freverse && st->flex_row) justify = justify == FJ_START ? FJ_END : justify == FJ_END ? FJ_START : justify;

    if (!st->flex_row) {                                              /* ---- a column ---- */
        int cy = y, total = 0;
        for (int i = 0; i < nk; i++) {
            struct dom_node *c = fw->kids[i];
            const struct css_style *cs = c->style;
            int a = flex_align(st, cs), ow = w, cx = x;
            int autos = cs->margin_auto & 3;                         /* (Ed10 V9) margin: 0 auto (how pages are centred): as wide as its content, in the middle */
            if (a != FA_STRETCH || autos || cs->width.unit || cs->width_fit || is_picture(c) || is_control(c)) {   /* as wide as its content, placed across */
                int mn, mx;
                measure(c, &mn, &mx, 0);
                if (is_solo(c)) { mn += solo_edge(c); mx += solo_edge(c); }
                if (is_solo(c) && cs->width.unit == 'p') { }
                else if (cs->width.unit == 'p') mx = cs->width.v * zoom + (cs->border_box ? (cs->pad_pct[1] ? 0 : cs->padding[1]) + (cs->pad_pct[3] ? 0 : cs->padding[3]) : cs->padding[1] + cs->padding[3]) * zoom + (cs->border[1] + cs->border[3] + cs->margin[1] + cs->margin[3]) * zoom;
                else if (cs->width.unit == '%') mx = css_pct(&cs->width, w, zoom);
                ow = mx < w ? mx : w;
                if (ow < mn && mn < w) ow = mn;
                if (!cs->width.unit && ow - box_extra(cs) * zoom < 8 * zoom && only_container(c)) ow = w;
            }
            if (!is_solo(c) && c->type == DOM_ELEMENT) {              /* (Ed10 V9) no wider than max-width, no narrower than min-width */
                int out = (cs->margin[1] + cs->margin[3]) * zoom, pe = out + (cs->border[1] + cs->border[3] + cs->padding[1] + cs->padding[3]) * zoom;
                int hi = cs->max_width.unit == 'p' && cs->max_width.v > 0 ? cs->max_width.v * zoom + pe : cs->max_width.unit == '%' ? css_pct(&cs->max_width, w, zoom) + (cs->border_box ? out : pe) : 1 << 28;
                int lo = cs->min_width.unit == 'p' ? cs->min_width.v * zoom + out : cs->min_width.unit == '%' ? css_pct(&cs->min_width, w, zoom) + out : 0;
                if (cs->border_box) for (int k = 1; k < 4; k += 2) if (cs->pad_pct[k] && cs->max_width.unit == 'p') hi -= cs->padding[k] * zoom;
                if (ow > hi) ow = hi;
                if (ow < lo) ow = lo < w ? lo : w;
            }
            if (autos && ow < w) cx = x + (autos == 3 ? (w - ow) / 2 : autos == 1 ? w - ow : 0);
            else cx = x + (a == FA_CENTER ? (w - ow) / 2 : a == FA_END ? w - ow : 0);
            pct_base = w;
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
        int b, solo = is_solo(c);
        if (solo) { edge = solo_edge(c); fw->mins[i] += edge; fw->maxs[i] += edge; }
        int pe = edge;
        if (cs->border_box && !solo) for (int k = 1; k < 4; k += 2) if (cs->pad_pct[k]) pe -= cs->padding[k] * zoom;
        if (cs->basis.unit == 'p') b = cs->basis.v * zoom + pe;
        else if (cs->basis.unit == '%') b = css_pct(&cs->basis, w, zoom) + pe;
        else if (cs->width.unit == 'p' && !solo) b = cs->width.v * zoom + pe;
        else if (cs->width.unit == '%') b = css_pct(&cs->width, w, zoom) + (cs->border_box && !solo ? (cs->margin[1] + cs->margin[3]) * zoom : edge);
        else b = fw->maxs[i];
        /* No smaller than its content (min-width: auto), unless min-width
           (or overflow) says it may be; no larger than max-width. */
        int lo = cs->min_width.unit == 'p' ? cs->min_width.v * zoom + (cs->border_box ? (cs->margin[1] + cs->margin[3]) * zoom : edge) : cs->min_width.unit == '%' ? css_pct(&cs->min_width, w, zoom) + (cs->margin[1] + cs->margin[3]) * zoom : cs->bfc == 1 ? edge : fw->mins[i];
        int hi = cs->max_width.unit == 'p' && cs->max_width.v > 0 ? cs->max_width.v * zoom + pe : 1 << 28;
        if (!solo && cs->max_width.unit == '%') hi = css_pct(&cs->max_width, w, zoom) + (cs->border_box ? (cs->margin[1] + cs->margin[3]) * zoom : pe);   /* (Ed10 V9) */
        if (cs->width.unit == 'p' && cs->basis.unit && cs->fgrow == 0 && cs->fshrink == 0) lo = hi = b;
        /* (Crimson can't cut text off with "...", so text is never squeezed
           below its longest word, whatever min-width says; pictures may be.) */
        if (!solo && lo < fw->mins[i]) {
            /* (Ed10 V9) if it says how narrow it may be: down to its longest word, not all of what's in it (a hidden advert of 1248 px) */
            int least = fw->mins[i];
            if ((cs->min_width.unit || cs->bfc == 1) && c->type == DOM_ELEMENT) { int k = longest_word(c) + edge; if (k < least) least = k; }
            if (lo < least) lo = least;
        }
        if (solo && (cs->width.unit == '%' || cs->max_width.unit == '%' || cs->basis.unit)) lo = edge + 8 * zoom;   /* (Ed10 V9: these may give way) */
        if (cs->min_width.unit && lo > hi) hi = lo;                   /* (Ed10 V9: a least it says itself goes before max-width) */
        if (lo > hi) lo = hi;
        fw->raw[i] = b;
        if (b < lo) b = lo;
        if (b > hi) b = hi;
        fw->base[i] = b; fw->lo[i] = lo; fw->hi[i] = hi;
        summin += st->bfc == 1 && !cs->fshrink ? b : lo;          /* (Ed10 V9: cards that don't shrink, in a strip that scrolls sideways) */
    }
    int wrap = st->fwrap || summin + (long)cg * (nk - 1) > w;          /* (too wide even at their smallest: wrapped, one under another) */
    if (wrap && !st->fwrap) for (int i = 0; i < nk; i++) {           /* (Ed10 V9: a strip that scrolls sideways: its cards as narrow as they say they may be, as there) */
        const struct css_style *cs = fw->kids[i]->style;
        if (cs->min_width.unit && cs->fshrink && fw->base[i] > fw->lo[i]) fw->base[i] = fw->raw[i] = fw->lo[i];
    }
    int cy = y, height = 0;
    for (int start = 0; start < nk; ) {
        /* The line: as many as fit (at least one). */
        int end = start, used = 0;
        while (end < nk) {
            int add = fw->base[end] + (end > start ? cg : 0);
            int past = st->fwrap ? 0 : fw->kids[end]->style->margin[1] * zoom;   /* (Ed10 V9: a strip's last margin may stick out) */
            if (wrap && end > start && used + add - past > w) break;
            used += add;
            end++;
        }
        /* Grow or shrink. */
        int free_ = w - used;
        for (int i = start; i < end; i++) fw->size[i] = fw->base[i];
        if (free_ > 0) {
            long grow = 0;
            int bare = 0;                                             /* (Ed10 V9: a container of no width of its own grows, asked or not) */
            for (int i = start; i < end; i++) grow += fw->kids[i]->style->fgrow;
            if (!grow) for (int i = start; i < end; i++) {
                const struct css_style *cs = fw->kids[i]->style;
                if (!cs->width.unit && !cs->basis.unit && !is_solo(fw->kids[i]) && fw->size[i] - box_extra(cs) * zoom < 8 * zoom && only_container(fw->kids[i])) bare++;
            }
            if (bare) for (int i = start; i < end; i++) {
                const struct css_style *cs = fw->kids[i]->style;
                if (!cs->width.unit && !cs->basis.unit && !is_solo(fw->kids[i]) && fw->size[i] - box_extra(cs) * zoom < 8 * zoom && only_container(fw->kids[i])) { fw->size[i] += free_ / bare; if (fw->size[i] > fw->hi[i]) fw->size[i] = fw->hi[i]; }
            }
            if (grow) flex_share(fw, start, end, w - cg * (end - start - 1));
        } else if (free_ < 0) flex_share(fw, start, end, w - cg * (end - start - 1));
        for (int i = start; i < end; i++) if (fw->size[i] > w) fw->size[i] = w;   /* (never wider than the line: what doesn't fit wraps inside it) */
        int sum = 0;
        for (int i = start; i < end; i++) sum += fw->size[i] + (i > start ? cg : 0);
        int left = w - sum, cnt = end - start, gap0 = 0, gapi = 0, autos = 0;
        /* (Ed10 V9) margin-left: auto and the like take what's left, before justify-content does. */
        for (int i = start; i < end; i++) { int m = fw->kids[i]->style->margin_auto; autos += (m & 1) + (m >> 1 & 1); }
        int each = left > 0 && autos ? left / autos : 0;
        if (autos && left > 0) left = 0;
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
            pct_base = w;
            if (each && fw->kids[i]->style->margin_auto & 1) cx += each;
            int hh = flex_item(fw, i, n, cx, cy, fw->size[i], depth);
            if (hh > lineh) lineh = hh;
            cx += fw->size[i] + cg + gapi;
            if (each && fw->kids[i]->style->margin_auto & 2) cx += each;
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
   grid-template-columns gives the columns. (Ed10 V9) Items that say where
   they go (grid-column, grid-row, or a named area) are put there; the
   rest fill the free places in order, row by row. A row is as tall as its
   tallest item (one over several rows makes the last of them taller if it
   must), and items are stretched to their rows (their backgrounds and
   borders, that is), or placed in them (align-items). */
#define GRID_COLS 32
#define GRID_ROWS 2000

/* Makes a box laid out `oldh` tall from `top` `newh` tall: its background and side borders longer, its bottom border lower. */
static void stretch_box(int first, int last, struct dom_node *n, int top, int oldh, int newh) {
    n->box_h = newh;
    for (int i = first; i < last; i++) {
        struct layout_item *it = &L->items[i];
        if (it->node != n || (it->kind != LI_RECT && it->kind != LI_CLIP)) continue;
        if (it->y == top && it->h == oldh) it->h = newh;
        else if (it->y > top && it->y + it->h == top + oldh) it->y += newh - oldh;
        if (it->y + it->h > L->height) L->height = it->y + it->h;
    }
}

/* (kept off the stack: grids in grids in grids...) */
struct grid_item { struct dom_node *n; int col, row, cspan, rspan, first, last, h, mt, mb, block; };
struct grid_work {
    int colw[GRID_COLS], colx[GRID_COLS], amin[GRID_COLS], amax[GRID_COLS], keep[GRID_COLS], word[GRID_COLS];
    struct css_len track[GRID_COLS];
};
static int layout_grid_in(struct dom_node *n, int x, int y, int w, int depth, struct grid_item *it, int nk, struct grid_work *gw);
/* The longest word in n (up to 160 px: a long address or a line of code may be cut). */
static int longest_word(struct dom_node *n) {
    int most = 0, limit = 160 * zoom;
    for (struct dom_node *k = n; k && most < limit; k = dom_next(k, n)) {
        while (k && k != n && k->type == DOM_ELEMENT && is_hidden(k)) {   /* (Ed10 V9: past all of what isn't shown) */
            while (k && k != n && !k->next) k = k->parent;
            k = k && k != n ? k->next : 0;
        }
        if (!k) break;
        if (k->type != DOM_TEXT || !k->text || !k->parent || !k->parent->style || k->parent->style->display == D_NONE || k->parent->style->hidden) continue;
        int len = 0, c = cw(k->parent->style);
        for (const char *t = k->text; ; t++) {
            if (!*t || *t == ' ' || *t == '\n' || *t == '\t' || *t == '\r') { if (len * c > most) most = len * c; len = 0; if (!*t) break; }
            else if (((unsigned char)*t & 0xC0) != 0x80) len++;
        }
    }
    return most < limit ? most : limit;
}
static int layout_grid(struct dom_node *n, int x, int y, int w, int depth) {
    if (depth > 40) return layout_flow(n, x, y, w, depth);
    int nk = 0;
    for (struct dom_node *c = kid_first(n); c; c = kid_next(n, c)) {
        if (c->type == DOM_TEXT) {                                   /* (loose text in a grid: just a block) */
            for (const char *t = c->text; t && *t; t++) if (*t != ' ' && *t != '\n' && *t != '\t' && *t != '\r') return layout_flow(n, x, y, w, depth);
            continue;
        }
        if (c->type == DOM_ELEMENT && !is_hidden(c)) nk++;
    }
    if (!nk) return 0;
    struct grid_item *it = calloc((size_t)nk, sizeof *it);
    struct grid_work *gw = calloc(1, sizeof *gw);
    int h = it && gw ? layout_grid_in(n, x, y, w, depth, it, nk, gw) : -1;
    free(it); free(gw);
    return h < 0 ? layout_flow(n, x, y, w, depth) : h;
}

/* From what an item says (start and end lines, a span) to where it starts (from 0; -1: anywhere) and
   how many it covers; n: how many there are, for lines counted from the end (0: not known). */
static void grid_lines(int s, int e, int span, int n, int max, int *at, int *over) {
    if (s < 0) s = n ? n + 2 + s : 0;
    if (e < 0) e = n ? n + 2 + e : 0;
    if (s < 0) s = 1;
    if (e < 0) e = 0;
    *over = span ? span : 1;
    *at = -1;
    if (s && e) { if (e < s) { int t = s; s = e; e = t; } *at = s - 1; *over = e > s ? e - s : 1; }
    else if (s) *at = s - 1;
    else if (e) { *at = e - 1 - *over; if (*at < 0) *at = 0; }
    if (*over > max) *over = max;
    if (*at > max - *over) *at = max - *over;
}

/* -1: no memory */
static int layout_grid_in(struct dom_node *n, int x, int y, int w, int depth, struct grid_item *it, int nk, struct grid_work *gw) {
    const struct css_style *st = n->style;
    int cg = st->col_gap * zoom, rg = st->row_gap * zoom;
    int k = 0;
    for (struct dom_node *c = kid_first(n); c && k < nk; c = kid_next(n, c)) if (c->type == DOM_ELEMENT && !is_hidden(c)) it[k++].n = c;
    nk = k;
    /* How many columns, and the rows it names. */
    int ncols, nrows = st->grid_rows, arows = 0;
    int acols = st->grid_areas ? areas_size(st->grid_areas, &arows) : 0;
    if (arows > nrows) nrows = arows;
    if (st->grid_min > 0) {
        int mw = st->grid_minp ? (int)((long)w * st->grid_minp / 10000) : st->grid_min * zoom;
        if (mw < 1) mw = 1;
        ncols = (w + cg) / (mw + cg);
        if (ncols < 1) ncols = 1;
        if (ncols > GRID_COLS) ncols = GRID_COLS;
        if (st->grid_fit) {                                          /* auto-fit: no empty columns */
            int total = 0;
            for (int i = 0; i < nk && total < ncols; i++) {
                const struct css_style *cs = it[i].n->style;
                total += cs->gcs && cs->gce < 0 ? ncols : cs->gcs > 0 && cs->gce > cs->gcs ? cs->gce - cs->gcs : cs->grid_span > 1 ? cs->grid_span : 1;
            }
            if (total < ncols) ncols = total;
        }
    } else ncols = st->grid_n > acols ? st->grid_n : acols;
    int named = ncols;                                               /* (lines from the end count these) */
    if (ncols > GRID_COLS) ncols = GRID_COLS;
    /* Where each item says it goes. */
    int maxrows = 1, placed = 0;
    for (int i = 0; i < nk; i++) {
        const struct css_style *cs = it[i].n->style;
        int c0, c1, r0, r1, gcs = cs->gcs, gce = cs->gce, grs = cs->grs, gre = cs->gre;
        if (cs->area && st->grid_areas && area_find(st->grid_areas, cs->area, &c0, &c1, &r0, &r1)) {
            if (!gcs && !gce) { gcs = c0; gce = c1; }
            if (!grs && !gre) { grs = r0; gre = r1; }
        }
        grid_lines(gcs, gce, cs->grid_span, named ? named : 1, st->grid_min > 0 && ncols ? ncols : GRID_COLS, &it[i].col, &it[i].cspan);
        grid_lines(grs, gre, cs->grid_rspan, nrows, GRID_ROWS, &it[i].row, &it[i].rspan);
        if (it[i].col >= 0 && it[i].col + it[i].cspan > ncols) ncols = it[i].col + it[i].cspan;   /* (columns past those named: made as needed) */
        if (it[i].col >= 0 || it[i].row >= 0) placed = 1;
        maxrows += it[i].rspan;
        if (it[i].row >= 0 && it[i].row > maxrows) maxrows = it[i].row;
    }
    int down = 0;
    if (st->grid_flow_col && !placed) {                              /* grid-auto-flow: column: down the rows it names, then the next column */
        down = nrows > 0 ? nrows : 1;
        int need = (nk + down - 1) / down;
        if (need > GRID_COLS) down = 0;
        else if (need > ncols) ncols = need;
    }
    if (ncols < 1) ncols = 1;
    /* The free places: a bit for each column of each row. */
    for (int i = 0; i < nk; i++) if (it[i].row >= 0 && it[i].row + it[i].rspan > maxrows) maxrows = it[i].row + it[i].rspan;
    maxrows += 2 * (nk + 1);
    unsigned *used = calloc((size_t)maxrows, sizeof *used);
    int *rowh = calloc((size_t)maxrows, 2 * sizeof *rowh);
    if (!used || !rowh) { free(used); free(rowh); return -1; }
    int *rowy = rowh + maxrows;
    #define GBITS(c, s) ((s) >= 32 ? ~0u : ((1u << (s)) - 1) << (c))
    #define GFREE(r, c, i) ({ int ok_ = 1; for (int q_ = 0; q_ < it[i].rspan && ok_; q_++) if ((r) + q_ < maxrows && (used[(r) + q_] & GBITS(c, it[i].cspan))) ok_ = 0; ok_; })
    #define GTAKE(i) for (int q_ = 0; q_ < it[i].rspan; q_++) if (it[i].row + q_ < maxrows) used[it[i].row + q_] |= GBITS(it[i].col, it[i].cspan)
    for (int i = 0; i < nk; i++) if (it[i].cspan > ncols) it[i].cspan = ncols;
    if (down) for (int i = 0; i < nk; i++) { it[i].col = i / down; it[i].row = i % down; it[i].cspan = it[i].rspan = 1; }
    else {
        for (int i = 0; i < nk; i++) if (it[i].col >= 0 && it[i].row >= 0) { GTAKE(i); }
        for (int i = 0; i < nk; i++) if (it[i].col < 0 && it[i].row >= 0) {      /* a row, any column in it */
            int c = 0;
            while (c + it[i].cspan <= GRID_COLS && !GFREE(it[i].row, c, i)) c++;
            if (c + it[i].cspan > GRID_COLS) c = 0;
            if (c + it[i].cspan > ncols) ncols = c + it[i].cspan;    /* (a full row: another column) */
            it[i].col = c;
            GTAKE(i);
        }
        int col = 0, row = 0;                                        /* the rest, in order */
        for (int i = 0; i < nk; i++) if (it[i].row < 0) {
            if (it[i].col >= 0) {
                if (it[i].col < col) row++;
                col = it[i].col;
                while (row + it[i].rspan < maxrows && !GFREE(row, col, i)) row++;
            } else {
                while (row + it[i].rspan < maxrows) {
                    if (col + it[i].cspan > ncols) { col = 0; row++; continue; }
                    if (GFREE(row, col, i)) break;
                    col++;
                }
                if (col + it[i].cspan > ncols) col = 0;
                it[i].col = col;
            }
            if (row + it[i].rspan > maxrows) row = maxrows - it[i].rspan;   /* (never: there are rows enough) */
            it[i].row = row;
            GTAKE(i);
            col += it[i].cspan;
            if (col >= ncols) { col = 0; row++; }
        }
    }
    int rows = 0;
    for (int i = 0; i < nk; i++) if (it[i].row + it[i].rspan > rows) rows = it[i].row + it[i].rspan;
    if (rows > maxrows) rows = maxrows;
    /* How wide each column is. */
    int *colw = gw->colw, *colx = gw->colx;
    for (int c = 0; c < ncols; c++) {
        if (c < st->grid_n) gw->track[c] = st->grid_cols[c];
        else { gw->track[c].unit = 'a'; gw->track[c].v = gw->track[c].add = 0; }
    }
    int room = w - cg * (ncols - 1);
    if (room < ncols) room = ncols;
    if (st->grid_min > 0) {
        for (int c = 0; c < ncols; c++) colw[c] = room / ncols;
        if (ncols == 1 && !st->grid_soft && colw[0] < st->grid_min * zoom) {               /* (Ed10 V9) no narrower than minmax() says: it sticks out, but not off the page */
            int most = L->width - x < st->grid_min * zoom ? L->width - x : st->grid_min * zoom;
            if (most > colw[0]) colw[0] = most;
        }
    } else {
        /* (Ed10 V9) As CSS says: each starts at its least (a column that isn't given a size: its longest
           word), those that may grow to fit their text do, and what's left goes to the fr ones. An fr
           column used to get only what an auto one beside it left: nothing, beside a long text. */
        int *amin = gw->amin, *amax = gw->amax, *keep = gw->keep;  /* (zeroed by calloc) */
        for (int i = 0; i < nk; i++) if (it[i].cspan == 1 && gw->track[it[i].col].unit != 'p' && gw->track[it[i].col].unit != '%') {
            int a, b, c = it[i].col;
            pad_px(it[i].n, 0);
            measure(it[i].n, &a, &b, 0);
            if (is_solo(it[i].n)) { int e = solo_edge(it[i].n); a += e; b += e; }
            else {
                const struct css_style *cs = it[i].n->style;
                int edge = box_extra(cs) * zoom, own = cs->width.unit == 'p' ? cs->width.v : 0;
                if (cs->min_width.unit == 'p' && cs->min_width.v > own) own = cs->min_width.v;
                if (own && own * zoom + edge > keep[c]) keep[c] = own * zoom + edge;
                if (gw->track[c].unit == 'f' && gw->track[c].add > 0) { int k = longest_word(it[i].n) + edge; if (k > gw->word[c]) gw->word[c] = k; }
                /* overflow: hidden or min-width: 0 on it: as narrow as its longest word (not all of a wide strip in it) */
                if (gw->track[c].unit == 'f' && cs->width.unit != 'p' && (cs->bfc == 1 || cs->min_width.unit == 'p')) {
                    int word = longest_word(it[i].n), lo = cs->min_width.unit == 'p' && cs->min_width.v * zoom > word ? cs->min_width.v * zoom : word;
                    if (lo + edge < a) a = lo + edge;
                }
            }
            if (a > amin[c]) amin[c] = a;
            if (b > amax[c]) amax[c] = b;
        }
        long sum = 0;
        int nfr = 0;
        for (int c = 0; c < ncols; c++) {
            const struct css_len *t = &gw->track[c];
            int lo = t->add > 0 ? (t->add - 1) * zoom : amin[c], hi = amax[c] > amin[c] ? amax[c] : amin[c];
            switch (t->unit) {
                case 'p': lo = hi = t->v * zoom; break;
                case '%': lo = hi = css_pct(t, w, zoom); break;
                case 'm': lo = t->add * zoom; hi = t->v * zoom; break;
                case 'i': hi = lo; break;
                case 'x': lo = hi; break;
                case 'F': if (hi > t->v * zoom) hi = t->v * zoom; break;
                case 'f': hi = lo; nfr++; break;
            }
            if (lo < 0) lo = 0;
            if (hi < lo) hi = lo;
            colw[c] = lo; amax[c] = hi;
            sum += lo;
        }
        /* Items over several columns: if those are too narrow for the longest word, the ones that can grow do. */
        for (int i = 0; i < nk; i++) if (it[i].cspan > 1) {
            int a, b, have = cg * (it[i].cspan - 1), can = 0, fr = 0;
            for (int c = it[i].col; c < it[i].col + it[i].cspan; c++) {
                have += colw[c];
                char u = gw->track[c].unit;
                if (u == 'f') { fr++; if (gw->track[c].add > 0) fr = 1000; }
                if (u == 'a' || u == 'i' || u == 'x' || u == 'F') can++;
            }
            if (fr || !can) continue;                                 /* (an fr one among them: it takes what's left anyway) */
            pad_px(it[i].n, 0);
            measure(it[i].n, &a, &b, 0);
            int more = a - have, most = 0;
            for (int c = it[i].col; c < it[i].col + it[i].cspan && more > 0; c++) {
                char u = gw->track[c].unit;
                if (u != 'a' && u != 'i' && u != 'x' && u != 'F') continue;
                int add = more / can;
                colw[c] += add; sum += add; more -= add; can--;
                if (amax[c] < colw[c]) amax[c] = colw[c];
            }
            for (int c = it[i].col; c < it[i].col + it[i].cspan; c++) most += amax[c];
            most = b - cg * (it[i].cspan - 1) - most;
            int autos = 0;
            for (int c = it[i].col; c < it[i].col + it[i].cspan; c++) autos += gw->track[c].unit == 'a';
            for (int c = it[i].col; c < it[i].col + it[i].cspan && most > 0; c++) if (gw->track[c].unit == 'a') { int add = most / autos--; amax[c] += add; most -= add; }
        }
        long left = room - sum;
        /* (minmax(0, 1fr): may be nothing at all, but beside columns that only would like to be wider it gets its longest word) */
        for (int c = 0; c < ncols; c++) if (gw->track[c].unit == 'f' && gw->word[c] > colw[c]) left -= gw->word[c] - colw[c];
        while (left > 0) {                                           /* up to what each would like, evenly */
            int k = 0;
            for (int c = 0; c < ncols; c++) if (colw[c] < amax[c]) k++;
            if (!k) break;
            long each = left / k;
            if (!each) each = 1;
            for (int c = 0; c < ncols && left > 0; c++) if (colw[c] < amax[c]) {
                long add = amax[c] - colw[c] < each ? amax[c] - colw[c] : each;
                if (add > left) add = left;
                colw[c] += (int)add; left -= add;
            }
        }
        if (nfr) {                                                   /* the rest by their fr; one whose share is under its least keeps that */
            for (int c = 0; c < ncols; c++) amax[c] = gw->track[c].unit == 'f';
            for (int again = 1; again; ) {
                long rest = room, frs = 0;
                again = 0;
                for (int c = 0; c < ncols; c++) if (amax[c]) frs += gw->track[c].v; else rest -= colw[c];
                if (!frs) break;
                if (rest < 0) rest = 0;
                for (int c = 0; c < ncols; c++) if (amax[c] && rest * gw->track[c].v / (frs < 100 ? 100 : frs) < colw[c]) { amax[c] = 0; again = 1; }
                if (again) continue;
                if (frs < 100) frs = 100;
                long seen = 0;                                       /* (rounded so they add up to all of it) */
                for (int c = 0; c < ncols; c++) if (amax[c]) { long was = rest * seen / frs; seen += gw->track[c].v; colw[c] = (int)(rest * seen / frs - was); }
            }
        } else if (left > 0) {
            int nauto = 0;
            for (int c = 0; c < ncols; c++) if (gw->track[c].unit == 'a') nauto++;
            for (int c = 0; c < ncols && nauto; c++) if (gw->track[c].unit == 'a') { int add = (int)(left / nauto); colw[c] += add; left -= add; nauto--; }
        }
        /* Too wide all the same: it may stick out of its box, but not off the page (we can't scroll sideways). */
        long all = 0, soft = 0;                                      /* (nor narrower than an item with a width of its own: they'd lie over each other) */
        for (int c = 0; c < ncols; c++) {
            all += colw[c];
            if (gw->track[c].unit == 'p' || keep[c] > colw[c]) keep[c] = colw[c];
            soft += colw[c] - keep[c];
        }
        int most = L->width - x - cg * (ncols - 1);
        if (most < room) most = room;
        if (all > most && soft > 0) {
            long cut = all - most;
            if (cut > soft) cut = soft;
            for (int c = 0; c < ncols; c++) colw[c] -= (int)(cut * (colw[c] - keep[c]) / soft);
        }
    }
    for (int c = 0; c < ncols; c++) {
        if (colw[c] < 1) colw[c] = 1;
        colx[c] = c ? colx[c - 1] + colw[c - 1] + cg : x;
    }
    /* Each item, laid out at the grid's top; then the rows' heights; then each moved down to its row. */
    for (int i = 0; i < nk; i++) {
        struct dom_node *c = it[i].n;
        int c0 = it[i].col, c9 = c0 + it[i].cspan - 1;
        int cx = colx[c0], cwid = colx[c9] + colw[c9] - cx;
        it[i].first = L->n;
        it[i].block = !is_picture(c) && !is_control(c);           /* (grid items are blocks, a <span> or <a> too) */
        if (it[i].block) {
            it[i].mt = c->style->margin[0] * zoom;
            want_bfc = 1;
            want_shrink = (c->style->margin_auto & 3) != 0;          /* (Ed10 V9: with margin: auto, as wide as its content) */
            it[i].h = layout_block(c, cx, y + it[i].mt, cwid, depth + 1, &it[i].mt, &it[i].mb);
        } else it[i].h = run_bfc(n, c, c->next, cx, y, cwid, depth + 1);
        it[i].last = L->n;
        int outer = it[i].h + it[i].mt + it[i].mb;
        if (it[i].rspan == 1 && outer > rowh[it[i].row]) rowh[it[i].row] = outer;
    }
    for (int i = 0; i < nk; i++) if (it[i].rspan > 1) {             /* over several rows: the last grows if they're too short */
        int have = rg * (it[i].rspan - 1), end = it[i].row + it[i].rspan, outer = it[i].h + it[i].mt + it[i].mb;
        if (end > rows) end = rows;
        for (int r = it[i].row; r < end; r++) have += rowh[r];
        if (outer > have && end > 0) rowh[end - 1] += outer - have;
    }
    if (rows && !st->grid_rows && !st->packed) {                     /* a set height with rows that say nothing: they share it (align-content: normal) */
        int edge = (st->padding[0] + st->padding[2] + st->border[0] + st->border[2]) * zoom, have = rg * (rows - 1);
        int want = st->height.unit == 'p' ? st->height.v * zoom : 0;
        if (st->min_height.unit == 'p' && st->min_height.v * zoom - edge > want) want = st->min_height.v * zoom - edge;
        for (int r = 0; r < rows; r++) have += rowh[r];
        for (int r = 0, extra = want - have; r < rows && extra > 0; r++) { int add = extra / (rows - r); rowh[r] += add; extra -= add; }
    }
    for (int r = 0, cy = 0; r < rows; r++) { rowy[r] = cy; cy += rowh[r] + rg; }
    for (int i = 0; i < nk; i++) {
        int end = it[i].row + it[i].rspan;
        if (end > rows) end = rows;
        const struct css_style *cs = it[i].n->style;
        int room_h = rowy[end - 1] + rowh[end - 1] - rowy[it[i].row], dy = rowy[it[i].row], a = flex_align(st, cs);
        int outer = it[i].h + it[i].mt + it[i].mb;
        if (a == FA_CENTER && outer < room_h) dy += (room_h - outer) / 2;
        else if (a == FA_END && outer < room_h) dy += room_h - outer;
        if (dy) shift_range(it[i].first, it[i].last, 0, dy);
        int newh = room_h - it[i].mt - it[i].mb;
        if (a == FA_STRETCH && it[i].block && !cs->height.unit && newh > it[i].h)
            stretch_box(it[i].first, it[i].last, it[i].n, y + dy + it[i].mt, it[i].h, newh);
    }
    int height = rows ? rowy[rows - 1] + rowh[rows - 1] : 0;
    free(used); free(rowh);
    return height;
}

/* ---------- (Ed10 V9) Cutting off, and drawing order ---------- */
/* The LI_CLIP items become L->clips, each cut down to those around it; what's wholly outside is
   `gone`. page_h: how tall the flow is (what's cut off doesn't make the page longer). */
static void cut_off(int page_h) {
    int n = 0;
    for (int i = 0; i < L->n; i++) if (L->items[i].kind == LI_CLIP) n++;
    if (!n) return;
    L->clips = malloc((size_t)n * sizeof *L->clips);
    if (!L->clips) { for (int i = 0; i < L->n; i++) L->items[i].clip = 0; return; }
    for (int i = 0; i < L->n; i++) {                                 /* (a box's comes before everything in it) */
        struct layout_item *it = &L->items[i];
        const struct layout_cut *o = it->clip && L->items[it->clip - 1].kind == LI_CLIP ? &L->clips[L->items[it->clip - 1].len] : 0;
        if (it->kind == LI_CLIP) {
            struct layout_cut *k = &L->clips[L->nclips];
            int across = it->color & 1, down = it->color >> 1 & 1;
            k->x0 = across ? it->x : -FAR; k->x1 = across ? it->x + it->w : FAR;
            k->y0 = down ? it->y : -FAR; k->y1 = down ? it->y + it->h : FAR;
            if (o) { if (o->x0 > k->x0) k->x0 = o->x0; if (o->x1 < k->x1) k->x1 = o->x1; if (o->y0 > k->y0) k->y0 = o->y0; if (o->y1 < k->y1) k->y1 = o->y1; }
            it->len = L->nclips++;                                    /* (which one it is, for those in it) */
        } else if (o && (it->x >= o->x1 || it->x + it->w <= o->x0 || it->y >= o->y1 || it->y + it->h <= o->y0)) it->gone = 1;
    }
    int most = page_h;
    for (int i = 0; i < L->n; i++) {
        struct layout_item *it = &L->items[i];
        it->clip = it->clip && L->items[it->clip - 1].kind == LI_CLIP ? L->items[it->clip - 1].len + 1 : 0;
        if (it->gone || it->kind == LI_CLIP || (it->flags & LF_FIXED)) continue;
        int b = it->y + it->h;
        if (it->clip && L->clips[it->clip - 1].y1 < b) b = L->clips[it->clip - 1].y1;
        if (b > most) most = b;
    }
    if (most < L->height) L->height = most;
}
static int layer_cmp(const void *a, const void *b) {
    int i = *(const int *)a, j = *(const int *)b;
    if (layers[i].parent != layers[j].parent) return layers[i].parent < layers[j].parent ? -1 : 1;
    if (layers[i].z != layers[j].z) return layers[i].z < layers[j].z ? -1 : 1;
    int a1 = layers[i].n ? layers[i].n->ord : -1, b1 = layers[j].n ? layers[j].n->ord : -1;
    if (a1 != b1) return a1 < b1 ? -1 : 1;
    return i < j ? -1 : i > j;
}
struct order { int *by, *kids, *from, *count, *first, n; struct layout_item *out; };
static int is_frame(const struct layout_item *it, const struct layer *l) {   /* a layer's own background and borders */
    if (it->kind != LI_RECT && it->kind != LI_BGIMAGE) return 0;
    return l->n ? it->node == l->n : it->node && (!strcmp(it->node->tag, "body") || !strcmp(it->node->tag, "html"));
}
static void emit_layer(struct order *o, int k, int depth) {
    int a = o->from[k], b = o->from[k + 1], c0 = o->first[k], c1 = c0 + o->count[k], c = c0;
    int under = c < c1 && layers[o->kids[c]].z < 0;
    if (under) {
        for (int i = a; i < b; i++) if (is_frame(&L->items[o->by[i]], &layers[k])) o->out[o->n++] = L->items[o->by[i]];
        for (; c < c1 && layers[o->kids[c]].z < 0; c++) if (depth < 500) emit_layer(o, o->kids[c], depth + 1);
    }
    for (int i = a; i < b; i++) if (!under || !is_frame(&L->items[o->by[i]], &layers[k])) o->out[o->n++] = L->items[o->by[i]];
    for (; c < c1; c++) if (depth < 500) emit_layer(o, o->kids[c], depth + 1);
}
static void layers_order(void) {
    if (nlayers < 2 || L->n < 2) return;
    int nl = nlayers, *mem = calloc((size_t)L->n + 4 * (size_t)nl + 1, sizeof *mem);
    struct order o = { 0 };
    o.out = malloc((size_t)L->n * sizeof *o.out);
    if (!mem || !o.out) { free(mem); free(o.out); return; }           /* (no memory: in the page's own order) */
    o.by = mem; o.from = mem + L->n; o.kids = o.from + nl + 1; o.count = o.kids + nl; o.first = o.count + nl;
    for (int i = 0; i < L->n; i++) o.from[L->items[i].layer + 1]++;
    for (int k = 0; k < nl; k++) o.from[k + 1] += o.from[k];
    for (int i = 0; i < L->n; i++) o.by[o.from[L->items[i].layer] + o.count[L->items[i].layer]++] = i;
    memset(o.count, 0, (size_t)nl * sizeof *o.count);
    for (int k = 1; k < nl; k++) { o.kids[k - 1] = k; o.count[layers[k].parent]++; }
    qsort(o.kids, (size_t)(nl - 1), sizeof *o.kids, layer_cmp);
    for (int k = 1; k < nl; k++) o.first[k] = o.first[k - 1] + o.count[k - 1];
    emit_layer(&o, 0, 0);
    if (o.n == L->n) { free(L->items); L->items = o.out; L->room = L->n; } else free(o.out);
    free(mem);
}

/* (Ed10 V9) The ::before and ::after boxes: in the tree only while it's laid out. */
static void link_generated(struct dom_node *doc, int in) {
    for (struct dom_node *n = doc; n; n = dom_next(n, doc)) {
        if (n->type != DOM_ELEMENT || n->generated) continue;
        struct dom_node *b = n->gen[0], *a = n->gen[1];
        if (in) {
            if (b && n->gen_on[0]) { b->parent = n; b->prev = 0; b->next = n->first; if (n->first) n->first->prev = b; else n->last = b; n->first = b; }
            if (a && n->gen_on[1]) { a->parent = n; a->next = 0; a->prev = n->last; if (n->last) n->last->next = a; else n->first = a; n->last = a; }
        } else {
            if (b && n->first == b) { n->first = b->next; if (b->next) b->next->prev = 0; else n->last = 0; b->next = b->prev = 0; }
            if (a && n->last == a) { n->last = a->prev; if (a->prev) a->prev->next = 0; else n->first = 0; a->next = a->prev = 0; }
        }
    }
}

/* ---------- The page ---------- */
static void layout_all(struct layout *l, struct dom_node *doc, int width, int dk, int zm);
/* What of an item shows: its box, less what cuts it off. 0 = nothing. */
static int showing(const struct layout_item *it, struct layout_cut *r) {
    *r = (struct layout_cut){ it->x, it->y, it->x + it->w, it->y + it->h };
    if (it->clip) {
        const struct layout_cut *k = &L->clips[it->clip - 1];
        if (k->x0 > r->x0) r->x0 = k->x0;
        if (k->x1 < r->x1) r->x1 = k->x1;
        if (k->y0 > r->y0) r->y0 = k->y0;
        if (k->y1 < r->y1) r->y1 = k->y1;
    }
    return r->x1 > r->x0 && r->y1 > r->y0;
}
/* A see-through sheet over the whole window (or the whole page) dims it behind a pop-up. With no pop-up
   on it, it's one the page keeps out of sight in a way we don't follow, so it's left out: nothing on
   it is lost. about:page says which. */
static void empty_sheets(void) {
    for (int i = 0; i < L->n; i++) {
        struct layout_item *s = &L->items[i];
        unsigned see = s->color >> 24;
        struct layout_cut r, q;
        if (s->kind != LI_RECT || !see || see == 255 || s->gone || (s->flags & LF_BEHIND) || !s->node || !s->node->style || !showing(s, &r)) continue;
        int fixed = s->flags & LF_FIXED, high = fixed ? view_height : L->height;
        if (!fixed && (s->node->style->pos != POS_ABSOLUTE || high < view_height)) continue;
        int x0 = r.x0 > 0 ? r.x0 : 0, x1 = r.x1 < L->width ? r.x1 : L->width, y0 = r.y0 > 0 ? r.y0 : 0, y1 = r.y1 < high ? r.y1 : high;
        if (x1 - x0 < L->width / 10 * 9 || y1 - y0 < high / 10 * 9) continue;
        int any = 0;
        for (int j = i + 1; j < L->n && !any; j++) {
            const struct layout_item *t = &L->items[j];
            if (t->gone || t->unseen || t->kind == LI_CLIP || (fixed && !(t->flags & LF_FIXED)) || !showing(t, &q)) continue;
            if (t->kind == LI_RECT && ((t->color >> 24) || t->w < 40 || t->h < 20)) continue;
            if (t->kind == LI_TEXT && t->len == 1 && *t->text == ' ') continue;
            if (!fixed && (t->flags & LF_FIXED))                     /* (over a sheet on the page: a pop-up in the window's middle, not a bar along its edge) */
                any = q.x0 < L->width / 3 * 2 && q.x1 > L->width / 3 && q.y0 < view_height / 3 * 2 && q.y1 > view_height / 3;
            else any = q.x0 < x1 && q.x1 > x0 && q.y0 < y1 && q.y1 > y0;
        }
        if (!any) s->gone = 2;
    }
}

void layout_page(struct layout *l, struct dom_node *doc, int width, int dk, int zm) {
    link_generated(doc, 1);
    layout_all(l, doc, width, dk, zm);
    link_generated(doc, 0);
}
static void layout_all(struct layout *l, struct dom_node *doc, int width, int dk, int zm) {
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
    nlayers = cur_layer = cur_ctx = cur_clip = 0;                    /* (Ed10 V9) */
    layer_new(0, 0, 1);
    want_shrink = 0;
    want_bfc = 0;
    squeezed = 0;
    if (!root->style) {                                    /* (a page with no <html>: lay out what's there) */
        int fh = flow_bfc(doc, 8 * zoom, 8 * zoom, width - 16 * zoom, 0);
        cut_off(fh + 16 * zoom);
        layers_order();
        empty_sheets();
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
    cut_off(h + mt + mb);
    layers_order();
    empty_sheets();
}
