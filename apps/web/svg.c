/* svg.c — drawing SVG pictures (Edition 9 V3.3); see svg.h.

   How: each shape becomes outlines (curves cut into short straight
   pieces), moved by its transform; a stroke becomes the outline of a
   ribbon along the line. Then the outlines are filled row by row: four
   rows of samples per pixel, and the exact covered length along each,
   give every pixel how much of it is inside (smooth edges). That much of
   the colour is mixed in. */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "web.h"
#include "dom.h"
#include "css.h"
#include "image.h"
#include "svg.h"

/* (Crimson's C library has the double versions only.) */
#define cosf(x) ((float)cos(x))
#define sinf(x) ((float)sin(x))
#define tanf(x) ((float)tan(x))
#define atan2f(y, x) ((float)atan2((y), (x)))
#define floorf(x) ((float)floor(x))
#define ceilf(x) ((float)ceil(x))
#define atof(s) to_double(s)
static double to_double(const char *s) {          /* "-1.5e3" (the C library has no strtod) */
    double v = 0, frac = 0.1; int neg = 0, e = 0, eneg = 0;
    while (*s == ' ') s++;
    if (*s == '-' || *s == '+') neg = *s++ == '-';
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    if (*s == '.') for (s++; *s >= '0' && *s <= '9'; s++) { v += (*s - '0') * frac; frac /= 10; }
    if (*s == 'e' || *s == 'E') { s++; if (*s == '-' || *s == '+') eneg = *s++ == '-'; while (*s >= '0' && *s <= '9' && e < 300) e = e * 10 + (*s++ - '0'); }
    while (e-- > 0) v = eneg ? v / 10 : v * 10;
    return neg ? -v : v;
}

#define SVG_MAX_SIDE 2048
#define DEPTH_MAX 24

/* ---------- Numbers ---------- */
static int is_sp(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ','; }

/* One number at *s ("1.5", "-.5e2"), skipping spaces and commas before it.
   "1.5.5" is 1.5 then .5, as SVG paths allow. 0 if there's none. */
static int num(const char **s, float *out) {
    const char *p = *s;
    while (*p && is_sp(*p)) p++;
    const char *start = p;
    if (*p == '+' || *p == '-') p++;
    int digits = 0, dot = 0;
    while ((*p >= '0' && *p <= '9') || (*p == '.' && !dot)) { if (*p == '.') dot = 1; else digits++; p++; }
    if (!digits) return 0;
    if ((*p == 'e' || *p == 'E') && (p[1] == '-' || p[1] == '+' || (p[1] >= '0' && p[1] <= '9'))) {
        p++;
        if (*p == '+' || *p == '-') p++;
        while (*p >= '0' && *p <= '9') p++;
    }
    char buf[48];
    int n = (int)(p - start);
    if (n > 47) n = 47;
    memcpy(buf, start, (size_t)n);
    buf[n] = 0;
    *out = (float)atof(buf);
    *s = p;
    return 1;
}

/* A length: "12", "12px", "50%" (of `whole`), "1em" (16). */
static float length(const char *v, float whole, float fallback) {
    if (!v) return fallback;
    float f;
    const char *p = v;
    if (!num(&p, &f)) return fallback;
    while (*p == ' ') p++;
    if (*p == '%') return f * whole / 100;
    if (p[0] == 'e' && p[1] == 'm') return f * 16;
    if (p[0] == 'p' && p[1] == 't') return f * 4 / 3;
    return f;
}

/* ---------- Attributes, also from style="a: b; c: d" ---------- */
static const char *style_value(struct dom_node *n, const char *name, char *buf, int max) {
    const char *st = dom_attr(n, "style");
    size_t nl = strlen(name);
    while (st && *st) {
        while (*st == ' ' || *st == ';') st++;
        if (!strncmp(st, name, nl)) {
            const char *p = st + nl;
            while (*p == ' ') p++;
            if (*p == ':') {
                p++;
                while (*p == ' ') p++;
                int k = 0;
                while (*p && *p != ';' && k < max - 1) buf[k++] = *p++;
                while (k > 0 && buf[k - 1] == ' ') k--;
                buf[k] = 0;
                return buf;
            }
        }
        while (*st && *st != ';') st++;
    }
    return 0;
}
static const char *prop(struct dom_node *n, const char *name, char *buf, int max) {
    const char *v = style_value(n, name, buf, max);
    if (!v) v = dom_attr(n, name);
    static char out[4][256];                                         /* (var(): its value; four at a time are enough) */
    static int at;
    if (v && strstr(v, "var(")) { at = (at + 1) & 3; v = css_resolve(n, v, out[at], sizeof out[at]); }
    return v;
}

/* ---------- Transforms: x' = a x + c y + e, y' = b x + d y + f ---------- */
struct mat { float a, b, c, d, e, f; };
static const struct mat IDENTITY = { 1, 0, 0, 1, 0, 0 };
static struct mat mul(struct mat m, struct mat n) {       /* m then n applied after: m x n */
    struct mat r;
    r.a = m.a * n.a + m.c * n.b; r.b = m.b * n.a + m.d * n.b;
    r.c = m.a * n.c + m.c * n.d; r.d = m.b * n.c + m.d * n.d;
    r.e = m.a * n.e + m.c * n.f + m.e; r.f = m.b * n.e + m.d * n.f + m.f;
    return r;
}
static struct mat parse_transform(const char *v, struct mat m) {
    while (v && *v) {
        while (*v && (is_sp(*v))) v++;
        const char *name = v;
        while (*v && *v != '(') v++;
        if (*v != '(') break;
        v++;
        float a[6] = { 0 };
        int k = 0;
        while (k < 6 && num(&v, &a[k])) k++;
        while (*v && *v != ')') v++;
        if (*v) v++;
        struct mat t = IDENTITY;
        if (!strncmp(name, "translate", 9)) { t.e = a[0]; t.f = k > 1 ? a[1] : 0; }
        else if (!strncmp(name, "scale", 5)) { t.a = a[0]; t.d = k > 1 ? a[1] : a[0]; }
        else if (!strncmp(name, "rotate", 6)) {
            float r = a[0] * 3.14159265f / 180, cs = cosf(r), sn = sinf(r);
            struct mat rot = { cs, sn, -sn, cs, 0, 0 };
            if (k >= 3) {
                struct mat to = { 1, 0, 0, 1, a[1], a[2] }, back = { 1, 0, 0, 1, -a[1], -a[2] };
                t = mul(mul(to, rot), back);
            } else t = rot;
        }
        else if (!strncmp(name, "matrix", 6) && k == 6) { t.a = a[0]; t.b = a[1]; t.c = a[2]; t.d = a[3]; t.e = a[4]; t.f = a[5]; }
        else if (!strncmp(name, "skewX", 5)) t.c = tanf(a[0] * 3.14159265f / 180);
        else if (!strncmp(name, "skewY", 5)) t.b = tanf(a[0] * 3.14159265f / 180);
        m = mul(m, t);
    }
    return m;
}

/* ---------- Outlines ---------- */
struct pt { float x, y; };
struct outline {
    struct pt *p; int n, room;
    int *starts; int ns, sroom;          /* where each part (subpath) begins */
};
static void ol_free(struct outline *o) { free(o->p); free(o->starts); memset(o, 0, sizeof *o); }
static int ol_point(struct outline *o, float x, float y) {
    if (o->n == o->room) {
        int r = o->room ? o->room * 2 : 64;
        if (r > 1 << 20) return 0;
        struct pt *np = realloc(o->p, (size_t)r * sizeof *np);
        if (!np) return 0;
        o->p = np; o->room = r;
    }
    o->p[o->n].x = x; o->p[o->n].y = y; o->n++;
    return 1;
}
static void ol_begin(struct outline *o) {
    if (o->ns && o->starts[o->ns - 1] == o->n) return;     /* (an empty part: reuse) */
    if (o->ns == o->sroom) {
        int r = o->sroom ? o->sroom * 2 : 16;
        int *ns = realloc(o->starts, (size_t)r * sizeof *ns);
        if (!ns) return;
        o->starts = ns; o->sroom = r;
    }
    o->starts[o->ns++] = o->n;
}

/* Curves cut into pieces: about one per 3 pixels of their size. */
static int pieces(float span) { int k = (int)(span / 3); return k < 4 ? 4 : k > 64 ? 64 : k; }
static void cubic(struct outline *o, float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3, float scale) {
    float span = (fabsf(x1 - x0) + fabsf(y1 - y0) + fabsf(x2 - x1) + fabsf(y2 - y1) + fabsf(x3 - x2) + fabsf(y3 - y2)) * scale;
    int k = pieces(span);
    for (int i = 1; i <= k; i++) {
        float t = (float)i / k, u = 1 - t;
        ol_point(o, u * u * u * x0 + 3 * u * u * t * x1 + 3 * u * t * t * x2 + t * t * t * x3,
                    u * u * u * y0 + 3 * u * u * t * y1 + 3 * u * t * t * y2 + t * t * t * y3);
    }
}
static void quad(struct outline *o, float x0, float y0, float x1, float y1, float x2, float y2, float scale) {
    float span = (fabsf(x1 - x0) + fabsf(y1 - y0) + fabsf(x2 - x1) + fabsf(y2 - y1)) * scale;
    int k = pieces(span);
    for (int i = 1; i <= k; i++) {
        float t = (float)i / k, u = 1 - t;
        ol_point(o, u * u * x0 + 2 * u * t * x1 + t * t * x2, u * u * y0 + 2 * u * t * y1 + t * t * y2);
    }
}
/* An elliptical arc from (x0, y0) to (x, y), as SVG describes it. */
static void arc(struct outline *o, float x0, float y0, float rx, float ry, float rot, int large, int sweep, float x, float y, float scale) {
    rx = fabsf(rx); ry = fabsf(ry);
    if (rx < 1e-6f || ry < 1e-6f || (x0 == x && y0 == y)) { ol_point(o, x, y); return; }
    float phi = rot * 3.14159265f / 180, cp = cosf(phi), sp = sinf(phi);
    float dx = (x0 - x) / 2, dy = (y0 - y) / 2;
    float x1 = cp * dx + sp * dy, y1 = -sp * dx + cp * dy;
    float lam = (x1 * x1) / (rx * rx) + (y1 * y1) / (ry * ry);
    if (lam > 1) { float s = sqrtf(lam); rx *= s; ry *= s; }
    float num_ = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1;
    float den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
    float co = den > 0 && num_ > 0 ? sqrtf(num_ / den) : 0;
    if (large == sweep) co = -co;
    float cx1 = co * rx * y1 / ry, cy1 = -co * ry * x1 / rx;
    float cx = cp * cx1 - sp * cy1 + (x0 + x) / 2, cy = sp * cx1 + cp * cy1 + (y0 + y) / 2;
    float t1 = atan2f((y1 - cy1) / ry, (x1 - cx1) / rx);
    float t2 = atan2f((-y1 - cy1) / ry, (-x1 - cx1) / rx);
    float dt = t2 - t1;
    if (sweep && dt < 0) dt += 2 * 3.14159265f;
    else if (!sweep && dt > 0) dt -= 2 * 3.14159265f;
    int k = pieces(fabsf(dt) * (rx > ry ? rx : ry) * scale);
    for (int i = 1; i <= k; i++) {
        float t = t1 + dt * i / k;
        float ex = rx * cosf(t), ey = ry * sinf(t);
        ol_point(o, cp * ex - sp * ey + cx, sp * ex + cp * ey + cy);
    }
}

/* <path d="...">. */
static void path_data(struct outline *o, const char *d, float scale) {
    float cx = 0, cy = 0, sx = 0, sy = 0, lx = 0, ly = 0;      /* current, start of part, last control point */
    char cmd = 0, last = 0;
    while (d && *d) {
        while (*d && is_sp(*d)) d++;
        if (!*d) break;
        if ((*d >= 'A' && *d <= 'Z') || (*d >= 'a' && *d <= 'z')) cmd = *d++;
        else if (!cmd) break;
        int rel = cmd >= 'a';
        char C = (char)(rel ? cmd - 32 : cmd);
        float a[7];
        if (C == 'Z') {
            ol_point(o, sx, sy);
            cx = sx; cy = sy;
            last = 'Z';
            cmd = 0;
            continue;
        }
        int need = C == 'M' || C == 'L' || C == 'T' ? 2 : C == 'H' || C == 'V' ? 1 : C == 'S' || C == 'Q' ? 4 : C == 'C' ? 6 : C == 'A' ? 7 : 0;
        if (!need) { d++; continue; }
        int got = 0;
        while (got < need && num(&d, &a[got])) got++;
        if (got < need) break;
        float ox = rel ? cx : 0, oy = rel ? cy : 0;
        switch (C) {
        case 'M':
            cx = a[0] + ox; cy = a[1] + oy; sx = cx; sy = cy;
            ol_begin(o); ol_point(o, cx, cy);
            cmd = rel ? 'l' : 'L';                         /* more pairs after M are lines */
            break;
        case 'L': cx = a[0] + ox; cy = a[1] + oy; ol_point(o, cx, cy); break;
        case 'H': cx = a[0] + (rel ? cx : 0); ol_point(o, cx, cy); break;
        case 'V': cy = a[0] + (rel ? cy : 0); ol_point(o, cx, cy); break;
        case 'C':
            cubic(o, cx, cy, a[0] + ox, a[1] + oy, a[2] + ox, a[3] + oy, a[4] + ox, a[5] + oy, scale);
            lx = a[2] + ox; ly = a[3] + oy; cx = a[4] + ox; cy = a[5] + oy;
            break;
        case 'S': {
            float c1x = (last == 'C' || last == 'S') ? 2 * cx - lx : cx, c1y = (last == 'C' || last == 'S') ? 2 * cy - ly : cy;
            cubic(o, cx, cy, c1x, c1y, a[0] + ox, a[1] + oy, a[2] + ox, a[3] + oy, scale);
            lx = a[0] + ox; ly = a[1] + oy; cx = a[2] + ox; cy = a[3] + oy;
            break;
        }
        case 'Q':
            quad(o, cx, cy, a[0] + ox, a[1] + oy, a[2] + ox, a[3] + oy, scale);
            lx = a[0] + ox; ly = a[1] + oy; cx = a[2] + ox; cy = a[3] + oy;
            break;
        case 'T': {
            float c1x = (last == 'Q' || last == 'T') ? 2 * cx - lx : cx, c1y = (last == 'Q' || last == 'T') ? 2 * cy - ly : cy;
            quad(o, cx, cy, c1x, c1y, a[0] + ox, a[1] + oy, scale);
            lx = c1x; ly = c1y; cx = a[0] + ox; cy = a[1] + oy;
            break;
        }
        case 'A':
            arc(o, cx, cy, a[0], a[1], a[2], a[3] != 0, a[4] != 0, a[5] + ox, a[6] + oy, scale);
            cx = a[5] + ox; cy = a[6] + oy;
            break;
        }
        if (o->ns == 0) { ol_begin(o); }                   /* (a path not starting with M) */
        last = C;
    }
}

static void ellipse_outline(struct outline *o, float cx, float cy, float rx, float ry, float scale) {
    int k = pieces(2 * 3.14159265f * (rx > ry ? rx : ry) * scale);
    if (k < 12) k = 12;
    ol_begin(o);
    for (int i = 0; i <= k; i++) {
        float t = 2 * 3.14159265f * i / k;
        ol_point(o, cx + rx * cosf(t), cy + ry * sinf(t));
    }
}

static void points_list(struct outline *o, const char *v, int close) {
    float x, y, fx = 0, fy = 0;
    int first = 1;
    ol_begin(o);
    while (num(&v, &x) && num(&v, &y)) {
        if (first) { fx = x; fy = y; first = 0; }
        ol_point(o, x, y);
    }
    if (close && !first) ol_point(o, fx, fy);
}

/* ---------- Filling ---------- */
struct canvas { int w, h; unsigned *px; float *cov; };

struct edge { float x0, y0, x1, y1; int dir; };

/* Fills the outlines (already in pixels) with colour, alpha 0..1. */
static void fill_outlines(struct canvas *cv, const struct pt *p, const int *starts, int ns, int n, unsigned colour, float alpha, int evenodd) {
    if (alpha <= 0.002f || n < 2) return;
    struct edge *e = malloc((size_t)n * sizeof *e);
    if (!e) return;
    int ne = 0;
    float miny = 1e30f, maxy = -1e30f;
    for (int s = 0; s < ns; s++) {
        int a = starts[s], b = s + 1 < ns ? starts[s + 1] : n;
        if (b - a < 2) continue;
        for (int i = a; i < b; i++) {
            struct pt p0 = p[i], p1 = i + 1 < b ? p[i + 1] : p[a];     /* (each part closes itself) */
            if (p0.y == p1.y) continue;
            struct edge *ed = &e[ne++];
            if (p0.y < p1.y) { ed->x0 = p0.x; ed->y0 = p0.y; ed->x1 = p1.x; ed->y1 = p1.y; ed->dir = 1; }
            else { ed->x0 = p1.x; ed->y0 = p1.y; ed->x1 = p0.x; ed->y1 = p0.y; ed->dir = -1; }
            if (ed->y0 < miny) miny = ed->y0;
            if (ed->y1 > maxy) maxy = ed->y1;
        }
    }
    if (!ne) { free(e); return; }
    int y0 = (int)floorf(miny), y1 = (int)ceilf(maxy);
    if (y0 < 0) y0 = 0;
    if (y1 > cv->h) y1 = cv->h;
    struct cross { float x; int dir; } *xs = malloc((size_t)ne * sizeof *xs);
    if (!xs) { free(e); return; }
    for (int y = y0; y < y1; y++) {
        float *row = cv->cov + (long)y * cv->w;
        int touched_lo = cv->w, touched_hi = -1;
        for (int sub = 0; sub < 4; sub++) {
            float sy = y + (sub + 0.5f) / 4;
            int nx = 0;
            for (int i = 0; i < ne; i++) {
                const struct edge *ed = &e[i];
                if (sy < ed->y0 || sy >= ed->y1) continue;
                xs[nx].x = ed->x0 + (sy - ed->y0) * (ed->x1 - ed->x0) / (ed->y1 - ed->y0);
                xs[nx].dir = ed->dir;
                nx++;
            }
            for (int i = 1; i < nx; i++) {                     /* (few: insertion sort) */
                struct cross c = xs[i];
                int j = i - 1;
                while (j >= 0 && xs[j].x > c.x) { xs[j + 1] = xs[j]; j--; }
                xs[j + 1] = c;
            }
            int wind = 0;
            for (int i = 0; i + 1 < nx; i++) {
                wind += evenodd ? 1 : xs[i].dir;
                int inside = evenodd ? (wind & 1) : wind != 0;
                if (!inside) continue;
                float a = xs[i].x, b = xs[i + 1].x;
                if (a < 0) a = 0;
                if (b > cv->w) b = (float)cv->w;
                if (b <= a) continue;
                int ia = (int)a, ib = (int)b;
                if (ia == ib) { row[ia] += (b - a) / 4; }
                else {
                    row[ia] += (ia + 1 - a) / 4;
                    for (int k = ia + 1; k < ib; k++) row[k] += 0.25f;
                    if (ib < cv->w) row[ib] += (b - ib) / 4;
                }
                if (ia < touched_lo) touched_lo = ia;
                if (ib > touched_hi) touched_hi = ib < cv->w ? ib : cv->w - 1;
            }
        }
        /* Mix the colour in, as much as each pixel is covered. */
        unsigned r = (colour >> 16) & 255, g = (colour >> 8) & 255, b = colour & 255;
        for (int x = touched_lo; x <= touched_hi; x++) {
            float c = row[x];
            if (c <= 0) continue;
            row[x] = 0;
            if (c > 1) c = 1;
            float sa = c * alpha;
            unsigned *d = &cv->px[(long)y * cv->w + x];
            float da = (float)(*d >> 24) / 255;
            float oa = sa + da * (1 - sa);
            if (oa <= 0) continue;
            unsigned dr = (*d >> 16) & 255, dg = (*d >> 8) & 255, db = *d & 255;
            unsigned nr = (unsigned)((r * sa + dr * da * (1 - sa)) / oa + 0.5f);
            unsigned ng = (unsigned)((g * sa + dg * da * (1 - sa)) / oa + 0.5f);
            unsigned nb = (unsigned)((b * sa + db * da * (1 - sa)) / oa + 0.5f);
            *d = (unsigned)(oa * 255 + 0.5f) << 24 | nr << 16 | ng << 8 | nb;
        }
    }
    free(xs);
    free(e);
}

/* A stroke: each straight piece becomes a ribbon `width` wide (all turned
   the same way, so overlapping ones add up instead of cancelling), with
   round joins where it's thick enough to show. */
static void stroke_outlines(struct canvas *cv, const struct pt *p, const int *starts, int ns, int n, float width, unsigned colour, float alpha) {
    struct outline r = { 0 };
    float hw = width / 2;
    if (hw < 0.35f) hw = 0.35f;
    for (int s = 0; s < ns; s++) {
        int a = starts[s], b = s + 1 < ns ? starts[s + 1] : n;
        for (int i = a; i + 1 < b; i++) {
            float x0 = p[i].x, y0 = p[i].y, x1 = p[i + 1].x, y1 = p[i + 1].y;
            float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy);
            if (len < 1e-4f) continue;
            float nx = -dy / len * hw, ny = dx / len * hw;
            ol_begin(&r);
            ol_point(&r, x0 + nx, y0 + ny); ol_point(&r, x1 + nx, y1 + ny);
            ol_point(&r, x1 - nx, y1 - ny); ol_point(&r, x0 - nx, y0 - ny);
            if (hw > 1.2f && i + 1 < b - 1) ellipse_outline(&r, x1, y1, hw, hw, 1);
        }
    }
    /* (all pieces wound the same way: fix any turned the other way) */
    for (int s = 0; s < r.ns; s++) {
        int a = r.starts[s], b = s + 1 < r.ns ? r.starts[s + 1] : r.n;
        float area = 0;
        for (int i = a; i < b; i++) { struct pt p0 = r.p[i], p1 = i + 1 < b ? r.p[i + 1] : r.p[a]; area += p0.x * p1.y - p1.x * p0.y; }
        if (area < 0) for (int i = a, j = b - 1; i < j; i++, j--) { struct pt t = r.p[i]; r.p[i] = r.p[j]; r.p[j] = t; }
    }
    fill_outlines(cv, r.p, r.starts, r.ns, r.n, colour, alpha, 0);
    ol_free(&r);
}

/* ---------- Painting the tree ---------- */
struct paint {
    int fill_on; unsigned fill; float fill_op;
    int stroke_on; unsigned stroke; float stroke_op;
    float sw, opacity;
    int evenodd;
    unsigned current;
    float fill_a, stroke_a;               /* how solid the paint itself is */
};

struct ctx {
    struct canvas *cv;
    struct dom_node *doc;
    float vbw, vbh;                       /* the viewBox, for % lengths */
    int depth;
};

static float opacity_of(const char *v) {
    if (!v) return 1;
    float f = (float)atof(v);
    if (strchr(v, '%')) f /= 100;
    return f < 0 ? 0 : f > 1 ? 1 : f;
}

/* A colour: none, currentColor, a CSS colour, or url(#gradient) (its
   first stop's colour stands in). */
static int paint_colour(struct ctx *c, const char *v, unsigned current, unsigned *out, float *alpha) {
    *alpha = 1;
    if (!v) return -1;
    while (*v == ' ') v++;
    if (!strncmp(v, "none", 4) || !strncmp(v, "transparent", 11)) return 0;
    if (!strncmp(v, "currentColor", 12) || !strncmp(v, "currentcolor", 12)) { *out = current; return 1; }
    if (!strncmp(v, "url(", 4)) {
        const char *h = strchr(v, '#');
        char id[64];
        int k = 0;
        if (h) for (h++; *h && *h != ')' && *h != '"' && *h != '\'' && k < 63; ) id[k++] = *h++;
        id[k] = 0;
        struct dom_node *g = k && c->doc ? dom_by_id(c->doc, id) : 0;
        /* (its most solid stop's colour stands in, as see-through as its stops are on average) */
        float best = -1, sum = 0;
        int ns = 0;
        for (struct dom_node *s = g ? g->first : 0; s; s = s->next) {
            if (s->type != DOM_ELEMENT || strcmp(s->tag, "stop")) continue;
            char buf[64];
            unsigned col = 0;
            float a = 1;
            const struct css_style *ss = s->style;
            if (ss && ss->stop_k == 2) { col = ss->stop & 0xFFFFFF; a = (255 - (ss->stop >> 24)) / 255.0f; }
            else {
                const char *sc = prop(s, "stop-color", buf, sizeof buf);
                int r = sc ? css_parse_color(sc, &col) : 1;             /* (not said: black) */
                if (!r) continue;
                a = r == 2 ? 0 : sc ? (255 - css_see) / 255.0f : 1;
            }
            const char *so = prop(s, "stop-opacity", buf, sizeof buf);
            if (so) a *= opacity_of(so);
            if (a > best) { best = a; *out = col & 0xFFFFFF; }
            sum += a; ns++;
        }
        if (ns) { *alpha = sum / ns; return 1; }
        *out = 0x888888;                                        /* (no stops: grey) */
        return 1;
    }
    int r = css_parse_color(v, out);
    if (r == 1) *alpha = (255 - css_see) / 255.0f;
    return r == 2 ? 0 : r ? 1 : -1;
}
/* Fill or stroke: what the styles say (they know style="" too), else the attribute. */
static int paint_of(struct ctx *c, struct dom_node *n, const char *name, int k, unsigned css, unsigned current, unsigned *out, float *alpha) {
    char buf[96];
    *alpha = 1;
    if (k == 1) return 0;
    if (k == 3) { *out = current; return 1; }
    if (k == 2) { *out = css & 0xFFFFFF; *alpha = (255 - (css >> 24)) / 255.0f; return 1; }
    return paint_colour(c, prop(n, name, buf, sizeof buf), current, out, alpha);
}

static struct paint inherit_paint(struct ctx *c, struct dom_node *n, struct paint p) {
    char buf[96];
    const char *v;
    unsigned col;
    float al;
    const struct css_style *st = n->style;
    if ((v = prop(n, "color", buf, sizeof buf)) && css_parse_color(v, &col)) p.current = col;
    int r;
    if ((r = paint_of(c, n, "fill", st ? st->fill_k : 0, st ? st->fill : 0, p.current, &col, &al)) >= 0) { p.fill_on = r; p.fill_a = al; if (r) p.fill = col; }
    if ((r = paint_of(c, n, "stroke", st ? st->stroke_k : 0, st ? st->stroke : 0, p.current, &col, &al)) >= 0) { p.stroke_on = r; p.stroke_a = al; if (r) p.stroke = col; }
    if (st && st->stroke_w) p.sw = (st->stroke_w - 1) / 1000.0f;
    else if ((v = prop(n, "stroke-width", buf, sizeof buf))) p.sw = length(v, c->vbw, p.sw);
    if ((v = prop(n, "fill-opacity", buf, sizeof buf))) p.fill_op = opacity_of(v);
    if ((v = prop(n, "stroke-opacity", buf, sizeof buf))) p.stroke_op = opacity_of(v);
    if ((v = prop(n, "fill-rule", buf, sizeof buf))) p.evenodd = !strncmp(v, "evenodd", 7);
    if (st && st->opacity) p.opacity *= (255 - st->opacity) / 255.0f;
    else if ((v = prop(n, "opacity", buf, sizeof buf))) p.opacity *= opacity_of(v);
    return p;
}

static void draw_shape(struct ctx *c, struct outline *o, struct mat m, const struct paint *p) {
    if (!o->n) return;
    for (int i = 0; i < o->n; i++) {                            /* into pixels */
        float x = o->p[i].x, y = o->p[i].y;
        o->p[i].x = m.a * x + m.c * y + m.e;
        o->p[i].y = m.b * x + m.d * y + m.f;
    }
    if (!o->ns) { int keep = o->n; o->n = 0; ol_begin(o); o->n = keep; }     /* (one part, from the start) */
    if (p->fill_on) fill_outlines(c->cv, o->p, o->starts, o->ns, o->n, p->fill, p->fill_op * p->fill_a * p->opacity, p->evenodd);
    if (p->stroke_on && p->sw > 0) {
        float s = sqrtf(fabsf(m.a * m.d - m.b * m.c));
        stroke_outlines(c->cv, o->p, o->starts, o->ns, o->n, p->sw * s, p->stroke, p->stroke_op * p->stroke_a * p->opacity);
    }
}

static float attr_len(struct ctx *c, struct dom_node *n, const char *name, float whole) {
    (void)c;
    char buf[48];
    return length(prop(n, name, buf, sizeof buf), whole, 0);
}

static void draw_node(struct ctx *c, struct dom_node *n, struct mat m, struct paint p);

static void draw_children(struct ctx *c, struct dom_node *n, struct mat m, struct paint p) {
    for (struct dom_node *k = n->first; k; k = k->next) if (k->type == DOM_ELEMENT) draw_node(c, k, m, p);
}

static void draw_node(struct ctx *c, struct dom_node *n, struct mat m, struct paint p) {
    if (c->depth > DEPTH_MAX) return;
    const char *t = n->tag;
    if (!strcmp(t, "defs") || !strcmp(t, "symbol") || !strcmp(t, "title") || !strcmp(t, "desc") || !strcmp(t, "style") ||
        !strcmp(t, "script") || !strcmp(t, "clippath") || !strcmp(t, "mask") || !strcmp(t, "lineargradient") ||
        !strcmp(t, "radialgradient") || !strcmp(t, "pattern") || !strcmp(t, "filter") || !strcmp(t, "metadata") ||
        !strcmp(t, "text") || !strcmp(t, "foreignobject")) return;
    char buf[64];
    const char *disp = prop(n, "display", buf, sizeof buf);
    if (disp && !strncmp(disp, "none", 4)) return;
    if (n->style && n->style->display == D_NONE) return;
    const char *vis = prop(n, "visibility", buf, sizeof buf);
    if (vis && !strncmp(vis, "hidden", 6)) return;
    p = inherit_paint(c, n, p);
    const char *tf = dom_attr(n, "transform");
    if (tf) m = parse_transform(tf, m);
    c->depth++;
    float scale = sqrtf(fabsf(m.a * m.d - m.b * m.c));
    struct outline o = { 0 };
    if (!strcmp(t, "g") || !strcmp(t, "a") || !strcmp(t, "switch")) draw_children(c, n, m, p);
    else if (!strcmp(t, "svg")) {                               /* (one inside another) */
        float x = attr_len(c, n, "x", c->vbw), y = attr_len(c, n, "y", c->vbh);
        struct mat t2 = { 1, 0, 0, 1, x, y };
        draw_children(c, n, mul(m, t2), p);
    }
    else if (!strcmp(t, "use")) {
        const char *href = dom_attr(n, "href");
        if (!href) href = dom_attr(n, "xlink:href");
        if (href && *href == '#' && c->doc) {
            struct dom_node *ref = dom_by_id(c->doc, href + 1);
            if (ref && ref != n) {
                float x = attr_len(c, n, "x", c->vbw), y = attr_len(c, n, "y", c->vbh);
                struct mat t2 = { 1, 0, 0, 1, x, y };
                struct mat mm = mul(m, t2);
                if (!strcmp(ref->tag, "symbol")) {
                    /* a symbol with its own viewBox: fitted to the use's size (or the symbol's) */
                    const char *vb = dom_attr(ref, "viewBox");
                    if (!vb) vb = dom_attr(ref, "viewbox");
                    float v[4];
                    int k = 0;
                    while (vb && k < 4 && num(&vb, &v[k])) k++;
                    float w = attr_len(c, n, "width", c->vbw), h = attr_len(c, n, "height", c->vbh);
                    if (k == 4 && v[2] > 0 && v[3] > 0) {
                        if (w <= 0) w = c->vbw;
                        if (h <= 0) h = c->vbh;
                        float s = w / v[2] < h / v[3] ? w / v[2] : h / v[3];
                        struct mat fit = { s, 0, 0, s, -v[0] * s + (w - v[2] * s) / 2, -v[1] * s + (h - v[3] * s) / 2 };
                        mm = mul(mm, fit);
                    }
                    draw_children(c, ref, mm, inherit_paint(c, ref, p));
                } else draw_node(c, ref, mm, p);
            }
        }
    }
    else if (!strcmp(t, "path")) { path_data(&o, dom_attr(n, "d"), scale); draw_shape(c, &o, m, &p); }
    else if (!strcmp(t, "rect")) {
        float x = attr_len(c, n, "x", c->vbw), y = attr_len(c, n, "y", c->vbh);
        float w = attr_len(c, n, "width", c->vbw), h = attr_len(c, n, "height", c->vbh);
        float rx = attr_len(c, n, "rx", c->vbw), ry = attr_len(c, n, "ry", c->vbh);
        if (rx > 0 && ry <= 0) ry = rx;
        if (ry > 0 && rx <= 0) rx = ry;
        if (rx > w / 2) rx = w / 2;
        if (ry > h / 2) ry = h / 2;
        if (w > 0 && h > 0) {
            ol_begin(&o);
            if (rx > 0.5f && ry > 0.5f) {                       /* rounded corners: quarter arcs */
                ol_point(&o, x + rx, y);
                ol_point(&o, x + w - rx, y); arc(&o, x + w - rx, y, rx, ry, 0, 0, 1, x + w, y + ry, scale);
                ol_point(&o, x + w, y + h - ry); arc(&o, x + w, y + h - ry, rx, ry, 0, 0, 1, x + w - rx, y + h, scale);
                ol_point(&o, x + rx, y + h); arc(&o, x + rx, y + h, rx, ry, 0, 0, 1, x, y + h - ry, scale);
                ol_point(&o, x, y + ry); arc(&o, x, y + ry, rx, ry, 0, 0, 1, x + rx, y, scale);
            } else {
                ol_point(&o, x, y); ol_point(&o, x + w, y); ol_point(&o, x + w, y + h); ol_point(&o, x, y + h); ol_point(&o, x, y);
            }
            draw_shape(c, &o, m, &p);
        }
    }
    else if (!strcmp(t, "circle")) {
        float r = attr_len(c, n, "r", c->vbw);
        if (r > 0) { ellipse_outline(&o, attr_len(c, n, "cx", c->vbw), attr_len(c, n, "cy", c->vbh), r, r, scale); draw_shape(c, &o, m, &p); }
    }
    else if (!strcmp(t, "ellipse")) {
        float rx = attr_len(c, n, "rx", c->vbw), ry = attr_len(c, n, "ry", c->vbh);
        if (rx > 0 && ry > 0) { ellipse_outline(&o, attr_len(c, n, "cx", c->vbw), attr_len(c, n, "cy", c->vbh), rx, ry, scale); draw_shape(c, &o, m, &p); }
    }
    else if (!strcmp(t, "line")) {
        ol_begin(&o);
        ol_point(&o, attr_len(c, n, "x1", c->vbw), attr_len(c, n, "y1", c->vbh));
        ol_point(&o, attr_len(c, n, "x2", c->vbw), attr_len(c, n, "y2", c->vbh));
        struct paint q = p;
        q.fill_on = 0;                                          /* (a line is only a stroke) */
        draw_shape(c, &o, m, &q);
    }
    else if (!strcmp(t, "polyline") || !strcmp(t, "polygon")) {
        points_list(&o, dom_attr(n, "points"), !strcmp(t, "polygon"));
        draw_shape(c, &o, m, &p);
    }
    ol_free(&o);
    c->depth--;
}

/* ---------- The whole picture ---------- */
static int read_viewbox(struct dom_node *svg, float v[4]) {
    const char *vb = dom_attr(svg, "viewBox");
    if (!vb) vb = dom_attr(svg, "viewbox");
    int k = 0;
    while (vb && k < 4 && num(&vb, &v[k])) k++;
    return k == 4 && v[2] > 0 && v[3] > 0;
}

void svg_natural_size(struct dom_node *svg, int *w, int *h) {
    float v[4];
    int has_vb = read_viewbox(svg, v);
    const char *aw = dom_attr(svg, "width"), *ah = dom_attr(svg, "height");
    float fw = aw && !strchr(aw, '%') ? length(aw, 0, 0) : 0, fh = ah && !strchr(ah, '%') ? length(ah, 0, 0) : 0;
    if (fw <= 0 && fh <= 0) { fw = has_vb ? v[2] : 150; fh = has_vb ? v[3] : 150; if (!has_vb) { fw = 300; fh = 150; } }
    else if (fw <= 0) fw = has_vb ? fh * v[2] / v[3] : fh;
    else if (fh <= 0) fh = has_vb ? fw * v[3] / v[2] : fw;
    *w = (int)(fw + 0.5f);
    *h = (int)(fh + 0.5f);
    if (*w < 1) *w = 1;
    if (*h < 1) *h = 1;
    if (*w > SVG_MAX_SIDE) *w = SVG_MAX_SIDE;
    if (*h > SVG_MAX_SIDE) *h = SVG_MAX_SIDE;
}

struct web_image *svg_render(struct dom_node *svg, struct dom_node *doc, int w, int h, unsigned colour) {
    if (w < 1 || h < 1) return 0;
    if (w > SVG_MAX_SIDE) w = SVG_MAX_SIDE;
    if (h > SVG_MAX_SIDE) h = SVG_MAX_SIDE;
    struct web_image *im = malloc(sizeof *im);
    struct canvas cv = { w, h, 0, 0 };
    cv.px = calloc((size_t)w * h, sizeof *cv.px);
    cv.cov = calloc((size_t)w * h, sizeof *cv.cov);
    if (!im || !cv.px || !cv.cov) { free(im); free(cv.px); free(cv.cov); return 0; }
    float v[4];
    struct mat m = IDENTITY;
    struct ctx c = { &cv, doc, (float)w, (float)h, 0 };
    if (read_viewbox(svg, v)) {
        /* fitted inside, centred (preserveAspectRatio's default), unless "none" */
        const char *par = dom_attr(svg, "preserveAspectRatio");
        if (!par) par = dom_attr(svg, "preserveaspectratio");
        float sx = w / v[2], sy = h / v[3];
        if (par && !strncmp(par, "none", 4)) { m.a = sx; m.d = sy; m.e = -v[0] * sx; m.f = -v[1] * sy; }
        else {
            float s = sx < sy ? sx : sy;
            m.a = m.d = s;
            m.e = -v[0] * s + (w - v[2] * s) / 2;
            m.f = -v[1] * s + (h - v[3] * s) / 2;
        }
        c.vbw = v[2]; c.vbh = v[3];
    } else {
        int nw, nh;
        svg_natural_size(svg, &nw, &nh);
        if (nw > 0 && nh > 0) { m.a = (float)w / nw; m.d = (float)h / nh; c.vbw = (float)nw; c.vbh = (float)nh; }
    }
    struct paint p = { 1, 0x000000, 1, 0, 0, 1, 1, 1, 0, colour, 1, 1 };
    for (struct dom_node *a = svg->parent; a && a->type == DOM_ELEMENT; a = a->parent)      /* (fill is passed down: .icon { fill: red } on what holds it) */
        if (a->style && a->style->fill_k) { p.fill_on = a->style->fill_k != 1; p.fill = a->style->fill_k == 3 ? colour : a->style->fill & 0xFFFFFF; break; }
    p = inherit_paint(&c, svg, p);
    draw_children(&c, svg, m, p);
    free(cv.cov);
    im->width = w; im->height = h; im->pixels = cv.px;
    return im;
}

int svg_is_svg(const char *data, long len) {
    long n = len < 1024 ? len : 1024;
    for (long i = 0; i + 4 < n; i++) if (data[i] == '<' && (data[i + 1] == 's' || data[i + 1] == 'S') && !strncmp(data + i + 1, "svg", 3)) return 1;
    return 0;
}

struct web_image *svg_decode(const char *data, long len, int max_side) {
    struct dom_node *doc = dom_parse(data, len);
    if (!doc) return 0;
    struct dom_node *svg = dom_find(doc, "svg");
    struct web_image *im = 0;
    if (svg) {
        int w, h;
        svg_natural_size(svg, &w, &h);
        if (max_side > 0 && (w > max_side || h > max_side)) {
            if (w >= h) { h = h * max_side / w; w = max_side; } else { w = w * max_side / h; h = max_side; }
            if (w < 1) w = 1;
            if (h < 1) h = 1;
        }
        im = svg_render(svg, doc, w, h, 0x000000);
    }
    dom_free(doc);
    return im;
}
