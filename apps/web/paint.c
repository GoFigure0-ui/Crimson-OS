/* paint.c — drawing a laid-out page (Edition 8 V8); see paint.h. */
#include <string.h>
#include <stdlib.h>
#include "web.h"
#include "dom.h"
#include "css.h"
#include "image.h"
#include "layout.h"
#include "paint.h"
#include "svg.h"
#include "image.h"

static struct paint_target *T;
static const struct paint_view *V;

static void fill(int x, int y, int w, int h, unsigned c) {
    int x0 = x < V->x ? V->x : x, y0 = y < V->y ? V->y : y;
    int x1 = x + w > V->x + V->w ? V->x + V->w : x + w, y1 = y + h > V->y + V->h ? V->y + V->h : y + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > T->width) x1 = T->width;
    if (y1 > T->height) y1 = T->height;
    for (int yy = y0; yy < y1; yy++) {
        unsigned *row = T->pixels + (long)yy * T->width;
        for (int xx = x0; xx < x1; xx++) row[xx] = c;
    }
}

static void dot(int x, int y, unsigned c) {
    if (x < V->x || y < V->y || x >= V->x + V->w || y >= V->y + V->h || x < 0 || y < 0 || x >= T->width || y >= T->height) return;
    T->pixels[(long)y * T->width + x] = c;
}

static void frame(int x, int y, int w, int h, unsigned c) {
    fill(x, y, w, 1, c); fill(x, y + h - 1, w, 1, c); fill(x, y, 1, h, c); fill(x + w - 1, y, 1, h, c);
}

static void glyph(int x, int y, unsigned char ch, unsigned c, int s, int flags) {
    const unsigned char *g = V->font + ch * 16;
    for (int r = 0; r < 16; r++) {
        unsigned bits = g[r];
        if (flags & LF_BOLD) bits |= bits >> 1;
        if (!bits) continue;
        int slant = (flags & LF_ITALIC) ? (15 - r) / 5 : 0;
        for (int i = 0; i < 9; i++) {                     /* (bold spills one pixel to the right) */
            int on = i < 8 ? (int)((bits >> (7 - i)) & 1) : ((flags & LF_BOLD) && (g[r] & 1));
            if (!on) continue;
            if (s == 1) dot(x + i + slant, y + r, c);
            else fill(x + (i + slant) * s, y + r * s, s, s, c);
        }
    }
}

static void text(int x, int y, const unsigned char *s, int len, unsigned c, int scale, int flags) {
    int w = 8 * scale;
    for (int i = 0; i < len; i++) if (s[i] != ' ') glyph(x + i * w, y + scale, s[i], c, scale, flags);
    if (flags & LF_UNDERLINE) fill(x, y + 16 * scale, len * w, scale, c);
    if (flags & LF_STRIKE) fill(x, y + 9 * scale, len * w, scale, c);
}

static unsigned blend(unsigned under, unsigned over) {
    unsigned a = over >> 24;
    if (a == 255) return over & 0xFFFFFF;
    if (a == 0) return under;
    unsigned r = ((over >> 16 & 255) * a + (under >> 16 & 255) * (255 - a)) / 255;
    unsigned g = ((over >> 8 & 255) * a + (under >> 8 & 255) * (255 - a)) / 255;
    unsigned b = ((over & 255) * a + (under & 255) * (255 - a)) / 255;
    return r << 16 | g << 8 | b;
}

/* (Ed10 V9) A see-through background: c's top byte is how see-through (255: nothing to draw). */
static void shade(int x, int y, int w, int h, unsigned c) {
    if (c >> 24 == 255) return;
    int x0 = x < V->x ? V->x : x, y0 = y < V->y ? V->y : y;
    int x1 = x + w > V->x + V->w ? V->x + V->w : x + w, y1 = y + h > V->y + V->h ? V->y + V->h : y + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > T->width) x1 = T->width;
    if (y1 > T->height) y1 = T->height;
    unsigned over = (255 - (c >> 24)) << 24 | (c & 0xFFFFFF);
    for (int yy = y0; yy < y1; yy++) {
        unsigned *row = T->pixels + (long)yy * T->width;
        for (int xx = x0; xx < x1; xx++) row[xx] = blend(row[xx], over);
    }
}

/* A picture, scaled to w x h (an average of the pixels it covers, when shrinking a lot).
   fit 1 (cover): cropped to fill the box without stretching; 2 (contain): fits inside it. */
static void picture_part(const struct web_image *im, int sx0, int sy0, int sw, int sh, int x, int y, int w, int h);
static void picture(const struct web_image *im, int x, int y, int w, int h, int fit) {
    if (w <= 0 || h <= 0 || im->width <= 0 || im->height <= 0) return;
    long iw = im->width, ih = im->height;
    if (fit == 1 && iw * h != ih * w) {
        if (iw * h > ih * w) { int sw = (int)(ih * w / h); picture_part(im, (int)(iw - sw) / 2, 0, sw ? sw : 1, (int)ih, x, y, w, h); }
        else { int sh = (int)(iw * h / w); picture_part(im, 0, (int)(ih - sh) / 2, (int)iw, sh ? sh : 1, x, y, w, h); }
        return;
    }
    if (fit == 2 && iw * h != ih * w) {
        if (iw * h > ih * w) { int nh = (int)(ih * w / iw); y += (h - nh) / 2; h = nh; }
        else { int nw = (int)(iw * h / ih); x += (w - nw) / 2; w = nw; }
    }
    picture_part(im, 0, 0, (int)iw, (int)ih, x, y, w, h);
}
static int tint_on; static unsigned tint;               /* (Ed10 V6) a mask: this colour, the picture's alpha */
static void picture_part(const struct web_image *im, int sx0, int sy0, int sw, int sh, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    int y0 = y < V->y ? V->y : y, y1 = y + h > V->y + V->h ? V->y + V->h : y + h;
    int x0 = x < V->x ? V->x : x, x1 = x + w > V->x + V->w ? V->x + V->w : x + w;
    if (y0 < 0) y0 = 0;
    if (x0 < 0) x0 = 0;
    if (y1 > T->height) y1 = T->height;
    if (x1 > T->width) x1 = T->width;
    int fx = sw / w, fy = sh / h;
    int sx2 = fx >= 2 ? 2 : 1, sy2 = fy >= 2 ? 2 : 1;
    for (int yy = y0; yy < y1; yy++) {
        long sy = sy0 + (long)(yy - y) * sh / h;
        unsigned *row = T->pixels + (long)yy * T->width;
        for (int xx = x0; xx < x1; xx++) {
            long sx = sx0 + (long)(xx - x) * sw / w;
            unsigned p;
            if (sx2 * sy2 == 1) p = im->pixels[sy * im->width + sx];
            else {
                unsigned a = 0, r = 0, g = 0, b = 0, n = 0;
                for (int dy = 0; dy < sy2; dy++)
                    for (int dx = 0; dx < sx2; dx++) {
                        long px = sx + dx * fx / 2, py = sy + dy * fy / 2;
                        if (px >= im->width) px = im->width - 1;
                        if (py >= im->height) py = im->height - 1;
                        unsigned q = im->pixels[py * im->width + px];
                        a += q >> 24; r += q >> 16 & 255; g += q >> 8 & 255; b += q & 255; n++;
                    }
                p = (a / n) << 24 | (r / n) << 16 | (g / n) << 8 | (b / n);
            }
            if (tint_on) p = (p & 0xFF000000u) | tint;
            row[xx] = blend(row[xx], p);
        }
    }
}

/* (Ed10 V6) A box's background picture (x, y, w, h: the box on the target): sized by
   background-size, placed by background-position, tiled by background-repeat,
   and kept inside the box. */
static int bg_len(const struct css_len *l, int box) { return l->unit == '%' ? box * l->v / 100 + l->add : l->v + l->add; }
static void background(const struct web_image *im, const struct css_style *st, int x, int y, int w, int h) {
    if (!im || im->width <= 0 || im->height <= 0 || w <= 0 || h <= 0) return;
    long iw = im->width, ih = im->height, tw = iw, th = ih;
    if (st->bg_size == BG_COVER || st->bg_size == BG_CONTAIN) {
        int wide = iw * h > ih * w;                               /* (wider in shape than the box) */
        if ((st->bg_size == BG_COVER) == wide) { th = h; tw = iw * h / ih; }
        else { tw = w; th = ih * w / iw; }
    } else {
        int has_w = st->bg_w.unit != 0, has_h = st->bg_h.unit != 0;
        if (has_w) tw = bg_len(&st->bg_w, w);
        if (has_h) th = bg_len(&st->bg_h, h);
        if (has_w && !has_h) th = ih * tw / iw;
        if (has_h && !has_w) tw = iw * th / ih;
    }
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;
    /* position: a percentage lines that point of the picture up with that point of the box */
    long px = st->bg_x.unit == '%' ? (w - tw) * st->bg_x.v / 100 + st->bg_x.add : st->bg_x.v + st->bg_x.add;
    long py = st->bg_y.unit == '%' ? (h - th) * st->bg_y.v / 100 + st->bg_y.add : st->bg_y.v + st->bg_y.add;
    /* clip to the box (and the window) */
    struct paint_view clip = *V;
    const struct paint_view *was = V;
    int cx0 = x > V->x ? x : V->x, cy0 = y > V->y ? y : V->y;
    int cx1 = x + w < V->x + V->w ? x + w : V->x + V->w, cy1 = y + h < V->y + V->h ? y + h : V->y + V->h;
    if (cx1 <= cx0 || cy1 <= cy0) return;
    clip.x = cx0; clip.y = cy0; clip.w = cx1 - cx0; clip.h = cy1 - cy0;
    V = &clip;
    long x0 = x + px, y0 = y + py;
    if (st->bg_repeat & 1) { while (x0 > cx0) x0 -= tw; while (x0 + tw <= cx0) x0 += tw; }
    if (st->bg_repeat & 2) { while (y0 > cy0) y0 -= th; while (y0 + th <= cy0) y0 += th; }
    int tiles = 0;
    for (long ty = y0; ty < cy1 && tiles < 4000; ty += th) {
        for (long tx = x0; tx < cx1 && tiles < 4000; tx += tw) {
            picture_part(im, 0, 0, (int)iw, (int)ih, (int)tx, (int)ty, (int)tw, (int)th);
            tiles++;
            if (!(st->bg_repeat & 1)) break;
        }
        if (!(st->bg_repeat & 2)) break;
    }
    V = was;
}

static int is_type(struct dom_node *n, const char *t) { const char *ty = dom_attr(n, "type"); return ty && !strcmp(ty, t); }

static void control(const struct layout_item *it, int x, int y) {
    struct dom_node *n = it->node;
    int dark = V->dark, w = it->w, h = it->h;
    unsigned bg = dark ? 0x101010 : 0xFFFFFF, fg = dark ? 0xE0E0E0 : 0x000000, line = dark ? 0x666666 : 0x767676;
    unsigned char buf[240];
    int focused = V->focus == n, chosen = V->chosen == n;
    if (!strcmp(n->tag, "input") && (is_type(n, "checkbox") || is_type(n, "radio"))) {
        fill(x, y, w, h, bg);
        frame(x, y, w, h, chosen ? 0xFF5577 : line);
        int on = n->checked >= 0 ? n->checked : dom_attr(n, "checked") != 0;
        if (on) fill(x + 4, y + 4, w - 8, h - 8, dark ? 0xFF5577 : 0x0060DF);
        return;
    }
    int button = !strcmp(n->tag, "button") || (!strcmp(n->tag, "input") && (is_type(n, "submit") || is_type(n, "button") || is_type(n, "reset") || is_type(n, "image")));
    if (button) {
        int hot = V->hover == n || chosen;
        fill(x, y, w, h, hot ? (dark ? 0xC2C3C7 : 0xD0D0D7) : (dark ? 0x333333 : 0xE9E9ED));
        frame(x, y, w, h, line);
        const char *l = dom_attr(n, "value");
        char tmp[80];
        if (!strcmp(n->tag, "button")) {
            char *t = dom_text_content(n);
            int k = 0;
            if (t) { for (char *c = t; *c && k < 79; c++) tmp[k++] = (*c == '\n' || *c == '\t' || *c == '\r') ? ' ' : *c; free(t); }
            while (k && tmp[k - 1] == ' ') k--;
            int st = 0;
            while (st < k && tmp[st] == ' ') st++;
            tmp[k] = 0;
            l = tmp + st;
        }
        if (!l || !*l) l = is_type(n, "reset") ? "Reset" : !strcmp(n->tag, "button") ? "Button" : "Submit";
        int len = 0;
        const unsigned char *p = (const unsigned char *)l, *e = p + strlen(l);
        while (p < e && len < 70) { char one[2]; const char *s = web_spell(web_next_char(&p, e), one); while (*s && len < 70) buf[len++] = (unsigned char)*s++; }
        int s = h >= 40 ? 2 : 1;
        if (len * 8 * s > w - 4) len = (w - 4) / (8 * s);          /* (a label that doesn't fit: as much as does) */
        if (len < 0) len = 0;
        text(x + (w - len * 8 * s) / 2, y + (h - 18 * s) / 2, buf, len, hot && dark ? 0x000000 : fg, s, 0);
        return;
    }
    fill(x, y, w, h, bg);
    frame(x, y, w, h, focused ? (dark ? 0xFFFFFF : 0x0060DF) : chosen ? 0xFF5577 : line);
    const char *val;
    char opt[160];
    if (!strcmp(n->tag, "select")) {
        struct dom_node *pick = 0, *firsto = 0;
        for (struct dom_node *o = n->first; o; o = o->next) {
            if (o->type != DOM_ELEMENT || strcmp(o->tag, "option")) continue;
            if (!firsto) firsto = o;
            if ((o->checked > 0) || (o->checked < 0 && dom_attr(o, "selected"))) pick = o;
        }
        if (!pick) pick = firsto;
        opt[0] = 0;
        if (pick) { char *t = dom_text_content(pick); if (t) { int k = 0; for (char *c = t; *c && k < 159; c++) opt[k++] = *c == '\n' ? ' ' : *c; opt[k] = 0; free(t); } }
        val = opt;
        unsigned char arrow = 0x1F;
        text(x + w - 14, y + (h - 18) / 2, &arrow, 1, fg, 1, 0);
    } else if (!strcmp(n->tag, "textarea")) {
        val = n->value ? n->value : "";
        if (!n->value && n->first && n->first->type == DOM_TEXT) val = n->first->text;
    } else val = n->value ? n->value : (dom_attr(n, "value") ? dom_attr(n, "value") : "");
    int len = 0, hint = 0;
    const char *show = val;
    if (!*val && !focused && dom_attr(n, "placeholder")) { show = dom_attr(n, "placeholder"); hint = 1; }
    const unsigned char *p = (const unsigned char *)show, *e = p + strlen(show);
    while (p < e && len < 230) {
        char one[2];
        const char *s = web_spell(web_next_char(&p, e), one);
        while (*s && len < 230) buf[len++] = is_type(n, "password") && !hint ? '*' : (unsigned char)*s, s++;
    }
    int room = (w - 8) / 8;
    if (room < 1) room = 1;
    int from = len > room - 1 && focused ? len - room + 1 : 0;
    int shown = len - from > room ? room : len - from;
    unsigned tc = fg;
    if (hint) {                                                      /* ::placeholder: its colour, mixed with what's under it */
        const struct css_style *ps = n->style;
        tc = ps && ps->ph_set && !dark ? blend(bg, (unsigned)(255 - ps->ph_see) << 24 | (ps->ph_color & 0xFFFFFF)) : 0x888888;
        if (ps && ps->ph_set && ps->ph_see == 255) shown = 0;
    }
    text(x + 4, y + (h > 30 ? 2 : (h - 18) / 2), buf + from, shown, tc, 1, 0);
    if (focused) fill(x + 4 + shown * 8, y + 3, 2, h - 6 > 16 ? 16 : h - 6, dark ? 0xFF5577 : 0x000000);
}

/* (Ed10 V9) Would an <svg> look different from when it was last drawn? (its colours, or what a script did to it) */
static unsigned mix(unsigned h, unsigned v) { return (h ^ v) * 16777619u; }
static int svg_moved(struct dom_node *svg) {
    if (svg->svg_run == css_runs()) return 0;
    svg->svg_run = css_runs();
    unsigned h = 2166136261u;
    for (struct dom_node *n = svg; n; n = dom_next(n, svg)) {
        if (n->type != DOM_ELEMENT) continue;
        for (int i = 0; i < n->nattrs; i++) for (const char *c = n->attrs[i].value; c && *c; c++) h = mix(h, (unsigned char)*c);
        const struct css_style *st = n->style;
        if (!st) continue;
        h = mix(mix(mix(h, st->color), st->fill), st->stroke);
        h = mix(mix(h, st->stop), (unsigned)st->stroke_w);
        h = mix(h, (unsigned)st->fill_k << 24 | (unsigned)st->stroke_k << 16 | (unsigned)st->stop_k << 8 | st->opacity);
        h = mix(h, st->display == D_NONE); if (n == svg) h = mix(h, st->turn);
    }
    for (struct dom_node *a = svg->parent; a && a->type == DOM_ELEMENT; a = a->parent)      /* (fill is passed down) */
        if (a->style && a->style->fill_k) { h = mix(mix(h, a->style->fill), a->style->fill_k); break; }
    if (h == svg->svg_key) return 0;
    svg->svg_key = h;
    if (svg->image_state == 3) svg->image_state = 0;
    return 1;
}

int paint_missed;
/* (Ed10 V9) An icon turned by quarters (a square one: others only by halves), or mirrored: see css.h. */
static void turn_picture(struct web_image *im, int how) {
    int w = im->width, h = im->height, q = how & 3;
    if ((q & 1) && w != h) q = 0;
    if (!q && !(how & 4)) return;
    unsigned *out = malloc((size_t)w * (size_t)h * sizeof *out);
    if (!out) return;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        int a = q == 0 ? x : q == 1 ? y : q == 2 ? w - 1 - x : w - 1 - y;     /* where (x, y) was before it was turned */
        int b = q == 0 ? y : q == 1 ? h - 1 - x : q == 2 ? h - 1 - y : x;
        if (how & 4) a = w - 1 - a;
        out[(long)y * w + x] = ((unsigned *)im->pixels)[(long)b * w + a];
    }
    free(im->pixels);
    im->pixels = out;
}
void paint_page(struct paint_target *t, const struct layout *L, const struct paint_view *v) {
    T = t; V = v;
    fill(v->x, v->y, v->w, v->h, L->background);
    int m = 0;
    /* (Ed9 V3.3) Two passes: the page, then what's fixed to the window on top. */
    for (int pass = 0; pass < 4; pass++) { m = 0;
    for (int i = 0; i < L->n; i++) {
        const struct layout_item *it = &L->items[i];
        int fixed = (it->flags & LF_FIXED) != 0;
        int root = !fixed && (it->kind == LI_RECT || it->kind == LI_BGIMAGE) && it->node && (!strcmp(it->node->tag, "body") || !strcmp(it->node->tag, "html"));
        if ((root ? 0 : fixed ? ((it->flags & LF_BEHIND) ? 1 : 3) : 2) != pass || it->gone || it->unseen || it->kind == LI_CLIP) continue;
        int sc = fixed ? 0 : v->scroll;
        V = v;
        if (it->y > sc + v->h || it->y + it->h < sc) { while (m < v->nmarks && v->marks[m].item < i) m++; continue; }
        int x = v->x + it->x, y = v->y + it->y - sc;
        struct paint_view cut;
        if (it->clip) {                                          /* (Ed10 V9) only what shows through the box that cuts it off */
            const struct layout_cut *k = &L->clips[it->clip - 1];
            long x0 = (long)v->x + k->x0, x1 = (long)v->x + k->x1, y0 = (long)v->y + k->y0 - sc, y1 = (long)v->y + k->y1 - sc;
            if (x0 < v->x) x0 = v->x;
            if (y0 < v->y) y0 = v->y;
            if (x1 > v->x + v->w) x1 = v->x + v->w;
            if (y1 > v->y + v->h) y1 = v->y + v->h;
            if (x1 <= x0 || y1 <= y0) continue;
            cut = *v;
            cut.x = (int)x0; cut.y = (int)y0; cut.w = (int)(x1 - x0); cut.h = (int)(y1 - y0);
            V = &cut;
        }
        switch (it->kind) {
        case LI_RECT: if (it->color >> 24) shade(x, y, it->w, it->h, it->color); else fill(x, y, it->w, it->h, it->color); break;
        case LI_TEXT: case LI_MARKER: {
            int cwid = 8 * (it->scale ? it->scale : 1);
            while (m < v->nmarks && v->marks[m].item < i) m++;
            for (int k = m; k < v->nmarks && v->marks[k].item == i; k++)
                fill(x + v->marks[k].from * cwid, y, v->marks[k].len * cwid, it->h, v->marks[k].colour);
            unsigned c = it->color;
            int flags = it->flags;
            struct dom_node *a = it->kind == LI_TEXT ? dom_ancestor(it->node, "a") : 0;
            if (a && (a == v->hover || a == v->chosen)) {
                if (a == v->chosen) { fill(x, y, it->w, it->h, v->dark ? 0xFF5577 : 0x0060DF); c = v->dark ? 0x000000 : 0xFFFFFF; }
                else { c = v->dark ? 0xFFFFFF : 0xD00020; flags |= LF_UNDERLINE; }
            }
            text(x, y, it->text, it->len, c, it->scale ? it->scale : 1, flags);
            break;
        }
        case LI_IMAGE: {
            struct dom_node *n = it->node, *root = n;
            if (v->still && !strcmp(n->tag, "svg")) {
                paint_missed = 1;
                if (n->image) picture(n->image, x, y, it->w, it->h, n->style ? n->style->object_fit : 0);
                break;
            }
            while (root->parent) root = root->parent;             /* (Ed10 V9: one a script has out of the page now isn't drawn anew: what it's made of may be gone) */
            if (!strcmp(n->tag, "svg") && it->w > 0 && it->h > 0 && root->type == DOM_DOCUMENT &&
                (svg_moved(n) || !n->image || n->image->width != it->w || n->image->height != it->h) && n->image_state != 3) {
                /* (Ed9 V3.3) An <svg> in the page: drawn at its size here (once; again if that or its colours change). */
                if (n->image) { image_free(n->image); n->image = 0; }
                n->image = svg_render(n, root, it->w, it->h, n->style ? n->style->color : 0);
                if (n->image && n->style && n->style->turn) turn_picture(n->image, n->style->turn);
                n->image_state = n->image ? 2 : 3;
            }
            if (n->image) picture(n->image, x, y, it->w, it->h, n->style ? n->style->object_fit : 0);
            else {
                fill(x, y, it->w, it->h, v->dark ? 0x1A1A1A : 0xEEEEEE);
                frame(x, y, it->w, it->h, v->dark ? 0x444444 : 0xBBBBBB);
                const char *alt = !strcmp(n->tag, "video") ? "Video (the Browser can't play it yet)" : dom_attr(n, "alt");
                if (alt && *alt && it->w > 24 && it->h >= 18) {
                    unsigned char b[120];
                    int len = 0;
                    const unsigned char *p = (const unsigned char *)alt, *e = p + strlen(alt);
                    while (p < e && len < 110) { char one[2]; const char *s = web_spell(web_next_char(&p, e), one); while (*s && len < 110) b[len++] = (unsigned char)*s++; }
                    int fit = (it->w - 8) / 8;
                    if (len > fit) len = fit;
                    text(x + 4, y + 2, b, len, v->dark ? 0x888888 : 0x666666, 1, 0);
                }
            }
            struct dom_node *a = dom_ancestor(n, "a");
            if (a && (a == v->hover || a == v->chosen)) frame(x, y, it->w, it->h, v->dark ? 0xFF5577 : 0xD00020);
            break;
        }
        case LI_CONTROL: control(it, x, y); break;
        case LI_BGIMAGE:
            if (!it->node->image || !it->node->style) break;
            if (it->flags & LF_MASK) {                         /* (Ed10 V6) a mask: fitted in the box, centred, in the box's colour */
                tint_on = 1; tint = it->color & 0xFFFFFF;
                picture(it->node->image, x, y, it->w, it->h, 2);
                tint_on = 0;
            } else background(it->node->image, it->node->style, x, y, it->w, it->h);
            break;
        }
    } }
    V = v;
}
