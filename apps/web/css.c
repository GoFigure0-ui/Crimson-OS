/* css.c — stylesheets and working out styles (Edition 8 V8); see css.h.

   Rules are filed under the last part of their selector (its id, a class,
   or its tag), so each element only checks the handful of rules that
   could apply, not all of them: big sites have thousands. Matching then
   goes right to left, as browsers do. The winners are applied in order of
   specificity and position, !important last, the style="" attribute above
   the sheets. Custom properties (--name) are passed down the tree and
   substituted wherever var() appears. */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "web.h"
#include "dom.h"
#include "css.h"

static char lc(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static int sp(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f'; }
static int ieq(const char *a, const char *b) { while (*a && *b) if (lc(*a++) != lc(*b++)) return 0; return *a == *b; }
static int istarts(const char *s, const char *p) { while (*p) if (lc(*s++) != lc(*p++)) return 0; return 1; }

/* ---------- Memory: one arena per sheet ---------- */
struct block { struct block *next; long used, size; char data[]; };
struct var_index;
struct css_var {
    const char *name, *value; struct css_var *up;
    unsigned h; int len;                                   /* (Ed10 V2) the name's hash and length */
    struct var_index *idx; unsigned hits;                  /* (an index of this one and all above it, once looked through often) */
};
struct var_index { int mask; struct css_var *slot[]; };

struct attrsel { const char *name, *value; char op; unsigned char ci; };     /* op: 0 has, '=' '~' '^' '$' '*' '|'; ci: (Ed10 V3) the "i" flag */
struct pseudo;
struct compound {
    const char *tag, *id;
    const char **cls; short ncls;
    struct attrsel *attrs; short nattrs;
    char comb;                                             /* how it relates to the part on its left: ' ' '>' '+' '~' */
    unsigned char first_child, last_child, root, link;
    unsigned char anchor;                                  /* (Ed10 V3) the element :has() is asked about */
    struct pseudo *ps; short nps;                          /* (Ed10 V3) other pseudo-classes */
    unsigned long long need;                               /* its tag, id and classes as bits (name_bits) */
};
/* (Ed10 V3) Pseudo-classes beyond the simple ones. :is(), :where(),
   :not() and :has() hold a list of selectors (for :has(), each starts with
   an "anchor" part: the element being asked about). :nth-child() and its
   family count from the start or the end, among all brothers, those of
   the same tag, or those matching a list ("of S"). */
enum { PS_IS, PS_NOT, PS_HAS, PS_NTH, PS_EMPTY, PS_CHECKED, PS_DISABLED, PS_ENABLED, PS_LANG, PS_NEVER, PS_POPOVER,
       PS_REQUIRED, PS_OPTIONAL, PS_READ_ONLY, PS_READ_WRITE, PS_PLACEHOLDER };
struct rule;
struct pseudo {
    unsigned char kind, from_end, of_type;
    int a, b;                                              /* :nth-...(an+b) */
    struct rule *list; short nlist;                        /* :is() and friends, "of S" */
    const char *arg;                                       /* :lang() */
    const struct dom_node *has_n; unsigned has_run; int has_is;   /* :has(): the last element asked about, in which css_compute, and the answer */
};
struct decl { const char *prop, *value; unsigned char important, noted, unknown, pid; };   /* unknown: (Ed10 V2) a property not understood: skipped */
struct rule { struct compound *parts; short nparts; int spec, order; struct decl *decls; short ndecls;
              unsigned short src;                          /* (Ed10 V9) the piece it came in (piece.id) */
              unsigned char layer;                         /* (Ed10 V3) its @layer (255: none) */
              unsigned stamp;                              /* (Ed10 V3) last element it was tried on (it may be in several buckets) */
              const char *text;                            /* (Ed10 V3) its selector as written (for the report) */
              unsigned char pe;                            /* (Ed10 V9) 1 ::before, 2 ::after */
              unsigned char says;                          /* (Ed10 V9) for those: it has content:, so it can make a box */
              short cq;                                    /* (Ed10 V9) the @container it's in (cqs[cq - 1]; 0 = none) */
              unsigned anc[4]; unsigned char nanc; };     /* (Ed10 V2) what must be among the element's ancestors */

#define BUCKETS 2048
struct filed { int rule; unsigned key, anc; };             /* key: the name's whole hash; anc: one thing it needs above it (0: nothing) */
struct bucket { struct filed *rules; int n, room; };
/* (Ed10 V9) What the sheet was made of: each <style> and linked sheet, in the page's order (css_update). */
struct piece { unsigned long long h; long len; int first, count; unsigned short id; unsigned char closed; };   /* its text's hash; its rules' orders, as read: first, how many; closed: it ends outside any { } */
struct css_sheet {
    struct block *tmp, *old;           /* what css_compute keeps (inline styles, variables, content:): this time's; and the earlier ones' that what's laid out may still point to (css_laid) */
    struct piece *pieces; int npieces, pieces_room, next_id, vw;
    struct block *mem;
    struct rule *rules; int nrules, rules_room;
    const char *layers[255]; int nlayers;                  /* (Ed10 V3) @layer names, in order */
    struct bucket ids[BUCKETS], classes[BUCKETS], tags[BUCKETS], any;
    struct bucket attrs[BUCKETS];                          /* (Ed10 V3) rules ending in [attr] only, by its name */
    int order;
    struct cquery { unsigned name; const char *cond; int len, up; int w[2]; char is[2]; } *cqs; int ncqs, cqs_room;   /* (Ed10 V9) @container (name) (cond); up: the one it's in */
    struct css_var *props;                                /* (Ed10 V9) @property: what a custom property is when nothing sets it */
    struct reach *reach;                                   /* (Ed10 V9) which names' coming and going reaches other elements */
    long kept;                                             /* bytes css_compute_touched has kept since the last css_compute */
    struct css_report rep;                                /* (Ed10 V1) */
};

/* (Ed10 V1) Notes something not understood ("kind" then a name). */
static inline unsigned long long cycles(void) {
#if defined(__x86_64__)
    unsigned lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((unsigned long long)hi << 32) | lo;
#elif defined(__clang__)
    return __builtin_readcyclecounter();                 /* (for testing on other machines) */
#else
    return 0;
#endif
}
static void note(struct css_sheet *s, const char *kind, const char *nm, long l) {
    if (!s) return;
    char what[40];
    int k = 0;
    for (const char *p = kind; *p && k < 39; p++) what[k++] = *p;
    for (long i = 0; i < l && k < 39; i++) what[k++] = nm[i];
    if (k && k < 39 && what[k - 1] == '(') what[k++] = ')';     /* ":not(" reads ":not()" */
    what[k] = 0;
    struct css_report *r = &s->rep;
    for (int i = 0; i < r->nitems; i++) if (!strcmp(r->item[i].what, what)) { r->item[i].n++; return; }
    if (r->nitems == CSS_REPORT_ITEMS) { r->others++; return; }
    memcpy(r->item[r->nitems].what, what, (size_t)k + 1);
    r->item[r->nitems++].n = 1;
}
const struct css_report *css_report_of(const struct css_sheet *s) { return s ? &s->rep : 0; }
/* Why the selector just read was dropped (parse_selector says, parse_sheet notes it). */
static const char *drop_kind;
static const char *drop_name;
static long drop_len;
#define DROP(kind, nm, l) do { drop_kind = (kind); drop_name = (nm); drop_len = (l); return 0; } while (0)

static int computing;
static void blocks_free(struct block *b) { for (struct block *n; b; b = n) { n = b->next; free(b); } }
static void *arena(struct css_sheet *s, long n) {
    struct block **m = computing ? &s->tmp : &s->mem;
    n = (n + 7) & ~7L;
    if (!*m || (*m)->used + n > (*m)->size) {
        long room = 65536 - (long)sizeof(struct block);  /* (Ed10 V5: header and all in 64 KB; 64 KB + header took a 128 KB block) */
        long size = n > room ? n : room;
        struct block *b = malloc(sizeof *b + size);
        if (!b) return 0;
        if (computing) s->kept += size;
        b->next = *m; b->used = 0; b->size = size;
        *m = b;
    }
    void *p = (*m)->data + (*m)->used;
    (*m)->used += n;
    return p;
}
static const char *keep(struct css_sheet *s, const char *a, long n) {
    char *c = arena(s, n + 1);
    if (!c) return "";
    memcpy(c, a, (size_t)n);
    c[n] = 0;
    return c;
}

struct css_sheet *css_new(void) { return calloc(1, sizeof(struct css_sheet)); }

static struct css_sheet *vars_sheet;
static void reach_free(struct reach *r);
static int touched_all = 1;                                /* (see css_touch_attr) */
void css_free(struct css_sheet *s) {
    if (!s) return;
    reach_free(s->reach);
    if (vars_sheet == s) { vars_sheet = 0; touched_all = 1; }
    blocks_free(s->mem); blocks_free(s->tmp); blocks_free(s->old);
    free(s->rules);
    for (int i = 0; i < BUCKETS; i++) { free(s->ids[i].rules); free(s->classes[i].rules); free(s->tags[i].rules); free(s->attrs[i].rules); }   /* (Ed10 V5: attrs were left) */
    free(s->any.rules);
    free(s->cqs);
    free(s->pieces);
    free(s);
}
/* (Ed10 V9) The page was laid out again: nothing drawn needs the styles from before. */
void css_laid(struct css_sheet *s) { if (s) { blocks_free(s->old); s->old = 0; } }
/* (Ed10 V9) Called every few milliseconds by whatever takes long here (and in layout.c), so the page can be scrolled meanwhile. */
void (*css_breathe)(void);

int css_rule_count(const struct css_sheet *s) { return s ? s->nrules : 0; }

/* (Ed10 V2) The ancestor filter. While styles are worked out, it holds
   the tags, ids and classes of the element's ancestors (counted, so they
   can be taken out again). A rule like ".nav li > a" needs a ".nav" and
   an "li" above the element: if the filter has never seen them, the rule
   can't match and isn't tried. (It can say "maybe" wrongly, never "no".) */
#define ANC_SIZE 8192
static unsigned short anc_count[ANC_SIZE];
static int anc_on;                                       /* 1 while css_compute keeps it */
static unsigned hash32(const char *k, char kind) { unsigned h = 2166136261u ^ (unsigned char)kind; while (*k) { h ^= (unsigned char)lc(*k++); h *= 16777619u; } return h ? h : 1; }
static unsigned hash32n(const char *k, long n, char kind) { unsigned h = 2166136261u ^ (unsigned char)kind; for (long i = 0; i < n; i++) { h ^= (unsigned char)lc(k[i]); h *= 16777619u; } return h ? h : 1; }
static void anc_add(unsigned h, int d) {
    anc_count[h % ANC_SIZE] += (unsigned short)d;
    anc_count[(h >> 13) % ANC_SIZE] += (unsigned short)d;
}
/* Each element's tag, id and classes as bits (two each), and what a part of a selector needs of them: a
   part whose bits aren't all there can't match (it may say "maybe" wrongly, never "no"). Only looked at
   while css_compute runs (it sets every element's first; scripts change them in between). */
static unsigned long long name_bits(unsigned h) { return 1ull << (h & 63) | 1ull << (h >> 26); }
static unsigned long long element_bits(const struct dom_node *n) {
    unsigned long long b = name_bits(hash32(n->tag, 't'));
    const char *id = dom_attr(n, "id"), *c = dom_attr(n, "class");
    if (id && *id) b |= name_bits(hash32(id, '#'));
    while (c && *c) {
        while (sp(*c)) c++;
        const char *w = c;
        while (*c && !sp(*c)) c++;
        if (c > w) b |= name_bits(hash32n(w, c - w, '.'));
    }
    return b;
}
static int anc_has(unsigned h) { return anc_count[h % ANC_SIZE] && anc_count[(h >> 13) % ANC_SIZE]; }
static void anc_element(const struct dom_node *n, int d) {      /* d = 1 in, -1 out */
    anc_add(hash32(n->tag, 't'), d);
    const char *id = dom_attr(n, "id");
    if (id && *id) anc_add(hash32(id, '#'), d);
    const char *c = dom_attr(n, "class");
    while (c && *c) {
        while (sp(*c)) c++;
        const char *w = c;
        while (*c && !sp(*c)) c++;
        if (c > w) anc_add(hash32n(w, c - w, '.'), d);
    }
}
static unsigned name_key(const char *k) { unsigned h = 5381; while (*k) h = h * 33 + (unsigned char)lc(*k++); return h; }
static unsigned name_key_n(const char *k, long n) { unsigned h = 5381; for (long i = 0; i < n; i++) h = h * 33 + (unsigned char)lc(k[i]); return h; }
static void file(struct bucket *b, int rule, unsigned key, unsigned anc) {
    if (b->n == b->room) {
        int room = b->room ? b->room * 2 : 8;
        struct filed *m = realloc(b->rules, (size_t)room * sizeof *m);
        if (!m) return;
        b->rules = m; b->room = room;
    }
    b->rules[b->n++] = (struct filed){ rule, key, anc };
}

/* ---------- Reading selectors ---------- */
static int ident_char(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || (unsigned char)c >= 0x80 || c == '\\'; }

static const char *read_ident(struct css_sheet *s, const char **ps, const char *end) {
    const char *a = *ps;
    char tmp[128];
    int n = 0;
    while (a < end && ident_char(*a)) {
        if (*a == '\\' && a + 1 < end) { a++; if (n < 127) tmp[n++] = *a++; continue; }
        if (n < 127) tmp[n++] = *a;
        a++;
    }
    *ps = a;
    return keep(s, tmp, n);
}

/* One selector (no commas) into a rule; 0 if it uses things we don't do. */
/* (Ed10 V3) A comma-separated list of selectors, inside :is(), :where(),
   :not(), :has() or "of S". Forgiving lists (:is, :where) leave out the
   ones that can't be read; the others fail with them. The highest
   specificity among them is put in *spec. */
static int parse_selector(struct css_sheet *s, const char *a, const char *end, struct rule *r, int depth, int relative);
static int parse_list(struct css_sheet *s, const char *a, const char *end, int depth, int relative, int forgiving,
                      struct rule **out, short *nout, int *spec) {
    struct rule tmp[16];
    int n = 0;
    *spec = 0;
    for (const char *p = a; p < end; ) {
        const char *q = p;
        int d = 0;
        while (q < end && (d || *q != ',')) {
            if (*q == '"' || *q == '\'') { char qc = *q++; while (q < end && *q != qc) q++; }
            else if (*q == '(' || *q == '[') d++;
            else if ((*q == ')' || *q == ']') && d) d--;
            q++;
        }
        if (q > end) q = end;
        struct rule r;
        memset(&r, 0, sizeof r);
        if (n < 16 && parse_selector(s, p, q, &r, depth + 1, relative)) { tmp[n++] = r; if (r.spec > *spec) *spec = r.spec; }
        else if (!forgiving) return 0;
        p = q < end ? q + 1 : q;
    }
    *nout = (short)n;
    *out = n ? arena(s, n * (long)sizeof **out) : 0;
    if (n && !*out) return 0;
    if (n) memcpy(*out, tmp, (size_t)n * sizeof *tmp);
    return 1;
}

/* "odd", "even", "3", "2n+1", "-n + 3": 1 if read (into a and b). */
static int parse_anb(const char *v, const char *end, int *pa, int *pb) {
    while (v < end && sp(*v)) v++;
    if (end - v >= 3 && istarts(v, "odd")) { *pa = 2; *pb = 1; return 1; }
    if (end - v >= 4 && istarts(v, "even")) { *pa = 2; *pb = 0; return 1; }
    int sign = 1, a = 0, b = 0, have_n = 0, digits = 0;
    if (v < end && (*v == '+' || *v == '-')) { if (*v == '-') sign = -1; v++; }
    long num = 0;
    while (v < end && *v >= '0' && *v <= '9') { num = num * 10 + (*v++ - '0'); digits = 1; if (num > 100000) return 0; }
    if (v < end && (*v == 'n' || *v == 'N')) {
        have_n = 1;
        a = sign * (digits ? (int)num : 1);
        v++;
        while (v < end && sp(*v)) v++;
        if (v < end && (*v == '+' || *v == '-')) {
            int bs = *v == '-' ? -1 : 1;
            v++;
            while (v < end && sp(*v)) v++;
            long bn = 0; int bd = 0;
            while (v < end && *v >= '0' && *v <= '9') { bn = bn * 10 + (*v++ - '0'); bd = 1; if (bn > 100000) return 0; }
            if (!bd) return 0;
            b = bs * (int)bn;
        }
    } else {
        if (!digits) return 0;
        b = sign * (int)num;
    }
    while (v < end && sp(*v)) v++;
    if (v != end) return 0;
    (void)have_n;
    *pa = a; *pb = b;
    return 1;
}

/* A pseudo-class by name (nm, l) with its argument (arg..ae, or none).
   1 = understood (into *c or a new entry of ps); 0 = not (DROP says why). */
static int pseudo_class(struct css_sheet *s, const char *nm, long l, const char *arg, const char *ae, struct compound *c,
                        struct pseudo *ps, int *nps, int depth, int *spec) {
#define IS(name) (l == (long)sizeof name - 1 && istarts(nm, name))
    struct pseudo p;
    memset(&p, 0, sizeof p);
    *spec = 100;                                              /* (a pseudo-class counts as a class) */
    if (arg) {
        if (depth > 3) DROP("selector: nested too deeply", "", 0);
        if (IS("is") || IS("matches") || IS("-webkit-any") || IS("-moz-any") || IS("where")) {
            p.kind = PS_IS;
            if (!parse_list(s, arg, ae, depth, 0, 1, &p.list, &p.nlist, spec)) return 0;
            if (IS("where")) *spec = 0;
        } else if (IS("not")) {
            p.kind = PS_NOT;
            if (!parse_list(s, arg, ae, depth, 0, 0, &p.list, &p.nlist, spec)) return 0;
        } else if (IS("has")) {
            p.kind = PS_HAS;
            if (!parse_list(s, arg, ae, depth, 1, 0, &p.list, &p.nlist, spec)) return 0;
        } else if (IS("nth-child") || IS("nth-last-child") || IS("nth-of-type") || IS("nth-last-of-type")) {
            p.kind = PS_NTH;
            p.from_end = IS("nth-last-child") || IS("nth-last-of-type");
            p.of_type = IS("nth-of-type") || IS("nth-last-of-type");
            const char *of = 0;                                 /* "2n+1 of .item" */
            for (const char *k = arg; k + 3 < ae; k++)
                if (sp(*k) && (k[1] == 'o' || k[1] == 'O') && (k[2] == 'f' || k[2] == 'F') && sp(k[3])) { of = k; break; }
            if (!parse_anb(arg, of ? of : ae, &p.a, &p.b)) DROP(":nth-child() we can't read", "", 0);
            if (of) {
                if (p.of_type) return 0;
                int ls;
                if (!parse_list(s, of + 4, ae, depth, 0, 0, &p.list, &p.nlist, &ls)) return 0;
                *spec += ls;
            }
        } else if (IS("lang")) {
            p.kind = PS_LANG;
            while (arg < ae && (sp(*arg) || *arg == '"' || *arg == '\'')) arg++;
            const char *e = arg;
            while (e < ae && !sp(*e) && *e != '"' && *e != '\'' && *e != ',') e++;
            p.arg = keep(s, arg, e - arg);
        } else if (IS("dir") || IS("state")) {
            p.kind = PS_NEVER;                                   /* (:dir(rtl): pages here are left to right) */
            if (IS("dir")) { while (arg < ae && sp(*arg)) arg++; if (ae - arg >= 3 && istarts(arg, "ltr")) return 1; }
        } else DROP(":", nm, l + 1);
    } else {
        if (IS("first-child")) { c->first_child = 1; return 1; }
        if (IS("last-child")) { c->last_child = 1; return 1; }
        if (IS("only-child")) { c->first_child = c->last_child = 1; return 1; }
        if (IS("root") || IS("scope")) { c->root = 1; return 1; }
        if (IS("link") || IS("any-link") || IS("-webkit-any-link")) { c->link = 1; return 1; }
        if (IS("first-of-type") || IS("last-of-type") || IS("only-of-type")) {
            p.kind = PS_NTH; p.of_type = 1; p.a = 0; p.b = 1;
            if (IS("only-of-type")) {                           /* first and last of its type */
                if (*nps >= 23) DROP("selector: too many pseudo-classes", "", 0);
                ps[(*nps)++] = p;
                p.from_end = 1;
            } else p.from_end = IS("last-of-type");
        }
        else if (IS("empty")) p.kind = PS_EMPTY;
        else if (IS("checked")) p.kind = PS_CHECKED;
        else if (IS("disabled")) p.kind = PS_DISABLED;
        else if (IS("enabled")) p.kind = PS_ENABLED;
        else if (IS("required")) p.kind = PS_REQUIRED;
        else if (IS("optional")) p.kind = PS_OPTIONAL;
        else if (IS("read-only") || IS("-moz-read-only")) p.kind = PS_READ_ONLY;
        else if (IS("read-write") || IS("-moz-read-write")) p.kind = PS_READ_WRITE;
        else if (IS("placeholder-shown") || IS("-moz-placeholder-shown")) p.kind = PS_PLACEHOLDER;
        else if (IS("popover-open")) p.kind = PS_POPOVER;
        else if (IS("defined")) return 1;                       /* (every element is) */
        /* States nothing is in when a page is first shown (the pointer isn't
           over it, nothing has the focus...): they never match, so
           :not(:hover) does. */
        else if (IS("hover") || IS("active") || IS("focus") || IS("focus-visible") || IS("focus-within") || IS("visited")
                 || IS("target") || IS("target-within") || IS("fullscreen") || IS("modal") || IS("open")
                 || IS("playing") || IS("paused") || IS("autofill") || IS("-webkit-autofill") || IS("indeterminate")
                 || IS("user-invalid") || IS("user-valid") || IS("picture-in-picture") || IS("closed")) p.kind = PS_NEVER;
        else DROP(":", nm, l);
    }
    if (*nps >= 24) DROP("selector: too many pseudo-classes", "", 0);
    ps[(*nps)++] = p;
    return 1;
#undef IS
}

/* (Ed10 V9) 1: "before", 2: "after", 0: anything else */
static int is_gen(const char *nm, long l) { return l == 11 && istarts(nm, "placeholder") ? 4 : l == 6 && istarts(nm, "before") ? 1 : l == 5 && istarts(nm, "after") ? 2 : 0; }

/* depth: how deep in :is() and friends; relative: (for :has()) the
   selector starts at the anchor, maybe with a combinator first ("> img"). */
static int parse_selector(struct css_sheet *s, const char *a, const char *end, struct rule *r, int depth, int relative) {
    struct compound parts[16];
    struct pseudo pss[24];                                      /* (the compound being read's; copied when it ends) */
    int n = 0, ids = 0, classes = 0, tags = 0, extra = 0;
    char comb = 0;
    while (a < end && sp(*a)) a++;
    if (relative) {                                            /* the anchor, then how the rest relates to it */
        memset(&parts[0], 0, sizeof parts[0]);
        parts[0].anchor = 1;
        n = 1;
        comb = ' ';
        if (a < end && (*a == '>' || *a == '+' || *a == '~')) { comb = *a++; while (a < end && sp(*a)) a++; }
        if (a >= end) return 0;
    }
    while (a < end) {
        if (n == 16) DROP("selector: too long", "", 0);
        struct compound *c = &parts[n];
        memset(c, 0, sizeof *c);
        c->comb = comb;
        const char *cls[24];
        struct attrsel at[4];
        int nps = 0;
        int any = 0;
        while (a < end && !sp(*a) && *a != '>' && *a != '+' && *a != '~') {
            any = 1;
            if (*a == '*') { a++; continue; }
            if (*a == '#') { a++; c->id = read_ident(s, &a, end); ids++; continue; }
            if (*a == '.') { a++; if (c->ncls == 24) DROP("selector: too many classes", "", 0); cls[c->ncls++] = read_ident(s, &a, end); classes++; continue; }
            if (*a == '[') {
                a++;
                if (c->nattrs == 4) DROP("selector: too many [attributes]", "", 0);
                struct attrsel *t = &at[c->nattrs++];
                while (a < end && sp(*a)) a++;
                t->name = read_ident(s, &a, end);
                while (a < end && sp(*a)) a++;
                t->op = 0; t->value = ""; t->ci = 0;
                if (a < end && *a != ']') {
                    if (*a == '=') t->op = '=';
                    else if (a + 1 < end && a[1] == '=') { t->op = *a; a++; }
                    else DROP("selector: attribute test ", a, 1);
                    a++;
                    while (a < end && sp(*a)) a++;
                    if (a < end && (*a == '"' || *a == '\'')) {
                        char q = *a++;
                        const char *v = a;
                        while (a < end && *a != q) a++;
                        t->value = keep(s, v, a - v);
                        if (a < end) a++;
                    } else t->value = read_ident(s, &a, end);
                    while (a < end && sp(*a)) a++;
                    if (a < end && (*a == 'i' || *a == 'I')) t->ci = 1;   /* (Ed10 V3) [x="y" i]: any case */
                    while (a < end && *a != ']') a++;
                }
                if (a < end) a++;
                classes++;
                continue;
            }
            if (*a == ':') {
                a++;
                if (a < end && *a == ':') { const char *pe = a + 1; while (pe < end && ident_char(*pe)) pe++; if (!is_gen(a + 1, pe - a - 1)) DROP("::", a + 1, pe - a - 1); a++; }
                const char *nm = a;
                while (a < end && ident_char(*a)) a++;
                long l = a - nm;
                if (is_gen(nm, l)) {                                 /* (Ed10 V9) ::before, ::after (or :before): the last thing in it */
                    if (depth || relative || (a < end && !sp(*a))) DROP("::", nm, l);
                    r->pe = (unsigned char)is_gen(nm, l);
                    tags++;
                    continue;
                }
                const char *arg = 0, *ae = 0;
                if (a < end && *a == '(') {                          /* (its argument: to the matching ")") */
                    int d = 1;
                    arg = ++a;
                    while (a < end) {
                        if (*a == '"' || *a == '\'') { char q = *a++; while (a < end && *a != q) a++; }
                        else if (*a == '(') d++;
                        else if (*a == ')' && !--d) break;
                        if (a < end) a++;
                    }
                    ae = a;
                    if (a < end) a++;
                }
                int sp_ = 0;
                if (!pseudo_class(s, nm, l, arg, ae, c, pss, &nps, depth, &sp_)) return 0;
                extra += sp_;
                continue;
            }
            if (ident_char(*a)) { c->tag = read_ident(s, &a, end); tags++; continue; }
            DROP("selector: character ", a, 1);
        }
        if (!any) return 0;
        if (c->tag) c->need |= name_bits(hash32(c->tag, 't'));
        if (c->id && *c->id) c->need |= name_bits(hash32(c->id, '#'));
        for (int k = 0; k < c->ncls; k++) if (*cls[k]) c->need |= name_bits(hash32(cls[k], '.'));
        if (c->ncls) { c->cls = arena(s, c->ncls * (long)sizeof *c->cls); if (!c->cls) return 0; memcpy(c->cls, cls, c->ncls * sizeof *cls); }
        if (c->nattrs) { c->attrs = arena(s, c->nattrs * (long)sizeof *c->attrs); if (!c->attrs) return 0; memcpy(c->attrs, at, c->nattrs * sizeof *at); }
        if (nps) { c->ps = arena(s, nps * (long)sizeof *c->ps); if (!c->ps) return 0; memcpy(c->ps, pss, (size_t)nps * sizeof *c->ps); c->nps = (short)nps; }
        n++;
        while (a < end && sp(*a)) a++;
        if (r->pe && a < end) return 0;                             /* (nothing can come after ::before) */
        comb = ' ';
        if (a < end && (*a == '>' || *a == '+' || *a == '~')) { comb = *a++; while (a < end && sp(*a)) a++; }
    }
    if (!n || (relative && n == 1)) return 0;
    r->parts = arena(s, n * (long)sizeof *r->parts);
    if (!r->parts) return 0;
    memcpy(r->parts, parts, n * sizeof *parts);
    r->nparts = (short)n;
    r->spec = ids * 10000 + classes * 100 + tags + extra;
    return 1;
}

/* ---------- Reading declarations ---------- */
static const char *skip_block(const char *a, const char *end);
/* (Ed10 V9) A quoted text, a at its quote: its closing quote (or the end of the line: it was never closed). A comment
   at a: its last character; 0 if it isn't one. Everything that looks for a bracket uses these: an apostrophe in a
   comment ("don't") used to swallow the rules after it. */
static const char *string_end(const char *a, const char *end) {
    char q = *a;
    for (a++; a < end && *a != q && *a != '\n'; a++) if (*a == '\\' && a + 1 < end) a++;
    return a < end ? a : end - 1;
}
static const char *comment_end(const char *a, const char *end) {
    if (a + 1 >= end || a[0] != '/' || a[1] != '*') return 0;
    for (a += 2; a + 1 < end; a++) if (a[0] == '*' && a[1] == '/') return a + 1;
    return end - 1;
}
/* Past a quoted text or a comment (the for loop's own step does the last character). */
#define SKIP_TEXT(p, e) do { const char *c_; if (*(p) == '"' || *(p) == '\'') (p) = string_end((p), (e)); else if ((c_ = comment_end((p), (e)))) (p) = c_; } while (0)
static const char *no_comments(const char *v) {             /* (a value, kept: its comments become a space) */
    char *w = (char *)v;
    const char *e = v + strlen(v);
    if (!strstr(v, "/*")) return v;
    for (const char *a = v; a < e; a++) {
        const char *c = comment_end(a, e);
        if (c) { a = c; *w++ = ' '; continue; }
        if (*a == '"' || *a == '\'') { const char *q = string_end(a, e); while (a < q) *w++ = *a++; }
        *w++ = *a;
    }
    while (w > v && sp(w[-1])) w--;
    *w = 0;
    while (sp(*v)) v++;
    return v;
}
static int parse_decls(struct css_sheet *s, const char *a, const char *end, struct decl **out) {
    /* (Ed10 V9) As many as there are: only a rule's first 128 used to count, and sites keep hundreds of
       custom properties (their spaces, colours and columns) in one ":root { ... }". */
    static struct decl *tmp;
    static int room;
    int n = 0;
    while (a < end && n < 30000) {
        if (n == room) {
            int more = room ? room * 2 : 128;
            struct decl *m = realloc(tmp, (size_t)more * sizeof *m);
            if (!m) break;
            tmp = m; room = more;
        }
        for (const char *c; a < end && (sp(*a) || *a == ';' || comment_end(a, end)); a++) if ((c = comment_end(a, end))) a = c;
        const char *p = a;
        /* A nested rule ("&.open { ... }", "@media ... { ... }"): not understood, and what's in it isn't this rule's. */
        if (p < end && !(p[0] == '-' && p[1] == '-')) {
            const char *q = p;
            for (int d = 0; q < end; q++) {
                SKIP_TEXT(q, end);
                if (*q == '(') d++;
                else if (*q == ')') { if (d) d--; }
                else if (!d && (*q == ';' || *q == '{')) break;
            }
            if (q < end && *q == '{') { a = skip_block(q, end); continue; }
        }
        while (a < end && *a != ':' && *a != ';') a++;
        if (a >= end || *a != ':') { while (a < end && *a != ';') a++; continue; }
        const char *pe = a;
        while (pe > p && sp(pe[-1])) pe--;
        a++;
        const char *v = a;
        int depth = 0;
        while (a < end && (depth || *a != ';')) {
            if (*a == '(') depth++;
            else if (*a == ')' && depth) depth--;
            else SKIP_TEXT(a, end);
            a++;
        }
        const char *ve = a < end ? a : end;
        while (v < ve && sp(*v)) v++;
        while (ve > v && sp(ve[-1])) ve--;
        int important = 0;
        if (ve - v >= 10 && istarts(ve - 10, "!important")) { important = 1; ve -= 10; while (ve > v && sp(ve[-1])) ve--; }
        if (pe > p && ve >= v) {
            char name[64];
            long pl = pe - p;
            int own = p[0] == '-' && p + 1 < pe && p[1] == '-';       /* (a custom property's name may be longer) */
            if (pl > 63) pl = 63;
            for (long i = 0; i < pl; i++) name[i] = p[0] == '-' && p[1] == '-' ? p[i] : lc(p[i]);   /* (--names keep their case) */
            name[pl] = 0;
            tmp[n].prop = own ? keep(s, p, pe - p) : keep(s, name, pl);
            tmp[n].value = no_comments(keep(s, v, ve - v));
            tmp[n].important = (unsigned char)important;
            tmp[n].noted = tmp[n].unknown = tmp[n].pid = 0;
            n++;
        }
    }
    *out = arena(s, n * (long)sizeof **out + 1);
    if (*out && n) memcpy(*out, tmp, n * sizeof *tmp);
    return n;
}

/* ---------- @media ---------- */
/* (Ed10 V3) @media, as the Browser is: a screen (landscape), a mouse
   (so hover: hover and pointer: fine), light colours, no motion (nothing
   moves here, so prefers-reduced-motion: reduce), one pixel per pixel.
   A list matches if any of its queries does; a feature it doesn't know
   doesn't match. */
static double num(const char **ps);
static double numstr(const char *s) { return num(&s); }   /* (Ed10 V3: Crimson's C library has no atof) */
static int media_len(const char *v, const char *e, double *px) {     /* "768px", "48em", "40rem" */
    while (v < e && sp(*v)) v++;
    const char *s = v;
    double n = num(&s);
    if (s == v) return 0;
    if (s < e && (lc(*s) == 'e' || lc(*s) == 'r')) n *= 16;
    *px = n;
    return 1;
}
static int media_feature(const char *a, const char *e, int vw) {   /* inside ( ): "min-width: 600px", "hover", "width >= 40em" */
    int vh = vw * 5 / 8;
    while (a < e && sp(*a)) a++;
    while (e > a && sp(e[-1])) e--;
    char name[40];
    int k = 0;
    const char *c = a;
    /* A range ("600px < width", "width <= 900px", "300px <= width <= 900px")? */
    const char *op = 0;
    for (const char *p = a; p < e; p++) if (*p == '<' || *p == '>' || (*p == '=' && (p == a || (p[-1] != '<' && p[-1] != '>')))) { op = p; break; }
    if (op) {
        /* Find the feature's name (the part that's a word) and test each comparison. */
        const char *parts[3][2]; char ops[2][3]; int np = 0, no = 0;
        const char *s = a;
        for (const char *p = a; p <= e; p++) {
            if (p == e || *p == '<' || *p == '>' || *p == '=') {
                if (np < 3) { parts[np][0] = s; parts[np][1] = p; np++; }
                if (p == e) break;
                int l = 0; char o[3] = { 0, 0, 0 };
                o[l++] = *p;
                if (p + 1 < e && p[1] == '=' && *p != '=') o[l++] = *++p;
                if (no < 2) memcpy(ops[no++], o, 3);
                s = p + 1;
            }
        }
        if (np < 2 || no != np - 1) return 0;
        int fi = -1;
        for (int i = 0; i < np; i++) {
            const char *x = parts[i][0], *y = parts[i][1];
            while (x < y && sp(*x)) x++;
            if (x < y && ((*x >= 'a' && *x <= 'z') || (*x >= 'A' && *x <= 'Z'))) fi = i;
        }
        if (fi < 0) return 0;
        const char *x = parts[fi][0], *y = parts[fi][1];
        while (x < y && sp(*x)) x++;
        while (y > x && sp(y[-1])) y--;
        double val;
        if (y - x == 5 && istarts(x, "width")) val = vw;
        else if (y - x == 6 && istarts(x, "height")) val = vh;
        else return 0;
        for (int i = 0; i < no; i++) {
            double lhs, rhs;
            if (i == fi) lhs = val; else if (!media_len(parts[i][0], parts[i][1], &lhs)) return 0;
            if (i + 1 == fi) rhs = val; else if (!media_len(parts[i + 1][0], parts[i + 1][1], &rhs)) return 0;
            const char *o = ops[i];
            int ok = !strcmp(o, "<") ? lhs < rhs : !strcmp(o, "<=") ? lhs <= rhs : !strcmp(o, ">") ? lhs > rhs : !strcmp(o, ">=") ? lhs >= rhs : lhs == rhs;
            if (!ok) return 0;
        }
        return 1;
    }
    while (c < e && *c != ':' && k < 39) name[k++] = lc(*c++);
    while (k && sp(name[k - 1])) k--;
    name[k] = 0;
    const char *v = c < e ? c + 1 : e;
    while (v < e && sp(*v)) v++;
    char val[40];
    int m = 0;
    while (v + m < e && m < 39) { val[m] = lc(v[m]); m++; }
    while (m && sp(val[m - 1])) m--;
    val[m] = 0;
    int has = c < e;
    double px;
#define F(x) (!strcmp(name, x))
#define V(x) (!strcmp(val, x))
    if (F("min-width") || F("min-device-width")) return media_len(v, e, &px) && vw >= px;
    if (F("max-width") || F("max-device-width")) return media_len(v, e, &px) && vw <= px;
    if (F("width")) return has ? media_len(v, e, &px) && vw == (int)px : 1;
    if (F("min-height")) return media_len(v, e, &px) && vh >= px;
    if (F("max-height")) return media_len(v, e, &px) && vh <= px;
    if (F("orientation")) return !has || V("landscape");
    if (F("hover") || F("any-hover")) return !has || V("hover");
    if (F("pointer") || F("any-pointer")) return !has || V("fine");
    if (F("prefers-color-scheme")) return V("light");
    if (F("prefers-reduced-motion")) return !has || V("reduce");
    if (F("prefers-reduced-transparency") || F("prefers-contrast") || F("prefers-reduced-data")) return has && V("no-preference");
    if (F("forced-colors") || F("inverted-colors")) return has && V("none");
    if (F("color")) return 1;
    if (F("monochrome")) return has && val[0] == '0';
    if (F("color-gamut")) return V("srgb");
    if (F("scripting")) return V("enabled");
    if (F("display-mode")) return V("browser");
    if (F("update")) return !has || V("fast");
    if (F("min-resolution") || F("-webkit-min-device-pixel-ratio") || F("min--moz-device-pixel-ratio")) return media_len(v, e, &px) && px <= (F("min-resolution") && strstr(val, "dpi") ? 96 : 1);
    if (F("max-resolution") || F("-webkit-max-device-pixel-ratio")) return media_len(v, e, &px) && px >= (F("max-resolution") && strstr(val, "dpi") ? 96 : 1);
    if (F("aspect-ratio") || F("min-aspect-ratio") || F("max-aspect-ratio")) {
        double w = numstr(val), h = 1;
        const char *sl = strchr(val, '/');
        if (sl) h = numstr(sl + 1);
        if (w <= 0 || h <= 0) return 0;
        double r = (double)vw / vh, want = w / h;
        return F("min-aspect-ratio") ? r >= want : F("max-aspect-ratio") ? r <= want : r == want;
    }
#undef F
#undef V
    return 0;
}
/* A condition: "(a) and (b)", "not (a)", "(a) or (b)", nested in ( ). */
static int media_cond(const char *a, const char *e, int vw) {
    while (a < e && sp(*a)) a++;
    if (e - a > 4 && istarts(a, "not") && (sp(a[3]) || a[3] == '(')) return !media_cond(a + 3, e, vw);
    int result = -1, joiner = 0;                                 /* joiner: 0 first, 'a' and, 'o' or */
    while (a < e) {
        while (a < e && sp(*a)) a++;
        if (a >= e) break;
        int one;
        if (*a == '(') {
            int d = 1;
            const char *b = ++a;
            while (a < e && d) { if (*a == '(') d++; else if (*a == ')') d--; if (d) a++; }
            /* "( (a) or (b) )" or a feature */
            const char *t = b;
            while (t < a && sp(*t)) t++;
            one = (*t == '(' || (a - t > 4 && istarts(t, "not") && (sp(t[3]) || t[3] == '('))) ? media_cond(b, a, vw) : media_feature(b, a, vw);
            if (a < e) a++;
        } else return 0;
        result = joiner == 0 ? one : joiner == 'a' ? (result && one) : (result || one);
        while (a < e && sp(*a)) a++;
        if (a >= e) break;
        if (e - a > 3 && istarts(a, "and")) { joiner = 'a'; a += 3; }
        else if (e - a > 2 && istarts(a, "or")) { joiner = 'o'; a += 2; }
        else return 0;
    }
    return result > 0;
}
static int media_query(const char *a, const char *e, int vw) {   /* "only screen and (...)", "not print", "(...)" */
    while (a < e && sp(*a)) a++;
    while (e > a && sp(e[-1])) e--;
    if (a >= e) return 1;
    if (*a == '(') return media_cond(a, e, vw);
    if (e - a > 4 && istarts(a, "not")) { const char *t = a + 3; while (t < e && sp(*t)) t++; if (*t == '(') return media_cond(a, e, vw); }
    int neg = 0;
    if (e - a > 4 && istarts(a, "not") && sp(a[3])) { neg = 1; a += 4; }
    else if (e - a > 5 && istarts(a, "only") && sp(a[4])) a += 5;
    while (a < e && sp(*a)) a++;
    const char *t = a;
    while (a < e && ident_char(*a)) a++;
    long tl = a - t;
    int type_ok = (tl == 3 && istarts(t, "all")) || (tl == 6 && istarts(t, "screen"));
    if (!type_ok && !(tl == 5 && istarts(t, "print")) && !(tl == 6 && istarts(t, "speech"))) return 0;   /* (a type we don't know: never) */
    int ok = type_ok;
    while (a < e && sp(*a)) a++;
    if (a < e) {
        if (!(e - a > 3 && istarts(a, "and"))) return 0;
        ok = ok && media_cond(a + 3, e, vw);
    }
    return neg ? !ok : ok;
}
static int media_ok(const char *a, const char *end, int vw) {
    int any = 0;
    for (const char *p = a; p <= end && !any; ) {                    /* any of a comma-separated list */
        const char *q = p;
        int d = 0;
        while (q < end && (d || *q != ',')) { if (*q == '(') d++; else if (*q == ')' && d) d--; q++; }
        if (media_query(p, q, vw)) any = 1;
        if (q >= end) break;
        p = q + 1;
    }
    return any;
}
int css_media(const char *q, int vw) { return media_ok(q, q + strlen(q), vw); }   /* (Ed10 V6: for <source media> and sizes) */

/* (Ed10 V3) @supports: a declaration is supported if the property is one
   the Browser understands (and, for display and position, the value too);
   selector() if it can be read. */
static int prop_known(const char *p);
static int supports_ok(struct css_sheet *s, const char *a, const char *e) {
    while (a < e && sp(*a)) a++;
    while (e > a && sp(e[-1])) e--;
    if (e - a > 4 && istarts(a, "not") && (sp(a[3]) || a[3] == '(')) return !supports_ok(s, a + 3, e);
    int result = -1, joiner = 0;
    while (a < e) {
        while (a < e && sp(*a)) a++;
        if (a >= e) break;
        int one = 0, fn = 0;
        if (e - a > 9 && istarts(a, "selector(")) { fn = 1; a += 8; }
        else if (*a != '(') {                                        /* font-tech() and other functions: no */
            while (a < e && *a != '(') a++;
            fn = 2;
        }
        if (a >= e || *a != '(') return 0;
        int d = 1;
        const char *b = ++a;
        while (a < e && d) { if (*a == '(') d++; else if (*a == ')') d--; if (d) a++; }
        const char *t = b;
        while (t < a && sp(*t)) t++;
        if (fn == 1) { struct rule r; memset(&r, 0, sizeof r); one = parse_selector(s, b, a, &r, 0, 0); }
        else if (fn == 2) one = 0;
        else if (*t == '(' || (a - t > 4 && istarts(t, "not") && (sp(t[3]) || t[3] == '('))) one = supports_ok(s, b, a);
        else {                                                       /* "display: grid" */
            const char *colon = t;
            while (colon < a && *colon != ':') colon++;
            if (colon < a) {
                char name[64], val[64];
                int k = 0;
                for (const char *p = t; p < colon && k < 63; p++) if (!sp(*p)) name[k++] = lc(*p);
                name[k] = 0;
                const char *v = colon + 1;
                while (v < a && sp(*v)) v++;
                int m = 0;
                while (v + m < a && m < 63) { val[m] = lc(v[m]); m++; }
                while (m && sp(val[m - 1])) m--;
                val[m] = 0;
                if (name[0] == '-' && name[1] == '-') one = 1;
                else if (!strcmp(name, "display")) {
                    static const char *ok[] = { "block", "inline", "inline-block", "flex", "inline-flex", "grid", "inline-grid", "none", "contents",
                                                "flow-root", "list-item", "table", "table-row", "table-cell", 0 };
                    for (int i = 0; ok[i]; i++) if (!strcmp(val, ok[i])) one = 1;
                } else if (!strcmp(name, "position")) one = !strcmp(val, "sticky") || !strcmp(val, "fixed") || !strcmp(val, "absolute") || !strcmp(val, "relative") || !strcmp(val, "static");
                else one = prop_known(name) && m > 0;
            }
        }
        if (a < e) a++;
        result = joiner == 0 ? one : joiner == 'a' ? (result && one) : (result || one);
        while (a < e && sp(*a)) a++;
        if (a >= e) break;
        if (e - a > 3 && istarts(a, "and")) { joiner = 'a'; a += 3; }
        else if (e - a > 2 && istarts(a, "or")) { joiner = 'o'; a += 2; }
        else return 0;
    }
    return result > 0;
}

/* (Ed10 V3) @layer: rules in a layer give way to rules in later layers,
   and all of them to rules in no layer (for !important it's the other
   way round). Layers are numbered as they're first named. */
static int layer_id(struct css_sheet *s, const char *name, long l) {
    for (int i = 0; i < s->nlayers; i++) if ((long)strlen(s->layers[i]) == l && !memcmp(s->layers[i], name, (size_t)l)) return i;
    if (s->nlayers == 255) return 254;
    s->layers[s->nlayers] = keep(s, name, l);
    return s->nlayers++;
}
static char cur_layer_name[160];
static int cur_layer = 255;                                      /* 255: no layer */
static int anon_layers;
/* "a.b" from the enclosing layer's name and this one */
static int enter_layer(struct css_sheet *s, const char *nm, long l, char *saved, int *saved_id) {
    strcpy(saved, cur_layer_name);
    *saved_id = cur_layer;
    char full[160];
    char anon[24];
    if (!l) { snprintf(anon, sizeof anon, "(anonymous %d)", ++anon_layers); nm = anon; l = (long)strlen(anon); }
    snprintf(full, sizeof full, "%s%s%.*s", cur_layer_name, cur_layer_name[0] ? "." : "", (int)l, nm);
    strcpy(cur_layer_name, full);
    cur_layer = layer_id(s, full, (long)strlen(full));
    return cur_layer;
}

/* ---------- Reading a whole sheet ---------- */
static const char *skip_block(const char *a, const char *end) {      /* a at '{': past its '}' */
    int depth = 0;
    for (; a < end; a++) {
        if (*a == '{') depth++;
        else if (*a == '}' && --depth == 0) return a + 1;
        else SKIP_TEXT(a, end);
    }
    return end;
}

/* Which bucket(s) a rule goes in, from the part that must match the
   element itself: its id, a class, its tag, an attribute's name, or
   (Ed10 V3) for ":is(.a, .b)" each alternative's (all must have one). */
static int compound_key(const struct compound *c) { return c->id || c->ncls || c->tag || c->nattrs; }
static void file_key(struct css_sheet *s, const struct compound *c, int i) {
    const struct rule *r = &s->rules[i];
    unsigned anc = r->nanc ? r->anc[0] : 0, k = name_key(c->id ? c->id : c->ncls ? c->cls[0] : c->tag ? c->tag : c->attrs[0].name);
    file(&(c->id ? s->ids : c->ncls ? s->classes : c->tag ? s->tags : s->attrs)[k % BUCKETS], i, k, anc);
}
static void file_rule(struct css_sheet *s, const struct compound *last, int i, int depth) {
    if (compound_key(last)) { file_key(s, last, i); return; }
    for (int k = 0; k < last->nps && depth < 2; k++) {
        const struct pseudo *p = &last->ps[k];
        if (p->kind != PS_IS || !p->nlist) continue;
        int all = 1;
        for (int j = 0; j < p->nlist && all; j++) all = compound_key(&p->list[j].parts[p->list[j].nparts - 1]);
        if (!all) continue;
        for (int j = 0; j < p->nlist; j++) file_key(s, &p->list[j].parts[p->list[j].nparts - 1], i);
        return;
    }
    file(&s->any, i, 0, s->rules[i].nanc ? s->rules[i].anc[0] : 0);
}
/* (Ed10 V9) What a change can reach. A script gives an element a class, or puts one in: that changes the
   element and what's in it, and others only through a few kinds of selector: ".x + y" and ".x ~ y" (its
   brothers), ":nth-child()", ":empty", and ":has(.x)" (something above). For each sheet, the names said in
   those places, as bits (they may say "yes" wrongly, never "no"); css_touch_attr and its like look here.
   Two questions: a name comes or goes on an element (any name in the selector counts), or an element with
   all its names comes or goes (one name of each part is enough: its key, without which it can't match).
   For :has(): what it looks for, and the key of the element it's asked of. */
#define SAID_BITS (1 << 19)                                /* (CNN says some 10,000 names: with 65,536 bits, one new name in seven seemed to be among them) */
struct dep { unsigned name, outer; unsigned char key, side, bro; };   /* name 0: any element; outer 0: any; side: it looks at brothers (2: at their places too); bro: the element asked is itself left of a + or ~ */
struct reach {
    unsigned char any[SAID_BITS / 8];                      /* named anywhere */
    unsigned char has[2048], bro[2048];                    /* ...in :has(); left of + or ~ (or in "of S") */
    unsigned char haskey[2048], brokey[2048], nthkey[2048], endkey[2048], placekey[3][2048], placeup[3][2048];   /* keys of the parts there; and of those with a general :nth-...(), counted from the start, or from the end; and with anything about their place (up: they've no key, but what they're in has: ".menu > :last-child"), [1] if it matters to what's in them: ".x:last-child a", [2] to the brothers after them */
    const struct attrsel **ats; int nats, ats_room;        /* every [name="value"] said anywhere, each once: does a new value change its answer? */
    struct dep *deps; int ndeps, deps_room;
    unsigned char lost;                                    /* (no memory for one of them: everything, always) */
    unsigned char has_any, bro_any, nth_any, end_any, place_any[3];   /* ...a part with no key: any element coming or going */
    unsigned char has_state, bro_state;                    /* :checked, :disabled and the like, there */
    unsigned char nth, end, last_of;                            /* a general :nth-...() at all, from the start, from the end; a :nth-last-child(n of S) */
    unsigned char bro_place;                               /* :first-child and the like, left of + or ~ */
    unsigned char empty, bro_empty, first, last, of_type;  /* :empty; left of + or ~; :first-child; :last-child; :first-of-type and :last-of-type */
    unsigned char next, chain;                             /* the most "+" in a row; a "~" after one */
};
static void reach_free(struct reach *r) { if (r) { free(r->deps); free(r->ats); } free(r); }
static void say(unsigned char *bits, unsigned size, unsigned h) { h ^= h >> 15; bits[(h / 8) % size] |= (unsigned char)(1u << (h & 7)); }
static int said(const unsigned char *bits, unsigned size, unsigned h) { h ^= h >> 15; return bits[(h / 8) % size] >> (h & 7) & 1; }
#define SAY(r, f, h) say((r)->f, sizeof (r)->f, h)
#define SAID(r, f, h) said((r)->f, sizeof (r)->f, h)
#define STATE_NAME 3u                                      /* (a dep's name for :checked and the like) */
static unsigned part_key(const struct compound *c) {
    return c->id && *c->id ? hash32(c->id, '#') : c->ncls ? hash32(c->cls[0], '.') : c->nattrs ? hash32(c->attrs[0].name, '[') : c->tag ? hash32(c->tag, 't') : 0;
}
static int never(const struct compound *c) { for (int k = 0; k < c->nps; k++) if (c->ps[k].kind == PS_NEVER) return 1; return 0; }
static void dep_add(struct reach *r, unsigned name, int key, struct dep d) {
    d.name = name; d.key = (unsigned char)key;
    if (key) { if (name) SAY(r, haskey, name); else r->has_any = 1; } else if (name == STATE_NAME) r->has_state = 1; else SAY(r, has, name);
    for (int i = 0; i < r->ndeps; i++) { struct dep *o = &r->deps[i]; if (o->name == d.name && o->outer == d.outer && o->key == d.key && o->side == d.side && o->bro == d.bro) return; }
    if (r->ndeps == r->deps_room) {
        int room = r->deps_room ? r->deps_room * 2 : 64;
        struct dep *m = realloc(r->deps, (size_t)room * sizeof *m);
        if (!m) { r->lost = 1; return; }
        r->deps = m; r->deps_room = room;
    }
    r->deps[r->ndeps++] = d;
}
static void at_add(struct reach *r, const struct attrsel *a) {
    for (int i = 0; i < r->nats; i++) { const struct attrsel *b = r->ats[i]; if (a->op == b->op && a->ci == b->ci && !strcmp(a->name, b->name) && (!a->op || !strcmp(a->value, b->value))) return; }
    if (r->nats == r->ats_room) {
        int room = r->ats_room ? r->ats_room * 2 : 32;
        const struct attrsel **m = realloc(r->ats, (size_t)room * sizeof *m);
        if (!m) { r->lost = 1; return; }
        r->ats = m; r->ats_room = room;
    }
    r->ats[r->nats++] = a;
}
static int reach_deep;                                     /* how many lists we're in */
/* What's known of the element a part is about, when the part itself names nothing (":not(:last-child)"): the whole
   part that's in, and the one to the left of that, if it's something the element is in. */
struct around { const struct compound *self, *up; int deep; };      /* deep: the rule is about something in it */
static struct around reach_at, reach_list;                 /* for the part being read; for the list in it */
static int keys_said(unsigned char *bits, const struct compound *c, int depth) {  /* its key, or each of ":is(.a, .b)"'s; 0: it has none */
    unsigned k = c ? part_key(c) : 0;
    if (k) { say(bits, 2048, k); return 1; }
    for (int i = 0; c && i < c->nps && depth < 4; i++) {
        const struct pseudo *p = &c->ps[i];
        if (p->kind != PS_IS || !p->nlist) continue;
        int all = 1;
        for (int j = 0; j < p->nlist && all; j++) all = keys_said(bits, &p->list[j].parts[p->list[j].nparts - 1], depth + 1);
        if (all) return 1;
    }
    return 0;
}
static void reach_rule(struct reach *r, const struct rule *u, int bro, unsigned own, const struct dep *in);
/* One part of a selector, about an element with the key `own` (if it has none itself). bro: that's left of a
   + or ~, or counted ("of S"); in: it's inside this :has(). */
static void reach_part(struct reach *r, const struct compound *c, int bro, unsigned own, const struct dep *in, int coming) {
    unsigned key = part_key(c);
    const struct around at = reach_at;
    if (key) own = key;
    unsigned nm[40];
    int n = 0;
    if (c->tag) nm[n++] = hash32(c->tag, 't');
    if (c->id) nm[n++] = hash32(c->id, '#');
    for (int k = 0; k < c->ncls; k++) nm[n++] = hash32(c->cls[k], '.');
    for (int k = 0; k < c->nattrs; k++) { nm[n++] = hash32(c->attrs[k].name, '['); at_add(r, &c->attrs[k]); }
    for (int k = 0; k < n; k++) { SAY(r, any, nm[k]); if (bro) SAY(r, bro, nm[k]); if (in) dep_add(r, nm[k], 0, *in); }
    int state = c->link, place = c->first_child || c->last_child, nth = 0, end = 0, listed = 0;
    if (c->first_child) r->first = 1;
    if (c->last_child) r->last = 1;
    reach_deep++;
    for (int k = 0; k < c->nps; k++) {
        const struct pseudo *p = &c->ps[k];
        if (p->kind == PS_NTH) { place = 1; if (p->of_type && p->a == 0 && p->b == 1) r->of_type = 1; else if (p->from_end) end = 1; else nth = 1; if (p->from_end && p->nlist) r->last_of = 1; }
        if (p->kind == PS_EMPTY) { r->empty = 1; place = 1; if (bro) r->bro_empty = 1; }
        if (p->kind >= PS_CHECKED && p->kind != PS_NEVER) state = 1;
        if (p->kind == PS_IS) listed = 1;
        for (int i = 0; i < p->nlist; i++) {
            if (p->kind == PS_HAS) {
                const struct rule *q = &p->list[i];
                struct dep d = { 0, own, 0, 0, (unsigned char)(bro != 0) };
                if (in) { d.outer = 0; d.side = 1; d.bro = 1; }      /* (in another, which the standard doesn't allow: anything above) */
                for (int j = 1; j < q->nparts; j++) if (q->parts[j].comb == '+' || q->parts[j].comb == '~') d.side = 1;
                reach_rule(r, q, 0, 0, &d);
            } else { if (p->kind != PS_NTH) reach_list = (struct around){ at.self ? at.self : c, at.up, at.deep }; else reach_list = (struct around){ 0, 0, 1 }; reach_rule(r, &p->list[i], bro || p->kind == PS_NTH, p->kind == PS_NTH ? 0 : own, in); }
        }
    }
    reach_deep--;
    if (place && (bro || in)) r->bro_place = 1;
    if (state) { if (bro) r->bro_state = 1; if (in) dep_add(r, STATE_NAME, 0, *in); }
    if (nth) { r->nth = 1; if (own) SAY(r, nthkey, own); else r->nth_any = 1; }
    if (end) { r->end = 1; if (own) SAY(r, endkey, own); else r->end_any = 1; }
    if (place) {
        /* (a bare tag says little, "div:last-child": what it's in says more, unless that's another bare tag) */
        const struct compound *self = at.self ? at.self : c;
        int bare = own && self->tag && own == hash32(self->tag, 't') && at.up && !(at.up->tag && part_key(at.up) == hash32(at.up->tag, 't'));
        for (int d = 0; d < 3; d++) {
            if ((d == 1 && !at.deep && !in) || (d == 2 && !bro && !in)) continue;
            if (bare && keys_said(r->placeup[d], at.up, 0)) { }
            else if (own) say(r->placekey[d], sizeof r->placekey[d], own);
            else if (!keys_said(r->placekey[d], c, 0) && !keys_said(r->placekey[d], at.self, 0) && !keys_said(r->placeup[d], at.up, 0)) r->place_any[d] = 1;
        }
    }
    if (!coming || c->anchor) return;
    /* (with no key of its own: ":is(.a, .b)" has its alternatives', said by them) */
    if (bro) { if (own) SAY(r, brokey, own); else if (!listed) r->bro_any = 1; }
    if (in) { if (place) { struct dep d = *in; if (d.side) d.side = 2; dep_add(r, 0, 1, d); } else if (own) dep_add(r, own, 1, *in); else if (!listed) dep_add(r, 0, 1, *in); }
}
static void reach_rule(struct reach *r, const struct rule *u, int bro, unsigned own, const struct dep *in) {
    const struct around outer = reach_list;
    reach_list = (struct around){ 0, 0, 0 };
    if (in) for (int j = 0; j < u->nparts; j++) if (never(&u->parts[j])) return;    /* (nothing ever matches it) */
    int run = 0;
    for (int j = 0; j < u->nparts; j++) {
        int right = j + 1 < u->nparts ? u->parts[j + 1].comb : 0, last = j + 1 == u->nparts;
        if (right == '+' && reach_deep) r->chain = 1;              /* (":is(.a + .b) + .c": what follows outside counts too) */
        if (right == '+') { if (++run > r->next) r->next = (unsigned char)run; } else { if (right == '~' && run) r->chain = 1; run = 0; }
        if (in && !u->parts[j].anchor && (right == '+' || right == '~')) dep_add(r, 0, 1, *in);     /* (something put between them is enough) */
        if (in && !j && u->parts[0].anchor && right == '+') dep_add(r, 0, 1, *in);
        reach_at = last ? outer : (struct around){ 0, 0, 1 };
        if (!reach_at.up && j && !u->parts[j - 1].anchor && (u->parts[j].comb == ' ' || u->parts[j].comb == '>')) reach_at.up = &u->parts[j - 1];
        reach_part(r, &u->parts[j], right == '+' || right == '~' || (bro && last), last ? own : 0, in, 1);
    }
}

static unsigned short cur_src;                              /* (Ed10 V9) the piece being read */
static void add_rule(struct css_sheet *s, struct rule *r) {
    if (s->nrules == s->rules_room) {
        int room = s->rules_room ? s->rules_room * 2 : 256;
        struct rule *m = realloc(s->rules, (size_t)room * sizeof *m);
        if (!m) return;
        s->rules = m; s->rules_room = room;
    }
    /* (Ed10 V2) What the ancestor filter needs: every part joined to the one
       on its right by " " or ">" is an ancestor (the parts left of "+" or
       "~" are brothers, but their own ancestors are the element's too). */
    r->nanc = 0;
    for (int j = r->nparts - 2; j >= 0; j--) {
        if (r->parts[j + 1].comb != ' ' && r->parts[j + 1].comb != '>') continue;
        const struct compound *c = &r->parts[j];
        if (c->id && r->nanc < 4) r->anc[r->nanc++] = hash32(c->id, '#');
        for (int k = 0; k < c->ncls && r->nanc < 4; k++) r->anc[r->nanc++] = hash32(c->cls[k], '.');
        if (c->tag && r->nanc < 4) r->anc[r->nanc++] = hash32(c->tag, 't');
    }
    int i = s->nrules++;
    s->rules[i] = *r;
    s->rules[i].stamp = 0;
    s->rules[i].src = cur_src;
    if (!(i & 63) && css_breathe) css_breathe();
    file_rule(s, &r->parts[r->nparts - 1], i, 0);
    if (!s->reach) s->reach = calloc(1, sizeof *s->reach);
    if (s->reach) reach_rule(s->reach, r, 0, 0, 0);
    else touched_all = 1;
}

static int cur_cq;                                         /* (Ed10 V9) the @container being read (0 = none) */
static void parse_sheet(struct css_sheet *s, const char *a, const char *end, int vw, int depth) {
    while (a < end) {
        while (a < end && sp(*a)) a++;
        if (a + 1 < end && a[0] == '/' && a[1] == '*') {
            a += 2;
            while (a + 1 < end && !(a[0] == '*' && a[1] == '/')) a++;
            a += 2;
            continue;
        }
        if (a >= end) break;
        if (*a == '}') { a++; continue; }
        if (*a == '@') {
            const char *at = a;
            while (a < end && *a != '{' && *a != ';') { SKIP_TEXT(a, end); a++; }
            if (a >= end) break;
            if (*a == ';') {                                         /* @import, @charset: skipped */
                if (istarts(at, "@layer")) {                         /* (Ed10 V3) "@layer base, theme;": their order */
                    for (const char *p = at + 6; p < a; ) {
                        while (p < a && (sp(*p) || *p == ',')) p++;
                        const char *q = p;
                        while (q < a && *q != ',' && !sp(*q)) q++;
                        if (q > p) { char sv[160]; int sid; enter_layer(s, p, q - p, sv, &sid); strcpy(cur_layer_name, sv); cur_layer = sid; }
                        p = q;
                    }
                }
                a++;
                continue;
            }
            const char *body = a + 1, *after = skip_block(a, end);
            if (depth > 16) { a = after; continue; }
            if (istarts(at, "@property")) {                          /* (Ed10 V9) "@property --x { syntax: ...; initial-value: 0px }" */
                const char *q = at + 9, *w;
                while (q < a && sp(*q)) q++;
                for (w = q; w < a && !sp(*w); w++) { }
                struct decl *pd;
                int np = w > q ? parse_decls(s, body, after - 1, &pd) : 0;
                for (int k = 0; k < np; k++) if (!strcmp(pd[k].prop, "initial-value")) {
                    struct css_var *nv = arena(s, sizeof *nv);
                    if (!nv) break;
                    memset(nv, 0, sizeof *nv);
                    nv->name = keep(s, q, w - q); nv->len = (int)(w - q); nv->value = pd[k].value;
                    nv->h = hash32n(nv->name, nv->len, '-');
                    nv->up = s->props; s->props = nv;
                }
            }
            else if (istarts(at, "@media")) { if (media_ok(at + 6, a, vw)) parse_sheet(s, body, after - 1, vw, depth + 1); }
            else if (istarts(at, "@supports")) { if (supports_ok(s, at + 9, a)) parse_sheet(s, body, after - 1, vw, depth + 1); }   /* (Ed10 V3) */
            else if (istarts(at, "@layer")) {                       /* (Ed10 V3) */
                const char *nm = at + 6;
                while (nm < a && sp(*nm)) nm++;
                const char *ne = a;
                while (ne > nm && sp(ne[-1])) ne--;
                char sv[160]; int sid;
                enter_layer(s, nm, ne - nm, sv, &sid);
                parse_sheet(s, body, after - 1, vw, depth + 1);
                strcpy(cur_layer_name, sv); cur_layer = sid;
            }
            else if (istarts(at, "@container")) {                    /* (Ed10 V9) */
                const char *q = at + 10, *e = a;
                while (q < e && sp(*q)) q++;
                unsigned name = 0;
                if (q < e && ident_char(*q) && !istarts(q, "not")) { const char *w = q; while (q < e && ident_char(*q)) q++; name = css_name_hash(w, (int)(q - w)); }
                if (s->ncqs == s->cqs_room && s->ncqs < 30000) {
                    int room = s->cqs_room ? s->cqs_room * 2 : 32;
                    struct cquery *m = realloc(s->cqs, (size_t)room * sizeof *m);
                    if (m) { s->cqs = m; s->cqs_room = room; }
                }
                if (s->ncqs < s->cqs_room) {
                    /* ("inline-size" is the width here: said as media queries say it) */
                    char *cond = arena(s, e - q + 1);
                    int n = 0;
                    if (cond) {
                        while (q < e) { if (istarts(q, "inline-size")) { memcpy(cond + n, "width", 5); n += 5; q += 11; } else cond[n++] = *q++; }
                        cond[n] = 0;
                        int was = cur_cq;
                        s->cqs[s->ncqs++] = (struct cquery){ name, cond, n, was, { -1, -1 }, { 0, 0 } };
                        cur_cq = s->ncqs;
                        parse_sheet(s, body, after - 1, vw, depth + 1);
                        cur_cq = was;
                    }
                }
            }
            else if (istarts(at, "@document")) parse_sheet(s, body, after - 1, vw, depth + 1);
            else { const char *e = at + 1; while (e < a && ident_char(*e)) e++; note(s, "skipped @", at + 1, e - at - 1); }   /* (Ed10 V1) */
            a = after;                                              /* @font-face, @keyframes...: skipped */
            continue;
        }
        const char *sel = a;
        while (a < end && *a != '{') {
            SKIP_TEXT(a, end);
            a++;
        }
        if (a >= end) break;
        const char *sel_end = a, *body = a + 1;
        const char *after = skip_block(a, end);
        /* Strip comments from the declarations by just letting parse_decls skip junk. */
        struct decl *decls;
        int nd = parse_decls(s, body, after - 1, &decls);
        a = after;
        if (!nd) continue;
        int order = s->order++;
        int layer = cur_layer;
        /* Each comma-separated selector is a rule of its own. */
        for (const char *p = sel; p < sel_end; ) {
            const char *q = p;
            int depth = 0;
            while (q < sel_end && (depth || *q != ',')) { if (*q == '(' || *q == '[') depth++; else if ((*q == ')' || *q == ']') && depth) depth--; q++; }
            struct rule r;
            memset(&r, 0, sizeof r);
            s->rep.selectors++;
            drop_kind = 0;
            if (parse_selector(s, p, q, &r, 0, 0)) {
                r.decls = decls; r.ndecls = (short)nd; r.order = order; r.layer = (unsigned char)layer; r.cq = (short)cur_cq;
                if (r.pe) for (int k = 0; k < nd && !r.says; k++) r.says = !strcmp(decls[k].prop, "content");
                if (r.pe == 4) r.says = 1;
                const char *t0 = p, *t1 = q;                          /* (Ed10 V3) kept for the report */
                while (t0 < t1 && sp(*t0)) t0++;
                while (t1 > t0 && sp(t1[-1])) t1--;
                r.text = keep(s, t0, t1 - t0 > 110 ? 110 : t1 - t0);
                add_rule(s, &r);
            }
            else { s->rep.dropped++; if (drop_kind) note(s, drop_kind, drop_name, drop_len); }   /* (Ed10 V1) */
            p = q < sel_end ? q + 1 : q;
        }
    }
}

/* (Ed10 V9) A page's components bring their own <style>s, dozens of them while it loads: reading every sheet and
   working out every element again for each took CNN's page longer than its scripts did. So the sheet knows
   what it's made of. If all of that is still there, in the same order, only what's new is read, and only the
   elements its rules could be about are worked out again (each has the name its last part asks for). */
static unsigned long long text_hash(const char *t, long n) {
    unsigned long long h = 1469598103934665603ull ^ (unsigned long long)n;
    for (; n >= 8; t += 8, n -= 8) { unsigned long long v; memcpy(&v, t, 8); h = (h ^ v) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    for (; n > 0; t++, n--) h = (h ^ (unsigned char)*t) * 1099511628211ull;
    return h ^ h >> 32;
}
static int text_closed(const char *t, long n) {              /* (what comes after it is read as if it began there) */
    int depth = 0;
    char last = '}';
    for (long i = 0; i < n; i++) {
        char c = t[i];
        const char *e = comment_end(t + i, t + n);
        if (e) { if (e - (t + i) < 3 || e[-1] != '*' || *e != '/') return 0; i = e - t; continue; }
        if (c == '\\') return 0;                              /* (rare, and hard to tell) */
        if (c == '"' || c == '\'') { e = string_end(t + i, t + n); if (e == t + i || *e != c) return 0; i = e - t; }
        if (c == '{') depth++; else if (c == '}' && --depth < 0) return 0;
        if (!sp(c)) last = c;
    }
    return !depth && last == '}';
}
static int text_has(const char *t, long n, const char *w) {
    long l = (long)strlen(w);
    for (long i = 0; i + l <= n; i++) if (t[i] == *w && istarts(t + i, w)) return 1;
    return 0;
}
static int piece_read(struct css_sheet *s, struct piece *k, const char *t, long n) {
    if (s->next_id > 60000) return 0;
    k->h = text_hash(t, n); k->len = n; k->closed = (unsigned char)text_closed(t, n);
    k->id = cur_src = (unsigned short)s->next_id++;
    k->first = s->order;
    css_add(s, t, n, s->vw);
    k->count = s->order - k->first;
    return 1;
}
void css_fill(struct css_sheet *s, const struct css_text *t, int n, int vw) {
    if (!s) return;
    s->vw = vw;
    s->pieces = malloc((size_t)(n + 1) * sizeof *s->pieces);
    s->pieces_room = s->pieces ? n : 0;
    for (int i = 0; i < n; i++) {
        struct piece k;
        if (t[i].len <= 0) continue;
        if (!piece_read(s, &k, t[i].text, t[i].len)) { css_add(s, t[i].text, t[i].len, vw); s->pieces_room = 0; continue; }
        if (s->pieces) s->pieces[s->npieces++] = k;
    }
}
static unsigned char new_keys[SAID_BITS / 8];
static int new_all, new_root;
static void new_key(const struct compound *c, int depth) {
    unsigned k = part_key(c);
    if (k) { say(new_keys, sizeof new_keys, k); return; }
    if (c->root) { new_root = 1; return; }
    for (int i = 0; i < c->nps && depth < 4; i++) {
        const struct pseudo *p = &c->ps[i];
        if (p->kind != PS_IS || !p->nlist) continue;            /* (each of its alternatives, then) */
        for (int j = 0; j < p->nlist; j++) new_key(&p->list[j].parts[p->list[j].nparts - 1], depth + 1);
        return;
    }
    new_all = 1;
}
static int is_new_key(unsigned h, void *about) { (void)about; return said(new_keys, sizeof new_keys, h); }
static int each_name(const struct dom_node *n, int (*ask)(unsigned, void *), void *about);
int css_update(struct css_sheet *s, struct dom_node *doc, const struct css_text *t, int n, int vw) {
    if (!s || !s->pieces_room || s->vw != vw || !s->reach || s->reach->lost) return 0;
    struct piece *was = s->pieces, *now = malloc((size_t)(s->npieces + n + 1) * sizeof *now);
    if (!now) return 0;
    struct fresh { int at, text; long off; } *fresh = malloc((size_t)(n + 1) * sizeof *fresh);
    int nn = 0, p = 0, nf = 0, between = 0, ok = fresh != 0;
    for (int i = 0; i < n && ok; i++)
        for (long off = 0; off < t[i].len; ) {
            const char *at = t[i].text + off;
            long left = t[i].len - off;
            if (p < s->npieces && was[p].len <= left && (was[p].len == left || was[p].closed) && text_hash(at, was[p].len) == was[p].h) {
                if (nf) between = 1;
                off += was[p].len;
                now[nn++] = was[p++];
                continue;
            }
            if (text_has(at, left, "@property")) ok = 0;            /* (changes what every element starts with) */
            fresh[nf++] = (struct fresh){ nn++, i, off };
            break;
        }
    if (p < s->npieces) ok = 0;                                 /* (something went, or changed places) */
    for (int i = 0; i < nf && ok && between; i++) if (text_has(t[fresh[i].text].text + fresh[i].off, t[fresh[i].text].len - fresh[i].off, "@layer")) ok = 0;   /* (layers count in the order they're named) */
    if (s->next_id + nf > 60000) ok = 0;
    if (!ok || !nf) { free(fresh); free(now); return ok; }
    int from = s->nrules;
    for (int i = 0; i < nf; i++) piece_read(s, &now[fresh[i].at], t[fresh[i].text].text + fresh[i].off, t[fresh[i].text].len - fresh[i].off);
    free(was); free(fresh);
    s->pieces = now; s->npieces = nn; s->pieces_room = nn;
    if (between) {                                  /* the rules' orders, by where their pieces are now */
        struct where { int first, base; } *w = malloc((size_t)(s->next_id + 1) * sizeof *w);
        if (!w) { s->pieces_room = 0; return 0; }
        int base = 0;
        for (int i = 0; i < nn; i++) { w[now[i].id] = (struct where){ now[i].first, base }; now[i].first = base; base += now[i].count; }
        for (int i = 0; i < s->nrules; i++) s->rules[i].order += w[s->rules[i].src].base - w[s->rules[i].src].first;
        free(w);
    }
    if (touched_all || !doc) return 1;
    memset(new_keys, 0, sizeof new_keys);
    new_all = new_root = 0;
    for (int i = from; i < s->nrules && !new_all; i++) { const struct compound *c = &s->rules[i].parts[s->rules[i].nparts - 1]; if (!never(c)) new_key(c, 0); }
    for (struct dom_node *k = doc; k; k = dom_next(k, doc))
        if (k->type == DOM_ELEMENT && (new_all || (new_root && k->parent && k->parent->type == DOM_DOCUMENT) || each_name(k, is_new_key, 0))) k->redo |= 1;
    return 1;
}

void css_add(struct css_sheet *s, const char *text, long len, int viewport_w) {
    if (!s) return;
    cur_cq = 0;
    cur_layer = 255; cur_layer_name[0] = 0;                  /* (Ed10 V3) each sheet starts in no layer */
    parse_sheet(s, text, text + len, viewport_w, 0);
    cur_layer = 255; cur_layer_name[0] = 0;
}

/* ---------- Matching ---------- */
static struct dom_node *prev_element(struct dom_node *n) { for (n = n->prev; n; n = n->prev) if (n->type == DOM_ELEMENT) return n; return 0; }
static struct dom_node *next_element(struct dom_node *n) { for (n = n->next; n; n = n->next) if (n->type == DOM_ELEMENT) return n; return 0; }

static int same_n(const char *x, const char *y, size_t l, int ci) {
    if (!ci) return !memcmp(x, y, l);
    for (size_t i = 0; i < l; i++) if (lc(x[i]) != lc(y[i])) return 0;
    return 1;
}
static int attr_is(const char *v, const struct attrsel *a) {           /* v: the attribute's value (0: not there) */
    if (!v) return 0;
    size_t vl = strlen(v), al = strlen(a->value);
    int ci = a->ci;
    switch (a->op) {
    case 0:   return 1;
    case '=': return vl == al && same_n(v, a->value, al, ci);
    case '^': return al && vl >= al && same_n(v, a->value, al, ci);
    case '$': return al && vl >= al && same_n(v + vl - al, a->value, al, ci);
    case '*': if (!al) return 0; for (size_t i = 0; i + al <= vl; i++) if (same_n(v + i, a->value, al, ci)) return 1; return 0;
    case '|': return (vl == al && same_n(v, a->value, al, ci)) || (vl > al && same_n(v, a->value, al, ci) && v[al] == '-');
    case '~': {
        for (const char *c = v; *c; ) {
            while (sp(*c)) c++;
            const char *w = c;
            while (*c && !sp(*c)) c++;
            if ((size_t)(c - w) == al && al && same_n(w, a->value, al, ci)) return 1;
        }
        return 0;
    }
    }
    return 0;
}

static int attr_match(const struct dom_node *n, const struct attrsel *a) { return attr_is(dom_attr(n, a->name), a); }

/* (Ed10 V3) The pseudo-classes. */
static int match_from(struct dom_node *n, const struct rule *r, int i);
static const struct dom_node *has_anchor;                /* the element :has() is being asked about */
static int list_match(struct dom_node *n, const struct rule *list, int nl) {
    for (int i = 0; i < nl; i++) if (match_from(n, &list[i], list[i].nparts - 1)) return 1;
    return 0;
}
static int is_tag(const struct dom_node *n, const char *const *tags) {
    for (; *tags; tags++) if (!strcmp(n->tag, *tags)) return 1;
    return 0;
}
static const char *const form_tags[] = { "input", "button", "select", "textarea", "fieldset", "optgroup", "option", 0 };
static int text_field(const struct dom_node *n) {
    if (!strcmp(n->tag, "textarea")) return 1;
    if (strcmp(n->tag, "input")) return 0;
    const char *t = dom_attr(n, "type");
    return !t || ieq(t, "text") || ieq(t, "search") || ieq(t, "email") || ieq(t, "url") || ieq(t, "tel") || ieq(t, "password") || ieq(t, "number");
}
static long match_budget;
static unsigned style_run;                               /* (counts css_computes) */
unsigned css_runs(void) { return style_run; }
static int pseudo_match(struct dom_node *n, const struct pseudo *p) {
    switch (p->kind) {
    case PS_IS:  return list_match(n, p->list, p->nlist);
    case PS_NOT: return !list_match(n, p->list, p->nlist);
    case PS_HAS: {
        if (anc_on && p->has_n == n && p->has_run == style_run) return p->has_is;   /* (body:has(.x) .y asks the same of <body> for every .y) */
        const struct dom_node *was = has_anchor;
        has_anchor = n;
        int found = 0;
        for (int i = 0; i < p->nlist && !found; i++) {
            const struct rule *r = &p->list[i];
            char first = r->parts[1].comb;                     /* how the rest relates to the anchor */
            /* Where to look (match_from then checks exactly): below n for " "
               and ">", or n's later brothers and below them for "+" and "~". */
            if (first == '+' || first == '~') {
                for (struct dom_node *b = n->next; b && !found && match_budget > 0; b = b->next)
                    for (struct dom_node *d = b; d && !found; d = dom_next(d, b)) {
                        if (--match_budget < 0) break;
                        if (d->type == DOM_ELEMENT && match_from(d, r, r->nparts - 1)) found = 1;
                    }
            } else {
                for (struct dom_node *d = dom_next(n, n); d && !found; d = dom_next(d, n)) {
                    if (--match_budget < 0) break;
                    if (d->type == DOM_ELEMENT && match_from(d, r, r->nparts - 1)) found = 1;
                }
            }
        }
        has_anchor = was;
        if (anc_on && match_budget > 0) { struct pseudo *m = (struct pseudo *)p; m->has_n = n; m->has_run = style_run; m->has_is = found; }
        return found;
    }
    case PS_NTH: {
        int idx = 0;
        for (struct dom_node *k = n; k; k = p->from_end ? k->next : k->prev) {
            if (k->type != DOM_ELEMENT) continue;
            if (p->of_type ? !strcmp(k->tag, n->tag) : !p->nlist || list_match(k, p->list, p->nlist)) idx++;
            if (--match_budget < 0) return 0;
        }
        if (p->nlist && !list_match(n, p->list, p->nlist)) return 0;
        if (!p->a) return idx == p->b;
        return (idx - p->b) % p->a == 0 && (idx - p->b) / p->a >= 0;
    }
    case PS_EMPTY:
        for (const struct dom_node *k = n->first; k; k = k->next)
            if (k->type == DOM_ELEMENT || (k->type == DOM_TEXT && k->text && k->text[0])) return 0;
        return 1;
    case PS_CHECKED:
        if (!strcmp(n->tag, "input")) {
            const char *t = dom_attr(n, "type");
            if (!t || !(ieq(t, "checkbox") || ieq(t, "radio"))) return 0;
            return n->checked >= 0 ? n->checked : dom_attr(n, "checked") != 0;
        }
        if (!strcmp(n->tag, "option")) return n->checked > 0 || (n->checked < 0 && dom_attr(n, "selected"));
        return 0;
    case PS_DISABLED: return is_tag(n, form_tags) && dom_attr(n, "disabled") != 0;
    case PS_ENABLED:  return is_tag(n, form_tags) && !dom_attr(n, "disabled");
    case PS_REQUIRED: return (!strcmp(n->tag, "input") || !strcmp(n->tag, "select") || !strcmp(n->tag, "textarea")) && dom_attr(n, "required");
    case PS_OPTIONAL: return (!strcmp(n->tag, "input") || !strcmp(n->tag, "select") || !strcmp(n->tag, "textarea")) && !dom_attr(n, "required");
    case PS_READ_WRITE: return (text_field(n) && !dom_attr(n, "readonly") && !dom_attr(n, "disabled")) || dom_attr(n, "contenteditable");
    case PS_READ_ONLY:  return !((text_field(n) && !dom_attr(n, "readonly") && !dom_attr(n, "disabled")) || dom_attr(n, "contenteditable"));
    case PS_PLACEHOLDER: {
        if (!text_field(n) || !dom_attr(n, "placeholder")) return 0;
        const char *v = n->value ? n->value : dom_attr(n, "value");
        return !v || !*v;
    }
    case PS_LANG:
        for (const struct dom_node *k = n; k && k->type == DOM_ELEMENT; k = k->parent) {
            const char *v = dom_attr(k, "lang");
            if (!v) continue;
            size_t l = strlen(p->arg);
            return l && (ieq(v, p->arg) || (strlen(v) > l && same_n(v, p->arg, l, 1) && v[l] == '-'));
        }
        return 0;
    case PS_NEVER: return 0;
    case PS_POPOVER: return dom_attr(n, "-popover-open") != 0;   /* (Ed10 V9: showPopover() in prelude.js says so) */
    }
    return 0;
}

static int compound_match(const struct dom_node *n, const struct compound *c) {
    if (n->type != DOM_ELEMENT || (anc_on && (c->need & ~n->bits))) return 0;
    if (c->tag && !ieq(c->tag, n->tag)) return 0;
    if (c->id) { const char *id = dom_attr(n, "id"); if (!id || strcmp(id, c->id)) return 0; }
    for (int i = 0; i < c->ncls; i++) if (!dom_has_class(n, c->cls[i])) return 0;
    for (int i = 0; i < c->nattrs; i++) if (!attr_match(n, &c->attrs[i])) return 0;
    if (c->first_child && prev_element((struct dom_node *)n)) return 0;
    if (c->last_child && next_element((struct dom_node *)n)) return 0;
    if (c->root && !(n->parent && n->parent->type == DOM_DOCUMENT)) return 0;
    if (c->link && !((!strcmp(n->tag, "a") || !strcmp(n->tag, "area")) && dom_attr(n, "href"))) return 0;
    if (c->anchor && n != has_anchor) return 0;                    /* (Ed10 V3) */
    for (int i = 0; i < c->nps; i++) if (!pseudo_match((struct dom_node *)n, &c->ps[i])) return 0;
    return 1;
}

/* Does part i of the selector (and everything left of it) match n? A
   budget of steps per element stops selectors built to take forever. */
static long tried;                                       /* (Ed10 V2) rules tried, for the report */
static int match_from(struct dom_node *n, const struct rule *r, int i) {
    if (--match_budget < 0) return 0;
    const struct compound *c = &r->parts[i];
    if (!compound_match(n, c)) return 0;
    if (i == 0) return 1;
    switch (c->comb) {
    case '>': return n->parent && match_from(n->parent, r, i - 1);
    case '+': { struct dom_node *p = prev_element(n); return p && match_from(p, r, i - 1); }
    case '~': for (struct dom_node *p = prev_element(n); p; p = prev_element(p)) if (match_from(p, r, i - 1)) return 1; return 0;
    default:  for (struct dom_node *p = n->parent; p && p->type == DOM_ELEMENT; p = p->parent) if (match_from(p, r, i - 1)) return 1; return 0;
    }
}

/* ---------- Values ---------- */
static const struct { const char *name; unsigned rgb; } named[] = {
    { "black", 0x000000 }, { "white", 0xFFFFFF }, { "red", 0xFF0000 }, { "green", 0x008000 }, { "blue", 0x0000FF },
    { "yellow", 0xFFFF00 }, { "gray", 0x808080 }, { "grey", 0x808080 }, { "silver", 0xC0C0C0 }, { "maroon", 0x800000 },
    { "purple", 0x800080 }, { "fuchsia", 0xFF00FF }, { "magenta", 0xFF00FF }, { "lime", 0x00FF00 }, { "olive", 0x808000 },
    { "navy", 0x000080 }, { "teal", 0x008080 }, { "aqua", 0x00FFFF }, { "cyan", 0x00FFFF }, { "orange", 0xFFA500 },
    { "darkgray", 0xA9A9A9 }, { "darkgrey", 0xA9A9A9 }, { "lightgray", 0xD3D3D3 }, { "lightgrey", 0xD3D3D3 },
    { "dimgray", 0x696969 }, { "gainsboro", 0xDCDCDC }, { "whitesmoke", 0xF5F5F5 }, { "darkred", 0x8B0000 },
    { "darkblue", 0x00008B }, { "darkgreen", 0x006400 }, { "crimson", 0xDC143C }, { "brown", 0xA52A2A },
    { "pink", 0xFFC0CB }, { "gold", 0xFFD700 }, { "beige", 0xF5F5DC }, { "ivory", 0xFFFFF0 }, { "lavender", 0xE6E6FA },
    { "steelblue", 0x4682B4 }, { "royalblue", 0x4169E1 }, { "dodgerblue", 0x1E90FF }, { "skyblue", 0x87CEEB },
    { "tomato", 0xFF6347 }, { "coral", 0xFF7F50 }, { "salmon", 0xFA8072 }, { "indigo", 0x4B0082 }, { "violet", 0xEE82EE },
    { "slategray", 0x708090 }, { "darkslategray", 0x2F4F4F }, { "lightblue", 0xADD8E6 }, { "aliceblue", 0xF0F8FF },
    { "linen", 0xFAF0E6 }, { "snow", 0xFFFAFA }, { "honeydew", 0xF0FFF0 }, { "mintcream", 0xF5FFFA },
    { "seagreen", 0x2E8B57 }, { "forestgreen", 0x228B22 }, { "firebrick", 0xB22222 }, { "orangered", 0xFF4500 },
    { "chocolate", 0xD2691E }, { "tan", 0xD2B48C }, { "khaki", 0xF0E68C }, { "darkorange", 0xFF8C00 } };

static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : (lc(c) >= 'a' && lc(c) <= 'f') ? lc(c) - 'a' + 10 : -1; }

static double num(const char **ps) {
    const char *s = *ps;
    while (sp(*s)) s++;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; } else if (*s == '+') s++;
    double v = 0;
    int any = 0;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s++ - '0'); any = 1; }
    if (*s == '.') { s++; double f = 0.1; while (*s >= '0' && *s <= '9') { v += (*s++ - '0') * f; f /= 10; any = 1; } }
    *ps = any ? s : *ps;
    return neg ? -v : v;
}

static unsigned hsl(double h, double s, double l) {
    h = h - 360.0 * (double)(long)(h / 360.0);
    if (h < 0) h += 360;
    s /= 100; l /= 100;
    double c = (1 - (l > 0.5 ? 2 * l - 1 : 1 - 2 * l)) * s;
    double hp = h / 60, x = c * (1 - ((hp - 2 * (double)(long)(hp / 2)) > 1 ? (hp - 2 * (double)(long)(hp / 2)) - 1 : 1 - (hp - 2 * (double)(long)(hp / 2))));
    double r = 0, g = 0, b = 0;
    if (hp < 1) { r = c; g = x; } else if (hp < 2) { r = x; g = c; } else if (hp < 3) { g = c; b = x; }
    else if (hp < 4) { g = x; b = c; } else if (hp < 5) { r = x; b = c; } else { r = c; b = x; }
    double m = l - c / 2;
    int R = (int)((r + m) * 255 + 0.5), G = (int)((g + m) * 255 + 0.5), B = (int)((b + m) * 255 + 0.5);
    R = R < 0 ? 0 : R > 255 ? 255 : R; G = G < 0 ? 0 : G > 255 ? 255 : G; B = B < 0 ? 0 : B > 255 ? 255 : B;
    return (unsigned)(R << 16 | G << 8 | B);
}

/* 1 = a colour; 2 = transparent; 0 = not a colour. */
int css_see;
static int see_of(double a) { return a >= 1 ? 0 : a <= 0 ? 255 : (int)((1 - a) * 255 + 0.5); }
int css_parse_color(const char *v, unsigned *out) {
    css_see = 0;
    while (sp(*v)) v++;
    if (*v == '#') {
        const char *h = v + 1;
        int n = 0;
        while (hexv(h[n]) >= 0) n++;
        if (n == 3 || n == 4) {
            if (n == 4 && hexv(h[3]) == 0) return 2;
            if (n == 4) css_see = 255 - hexv(h[3]) * 17;
            *out = (unsigned)(hexv(h[0]) * 17 << 16 | hexv(h[1]) * 17 << 8 | hexv(h[2]) * 17);
            return 1;
        }
        if (n == 6 || n == 8) {
            if (n == 8 && hexv(h[6]) == 0 && hexv(h[7]) == 0) return 2;
            if (n == 8) css_see = 255 - (hexv(h[6]) * 16 + hexv(h[7]));
            unsigned c = 0;
            for (int i = 0; i < 6; i++) c = c << 4 | (unsigned)hexv(h[i]);
            *out = c;
            return 1;
        }
        return 0;
    }
    if (istarts(v, "rgb")) {
        const char *s = strchr(v, '(');
        if (!s) return 0;
        s++;
        double c[4] = { 0, 0, 0, 1 };
        for (int i = 0; i < 4; i++) {
            const char *before = s;
            c[i] = num(&s);
            if (s == before) { if (i == 3) break; return 0; }
            if (*s == '%') { c[i] = i < 3 ? c[i] * 2.55 : c[i] / 100; s++; }
            while (sp(*s) || *s == ',' || *s == '/') s++;
            if (*s == ')') break;
        }
        if (c[3] <= 0.05) return 2;
        css_see = see_of(c[3]);
        int r = (int)c[0], g = (int)c[1], b = (int)c[2];
        r = r < 0 ? 0 : r > 255 ? 255 : r;
        g = g < 0 ? 0 : g > 255 ? 255 : g;
        b = b < 0 ? 0 : b > 255 ? 255 : b;
        *out = (unsigned)(r << 16 | g << 8 | b);
        return 1;
    }
    if (istarts(v, "hsl")) {
        const char *s = strchr(v, '(');
        if (!s) return 0;
        s++;
        double h = num(&s);
        if (istarts(s, "deg")) s += 3;
        while (sp(*s) || *s == ',') s++;
        double sat = num(&s); if (*s == '%') s++;
        while (sp(*s) || *s == ',') s++;
        double l = num(&s); if (*s == '%') s++;
        while (sp(*s) || *s == ',' || *s == '/') s++;
        if (*s && *s != ')') { const char *b = s; double a = num(&s); if (s != b) { if (*s == '%') a /= 100; if (a <= 0.05) return 2; css_see = see_of(a); } }
        *out = hsl(h, sat, l);
        return 1;
    }
    if (istarts(v, "transparent") || istarts(v, "initial") || istarts(v, "unset") || istarts(v, "revert")) return 2;
    char w[24];
    int n = 0;
    while (v[n] && !sp(v[n]) && v[n] != ';' && n < 23) { w[n] = lc(v[n]); n++; }
    w[n] = 0;
    if (w[0] < 'a' || w[0] > 'z') return 0;                          /* (Ed10 V2) "1px", "0": not a name, so no need to look */
    for (unsigned i = 0; i < sizeof named / sizeof named[0]; i++) if (named[i].name[0] == w[0] && !strcmp(w, named[i].name)) { *out = named[i].rgb; return 1; }
    return 0;
}

struct ctx { int vw, vh, em, root_em, parent_w; const struct css_style *up; };

/* (Ed10 V3) calc(), min(), max(), clamp(): a value is pixels plus a
   percentage (kept apart: the % is of a width only layout knows), or a
   plain number (for * and /). min() and max() compare % against the
   parent's width. */
struct cval { double px, pct; int number, ok; };
static struct cval calc_expr(const char **ps, const struct ctx *c, int depth);
static void calc_space(const char **ps) { while (sp(**ps)) (*ps)++; }
static struct cval calc_factor(const char **ps, const struct ctx *c, int depth) {
    struct cval r = { 0, 0, 0, 0 };
    if (depth > 16) return r;
    calc_space(ps);
    const char *s = *ps;
    if (*s == '(' ) { *ps = s + 1; r = calc_expr(ps, c, depth + 1); calc_space(ps); if (**ps == ')') (*ps)++; else r.ok = 0; return r; }
    int fn = istarts(s, "calc(") ? 5 : istarts(s, "-webkit-calc(") ? 13 : 0;
    if (fn) { *ps = s + fn; r = calc_expr(ps, c, depth + 1); calc_space(ps); if (**ps == ')') (*ps)++; else r.ok = 0; return r; }
    if (istarts(s, "round(")) {                                    /* (Ed10 V9) round(down, 355.6px, 1px); one with a % in it is left as it is */
        int how = 0;
        *ps = s + 6;
        calc_space(ps);
        static const char *const hows[] = { "nearest", "up", "down", "to-zero" };
        for (int i = 0; i < 4; i++) if (istarts(*ps, hows[i])) { how = i; *ps += strlen(hows[i]); calc_space(ps); if (**ps == ',') (*ps)++; break; }
        struct cval a = calc_expr(ps, c, depth + 1), b = { 1, 0, a.ok, a.number };
        calc_space(ps);
        if (a.ok && **ps == ',') { (*ps)++; b = calc_expr(ps, c, depth + 1); calc_space(ps); }
        if (**ps == ')') (*ps)++; else a.ok = 0;
        if (!a.ok || !b.ok) { a.ok = 0; return a; }
        if (a.pct == 0 && b.pct == 0 && b.px > 0 && a.px / b.px < 1e8 && a.px / b.px > -1e8) {
            double q = a.px / b.px;
            long k = (long)q;                                       /* (toward zero) */
            if (how == 0) k = (long)(q < 0 ? q - 0.5 : q + 0.5);
            else if (how == 1) { if ((double)k < q) k++; }
            else if (how == 2) { if ((double)k > q) k--; }
            a.px = (double)k * b.px;
        }
        return a;
    }
    int kind = istarts(s, "min(") ? 1 : istarts(s, "max(") ? 2 : istarts(s, "clamp(") ? 3 : 0;
    if (kind) {
        *ps = s + (kind == 3 ? 6 : 4);
        struct cval v[8];
        int n = 0;
        for (;;) {
            if (n == 8) return r;
            v[n++] = calc_expr(ps, c, depth + 1);
            if (!v[n - 1].ok) return r;
            calc_space(ps);
            if (**ps == ',') { (*ps)++; continue; }
            if (**ps == ')') { (*ps)++; break; }
            return r;
        }
        double base = c->parent_w > 0 ? c->parent_w : c->vw;
        #define TOTAL(x) ((x).px + (x).pct * base / 100)
        if (kind == 3) {                                          /* clamp(lo, want, hi) = max(lo, min(want, hi)) */
            if (n != 3) return r;
            struct cval m = TOTAL(v[1]) < TOTAL(v[2]) ? v[1] : v[2];
            return TOTAL(v[0]) > TOTAL(m) ? v[0] : m;
        }
        int best = 0;
        for (int i = 1; i < n; i++) if (kind == 1 ? TOTAL(v[i]) < TOTAL(v[best]) : TOTAL(v[i]) > TOTAL(v[best])) best = i;
        #undef TOTAL
        return v[best];
    }
    double n = num(&s);
    if (s == *ps) return r;
    r.ok = 1;
    if (*s == '%') { r.pct = n; s++; }
    else if (istarts(s, "px")) { r.px = n; s += 2; }
    else if (istarts(s, "rem")) { r.px = n * c->root_em; s += 3; }
    else if (istarts(s, "em")) { r.px = n * c->em; s += 2; }
    else if (istarts(s, "pt")) { r.px = n * 4 / 3; s += 2; }
    else if (istarts(s, "vw")) { r.px = n * c->vw / 100; s += 2; }
    else if (istarts(s, "vh")) { r.px = n * c->vh / 100; s += 2; }
    else if (istarts(s, "dvh") || istarts(s, "svh") || istarts(s, "lvh")) { r.px = n * c->vh / 100; s += 3; }
    else if (istarts(s, "dvw") || istarts(s, "svw") || istarts(s, "lvw")) { r.px = n * c->vw / 100; s += 3; }
    else if (istarts(s, "ch") || istarts(s, "ex")) { r.px = n * c->em / 2; s += 2; }
    else if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z')) { r.ok = 0; return r; }   /* (a unit we don't know) */
    else { r.px = n; r.number = 1; }
    *ps = s;
    return r;
}
static struct cval calc_term(const char **ps, const struct ctx *c, int depth) {
    struct cval a = calc_factor(ps, c, depth);
    for (;;) {
        if (!a.ok) return a;
        calc_space(ps);
        char op = **ps;
        if (op != '*' && op != '/') return a;
        (*ps)++;
        struct cval b = calc_factor(ps, c, depth);
        if (!b.ok) return b;
        if (op == '*') {
            if (b.number) { a.px *= b.px; a.pct *= b.px; }
            else if (a.number) { b.px *= a.px; b.pct *= a.px; a = b; }
            else { a.ok = 0; return a; }
        } else {
            if (!b.number || b.px == 0) { a.ok = 0; return a; }
            a.px /= b.px; a.pct /= b.px;
        }
    }
}
static struct cval calc_expr(const char **ps, const struct ctx *c, int depth) {
    struct cval a = calc_term(ps, c, depth);
    for (;;) {
        if (!a.ok) return a;
        calc_space(ps);
        char op = **ps;
        if (op != '+' && op != '-') return a;
        (*ps)++;
        struct cval b = calc_term(ps, c, depth);
        if (!b.ok) return b;
        if (op == '-') { b.px = -b.px; b.pct = -b.pct; }
        a.px += b.px; a.pct += b.pct;
        a.number = a.number && b.number;
    }
}

/* A length in px (or %: unit '%'). 0 = not a length. */
static short px16(double px) { return (short)(px < -20000 ? -20000 : px > 20000 ? 20000 : px < 0 ? px - 0.5 : px + 0.5); }
static void set_pct(struct css_len *out, double n) {               /* n % */
    if (n > 1000) n = 1000;
    if (n < -1000) n = -1000;
    out->v = (short)n;
    out->f = (short)((n - out->v) * 100 + (n < 0 ? -0.5 : 0.5));
    out->unit = '%';
}
/* (Ed10 V9) min(), max() or clamp() of one length with a % and others in px: which it is depends on the box
   it's in, so layout decides (it was decided here, by the window's width). */
static int mixed_len(const char *v, const struct ctx *c, struct css_len *out) {
    int kind = istarts(v, "min(") ? 1 : istarts(v, "max(") ? 2 : istarts(v, "clamp(") ? 3 : 0, n = 0, at = -1, pcts = 0;
    if (!kind) return 0;
    struct cval a[8];
    const char *s = v + (kind == 3 ? 6 : 4);
    for (;;) {
        if (n == 8) return 0;
        a[n] = calc_expr(&s, c, 1);
        if (!a[n].ok) return 0;
        if (a[n].pct != 0) { at = n; pcts++; }
        n++;
        calc_space(&s);
        if (*s == ',') { s++; continue; }
        if (*s == ')') break;
        return 0;
    }
    if (pcts != 1 || n < 2 || (kind == 3 && (n != 3 || at != 1))) return 0;
    double lo = -20000, hi = 20000;
    for (int i = 0; i < n; i++) if (i != at) {
        if (kind == 1 && a[i].px < hi) hi = a[i].px;
        if (kind == 2 && a[i].px > lo) lo = a[i].px;
    }
    if (kind == 3) { lo = a[0].px; hi = a[2].px; }
    set_pct(out, a[at].pct);
    out->add = px16(a[at].px);
    out->lim = (unsigned char)(kind == 1 ? 2 : kind == 2 ? 1 : 3);
    out->lo = px16(lo); out->hi = px16(hi);
    return 1;
}
static int parse_len(const char *v, const struct ctx *c, struct css_len *out) {
    while (sp(*v)) v++;
    memset(out, 0, sizeof *out);
    if (mixed_len(v, c, out)) return 1;
    if (istarts(v, "calc(") || istarts(v, "-webkit-calc(") || istarts(v, "min(") || istarts(v, "max(") || istarts(v, "clamp(") || istarts(v, "round(")) {
        const char *s = v;
        struct cval r = calc_factor(&s, c, 0);
        if (!r.ok || (r.number && r.px != 0)) return 0;
        double px = r.px < -20000 ? -20000 : r.px > 20000 ? 20000 : r.px;
        if (r.pct != 0) {
            set_pct(out, r.pct);
            out->add = (short)(px < 0 ? px - 0.5 : px + 0.5);
        } else {
            out->unit = 'p';
            out->v = (short)(px < 0 ? px - 0.5 : px + 0.5);
        }
        return 1;
    }
    if (istarts(v, "auto") || istarts(v, "none") || istarts(v, "initial") || istarts(v, "unset")) { out->v = 0; out->unit = 0; return 1; }
    const char *s = v;
    double n = num(&s);
    if (s == v) return 0;
    double px;
    if (*s == '%') { set_pct(out, n); return 1; }
    if (istarts(s, "px") || !*s || sp(*s)) px = n;
    else if (istarts(s, "rem")) px = n * c->root_em;
    else if (istarts(s, "em")) px = n * c->em;
    else if (istarts(s, "pt")) px = n * 4 / 3;
    else if (istarts(s, "vw")) px = n * c->vw / 100;
    else if (istarts(s, "vh")) px = n * c->vh / 100;
    else if (istarts(s, "ch") || istarts(s, "ex")) px = n * c->em / 2;
    else return 0;
    if (px > 20000) px = 20000;
    if (px < -20000) px = -20000;
    out->v = (short)(px < 0 ? px - 0.5 : px + 0.5);
    out->unit = 'p';
    return 1;
}

static short px_of(const struct css_len *l, const struct ctx *c) {
    if (l->unit == '%') return (short)css_pct(l, c->parent_w, 1);      /* (Ed10 V9: calc()'s pixels too) */
    return l->unit == 'p' ? l->v : 0;
}

/* var(--x, fallback): substituted, into out. */
/* (Ed10 V2) Finding a custom property. An element's are a list: its own,
   then its parent's, and so on to the top; a page may have hundreds. The
   list is read for the first few; past that, a part of the list that many
   elements share gets an index (nearest of the same name first). */
static struct css_sheet *vars_sheet;                     /* where the indexes are kept (css_compute's sheet) */
static struct var_index *index_vars(struct css_var *from) {
    int m = 0;
    for (struct css_var *k = from; k; k = k->up) m++;
    int size = 16;
    while (size < m * 2) size *= 2;
    struct var_index *x = vars_sheet ? arena(vars_sheet, (long)sizeof *x + (long)size * (long)sizeof x->slot[0]) : 0;
    if (!x) return 0;
    memset(x->slot, 0, (size_t)size * sizeof x->slot[0]);
    x->mask = size - 1;
    for (struct css_var *k = from; k; k = k->up) {
        int i = (int)(k->h & (unsigned)x->mask);
        while (x->slot[i] && !(x->slot[i]->len == k->len && !memcmp(x->slot[i]->name, k->name, (size_t)k->len))) i = (i + 1) & x->mask;
        if (!x->slot[i]) x->slot[i] = k;                    /* (the nearer one, already there, wins) */
    }
    return x;
}
static const char *var_find(struct css_var *vars, const char *name, long nl) {
    unsigned h = hash32n(name, nl, '-');
    int steps = 0;
    for (struct css_var *k = vars; k; k = k->up) {
        if (!k->idx && ++steps % 16 == 0 && ++k->hits >= 32) k->idx = index_vars(k);
        if (k->idx) {
            const struct var_index *x = k->idx;
            for (int i = (int)(h & (unsigned)x->mask); x->slot[i]; i = (i + 1) & x->mask)
                if (x->slot[i]->len == nl && !memcmp(x->slot[i]->name, name, (size_t)nl)) return x->slot[i]->value;
            return 0;
        }
        if (k->h == h && k->len == nl && !memcmp(k->name, name, (size_t)nl)) return k->value;
    }
    return 0;
}

static long var_budget;
static int var_missing;                                        /* (Ed10 V9) a var() named a property that isn't set, and had no fallback */
static void substitute(const char *v, struct css_var *vars, char *out, int max, int depth) {
    int n = 0;
    if (depth == 0) var_budget = 2000;
    while (*v && n < max - 1) {
        if ((*v == 'v' || *v == 'V') && istarts(v, "var(") && depth < 8 && --var_budget > 0) {
            const char *s = v + 4;
            while (sp(*s)) s++;
            const char *name = s;
            while (*s && *s != ',' && *s != ')' && !sp(*s)) s++;
            long nl = s - name;
            while (sp(*s)) s++;
            const char *fb = 0;
            if (*s == ',') { fb = ++s; }
            int d = 1;
            const char *e = s;
            while (*e && d) { if (*e == '(') d++; else if (*e == ')') d--; if (d) e++; }
            const char *val = var_find(vars, name, nl);
            if (val && istarts(val, "initial") && !val[7]) val = 0;      /* (Ed10 V9) "--x: initial": as if it weren't set */
            if (!val && vars_sheet && vars_sheet->props) val = var_find(vars_sheet->props, name, nl);
            char tmp[512];
            int was = var_missing, good = 0;
            if (val) { var_missing = 0; substitute(val, vars, tmp, sizeof tmp, depth + 1); good = !var_missing; var_missing = was; }   /* (one made of a missing one is missing too) */
            if (good) { }
            else if (fb) {
                char f[512];
                long fl = e - fb;
                if (fl > 511) fl = 511;
                memcpy(f, fb, (size_t)fl); f[fl] = 0;
                substitute(f, vars, tmp, sizeof tmp, depth + 1);
            } else { tmp[0] = 0; var_missing = 1; }
            /* (Ed10 V9) A word of its own, however close it's written: "var(--a)minmax(0,1fr)" is two (CNN's columns). */
            #define WORDY(c) (((c) >= '0' && (c) <= '9') || ((c) >= 'a' && (c) <= 'z') || ((c) >= 'A' && (c) <= 'Z') || (c) == ')' || (c) == '%' || (c) == '#' || (c) == '.' || (c) == '-' || (c) == '_')
            if (n && WORDY(out[n - 1]) && out[n - 1] != '-' && WORDY(tmp[0]) && n < max - 1) out[n++] = ' ';
            for (char *t = tmp; *t && n < max - 1; t++) out[n++] = *t;
            v = *e ? e + 1 : e;
            if (n && WORDY(*v) && *v != ')' && WORDY(out[n - 1]) && n < max - 1) out[n++] = ' ';
            continue;
        }
        out[n++] = *v++;
    }
    out[n] = 0;
}

const char *css_resolve(const struct dom_node *n, const char *v, char *buf, int max) {
    if (!v || !strstr(v, "var(")) return v;
    substitute(v, n && n->style ? n->style->vars : 0, buf, max, 0);
    return buf;
}

/* ---------- Applying declarations ---------- */
static const char *word(const char *v, char *w, int max) {           /* the next space-separated word */
    while (sp(*v)) v++;
    int n = 0, depth = 0;
    while (*v && (depth || !sp(*v)) && n < max - 1) {
        if (*v == '(') depth++; else if (*v == ')') depth--;
        w[n++] = *v++;
        /* (Ed10 V9) ")" ends a word, with no space after it too: "minmax(0,1fr)max(340px,30%)" is two (CNN's page columns) */
        if (!depth && v[-1] == ')' && n > 1 && ((*v >= 'a' && *v <= 'z') || (*v >= 'A' && *v <= 'Z') || (*v >= '0' && *v <= '9') || *v == '#' || *v == '.' || *v == '-')) break;
    }
    w[n] = 0;
    return v;
}

/* padding: N%: of the width of the box it is in, which only layout knows (a plain N%; calc() stays as it was) */
static void pad_percent(struct css_style *st, int i, const char *v) {
    const char *q = v;
    double n = num(&q);
    st->pad_pct[i] = q != v && *q == '%' && n > 0 ? (short)(n > 300 ? 30000 : n * 100 + 0.5) : 0;
    if (st->pad_pct[i]) st->padding[i] = 0;
}
static void box4(const char *v, const struct ctx *c, short out[4], unsigned char *autos) {
    char w[4][64];
    int n = 0;
    while (n < 4) { v = word(v, w[n], 64); if (!w[n][0]) break; n++; }
    if (!n) return;
    int idx[4][4] = { { 0, 0, 0, 0 }, { 0, 1, 0, 1 }, { 0, 1, 2, 1 }, { 0, 1, 2, 3 } };
    for (int i = 0; i < 4; i++) {
        const char *x = w[idx[n - 1][i]];
        struct css_len l = { 0 };
        if (autos && istarts(x, "auto")) { if (i == 1) *autos |= 2; if (i == 3) *autos |= 1; out[i] = 0; continue; }
        if (parse_len(x, c, &l)) { out[i] = px_of(&l, c); if (autos) *autos &= (unsigned char)~(i == 1 ? 2 : i == 3 ? 1 : 0); }   /* (Ed10 V9: no longer auto) */
    }
}

static void border_side(struct css_style *st, int i, const char *v, const struct ctx *c) {
    char w[64];
    unsigned col = st->color;
    int width = -1, style_none = 0, clear = (st->border_clear >> i) & 1, r;
    while (*v) {
        v = word(v, w, 64);
        if (!w[0]) break;
        struct css_len l = { 0 };
        unsigned cc;
        if (istarts(w, "none") || istarts(w, "hidden")) style_none = 1;
        else if (istarts(w, "thin")) width = 1;
        else if (istarts(w, "medium")) width = 3;
        else if (istarts(w, "thick")) width = 5;
        else if (parse_len(w, c, &l) && l.unit == 'p') width = l.v;
        else if ((r = css_parse_color(w, &cc)) == 1) { col = cc | (unsigned)css_see << 24; clear = 0; }
        else if (r == 2) clear = 1;                            /* (Ed10 V6) transparent */
        else if (istarts(w, "solid") || istarts(w, "dashed") || istarts(w, "dotted") || istarts(w, "double")) { if (width < 0) width = 3; }
    }
    if (style_none) { st->border[i] = 0; return; }
    if (width >= 0) st->border[i] = (unsigned char)(width > 8 ? 8 : width);
    st->border_color[i] = col;                                /* (its top byte: how see-through) */
    st->border_clear = (unsigned char)((st->border_clear & ~(1 << i)) | clear << i);
}

/* ---------- Grids ---------- */
/* (Ed10 V9) transform: translate(...), translateX/Y/3d, matrix() (its last two numbers); anything else isn't done. */
static void one_shift(const char **s, const struct ctx *c, struct css_len *out) {
    char w[80];
    int n = 0, d = 0;
    while (sp(**s)) (*s)++;
    while (**s && (d || (**s != ',' && **s != ')'))) { if (**s == '(') d++; else if (**s == ')') d--; if (n < 79) w[n++] = **s; (*s)++; }
    w[n] = 0;
    if (**s == ',') (*s)++;
    struct css_len l = { 0 };
    out->unit = 0; out->v = out->add = 0;
    if (w[0] && parse_len(w, c, &l) && l.unit) *out = l;
}
static void transform(struct css_style *st, const char *v, const struct ctx *c) {
    st->tx.unit = st->ty.unit = 0;
    const char *t = strstr(v, "translate"), *m = strstr(v, "matrix(");
    if (t) {
        t += 9;
        char axis = *t;
        const char *a = strchr(t, '(');
        if (!a) return;
        a++;
        if (axis == 'Y' || axis == 'y') one_shift(&a, c, &st->ty);
        else if (axis == 'X' || axis == 'x') { one_shift(&a, c, &st->tx); const char *y = strstr(a, "translateY("); if (y) { y += 11; one_shift(&y, c, &st->ty); } }
        else if (axis != 'Z' && axis != 'z') { one_shift(&a, c, &st->tx); one_shift(&a, c, &st->ty); }
    } else if (m) {
        const char *a = m + 7;
        double n[6] = { 0 };
        for (int i = 0; i < 6; i++) { while (sp(*a) || *a == ',') a++; n[i] = num(&a); }
        st->tx.unit = st->ty.unit = 'p';
        st->tx.v = (short)(n[4] > 30000 ? 30000 : n[4] < -30000 ? -30000 : n[4]); st->tx.add = 0;
        st->ty.v = (short)(n[5] > 30000 ? 30000 : n[5] < -30000 ? -30000 : n[5]); st->ty.add = 0;
    }
}
static struct css_sheet *report_sheet;                   /* (Ed10 V1) the page's, while working out styles */
/* One track size: "200px", "25%", "1fr", "auto", "minmax(a, b)". An fr or auto one's `add`: the least it
   may be, + 1 (0: as narrow as what's in it). 'i' min-content, 'x' max-content, 'F' fit-content(v),
   'm' from `add` to v px. */
/* (Ed10 V9) A mixed one where only px will do: worked out by the window. */
static void flat_len(struct css_len *l, const struct ctx *c) { if (l->unit == '%' && l->lim) { int x = css_pct(l, c->parent_w > 0 ? c->parent_w : c->vw, 1); l->v = px16(x); l->unit = 'p'; l->add = 0; l->lim = 0; l->f = 0; } }
static int grid_track(const char *w, const struct ctx *c, struct css_len *out) {
    while (sp(*w)) w++;
    if (istarts(w, "minmax(")) {
        const char *b = strchr(w, ',');
        if (!b) return 0;
        char t[64];
        int n = 0;
        b++;
        while (*b && *b != ')' && n < 63) t[n++] = *b++;
        t[n] = 0;
        if (!grid_track(t, c, out)) return 0;
        flat_len(out, c);
        struct css_len lo = { 0 };                                       /* (Ed10 V9) and the least it may be */
        char m[64];
        n = 0;
        for (const char *a = w + 7; *a && *a != ',' && n < 63; a++) m[n++] = *a;
        m[n] = 0;
        int got = parse_len(m, c, &lo);
        if (got) flat_len(&lo, c);
        int px = got && lo.unit == 'p' && lo.v >= 0 ? lo.v : -1;
        if (out->unit == 'f' || out->unit == 'a') out->add = (short)(px + 1);
        else if (out->unit == 'p' && px >= 0 && px < out->v) { out->unit = 'm'; out->add = (short)px; }
        return 1;
    }
    out->v = out->add = out->f = 0; out->lim = 0;
    if (istarts(w, "auto")) { out->unit = 'a'; return 1; }
    if (istarts(w, "min-content")) { out->unit = 'i'; return 1; }
    if (istarts(w, "max-content")) { out->unit = 'x'; return 1; }
    if (istarts(w, "fit-content")) {
        struct css_len l = { 0 };
        char m[64];
        int k = 0;
        const char *a = strchr(w, '(');
        for (a = a ? a + 1 : ""; *a && *a != ')' && k < 63; a++) m[k++] = *a;
        m[k] = 0;
        out->unit = 'a';
        if (parse_len(m, c, &l) && l.unit == 'p') { out->unit = 'F'; out->v = l.v; }
        return 1;
    }
    const char *s = w;
    double n = num(&s);
    if (s != w && istarts(s, "fr")) { if (n < 0) n = 0; if (n > 300) n = 300; out->unit = 'f'; out->v = (short)(n * 100 + 0.5); return 1; }
    if (parse_len(w, c, out) && out->unit) return 1;
    return 0;
}

static void grid_add(struct css_style *st, const struct css_len *t) {
    if (st->grid_n < CSS_GRID_MAX) st->grid_cols[st->grid_n++] = *t;
}

/* grid-template-columns: a list of tracks, with repeat(N, ...) and repeat(auto-fill, minmax(Wpx, 1fr)). */
static void grid_columns(struct css_style *st, const char *v, const struct ctx *c) {
    char w[256];
    st->grid_n = 0; st->grid_min = 0; st->grid_fit = 0; st->grid_minp = 0;
    while (*v) {
        v = word(v, w, sizeof w);
        if (!w[0]) break;
        if (w[0] == '[') { while (!strchr(w, ']') && *v) v = word(v, w, sizeof w); continue; }   /* [line names] */
        if (istarts(w, "repeat(")) {
            char *a = w + 7, *comma = strchr(a, ',');
            if (!comma) continue;
            *comma = 0;
            char *body = comma + 1, *end = body + strlen(body);
            if (end > body && end[-1] == ')') end[-1] = 0;
            while (sp(*a)) a++;
            if (istarts(a, "auto-fill") || istarts(a, "auto-fit")) {
                char t[128];
                word(body, t, sizeof t);
                struct css_len one = { 0 };
                const char *mm = t;
                if (istarts(t, "minmax(")) mm = t + 7;                    /* the minimum is the column's width */
                int got = parse_len(mm, c, &one);
                if (got) flat_len(&one, c);
                if (got && one.unit == '%' && one.v > 0 && one.v <= 100) {
                    st->grid_min = 1; st->grid_minp = (short)(one.v * 100 + one.f); st->grid_soft = 1; st->grid_n = 0; st->grid_fit = istarts(a, "auto-fit");
                    return;
                }
                if (got && one.unit == 'p' && one.v > 0) {
                    st->grid_min = one.v; st->grid_soft = 0;
                    for (int d = 0; *mm && (d || *mm != ','); mm++) { if (*mm == '(') d++; else if (*mm == ')' && !d--) break; else if (*mm == '%') st->grid_soft = 1; }   /* (a % in its least: min(100%, Npx), clamp()...) */
                    st->grid_n = 0; st->grid_fit = istarts(a, "auto-fit");
                    return;
                }
                continue;
            }
            const char *q = a;
            int times = (int)num(&q);
            if (times < 1) times = 1;
            if (times > CSS_GRID_MAX) times = CSS_GRID_MAX;
            struct css_len list[CSS_GRID_MAX];
            int nl = 0;
            const char *b = body;
            char t[128];
            while (*b && nl < CSS_GRID_MAX) {
                b = word(b, t, sizeof t);
                if (!t[0]) break;
                if (t[0] == '[') continue;
                if (grid_track(t, c, &list[nl])) nl++;
            }
            for (int k = 0; k < times && nl; k++) for (int i = 0; i < nl; i++) grid_add(st, &list[i]);
            continue;
        }
        struct css_len t = { 0 };
        if (grid_track(w, c, &t)) grid_add(st, &t);
    }
}

/* ---------- (Ed10 V9) Where a grid item goes ---------- */
unsigned css_name_hash(const char *s, int n) {
    unsigned h = 2166136261u;
    for (int i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 16777619u;
    return h ? h : 1;
}
/* One end of grid-column or grid-row: a line number, "span N", or auto (names aren't lines here). */
static void grid_line(const char *q, short *line, unsigned char *span) {
    while (sp(*q)) q++;
    if (istarts(q, "span")) { q += 4; int n = (int)num(&q); *span = (unsigned char)(n < 1 ? 1 : n > 200 ? 200 : n); return; }
    const char *r = q;
    int n = (int)num(&r);
    if (r != q) *line = (short)(n > 1000 ? 1000 : n < -1000 ? -1000 : n);
}
/* "2 / span 3", "1 / -1", "span 2", "3" */
static void grid_place(const char *v, short *start, short *end, unsigned char *span) {
    *start = *end = 0; *span = 0;
    grid_line(v, start, span);
    const char *slash = strchr(v, '/');
    if (slash) grid_line(slash + 1, end, span);
}
/* grid-area: a name, or "row / column / row end / column end" */
static void grid_area(struct css_style *st, const char *v) {
    while (sp(*v)) v++;
    st->area = 0;
    st->gcs = st->gce = st->grs = st->gre = 0; st->grid_span = st->grid_rspan = 0;
    int n = 0;
    while (v[n] && !sp(v[n]) && v[n] != '/') n++;
    if (n && !(v[0] >= '0' && v[0] <= '9') && v[0] != '-' && !istarts(v, "span") && !istarts(v, "auto")) { st->area = css_name_hash(v, n); return; }
    for (int k = 0; k < 4 && v; k++) {
        short *line = k == 0 ? &st->grs : k == 1 ? &st->gcs : k == 2 ? &st->gre : &st->gce;
        grid_line(v, line, k & 1 ? &st->grid_span : &st->grid_rspan);
        v = strchr(v, '/');
        if (v) v++;
    }
}
/* How many tracks a list names (for grid-template-rows: only their number matters here). */
static int grid_count(const char *v, const struct ctx *c) {
    static struct css_style tmp;
    grid_columns(&tmp, v, c);
    return tmp.grid_n;
}
static void grid_areas(struct css_style *st, const char *v) {
    st->grid_areas = strchr(v, '"') || strchr(v, '\'') ? (report_sheet ? keep(report_sheet, v, (long)strlen(v)) : 0) : 0;
}
/* grid-template (and grid): rows / columns, or areas with their rows, / columns */
static void grid_template(struct css_style *st, const char *v, const struct ctx *c) {
    const char *slash = 0;
    int paren = 0; char q = 0;
    for (const char *k = v; *k; k++) {
        if (q) { if (*k == q) q = 0; }
        else if (*k == '"' || *k == '\'') q = *k;
        else if (*k == '(') paren++; else if (*k == ')') paren--;
        else if (*k == '/' && !paren) slash = k;
    }
    grid_areas(st, v);
    if (slash) grid_columns(st, slash + 1, c);
    if (slash && !st->grid_areas) {
        char rows[256];
        long n = slash - v;
        if (n > (long)sizeof rows - 1) n = sizeof rows - 1;
        memcpy(rows, v, (size_t)n); rows[n] = 0;
        st->grid_rows = (unsigned char)grid_count(rows, c);
    }
}

static void gap_len(const char *w, const struct ctx *c, short *out) {
    struct css_len l = { 0 };
    if (istarts(w, "normal")) { *out = 0; return; }
    if (parse_len(w, c, &l) && l.unit == 'p') *out = l.v < 0 ? 0 : l.v;
}

static struct decl *cur_decl;                            /* (and the declaration being applied) */
static int page_decls;                                   /* (1 while applying the page's own rules) */
static int applying_inline;                              /* (Ed10 V4) 1 while applying style="" */
/* (Ed10 V2) The properties apply() understands, by number, so a
   declaration's property is looked up once, not compared name by name
   every time (P_OTHER: anything else). */
enum { P_NONE, P_color, P_background_color, P_background, P_display, P_visibility, P_font_weight, P_font_style, P_font_size, P_font, P_text_decoration, P_text_decoration_line, P_text_align, P_white_space, P_list_style_type, P_list_style, P_margin, P_padding, P_border, P_border_top, P_border_right, P_border_bottom, P_border_left, P_border_width, P_border_color, P_border_style, P_width, P_max_width, P_min_width, P_height, P_flex_direction, P_float, P_clear, P_overflow, P_overflow_y, P_grid_template_columns, P_grid_column, P_gap, P_grid_gap, P_column_gap, P_grid_column_gap, P_row_gap, P_grid_row_gap, P_clip, P_clip_path, P_aspect_ratio, P_object_fit, P_position, P_top, P_right, P_bottom, P_left, P_inset, P_max_height, P_flex_grow, P_flex, P_opacity, P_animation, P_animation_name, P_transition, P_transition_property, P_transition_duration, P_margin_inline, P_margin_inline_start, P_margin_inline_end, P_margin_block, P_margin_block_start, P_margin_block_end, P_padding_inline, P_padding_inline_start, P_padding_inline_end, P_padding_block, P_padding_block_start, P_padding_block_end, P_inset_inline, P_inset_inline_start, P_inset_inline_end, P_inset_block, P_inset_block_start, P_inset_block_end, P_inline_size, P_block_size, P_min_inline_size, P_max_inline_size, P_min_block_size, P_max_block_size, P_grid_column_start, P_grid_column_end, P_flex_basis, P_flex_shrink, P_flex_wrap, P_flex_flow, P_order, P_justify_content, P_align_items, P_align_self, P_min_height, P_background_image, P_background_position, P_background_size, P_background_repeat, P_background_position_x, P_background_position_y, P_mask_image, P_webkit_mask_image, P_mask, P_webkit_mask, P_webkit_line_clamp, P_line_clamp,
       P_box_sizing, P_webkit_box_sizing, P_moz_box_sizing, P_grid_row, P_grid_row_start, P_grid_row_end, P_grid_area, P_grid_template_areas, P_grid_template_rows, P_grid_template, P_grid, P_grid_auto_flow, P_z_index, P_overflow_x, P_transform, P_translate, P_pointer_events, P_content, P_container, P_container_type, P_container_name, P_fill, P_stroke, P_stop_color, P_stroke_width, P_align_content, P_place_content, P_scale, P_content_visibility, P_filter, P_line_height, P_OTHER };
static const char *const prop_names[] = { "", "color", "background-color", "background", "display", "visibility", "font-weight", "font-style", "font-size", "font", "text-decoration", "text-decoration-line", "text-align", "white-space", "list-style-type", "list-style", "margin", "padding", "border", "border-top", "border-right", "border-bottom", "border-left", "border-width", "border-color", "border-style", "width", "max-width", "min-width", "height", "flex-direction", "float", "clear", "overflow", "overflow-y", "grid-template-columns", "grid-column", "gap", "grid-gap", "column-gap", "grid-column-gap", "row-gap", "grid-row-gap", "clip", "clip-path", "aspect-ratio", "object-fit", "position", "top", "right", "bottom", "left", "inset", "max-height", "flex-grow", "flex", "opacity", "animation", "animation-name", "transition", "transition-property", "transition-duration", "margin-inline", "margin-inline-start", "margin-inline-end", "margin-block", "margin-block-start", "margin-block-end", "padding-inline", "padding-inline-start", "padding-inline-end", "padding-block", "padding-block-start", "padding-block-end", "inset-inline", "inset-inline-start", "inset-inline-end", "inset-block", "inset-block-start", "inset-block-end", "inline-size", "block-size", "min-inline-size", "max-inline-size", "min-block-size", "max-block-size", "grid-column-start", "grid-column-end", "flex-basis", "flex-shrink", "flex-wrap", "flex-flow", "order", "justify-content", "align-items", "align-self", "min-height", "background-image", "background-position", "background-size", "background-repeat", "background-position-x", "background-position-y", "mask-image", "-webkit-mask-image", "mask", "-webkit-mask", "-webkit-line-clamp", "line-clamp",
    "box-sizing", "-webkit-box-sizing", "-moz-box-sizing", "grid-row", "grid-row-start", "grid-row-end", "grid-area", "grid-template-areas", "grid-template-rows", "grid-template", "grid", "grid-auto-flow", "z-index", "overflow-x", "transform", "translate", "pointer-events", "content", "container", "container-type", "container-name", "fill", "stroke", "stop-color", "stroke-width", "align-content", "place-content", "scale", "content-visibility", "filter", "line-height" };
static int prop_id(const char *p) {
    for (int i = 1; i < P_OTHER; i++) if (!strcmp(p, prop_names[i])) return i;
    return P_OTHER;
}
static int prop_known(const char *p) { return prop_id(p) != P_OTHER || !strncmp(p, "margin-", 7) || !strncmp(p, "padding-", 8); }

/* (Ed10 V6) Background pictures. url(...) -> kept in the page's sheet (the value
   may be a passing buffer); "none" -> 0. Gradients and image-set() aren't pictures here. */
/* the first url(...) in v, unescaped (\" in a data: URL), kept in the sheet; 0 if none */
static const char *css_url(const char *v) {
    const char *u = strstr(v, "url(");
    if (!u || !report_sheet) return 0;
    u += 4;
    while (sp(*u)) u++;
    char q = (*u == '"' || *u == '\'') ? *u++ : 0;
    static char buf[8192];
    int n = 0;
    for (const char *e = u; *e && n < (int)sizeof buf - 1; e++) {
        if (q ? *e == q : (*e == ')' || sp(*e))) break;
        if (*e == '\\' && e[1]) e++;
        buf[n++] = *e;
    }
    if (!n) return 0;
    return keep(report_sheet, buf, n);
}
static void bg_image(struct css_style *st, const char *v) {
    if (!strstr(v, "url(")) { if (istarts(v, "none")) st->bg_url = 0; return; }
    const char *u = css_url(v);
    if (u) st->bg_url = u;
}
/* one position word: left/center/right/top/bottom, N%, Npx; which: 0 either, 1 x, 2 y */
static int bg_pos_word(const char *w, struct ctx *c, struct css_len *out, int *axis) {
    *axis = 0;
    memset(out, 0, sizeof *out);
    if (!strcmp(w, "left")) { out->v = 0; out->unit = '%'; *axis = 1; return 1; }
    if (!strcmp(w, "right")) { out->v = 100; out->unit = '%'; *axis = 1; return 1; }
    if (!strcmp(w, "top")) { out->v = 0; out->unit = '%'; *axis = 2; return 1; }
    if (!strcmp(w, "bottom")) { out->v = 100; out->unit = '%'; *axis = 2; return 1; }
    if (!strcmp(w, "center")) { out->v = 50; out->unit = '%'; return 1; }
    if ((*w >= '0' && *w <= '9') || *w == '-' || *w == '.' || istarts(w, "calc(")) return parse_len(w, c, out);
    return 0;
}
static void bg_position(struct css_style *st, const char *v, struct ctx *c) {
    char w[64];
    struct css_len got[2] = { 0 };
    int axis[2], n = 0;
    const char *s = v;
    while (*s && n < 2) {
        s = word(s, w, sizeof w);
        if (!w[0] || w[0] == ',') break;
        if (bg_pos_word(w, c, &got[n], &axis[n])) n++;
    }
    if (!n) return;
    if (n == 1) { got[1].v = 50; got[1].unit = '%'; got[1].add = 0; axis[1] = 0; if (axis[0] == 2) { got[1] = got[0]; got[0].v = 50; got[0].unit = '%'; got[0].add = 0; } }
    else if (axis[0] == 2 || axis[1] == 1) { struct css_len t = got[0]; got[0] = got[1]; got[1] = t; }   /* "top left" */
    st->bg_x = got[0]; st->bg_y = got[1];
}
static void bg_sizes(struct css_style *st, const char *v, struct ctx *c) {
    char w1[64], w2[64];
    const char *rest = word(v, w1, sizeof w1);
    word(rest, w2, sizeof w2);
    if (!strcmp(w1, "cover")) { st->bg_size = BG_COVER; return; }
    if (!strcmp(w1, "contain")) { st->bg_size = BG_CONTAIN; return; }
    st->bg_size = BG_LENGTHS;
    struct css_len z = { 0 };
    st->bg_w = z; st->bg_h = z;
    if (strcmp(w1, "auto")) parse_len(w1, c, &st->bg_w);
    if (w2[0] && w2[0] != ',' && strcmp(w2, "auto")) parse_len(w2, c, &st->bg_h);
}
static void bg_repeat_word(struct css_style *st, const char *w) {
    if (!strcmp(w, "no-repeat")) st->bg_repeat = 0;
    else if (!strcmp(w, "repeat-x")) st->bg_repeat = 1;
    else if (!strcmp(w, "repeat-y")) st->bg_repeat = 2;
    else if (!strcmp(w, "repeat") || !strcmp(w, "round") || !strcmp(w, "space")) st->bg_repeat = 3;
}
static void add_word(char *to, int max, const char *w) {     /* to += w + " " (if it fits) */
    int n = (int)strlen(to), l = (int)strlen(w);
    if (n + l + 2 > max) return;
    memcpy(to + n, w, (size_t)l); to[n + l] = ' '; to[n + l + 1] = 0;
}
/* the background shorthand's first layer: url(), position [/ size], repeat (the colour is done elsewhere) */
static void bg_layer(struct css_style *st, const char *v, struct ctx *c) {
    st->bg_url = 0; st->bg_repeat = 3; st->bg_size = BG_LENGTHS;
    struct css_len z = { 0 };
    st->bg_x = st->bg_y = st->bg_w = st->bg_h = z;
    bg_image(st, v);
    char sep[600];                                               /* (spaces around "/" and "," outside brackets) */
    {
        int k = 0, d = 0;
        for (const char *q = v; *q && k < (int)sizeof sep - 4; q++) {
            if (*q == '(') d++; else if (*q == ')' && d) d--;
            if (!d && (*q == '/' || *q == ',')) { sep[k++] = ' '; sep[k++] = *q; sep[k++] = ' '; }
            else sep[k++] = *q;
        }
        sep[k] = 0;
        v = sep;
    }
    char pos[200] = "", size[200] = "";
    int in_size = 0;
    char w[160];
    const char *s = v;
    while (*s) {
        s = word(s, w, sizeof w);
        if (!w[0] || w[0] == ',') break;                         /* (only the first layer) */
        if (istarts(w, "url(") || istarts(w, "linear-gradient") || istarts(w, "radial-gradient") || istarts(w, "image-set")) continue;
        if (!strcmp(w, "/")) { in_size = 1; continue; }
        if (!strcmp(w, "no-repeat") || !strcmp(w, "repeat-x") || !strcmp(w, "repeat-y") || !strcmp(w, "repeat") || !strcmp(w, "round") || !strcmp(w, "space")) { bg_repeat_word(st, w); continue; }
        struct css_len l = { 0 }; int ax;
        if (in_size && (bg_pos_word(w, c, &l, &ax) || !strcmp(w, "cover") || !strcmp(w, "contain") || !strcmp(w, "auto"))) {
            add_word(size, sizeof size, w);
            continue;
        }
        in_size = 0;
        if (bg_pos_word(w, c, &l, &ax)) add_word(pos, sizeof pos, w);
    }
    if (pos[0]) bg_position(st, pos, c);
    if (size[0]) bg_sizes(st, size, c);
}

static void content(struct css_style *st, const char *v);
/* (Ed10 V9) What's passed down to children anyway, said to be: "a { color: inherit }", how half the web writes its
   links, or "unset", or "initial" (and "currentColor" for color). It was left as the Browser's own styles had it:
   links blue, headings big and bold. 1 = done. */
static void initial(struct css_style *st, const struct css_style *parent);
static int passed_down(struct css_style *st, int pid, const char *p, const char *v, struct ctx *c) {
    int up = ieq(v, "inherit") || ieq(v, "unset"), first = ieq(v, "initial");
    if (!up && !first) { if (pid != P_color || !ieq(v, "currentcolor")) return 0; up = 1; }
    struct css_style none;
    const struct css_style *f = up ? c->up : 0;
    if (!f) { initial(&none, 0); f = &none; }
    switch (pid) {
    case P_color: st->color = f->color; return 1;
    case P_font_size: st->size = f->size; c->em = f->size; return 1;
    case P_font_weight: st->bold = f->bold; return 1;
    case P_font_style: st->italic = f->italic; return 1;
    case P_font: st->size = f->size; c->em = f->size; st->bold = f->bold; st->italic = f->italic; st->line = f->line; return 1;
    case P_text_align: st->align = f->align; return 1;
    case P_white_space: st->pre = f->pre; st->nowrap = f->nowrap; return 1;
    case P_list_style: case P_list_style_type: st->list = f->list; return 1;
    }
    if (pid == P_OTHER && !strcmp(p, "all")) {                  /* (everything but its variables) */
        struct css_var *vars = st->vars;
        initial(st, ieq(v, "inherit") || ieq(v, "unset") ? c->up : 0);
        st->vars = vars;
        c->em = st->size;
        return 1;
    }
    return 0;
}
static int wide(const char *v) { return istarts(v, "inherit") ? 2 : istarts(v, "initial") || istarts(v, "unset") || istarts(v, "revert"); }
/* opacity's value: a number, a % or calc(); 0 = not one (the declaration doesn't count) */
static int opacity_value(const char *v, const struct ctx *c, double *o) {
    while (sp(*v)) v++;
    int w = wide(v);
    if (w) { *o = w == 2 && c->up ? (c->up->opacity0 ? 0 : 1 - c->up->opacity / 255.0) : 1; return 1; }
    const char *s = v;
    struct cval r = calc_factor(&s, c, 0);
    if (!r.ok || !(r.number || (r.px == 0))) return 0;
    *o = r.number ? r.px : r.pct / 100;
    return 1;
}
/* (Ed10 V9) transform: rotate() by quarter turns, and scale(-1): an icon's arrow that points the other way. */
static double angle(const char **a) {                      /* in degrees, 0 to 360 */
    while (sp(**a) || **a == '(' || istarts(*a, "calc(")) *a += istarts(*a, "calc(") ? 5 : 1;
    double d = num(a);
    if (istarts(*a, "turn")) d *= 360; else if (istarts(*a, "rad")) d *= 57.29578; else if (istarts(*a, "grad")) d *= 0.9;
    d -= 360.0 * (double)(long)(d / 360);
    return d < 0 ? d + 360 : d;
}
static unsigned char turned(const char *v) {
    int turn = 0, mirror = 0;                                  /* what's done so far: mirrored (or not), then turned */
    const char *all[12];
    int n = 0;
    for (const char *a = v; *a && n < 12; ) {
        while (sp(*a)) a++;
        const char *w = a;
        while (*a && *a != '(' && !sp(*a)) a++;
        if (*a != '(') break;
        all[n++] = w;
        int deep = 0;
        for (; *a; a++) if (*a == '(') deep++; else if (*a == ')' && !--deep) { a++; break; }
    }
    while (n--) {                                               /* the last is done first */
        const char *w = all[n], *a = strchr(w, '(') + 1;
        int x = 0, y = 0, q = 0;                                /* mirrored left to right, top to bottom; quarter turns */
        if (istarts(w, "rotate(") || istarts(w, "rotateZ(")) {
            double d = angle(&a);
            int k = (int)(d / 90 + 0.5);
            if (d - k * 90 < 8 && d - k * 90 > -8) q = k & 3;
        } else if (istarts(w, "rotateY(")) { double d = angle(&a); x = d > 90 && d < 270; }
        else if (istarts(w, "rotateX(")) { double d = angle(&a); y = d > 90 && d < 270; }
        else if (istarts(w, "scaleX(")) x = num(&a) < 0;
        else if (istarts(w, "scaleY(")) y = num(&a) < 0;
        else if (istarts(w, "scale(") || istarts(w, "scale3d(")) { x = y = num(&a) < 0; while (sp(*a)) a++; if (*a == ',') { a++; y = num(&a) < 0; } }
        else if (istarts(w, "matrix(")) {
            double m[4];
            for (int i = 0; i < 4; i++) { while (sp(*a) || *a == ',') a++; m[i] = num(&a); }
            if (m[1] < 0.1 && m[1] > -0.1 && m[2] < 0.1 && m[2] > -0.1) { x = m[0] < 0; y = m[3] < 0; }
            else if (m[0] < 0.1 && m[0] > -0.1 && m[3] < 0.1 && m[3] > -0.1) { q = m[1] > 0 ? 1 : 3; if (m[1] * m[2] > 0) { mirror ^= 1; turn = -turn & 3; q = m[1] > 0 ? 3 : 1; } }
        }
        if (x) { mirror ^= 1; turn = -turn & 3; }               /* (a mirror after a turn is the turn the other way after the mirror) */
        if (y) { mirror ^= 1; turn = (2 - turn) & 3; }
        turn = (turn + q) & 3;
    }
    return (unsigned char)(turn | mirror << 2);
}
/* transform: / scale: that leaves nothing to see */
static int flat(const char *v, int is_scale) {
    const char *t = is_scale ? v : strstr(v, "scale");
    if (t) {
        char axis = 0;
        if (!is_scale) { t += 5; axis = *t; while (*t && *t != '(') t++; if (*t) t++; }
        for (int i = 0; i < (axis == 'X' || axis == 'Y' || axis == 'x' || axis == 'y' ? 1 : 2); i++) {
            const char *b; while (sp(*t) || *t == ',') t++; b = t; double n = num(&t); if (t == b) break; if (n == 0) return axis != 'Z' && axis != 'z';
        }
    }
    if (!is_scale && (t = strstr(v, "matrix("))) { double n[4]; t += 7; for (int i = 0; i < 4; i++) { while (sp(*t) || *t == ',') t++; n[i] = num(&t); } if (n[0] * n[3] - n[1] * n[2] == 0) return 1; }
    return !is_scale && (strstr(v, "rotateX(90deg") || strstr(v, "rotateY(90deg"));
}
/* clip-path with no area: circle(0 ...), inset() whose sides meet, polygon() of one point */
static int clip_empty(const char *v) {
    const char *t;
    if ((t = strstr(v, "circle("))) { t += 7; const char *b = t; double n = num(&t); return t != b && n == 0; }
    if ((t = strstr(v, "inset("))) {
        double q[4]; int pc[4], n = 0; t += 6;
        while (n < 4) { while (sp(*t)) t++; const char *b = t; q[n] = num(&t); if (t == b) break; pc[n] = *t == '%'; while (*t && !sp(*t) && *t != ')') t++; n++; }
        if (!n) return 0;
        if (n == 1) { q[1] = q[0]; pc[1] = pc[0]; }
        if (n < 3) { q[2] = q[0]; pc[2] = pc[0]; }
        if (n < 4) { q[3] = q[1]; pc[3] = pc[1]; }
        return (pc[0] || q[0] == 0) && (pc[2] || q[2] == 0) ? q[0] + q[2] >= 100 || ((pc[1] || q[1] == 0) && (pc[3] || q[3] == 0) && q[1] + q[3] >= 100) : (pc[1] || q[1] == 0) && (pc[3] || q[3] == 0) && q[1] + q[3] >= 100;
    }
    if ((t = strstr(v, "polygon("))) {
        double x0 = 0, y0 = 0; int k = 0, sx = 1, sy = 1; t += 8;
        for (;;) {
            double p[2];
            for (int i = 0; i < 2; i++) {
                while (sp(*t)) t++;
                const char *b = t;
                p[i] = num(&t);
                if (t == b) return 0;
                while (*t && !sp(*t) && *t != ',' && *t != ')') t++;
            }
            if (!k++) { x0 = p[0]; y0 = p[1]; } else { if (p[0] != x0) sx = 0; if (p[1] != y0) sy = 0; }
            while (sp(*t)) t++;
            if (*t != ',') break;
            t++;
        }
        return k > 0 && (sx || sy);
    }
    return 0;
}
static void apply(struct css_style *st, const char *prop, const char *raw, struct ctx *c) {
    if (prop[0] == '-' && prop[1] == '-') return;                    /* custom properties: handled earlier */
    char v[512];
    if (strstr(raw, "var(")) {
        var_missing = 0;
        substitute(raw, st->vars, v, sizeof v, 0);
        /* (Ed10 V9) As CSS says: then the whole declaration is as if it said "unset", not what's left of it
           ("var(--a) minmax(0,1fr)" was one column; it's none). */
        if (var_missing) {
            if (!strcmp(prop, "content")) return;
            if (!strcmp(prop, "display")) { st->display = D_INLINE; st->grid = st->inline_flex = st->contents = 0; return; }
            if (!strcmp(prop, "font-size")) { st->size = c->up ? c->up->size : 16; return; }
            if (!strcmp(prop, "color")) { st->color = c->up ? c->up->color : 0; return; }
            if (!strcmp(prop, "font-weight")) { st->bold = c->up ? c->up->bold : 0; return; }
            if (!strcmp(prop, "border") || !strcmp(prop, "border-style")) { for (int i = 0; i < 4; i++) st->border[i] = 0; return; }
            if (!strcmp(prop, "border-top")) { st->border[0] = 0; return; }
            if (!strcmp(prop, "border-right")) { st->border[1] = 0; return; }
            if (!strcmp(prop, "border-bottom")) { st->border[2] = 0; return; }
            if (!strcmp(prop, "border-left")) { st->border[3] = 0; return; }
            if (!strcmp(prop, "flex")) { st->fgrow = 0; st->fshrink = 100; st->basis.unit = 0; return; }
            if (!strcmp(prop, "gap") || !strcmp(prop, "grid-gap")) { st->col_gap = st->row_gap = 0; return; }
            if (!strcmp(prop, "column-gap") || !strcmp(prop, "grid-column-gap")) { st->col_gap = 0; return; }
            if (!strcmp(prop, "row-gap") || !strcmp(prop, "grid-row-gap")) { st->row_gap = 0; return; }
            snprintf(v, sizeof v, "unset");
        }
    }
    else { size_t rl = strlen(raw); if (rl > sizeof v - 1) rl = sizeof v - 1; memcpy(v, raw, rl); v[rl] = 0; }
    const char *p = prop;
    /* (Ed10 V2) The property by number: worked out once for each declaration. */
    int pid = cur_decl ? (cur_decl->pid ? cur_decl->pid : (cur_decl->pid = (unsigned char)prop_id(p))) : prop_id(p);
    unsigned col;
    struct css_len l = { 0 };
    if ((v[0] | 32) == 'i' || (v[0] | 32) == 'u' || (v[0] | 32) == 'c') { if (passed_down(st, pid, p, v, c)) return; }
    /* (Ed10 V3) opacity, and whether it's animated */
    /* (Ed10 V4) opacity: 0 in an element's own style="" is where a script's
       fade-in starts (GitHub's front page: style="opacity:0", then faded in
       frame by frame). We don't run those, so it's taken as shown. */
    if (pid == P_opacity) { double o; if (!opacity_value(v, c, &o)) return; st->opacity = (unsigned char)(applying_inline && o <= 0.01 ? 254 : see_of(o)); st->opacity0 = !applying_inline && o <= 0.01; st->fade0 = applying_inline && o <= 0.01; }
    else if (pid == P_animation || pid == P_animation_name) st->animated = !istarts(v, "none") && !istarts(v, "initial") && !istarts(v, "unset");
    else if (pid == P_transition || pid == P_transition_property || pid == P_transition_duration) { }   /* (Ed10 V9: it only plays when something changes: what's said now is what shows) */
    else if (pid == P_scale) st->nil = (unsigned char)((st->nil & ~2) | (flat(v, 1) ? 2 : 0));
    else if (pid == P_content_visibility) st->nil = (unsigned char)((st->nil & ~8) | (istarts(v, "hidden") ? 8 : 0));
    else if (pid == P_filter) { const char *f = strstr(v, "opacity("); int z = 0; if (f) { f += 8; const char *b = f; z = num(&f) <= 0 && f != b; } st->nil = (unsigned char)((st->nil & ~16) | (z ? 16 : 0)); }
    /* (Ed10 V3) Logical properties, for left-to-right pages: inline is
       left and right, block is top and bottom. */
    else if (pid >= P_margin_inline && pid <= P_max_block_size) {
        static const char *const map[][2] = {
            { "margin-left", "margin-right" }, { "margin-left", 0 }, { "margin-right", 0 }, { "margin-top", "margin-bottom" }, { "margin-top", 0 }, { "margin-bottom", 0 },
            { "padding-left", "padding-right" }, { "padding-left", 0 }, { "padding-right", 0 }, { "padding-top", "padding-bottom" }, { "padding-top", 0 }, { "padding-bottom", 0 },
            { "left", "right" }, { "left", 0 }, { "right", 0 }, { "top", "bottom" }, { "top", 0 }, { "bottom", 0 },
            { "width", 0 }, { "height", 0 }, { "min-width", 0 }, { "max-width", 0 }, { "min-height", 0 }, { "max-height", 0 } };
        const char *const *m = map[pid - P_margin_inline];
        struct decl *keep_decl = cur_decl;
        cur_decl = 0;                                            /* (the inner ones look their names up) */
        if (m[1]) {                                              /* "a b": start a, end b ("a": both) */
            char w1[128], w2[128];
            const char *rest = word(v, w1, sizeof w1);
            word(rest, w2, sizeof w2);
            apply(st, m[0], w1, c);
            apply(st, m[1], w2[0] ? w2 : w1, c);
        } else apply(st, m[0], v, c);
        cur_decl = keep_decl;
    }
    else if (pid == P_color) { if (css_parse_color(v, &col) == 1) st->color = col; }
    else if (pid == P_background_color || pid == P_background) {
        if (pid == P_background) bg_layer(st, v, c);                 /* (Ed10 V6) */
        if (pid == P_background && (istarts(v, "none") || strstr(v, "url(") || strstr(v, "gradient"))) {
            int r = 0;
            char w[64];
            const char *s = v;
            while (*s) { s = word(s, w, 64); if (!w[0]) break; if ((r = css_parse_color(w, &col)) != 0) break; }
            if (r == 1) { st->background = col; st->has_background = 1; st->bg_see = (unsigned char)css_see; }
            else st->has_background = 0;                             /* (the shorthand sets the colour too: none, if it gives none) */
            return;
        }
        int r = 0;
        char w[64];
        const char *s = v;
        while (*s) { s = word(s, w, 64); if (!w[0]) break; if ((r = css_parse_color(w, &col)) != 0) break; }
        if (r == 1) { st->background = col; st->has_background = 1; st->bg_see = (unsigned char)css_see; }
        else if (r == 2 || (pid == P_background && r == 0 && v[0] && !strchr(v, '('))) st->has_background = 0;   /* (background: 0 0 says no colour: back to none) */
    }
    else if (pid == P_display) {
        st->grid = istarts(v, "grid") || istarts(v, "inline-grid");
        st->inline_flex = istarts(v, "inline-flex");                 /* (Ed10 V9) */
        st->bfc = (unsigned char)((st->bfc & ~2) | (istarts(v, "flow-root") ? 2 : 0));
        if (istarts(v, "inherit")) { if (c->up) { st->display = c->up->display; st->grid = c->up->grid; st->inline_flex = c->up->inline_flex; } st->contents = 0; return; }   /* (Ed10 V9) */
        if (istarts(v, "none")) st->display = D_NONE;
        else if (istarts(v, "-webkit-box")) st->display = D_BLOCK;      /* (Ed10 V9: with line-clamp: CNN's descriptions) */
        else if (istarts(v, "-webkit-inline-box")) st->display = D_INLINE_BLOCK;
        else if (istarts(v, "inline-block") || istarts(v, "inline-flex") || istarts(v, "inline-table") || istarts(v, "inline-grid")) st->display = D_INLINE_BLOCK;
        else if (istarts(v, "inline")) st->display = D_INLINE;
        else if (istarts(v, "list-item")) st->display = D_LIST_ITEM;
        else if (istarts(v, "table-row-group") || istarts(v, "table-header-group") || istarts(v, "table-footer-group")) st->display = D_ROW_GROUP;
        else if (istarts(v, "table-row")) st->display = D_ROW;
        else if (istarts(v, "table-cell")) st->display = D_CELL;
        else if (istarts(v, "table")) st->display = D_TABLE;
        else if (istarts(v, "flex")) st->display = D_FLEX;
        else if (istarts(v, "block") || istarts(v, "grid") || istarts(v, "flow-root")) st->display = D_BLOCK;
        else if (istarts(v, "contents")) st->display = D_INLINE;       /* (Ed10 V9: no box of its own; was a block) */
        if (!wide(v)) st->contents = istarts(v, "contents");
    }
    else if (pid == P_visibility) { int w = wide(v); if (w == 2 || istarts(v, "unset") || istarts(v, "revert")) st->hidden = c->up ? c->up->hidden : 0; else st->hidden = istarts(v, "hidden") || istarts(v, "collapse"); }
    else if (pid == P_font_weight) {
        if (istarts(v, "bold") || istarts(v, "bolder")) st->bold = 1;
        else if (istarts(v, "normal") || istarts(v, "lighter")) st->bold = 0;
        else { const char *s = v; double n = num(&s); if (s != v) st->bold = n >= 600; }
    }
    else if (pid == P_font_style) st->italic = istarts(v, "italic") || istarts(v, "oblique");
    else if (pid == P_font_size) {
        static const struct { const char *k; short px; } kw[] = { { "xx-small", 9 }, { "x-small", 10 }, { "small", 13 }, { "medium", 16 },
            { "large", 18 }, { "x-large", 24 }, { "xx-large", 32 }, { "xxx-large", 48 }, { "smaller", 0 }, { "larger", 0 } };
        for (unsigned i = 0; i < sizeof kw / sizeof kw[0]; i++)
            if (ieq(v, kw[i].k)) { st->size = kw[i].px ? kw[i].px : (short)(i == 8 ? st->size * 5 / 6 : st->size * 6 / 5); return; }
        if (parse_len(v, c, &l)) {
            if (l.unit == '%') st->size = (short)css_pct(&l, (int)c->em, 1);
            else if (l.unit == 'p') st->size = l.v;
            if (st->size < 6) st->size = 6;
            if (st->size > 96) st->size = 96;
            c->em = st->size;
        }
    }
    else if (pid == P_font) {                                    /* the parts we use: weight, style, size */
        char w[64];
        const char *s = v;
        while (*s) {
            s = word(s, w, 64);
            if (!w[0]) break;
            if (istarts(w, "bold")) st->bold = 1;
            else if (istarts(w, "italic")) st->italic = 1;
            else if (w[0] >= '0' && w[0] <= '9') {
                char *slash = strchr(w, '/');
                if (slash) *slash = 0;
                if (parse_len(w, c, &l) && l.unit == 'p' && (strstr(w, "px") || strstr(w, "em") || strstr(w, "pt"))) { st->size = l.v; c->em = l.v; }
                else if (!strstr(w, "px") && !strstr(w, "em")) { const char *q = w; double n = num(&q); if (n >= 600) st->bold = 1; }
            }
        }
    }
    else if (pid == P_text_decoration || pid == P_text_decoration_line) {
        st->underline = strstr(v, "underline") != 0;
        st->strike = strstr(v, "line-through") != 0;
    }
    else if (pid == P_text_align) {
        if (istarts(v, "center")) st->align = TA_CENTER;
        else if (istarts(v, "right") || istarts(v, "end")) st->align = TA_RIGHT;
        else st->align = TA_LEFT;
    }
    else if (pid == P_white_space) { st->pre = istarts(v, "pre") && !istarts(v, "pre-line"); st->nowrap = istarts(v, "nowrap"); }
    else if (pid == P_list_style_type || pid == P_list_style) {
        if (strstr(v, "none")) st->list = LS_NONE;
        else if (strstr(v, "decimal")) st->list = LS_DECIMAL;
        else if (strstr(v, "square")) st->list = LS_SQUARE;
        else if (strstr(v, "circle")) st->list = LS_CIRCLE;
        else if (strstr(v, "disc")) st->list = LS_DISC;
    }
    else if (pid == P_margin) box4(v, c, st->margin, &st->margin_auto);
    else if (pid == P_padding) {
        box4(v, c, st->padding, 0);
        char w[4][64]; int k = 0; const char *q = v;
        while (k < 4) { q = word(q, w[k], 64); if (!w[k][0]) break; k++; }
        static const int idx[4][4] = { { 0, 0, 0, 0 }, { 0, 1, 0, 1 }, { 0, 1, 2, 1 }, { 0, 1, 2, 3 } };
        for (int i = 0; k && i < 4; i++) pad_percent(st, i, w[idx[k - 1][i]]);
    }
    else if (!strncmp(p, "margin-", 7) || !strncmp(p, "padding-", 8)) {
        int pad = p[0] == 'p';
        const char *side = p + (pad ? 8 : 7);
        int i = !strcmp(side, "top") ? 0 : !strcmp(side, "right") ? 1 : !strcmp(side, "bottom") ? 2 : !strcmp(side, "left") ? 3 :
                !strcmp(side, "inline-start") ? 3 : !strcmp(side, "inline-end") ? 1 : !strcmp(side, "block-start") ? 0 : !strcmp(side, "block-end") ? 2 : -1;
        if (i < 0) {
            if (!strcmp(side, "inline") || !strcmp(side, "block")) {
                short two[4] = { 0, 0, 0, 0 };
                unsigned char au = 0, both = 0;
                box4(v, c, two, pad ? 0 : &au);
                { char w1[64], w2[64]; const char *q = word(v, w1, 64); word(q, w2, 64); both = (unsigned char)((istarts(w1, "auto") ? 1 : 0) | (istarts(w2[0] ? w2 : w1, "auto") ? 2 : 0)); }
                short *t = pad ? st->padding : st->margin;
                if (side[0] == 'i') { t[3] = two[0]; t[1] = two[1]; if (!pad) st->margin_auto = both; }
                else { t[0] = two[0]; t[2] = two[1]; }
            }
            return;
        }
        if (!pad && istarts(v, "auto")) { if (i == 1) st->margin_auto |= 2; if (i == 3) st->margin_auto |= 1; return; }
        if (parse_len(v, c, &l)) { (pad ? st->padding : st->margin)[i] = px_of(&l, c); if (pad) pad_percent(st, i, v); else st->margin_auto &= (unsigned char)~(i == 1 ? 2 : i == 3 ? 1 : 0); }
    }
    else if (pid == P_border) { for (int i = 0; i < 4; i++) border_side(st, i, v, c); }
    else if (pid == P_border_top) border_side(st, 0, v, c);
    else if (pid == P_border_right) border_side(st, 1, v, c);
    else if (pid == P_border_bottom) border_side(st, 2, v, c);
    else if (pid == P_border_left) border_side(st, 3, v, c);
    else if (pid == P_border_width) { short w[4] = { -1, -1, -1, -1 }; box4(v, c, w, 0); for (int i = 0; i < 4; i++) if (w[i] >= 0) st->border[i] = (unsigned char)(w[i] > 8 ? 8 : w[i]); }
    else if (pid == P_border_color) {
        int r = css_parse_color(v, &col);
        if (r == 1) { for (int i = 0; i < 4; i++) st->border_color[i] = col | (unsigned)css_see << 24; st->border_clear = 0; }
        else if (r == 2) st->border_clear = 15;                         /* (Ed10 V6) transparent */
    }
    else if (pid == P_border_style) { if (istarts(v, "none")) for (int i = 0; i < 4; i++) st->border[i] = 0; }
    else if (pid == P_width) {
        int fit = istarts(v, "max-content") || istarts(v, "-webkit-max-content") || istarts(v, "-moz-max-content") ? 1 : istarts(v, "fit-content") || istarts(v, "-moz-fit-content") ? 2 : istarts(v, "min-content") ? 3 : 0;
        if (fit) { st->width.unit = 0; st->width.v = st->width.add = 0; st->width_fit = (unsigned char)fit; }
        else if (parse_len(v, c, &l)) { st->width = l; st->width_fit = 0; }
    }
    else if (pid == P_fill || pid == P_stroke || pid == P_stop_color) {
        int r, k = 0;
        while (sp(*v)) memmove(v, v + 1, strlen(v));
        if (istarts(v, "none")) k = 1;
        else if (istarts(v, "currentcolor")) k = 3;
        else if ((r = css_parse_color(v, &col)) == 1) { k = 2; col = (col & 0xFFFFFF) | (unsigned)css_see << 24; }
        else if (r == 2) k = 1;
        if (k) {
            if (pid == P_fill) { st->fill_k = (unsigned char)k; st->fill = col; }
            else if (pid == P_stroke) { st->stroke_k = (unsigned char)k; st->stroke = col; }
            else { st->stop_k = (unsigned char)k; st->stop = col; }
        }
    }
    else if (pid == P_stroke_width) { const char *q = v; double sw = num(&q); if (q != v && *q != '%' && sw >= 0 && sw < 1000) st->stroke_w = (int)(sw * 1000 + 0.5) + 1; }
    else if (pid == P_align_content || pid == P_place_content) st->packed = !istarts(v, "normal") && !istarts(v, "stretch");
    else if (pid == P_max_width) { if (parse_len(v, c, &l)) st->max_width = l; }
    else if (pid == P_line_height) {                                 /* (Ed10 V9) */
        const char *s = v;
        double n = num(&s);
        while (sp(*s)) s++;
        if (wide(v) == 2) return;
        double px = s != v && !*s ? n * st->size : parse_len(v, c, &l) && l.unit ? (l.unit == '%' ? css_pct(&l, st->size, 1) : l.v) : 0;
        int own = 18 * (st->size >= 40 ? 3 : st->size >= 23 ? 2 : 1);
        st->line = (short)(px >= own * 1.6 && px <= 400 ? px + 0.5 : 0);
    }
    else if (pid == P_min_width) {
        int fit = istarts(v, "max-content") ? 1 : istarts(v, "fit-content") ? 2 : istarts(v, "min-content") ? 3 : 0;
        if (fit) { st->min_width.unit = 0; st->min_width.v = st->min_width.add = 0; st->min_width.lim = 0; st->min_fit = (unsigned char)fit; }
        else if (parse_len(v, c, &l)) { st->min_width = l; st->min_fit = 0; }
    }
    else if (pid == P_min_height) { if (parse_len(v, c, &l)) st->min_height = l; }   /* (Ed10 V6) */
    else if (pid == P_background_image) bg_image(st, v);
    else if (pid >= P_mask_image && pid <= P_webkit_mask) st->mask_url = strstr(v, "url(") ? css_url(v) : 0;   /* (Ed10 V6) */
    else if (pid == P_background_position) bg_position(st, v, c);
    else if (pid == P_background_position_x) { struct css_len q = { 0 }; int ax; if (bg_pos_word(v, c, &q, &ax)) st->bg_x = q; }
    else if (pid == P_background_position_y) { struct css_len q = { 0 }; int ax; if (bg_pos_word(v, c, &q, &ax)) st->bg_y = q; }
    else if (pid == P_background_size) bg_sizes(st, v, c);
    else if (pid == P_background_repeat) { char w[32]; word(v, w, sizeof w); bg_repeat_word(st, w); }
    else if (pid == P_height) { if (parse_len(v, c, &l)) st->height = l; }
    else if (pid == P_flex_direction) { st->flex_row = !istarts(v, "column"); st->freverse = strstr(v, "reverse") != 0; }
    /* (Ed10 V4) The rest of flexbox. */
    else if (pid == P_flex_wrap) st->fwrap = istarts(v, "wrap");
    else if (pid == P_flex_flow) {
        char w[40];
        for (const char *q = v; *q; ) {
            q = word(q, w, sizeof w);
            if (!w[0]) break;
            if (istarts(w, "row") || istarts(w, "column")) { st->flex_row = !istarts(w, "column"); st->freverse = strstr(w, "reverse") != 0; }
            else if (istarts(w, "wrap")) st->fwrap = 1;
            else if (istarts(w, "nowrap")) st->fwrap = 0;
        }
    }
    else if (pid == P_flex_basis) { if (istarts(v, "auto") || istarts(v, "content")) st->basis.unit = 0; else parse_len(v, c, &st->basis); }
    else if (pid == P_flex_shrink) { double f = numstr(v); st->fshrink = (unsigned short)(f < 0 ? 0 : f > 600 ? 60000 : f * 100 + 0.5); }
    else if (pid == P_order) { int o = atoi(v); st->order = (short)(o < -9999 ? -9999 : o > 9999 ? 9999 : o); }
    else if (pid == P_justify_content) {
        st->justify = (istarts(v, "center")) ? FJ_CENTER : (istarts(v, "flex-end") || istarts(v, "end") || istarts(v, "right")) ? FJ_END
                    : istarts(v, "space-between") ? FJ_BETWEEN : istarts(v, "space-around") ? FJ_AROUND : istarts(v, "space-evenly") ? FJ_EVENLY : FJ_START;
    }
    else if (pid == P_align_items || pid == P_align_self) {
        unsigned char a = istarts(v, "center") ? FA_CENTER : (istarts(v, "flex-start") || istarts(v, "start") || istarts(v, "baseline") || istarts(v, "self-start")) ? FA_START
                        : (istarts(v, "flex-end") || istarts(v, "end") || istarts(v, "self-end")) ? FA_END : istarts(v, "stretch") || istarts(v, "normal") ? FA_STRETCH : FA_AUTO;
        if (pid == P_align_items) st->align_items = a == FA_AUTO ? FA_STRETCH : a; else st->align_self = a;
    }
    else if (pid == P_float) st->floating = istarts(v, "left") ? 1 : istarts(v, "right") ? 2 : 0;
    else if (pid == P_clear) st->clear = istarts(v, "left") ? 1 : istarts(v, "right") ? 2 : istarts(v, "both") ? 3 : 0;
    /* (Ed10 V9) */
    else if (pid == P_z_index) { const char *q = v; double n = num(&q); st->zset = q != v; st->z = (short)(n > 30000 ? 30000 : n < -30000 ? -30000 : n); }
    else if (pid == P_transform) { transform(st, v, c); st->turn = turned(v); st->nil = (unsigned char)((st->nil & ~1) | (flat(v, 0) ? 1 : 0)); }
    else if (pid == P_content) content(st, v);
    else if (pid == P_container || pid == P_container_type || pid == P_container_name) {
        const char *q = v, *type = pid == P_container_type ? v : 0;
        if (pid != P_container_type) {
            st->cont_name[0] = st->cont_name[1] = 0;
            for (int k = 0; *q && *q != '/'; ) { while (sp(*q)) q++; int l = 0; while (q[l] && !sp(q[l]) && q[l] != '/') l++; if (l && k < 2 && !istarts(q, "none")) st->cont_name[k++] = css_name_hash(q, l); q += l; while (sp(*q)) q++; }
            if (pid == P_container) type = *q == '/' ? q + 1 : "";
        }
        if (type) { while (sp(*type)) type++; st->container = istarts(type, "inline-size") || istarts(type, "size"); }
    }
    else if (pid == P_pointer_events) st->no_click = istarts(v, "none");
    else if (pid == P_translate) { char w[80]; const char *r = word(v, w, 80), *q = w; one_shift(&q, c, &st->tx); word(r, w, 80); q = w; one_shift(&q, c, &st->ty); }
    else if (pid == P_overflow_x) st->cut = (unsigned char)((st->cut & ~1) | (istarts(v, "hidden") || istarts(v, "clip") ? 1 : 0));
    else if (pid == P_overflow || pid == P_overflow_y) {
        char w1[24], w2[24];
        word(word(v, w1, 24), w2, 24);
        const char *y = w2[0] ? w2 : w1;
        int cx = istarts(w1, "hidden") || istarts(w1, "clip"), cy = istarts(y, "hidden") || istarts(y, "clip");
        st->cut = (unsigned char)((pid == P_overflow ? cx : (st->cut & 1)) | cy << 1);
        st->bfc = (unsigned char)((st->bfc & ~1) | (istarts(v, "visible") ? 0 : 1));
    }
    else if (pid == P_grid_template_columns) grid_columns(st, v, c);
    /* (Ed10 V9) Lines, rows and areas */
    else if (pid == P_grid_column) grid_place(v, &st->gcs, &st->gce, &st->grid_span);
    else if (pid == P_grid_row) grid_place(v, &st->grs, &st->gre, &st->grid_rspan);
    else if (pid == P_grid_column_start) { st->gcs = 0; grid_line(v, &st->gcs, &st->grid_span); }
    else if (pid == P_grid_column_end) { st->gce = 0; grid_line(v, &st->gce, &st->grid_span); }
    else if (pid == P_grid_row_start) { st->grs = 0; grid_line(v, &st->grs, &st->grid_rspan); }
    else if (pid == P_grid_row_end) { st->gre = 0; grid_line(v, &st->gre, &st->grid_rspan); }
    else if (pid == P_grid_area) grid_area(st, v);
    else if (pid == P_grid_template_areas) grid_areas(st, v);
    else if (pid == P_grid_template_rows) st->grid_rows = (unsigned char)grid_count(v, c);
    else if (pid == P_grid_template || pid == P_grid) grid_template(st, v, c);
    else if (pid == P_grid_auto_flow) st->grid_flow_col = strstr(v, "column") != 0;
    else if (pid == P_box_sizing || pid == P_webkit_box_sizing || pid == P_moz_box_sizing)
        st->border_box = istarts(v, "border-box") ? 1 : istarts(v, "inherit") ? 2 : 0;       /* (2: worked out in css_compute) */
    else if (pid == P_gap || pid == P_grid_gap) {
        char w[64];
        const char *s = word(v, w, 64);
        gap_len(w, c, &st->row_gap);
        st->col_gap = st->row_gap;
        word(s, w, 64);
        if (w[0]) gap_len(w, c, &st->col_gap);
    }
    else if (pid == P_column_gap || pid == P_grid_column_gap) { char w[64]; word(v, w, 64); gap_len(w, c, &st->col_gap); }
    else if (pid == P_row_gap || pid == P_grid_row_gap) { char w[64]; word(v, w, 64); gap_len(w, c, &st->row_gap); }
    else if (pid == P_clip || pid == P_clip_path) {
        if (strstr(v, "rect(0") || strstr(v, "rect(1px") || strstr(v, "inset(50%") || strstr(v, "inset(100%")) st->display = D_NONE;
        if (pid == P_clip_path) st->nil = (unsigned char)((st->nil & ~4) | (clip_empty(v) ? 4 : 0));
    }
    else if (pid == P_aspect_ratio) {
        const char *s = v;
        while (sp(*s)) s++;
        if (istarts(s, "auto")) { st->aspect = 0; s += 4; while (sp(*s)) s++; }
        const char *t = s;
        double a = num(&t), b = 1;
        if (t != s) {
            while (sp(*t)) t++;
            if (*t == '/') { t++; const char *u = t; double d = num(&u); if (u != t) b = d; }
            if (a > 0 && b > 0 && a / b > 0.01 && a / b < 60) st->aspect = (unsigned short)(a / b * 1000 + 0.5);
        }
    }
    else if (pid == P_object_fit) st->object_fit = istarts(v, "cover") ? 1 : istarts(v, "contain") || istarts(v, "scale-down") ? 2 : 0;
    else if (pid == P_position) {
        st->pos = istarts(v, "absolute") ? POS_ABSOLUTE : istarts(v, "fixed") ? POS_FIXED : istarts(v, "relative") ? POS_RELATIVE :
                  istarts(v, "sticky") ? POS_STICKY : POS_STATIC;
        st->fixed = st->pos == POS_ABSOLUTE || st->pos == POS_FIXED;
    }
    /* (Ed9 V3.3) Where a positioned box goes. */
    else if (pid == P_top || pid == P_right || pid == P_bottom || pid == P_left) {
        int k = p[0] == 't' ? 0 : p[0] == 'r' ? 1 : p[0] == 'b' ? 2 : 3;
        if (istarts(v, "auto")) st->off[k] = (struct css_len){ 0 };
        else if (parse_len(v, c, &l)) st->off[k] = l;
    }
    else if (pid == P_inset) {                  /* inset: 1 to 4 lengths, like margin */
        struct css_len q[4] = { 0 };
        int nq = 0;
        const char *s = v;
        while (*s && nq < 4) {
            while (*s == ' ') s++;
            if (!*s) break;
            char word[32];
            int k = 0;
            while (*s && *s != ' ' && k < 31) word[k++] = *s++;
            word[k] = 0;
            if (!strcmp(word, "auto")) { q[nq].unit = 0; q[nq].v = 0; q[nq].add = 0; nq++; }
            else if (parse_len(word, c, &q[nq])) nq++;
            else break;
        }
        if (nq == 1) { q[1] = q[2] = q[3] = q[0]; }
        else if (nq == 2) { q[2] = q[0]; q[3] = q[1]; }
        else if (nq == 3) { q[3] = q[1]; }
        if (nq) for (int k = 0; k < 4; k++) st->off[k] = q[k];
    }
    /* (Ed9 V3.3) flex-grow, and the flex shorthand's first number ("flex: 1", "flex: 1 1 0%"; "none" 0, "auto" 1). */
    else if (pid == P_webkit_line_clamp || pid == P_line_clamp) { const char *q = v; double k = num(&q); st->lines = (unsigned char)(q != v && k >= 1 && k < 250 ? k : 0); }   /* (Ed10 V9) */
    else if (pid == P_max_height) {
        st->max_height.unit = 0;
        if (parse_len(v, c, &l)) { st->collapsed = l.v == 0 && l.unit != 0; if (l.v > 0) st->max_height = l; } else st->collapsed = 0;   /* (Ed10 V9: kept, for a box that cuts off) */
    }
    else if (pid == P_flex_grow) { int g = atoi(v); st->grow = (unsigned char)(g < 0 ? 0 : g > 99 ? 99 : g); double f = numstr(v); st->fgrow = (unsigned short)(f < 0 ? 0 : f > 600 ? 60000 : f * 100 + 0.5); }
    else if (pid == P_flex) {
        if (istarts(v, "none")) { st->grow = 0; st->fgrow = 0; st->fshrink = 0; st->basis.unit = 0; }
        else if (istarts(v, "auto")) { st->grow = 1; st->fgrow = 100; st->fshrink = 100; st->basis.unit = 0; }
        else if (istarts(v, "initial")) { st->grow = 0; st->fgrow = 0; st->fshrink = 100; st->basis.unit = 0; }
        else if ((*v >= '0' && *v <= '9') || *v == '.') {
            int g = atoi(v); if (g == 0 && v[0] == '0' && v[1] == '.' && v[2] > '0') g = 1; st->grow = (unsigned char)(g > 99 ? 99 : g);
            /* (Ed10 V4) "grow [shrink] [basis]": "1" is 1 1 0%; "0 0 150px" */
            char w[40];
            const char *q = word(v, w, sizeof w);
            double f = numstr(w); st->fgrow = (unsigned short)(f < 0 ? 0 : f > 600 ? 60000 : f * 100 + 0.5);
            st->fshrink = 100;
            st->basis.unit = '%'; st->basis.v = 0; st->basis.add = st->basis.f = 0;
            q = word(q, w, sizeof w);
            if (w[0]) {
                const char *e = w; double s2 = num(&e);
                if (e != w && !*e) { st->fshrink = (unsigned short)(s2 < 0 ? 0 : s2 > 600 ? 60000 : s2 * 100 + 0.5); word(q, w, sizeof w); }
                if (w[0]) { if (istarts(w, "auto") || istarts(w, "content")) st->basis.unit = 0; else parse_len(w, c, &st->basis); }
            }
        }
        else { parse_len(v, c, &st->basis); st->fgrow = 100; st->fshrink = 100; st->grow = 1; }   /* "flex: 200px" */
    }
    else if (cur_decl) {                                                /* not understood: */
        cur_decl->unknown = 1;                                          /* (Ed10 V2) skipped from now on */
        if (page_decls && !cur_decl->noted) { cur_decl->noted = 1; note(report_sheet, "property ", p, (long)strlen(p)); }   /* (Ed10 V1) the report: once a rule */
    }
}

/* ---------- Working it out ---------- */
static const char browser_sheet[] =
    "html,body,div,section,article,header,footer,nav,main,aside,address,blockquote,figure,figcaption,form,fieldset,"
    "details,summary,dl,dd,dt,center,hgroup,legend,menu,search,dialog{display:block}"
    "head,script,style,title,meta,link,base,noscript,template,datalist,param,source,track,area,map,iframe,object,embed,"
    "math,canvas,audio,select option,[hidden],[popover]:not(:popover-open){display:none}"   /* (Ed9 V3.3: svg is drawn now) */
    "body{margin:8px}"
    "p{display:block;margin:1em 0}"
    "h1{display:block;font-size:2em;font-weight:bold;margin:.67em 0}"
    "h2{display:block;font-size:1.5em;font-weight:bold;margin:.83em 0}"
    "h3{display:block;font-size:1.17em;font-weight:bold;margin:1em 0}"
    "h4,h5,h6{display:block;font-weight:bold;margin:1.33em 0}"
    "ul,ol,menu{display:block;margin:1em 0;padding-left:40px}"
    "ul ul,ol ul,ul ol,ol ol{margin:0}"
    "ol{list-style-type:decimal}"
    "li{display:list-item}"
    "dd{margin-left:40px}"
    "blockquote{margin:1em 40px}"
    "figure{margin:1em 40px}"
    "pre,xmp,listing,plaintext{display:block;white-space:pre;margin:1em 0}"
    "hr{display:block;border:1px solid #888;margin:.5em 0}"
    "b,strong,th{font-weight:bold}"
    "i,em,cite,var,dfn,address{font-style:italic}"
    "u,ins{text-decoration:underline}"
    "s,strike,del{text-decoration:line-through}"
    "small{font-size:smaller}"
    "big{font-size:larger}"
    "a{color:#0000EE;text-decoration:underline}"
    "center{text-align:center}"
    "table{display:table;text-align:left}"
    "center table{margin-left:auto;margin-right:auto}"
    "thead,tbody,tfoot{display:table-row-group}"
    "tr{display:table-row}"
    "td,th{display:table-cell;padding:1px}"
    "th{text-align:center}"
    "caption{display:block;text-align:center}"
    "img,input,button,select,textarea{display:inline-block}"
    "button{box-sizing:border-box;padding:1px 6px;border:1px solid #767676;background:#e9e9ed;color:#000;text-align:center}"   /* (Ed10 V6: drawn from CSS, so a page can restyle it) */
    "mark{background-color:yellow;color:black}"
    "summary{font-weight:bold}";

static struct css_sheet *defaults;

struct hit { struct rule *r; int sheet; };
/* (Ed10 V9) Does the @container rule hold for n? Asked of its nearest container (of that name): its
   width in the last layout, or before there's been one, the window's. */
static int cq_vw;
static int cq_at(struct cquery *q, int w) {                     /* (the last two widths' answers are kept: reading the condition takes long) */
    if (q->w[0] == w) return q->is[0];
    if (q->w[1] == w) return q->is[1];
    q->w[1] = q->w[0]; q->is[1] = q->is[0];
    q->w[0] = w; q->is[0] = (char)media_ok(q->cond, q->cond + q->len, w);
    return q->is[0];
}
static int cq_holds(const struct css_sheet *s, struct dom_node *n, int k) {
    for (; k; k = s->cqs[k - 1].up) {
        struct cquery *q = &s->cqs[k - 1];
        struct dom_node *p = n->parent;
        for (; p && p->type == DOM_ELEMENT; p = p->parent)
            if (p->style && p->style->container && (!q->name || p->style->cont_name[0] == q->name || p->style->cont_name[1] == q->name)) break;
        if (!p || p->type != DOM_ELEMENT) return 0;
        if (!p->cq_used) p->cq_used = p->cq_w > 0 ? p->cq_w : cq_vw;   /* (when only a part is worked out: as the rest took it to be; css_containers_moved sees if that's wrong) */
        if (!cq_at(q, p->cq_used)) return 0;
    }
    return 1;
}
int css_containers_moved(struct dom_node *doc, const struct css_sheet *s) {
    int moved = 0;
    if (!s || !s->ncqs) return 0;
    for (struct dom_node *n = doc; n; n = dom_next(n, doc)) {
        if (n->type != DOM_ELEMENT) continue;
        n->cq_moved = 0;
        if (!n->cq_used || n->cq_w <= 0 || n->cq_w == n->cq_used) continue;
        for (int i = 0; i < s->ncqs && !n->cq_moved; i++)
            if (cq_at(&s->cqs[i], n->cq_used) != cq_at(&s->cqs[i], n->cq_w)) n->cq_moved = 1;
        moved += n->cq_moved;
    }
    return moved;
}

static struct hit pe_hits[256];                 /* (Ed10 V9) the ::before and ::after rules that match the element, as match_rules finds them */
static int npe;
#define LISTS_MAX 82
static void match_rules(struct css_sheet *s, struct dom_node *n, int *found, int *nfound, int max) {
    match_budget = 200000;
    struct { const struct bucket *b; unsigned key; } lists[LISTS_MAX];
    int nl = 0;
#define LOOK(table, k) do { unsigned k_ = (k); const struct bucket *b_ = &s->table[k_ % BUCKETS]; int dup = !b_->n; \
        for (int i = 0; i < nl && !dup; i++) dup = lists[i].b == b_ && lists[i].key == k_; \
        if (!dup) { lists[nl].b = b_; lists[nl++].key = k_; } } while (0)
    const char *id = dom_attr(n, "id");
    if (id) LOOK(ids, name_key(id));
    const char *cls = dom_attr(n, "class");
    if (cls) {
        for (const char *c = cls; *c && nl < LISTS_MAX - 18; ) {
            while (sp(*c)) c++;
            const char *w = c;
            while (*c && !sp(*c)) c++;
            if (c > w) { LOOK(classes, name_key_n(w, c - w)); }
        }
    }
    LOOK(tags, name_key(n->tag));
    if (s->any.n) { lists[nl].b = &s->any; lists[nl++].key = 0; }
    for (int k = 0; k < n->nattrs && nl < LISTS_MAX; k++) LOOK(attrs, name_key(n->attrs[k].name));   /* (Ed10 V3) by attribute name */
#undef LOOK
    static unsigned stamp;
    int later[256], nlater = 0, makes = 0;                         /* (Ed10 V9) ::before and ::after rules with no content: only matter if another has it */
    if (++stamp == 0) { for (int i = 0; i < s->nrules; i++) s->rules[i].stamp = 0; stamp = 1; }
    for (int i = 0; i < nl; i++)
        for (int j = 0; j < lists[i].b->n && *nfound < max; j++) {
            const struct filed *f = &lists[i].b->rules[j];
            if (f->key != lists[i].key || (anc_on && f->anc && !anc_has(f->anc))) continue;   /* (another name that shares the bucket, or it can't match) */
            int ri = f->rule;
            struct rule *r = &s->rules[ri];
            if (r->stamp == stamp) continue;                         /* (Ed10 V3) in two buckets: tried once */
            r->stamp = stamp;
            if (anc_on && r->nanc > 1) {                                 /* (Ed10 V2) can't match: skip */
                int ok = 1;
                for (int k = 1; k < r->nanc && ok; k++) ok = anc_has(r->anc[k]);
                if (!ok) continue;
            }
            if (r->pe && !r->says) { if (nlater < 256) later[nlater++] = ri; continue; }
            tried++;
            if (!match_from(n, r, r->nparts - 1) || (r->cq && (n->cq_dep = 1) && !cq_holds(s, n, r->cq))) continue;
            if (r->pe) { if (npe < 256) pe_hits[npe++] = (struct hit){ r, s != defaults }; makes |= r->pe; }   /* (Ed10 V9) */
            else found[(*nfound)++] = ri;
        }
    for (int i = 0; makes && i < nlater && npe < 256; i++) {
        struct rule *r = &s->rules[later[i]];
        if (!(makes & r->pe)) continue;
        tried++;
        if (match_from(n, r, r->nparts - 1) && (!r->cq || ((n->cq_dep = 1) && cq_holds(s, n, r->cq)))) pe_hits[npe++] = (struct hit){ r, s != defaults };
    }
}

static int hit_before(const struct hit *a, const struct hit *b) {
    if (a->sheet != b->sheet) return a->sheet < b->sheet;            /* the page's rules after the browser's */
    if (a->r->layer != b->r->layer) return a->r->layer < b->r->layer; /* (Ed10 V3) earlier layers first, no layer last */
    if (a->r->spec != b->r->spec) return a->r->spec < b->r->spec;
    return a->r->order < b->r->order;
}

static void initial(struct css_style *st, const struct css_style *parent) {
    memset(st, 0, sizeof *st);
    if (parent) {                                                     /* what children take from their parent */
        st->color = parent->color; st->bold = parent->bold; st->italic = parent->italic; st->align = parent->align;
        st->pre = parent->pre; st->nowrap = parent->nowrap; st->list = parent->list; st->size = parent->size; st->hidden = parent->hidden;
        st->underline = parent->underline; st->strike = parent->strike; st->vars = parent->vars;
        st->no_click = parent->no_click; st->line = parent->line;
        st->transparent = parent->transparent;                       /* (Ed10 V3) */
    } else { st->color = 0x000000; st->size = 16; }
    st->display = D_INLINE;
    st->flex_row = 1;                                                 /* (flex-direction's default: row) */
    st->fshrink = 100;                                                /* (Ed10 V4) flex-shrink: 1 */
    st->align_items = FA_STRETCH;
    st->bg_repeat = 3;                                                /* (Ed10 V6) background-repeat: repeat */
    for (int i = 0; i < 4; i++) st->border_color[i] = st->color;
}

/* (Ed10 V9) Once every rule has had its say: how see-through, and box-sizing. */
/* (Ed10 V9) display: contents: everything that's about a box, away. */
static void no_box(struct css_style *st) {
    static const struct css_len none;
    for (int i = 0; i < 4; i++) { st->margin[i] = st->padding[i] = st->pad_pct[i] = 0; st->border[i] = 0; st->off[i] = none; }
    st->width = st->min_width = st->max_width = st->height = st->min_height = st->max_height = st->tx = st->ty = none;
    st->margin_auto = st->has_background = st->floating = st->fixed = st->clear = st->bfc = st->grid = st->pos = 0;
    st->bg_url = st->mask_url = st->grid_areas = 0;
    st->min_fit = 0;
    st->zset = st->cut = st->container = st->width_fit = st->inline_flex = st->collapsed = 0;
    st->nil = st->opacity0 = st->fade0 = st->opacity = 0;
    st->aspect = 0; st->z = 0;
}
static void settle(struct css_style *st, const struct dom_node *n, const struct css_style *parent) {
    if (st->opacity == 254 || (st->opacity0 && st->animated && st->pos != POS_FIXED && st->pos != POS_ABSOLUTE)) st->opacity = n->first ? 0 : 255;     /* (Ed10 V9: a fade-in's start, as above; but an empty box is a cover) */
    if (st->opacity && st->has_background) st->bg_see = (unsigned char)(255 - (255 - st->bg_see) * (255 - st->opacity) / 255);   /* (an opacity: 0 backdrop doesn't cover the page) */
    if (st->pos == POS_FIXED) for (const struct dom_node *p = n->parent; p && p->type == DOM_ELEMENT && p->style; p = p->parent) if (p->style->opacity0 || p->style->fade0) { st->bg_see = 255; break; }
    if (st->border_box == 2) st->border_box = parent ? parent->border_box : 0;
    if (st->border_box && strcmp(n->tag, "input") && strcmp(n->tag, "select") && strcmp(n->tag, "textarea")) {
        int pw = st->padding[1] + st->padding[3] + st->border[1] + st->border[3], ph = st->padding[0] + st->padding[2] + st->border[0] + st->border[2];
        if (st->width.unit == 'p' && st->width.v > 0) st->width.v = (short)(st->width.v > pw ? st->width.v - pw : 1);
        if (st->max_width.unit == 'p' && st->max_width.v > 0) st->max_width.v = (short)(st->max_width.v > pw ? st->max_width.v - pw : 1);
        if (st->max_height.unit == 'p') st->max_height.v = (short)(st->max_height.v > ph ? st->max_height.v - ph : 0);
        if (st->height.unit == 'p') st->height.v = (short)(st->height.v > ph ? st->height.v - ph : 0);
        if (st->basis.unit == 'p') st->basis.v = (short)(st->basis.v > pw ? st->basis.v - pw : 0);
        else if (st->basis.unit == '%') st->basis.add = (short)(st->basis.add - pw);
    }
}

static void apply_decls(struct css_sheet *s, struct css_style *st, struct decl *d, int n, int important, struct ctx *c) {
    (void)s;
    /* font-size first: em lengths in the same rule depend on it */
    for (int i = 0; i < n; i++) if (d[i].important == important && !strcmp(d[i].prop, "font-size")) apply(st, d[i].prop, d[i].value, c);
    for (int i = 0; i < n; i++) if (d[i].important == important && !d[i].unknown && strcmp(d[i].prop, "font-size")) {
        if (d[i].prop[0] == '-' && d[i].prop[1] == '-') continue;   /* (custom properties: done before) */
        cur_decl = &d[i];                                      /* (Ed10 V2) to mark one not understood */
        apply(st, d[i].prop, d[i].value, c);
    }
    cur_decl = 0;
}

static void add_vars(struct css_sheet *keep_in, struct css_style *st, struct decl *d, int n) {
    for (int i = 0; i < n; i++) {
        if (d[i].prop[0] != '-' || d[i].prop[1] != '-') continue;
        struct css_var *v = arena(keep_in, sizeof *v);
        if (!v) return;
        v->name = d[i].prop;
        v->value = d[i].value;
        v->len = (int)strlen(v->name);
        v->h = hash32n(v->name, v->len, '-');
        v->idx = 0; v->hits = 0;
        v->up = st->vars;
        st->vars = v;
    }
}

/* (Ed10 V9) content: strings and attr(name), joined; "none" and "normal" are no box. Characters from
   icon fonts (which Crimson doesn't load) are left out: they'd show as "?". */
static struct dom_node *content_of;             /* (the element, while its ::before and ::after are worked out) */
static int put_utf8(char *b, int n, int max, unsigned cp) {
    if (cp < 32 && cp != '\n') return n;
    if ((cp >= 0xE000 && cp <= 0xF8FF) || cp >= 0xF0000 || (cp >= 0xD800 && cp < 0xE000)) return n;
    if (n > max - 5) return n;
    if (cp < 0x80) b[n++] = (char)cp;
    else if (cp < 0x800) { b[n++] = (char)(0xC0 | cp >> 6); b[n++] = (char)(0x80 | (cp & 63)); }
    else if (cp < 0x10000) { b[n++] = (char)(0xE0 | cp >> 12); b[n++] = (char)(0x80 | (cp >> 6 & 63)); b[n++] = (char)(0x80 | (cp & 63)); }
    else { b[n++] = (char)(0xF0 | cp >> 18); b[n++] = (char)(0x80 | (cp >> 12 & 63)); b[n++] = (char)(0x80 | (cp >> 6 & 63)); b[n++] = (char)(0x80 | (cp & 63)); }
    return n;
}
static void content(struct css_style *st, const char *v) {
    st->content = 0;
    while (sp(*v)) v++;
    if (!content_of || !*v || istarts(v, "none") || istarts(v, "normal") || istarts(v, "initial") || istarts(v, "unset") || istarts(v, "inherit")) return;
    static char b[1024];
    int n = 0;
    while (*v && *v != '/') {                                        /* ("/ alt text": not shown) */
        if (*v == '"' || *v == '\'') {
            const unsigned char *u = (const unsigned char *)v + 1, *e = u + strlen((const char *)u);
            char q = *v;
            while (u < e && *u != (unsigned char)q) {
                unsigned cp;
                if (*u == '\\') {
                    u++;
                    int k = 0;
                    cp = 0;
                    while (k < 6 && u < e && hexv((char)*u) >= 0) { cp = cp << 4 | (unsigned)hexv((char)*u); u++; k++; }
                    if (k) { if (u < e && sp((char)*u)) u++; }
                    else if (u < e) cp = *u++; else break;
                    if (cp > 0x10FFFF) continue;
                } else cp = web_next_char(&u, e);
                n = put_utf8(b, n, sizeof b, cp);
            }
            v = (const char *)u;
            if (*v) v++;
        } else if (istarts(v, "attr(")) {
            v += 5;
            char nm[48];
            int k = 0;
            while (*v && *v != ')' && *v != ',' && !sp(*v)) { if (k < 47) nm[k++] = lc(*v); v++; }
            nm[k] = 0;
            while (*v && *v != ')') v++;
            if (*v) v++;
            const char *a = dom_attr(content_of, nm);
            if (a) { const unsigned char *u = (const unsigned char *)a, *e = u + strlen(a); while (u < e) n = put_utf8(b, n, sizeof b, web_next_char(&u, e)); }
        } else if (istarts(v, "open-quote")) { n = put_utf8(b, n, sizeof b, 0x201C); v += 10; }
        else if (istarts(v, "close-quote")) { n = put_utf8(b, n, sizeof b, 0x201D); v += 11; }
        else { int d = 0; while (*v && (d || !sp(*v))) { if (*v == '(') d++; else if (*v == ')') d--; v++; } }   /* (counter(), url(): not done) */
        while (sp(*v)) v++;
    }
    b[n] = 0;
    st->content = n && report_sheet ? keep(report_sheet, b, n) : "";
}

/* Element n's ::before and ::after, from the rules in pe_hits: a box each, if they give it content. */
static void generate(struct css_sheet *s, struct dom_node *n, const struct css_style *st, int vw, int vh) {
    n->gen_on[0] = n->gen_on[1] = 0;
    if (!npe || st->display == D_NONE || st->display == D_TABLE || st->display == D_ROW || st->display == D_ROW_GROUP) return;
    static const char *const never[] = { "img", "svg", "input", "select", "textarea", "br", "hr", "video", "iframe", "html", 0 };
    for (int k = 0; never[k]; k++) if (!strcmp(n->tag, never[k])) return;
    for (struct dom_node *p = n->parent; p && p->type == DOM_ELEMENT; p = p->parent) if (!strcmp(p->tag, "svg")) return;
    for (int i = 1; i < npe; i++) {
        struct hit h = pe_hits[i];
        int j = i;
        while (j > 0 && hit_before(&h, &pe_hits[j - 1])) { pe_hits[j] = pe_hits[j - 1]; j--; }
        pe_hits[j] = h;
    }
    for (int w = 0; w < 2; w++) {
        int has = 0;                                                 /* (many sheets say things about every ::before: only content makes one) */
        for (int i = 0; i < npe && !has; i++) has = pe_hits[i].r->pe == w + 1 && pe_hits[i].r->says;
        if (!has) continue;
        struct dom_node *g = n->gen[w];
        if (!g) {
            g = dom_new(DOM_ELEMENT, w ? "::after" : "::before");
            if (!g) continue;
            struct dom_node *t = dom_new_text("", 0);
            if (!t || !(g->style = malloc(sizeof *g->style))) { dom_free(t); dom_free(g); continue; }
            g->generated = 1;
            dom_append(g, t);
            g->parent = n;
            n->gen[w] = g;
        }
        struct css_style *gs = g->style;
        initial(gs, st);
        struct ctx c = { vw, vh, st->size, 16, vw, st };
        content_of = n;
        for (int i = 0; i < npe; i++) if (pe_hits[i].r->pe == w + 1) add_vars(s ? s : defaults, gs, pe_hits[i].r->decls, pe_hits[i].r->ndecls);
        for (int imp = 0; imp < 2; imp++)
            for (int i = 0; i < npe; i++) if (pe_hits[i].r->pe == w + 1) { page_decls = pe_hits[i].sheet; apply_decls(s, gs, pe_hits[i].r->decls, pe_hits[i].r->ndecls, imp, &c); }
        page_decls = 0;
        content_of = 0;
        if (!gs->content || gs->display == D_NONE || gs->collapsed) continue;
        if (gs->fixed && ((gs->width.unit == 'p' && gs->width.v == 0) || (gs->height.unit == 'p' && gs->height.v == 0) || (gs->max_width.unit == 'p' && gs->max_width.v == 0))) continue;
        if ((gs->opacity0 || gs->nil) && !gs->animated) gs->transparent = 1;
        if (gs->transparent) gs->hidden = 1;
        if (gs->display == D_INLINE && gs->floating) gs->display = D_BLOCK;
        settle(gs, g, st);
        struct dom_node *t = g->first;
        if (!t->text || strcmp(t->text, gs->content)) {
            char *m = malloc(strlen(gs->content) + 1);
            if (!m) continue;
            strcpy(m, gs->content);
            free(t->text);
            t->text = m;
        }
        n->gen_on[w] = 1;
    }
}

/* A text box's ::placeholder: only its colour and opacity count. */
static void placeholder(struct css_sheet *s, struct dom_node *n, struct css_style *st, int vw, int vh) {
    int any = 0;
    for (int i = 0; i < npe; i++) any |= pe_hits[i].r->pe == 4;
    if (!any || (strcmp(n->tag, "input") && strcmp(n->tag, "textarea"))) return;
    static struct css_style ps;
    initial(&ps, st);
    ps.color = 0x888888;
    struct ctx c = { vw, vh, st->size, 16, vw, st };
    static struct hit h[256];
    int k = 0;
    for (int i = 0; i < npe; i++) if (pe_hits[i].r->pe == 4) { int j = k++; while (j > 0 && hit_before(&pe_hits[i], &h[j - 1])) { h[j] = h[j - 1]; j--; } h[j] = pe_hits[i]; }
    for (int i = 0; i < k; i++) add_vars(s ? s : defaults, &ps, h[i].r->decls, h[i].r->ndecls);
    for (int imp = 0; imp < 2; imp++) for (int i = 0; i < k; i++) { page_decls = h[i].sheet; apply_decls(s, &ps, h[i].r->decls, h[i].r->ndecls, imp, &c); }
    page_decls = 0;
    st->ph_set = 1; st->ph_color = ps.color; st->ph_see = ps.opacity;
}

/* The path from the top to the element whose children are being styled: what the ancestor filter holds. */
static struct dom_node **path;
static int path_room, depth;
static int within(const struct dom_node *n, const struct dom_node *top) { while (n && n != top) n = n->parent; return n != 0; }
static void path_to(struct dom_node *p) {                        /* (adds what's missing below the part already there) */
    if (!p || p->type != DOM_ELEMENT || (depth && path[depth - 1] == p)) return;
    path_to(p->parent);
    if (depth == path_room) {
        int room = path_room ? path_room * 2 : 256;
        struct dom_node **m = realloc(path, (size_t)room * sizeof *m);
        if (!m) { anc_on = 0; return; }                          /* (no memory: every rule is tried) */
        path = m; path_room = room;
    }
    path[depth++] = p;
    anc_element(p, 1);
}

/* (Ed10 V1) For the report: the outermost of each hidden part of the page (not <head>, scripts and the
   like, which are never shown), and the biggest of them. */
static void report_hidden(struct dom_node *doc, struct css_sheet *s) {
    s->rep.elements = 0; s->rep.hidden = 0; s->rep.nbig = 0; memset(s->rep.hid_why, 0, sizeof s->rep.hid_why);
    for (struct dom_node *n = doc; n; n = dom_next(n, doc)) {
        if (n->type != DOM_ELEMENT || !n->style) continue;
        const struct css_style *st = n->style, *parent = n->parent && n->parent->type == DOM_ELEMENT ? n->parent->style : 0;
        int why = (int)n->hid - 1;
        {
            s->rep.elements++;
            static const char *never[] = { "head", "script", "style", "template", "noscript", "meta", "link", "title", "base", 0 };
            int skip = !parent || parent->display == D_NONE;
            for (int k = 0; never[k] && !skip; k++) if (!strcmp(n->tag, never[k])) skip = 1;
            if (st->display == D_NONE && !skip) {
                s->rep.hidden++;
                if (why >= 0) s->rep.hid_why[why]++;
                /* (Ed10 V3) Among the biggest? (how many elements it holds) */
                int size = 0;
                for (struct dom_node *k = n; k; k = dom_next(k, n)) if (k->type == DOM_ELEMENT) size++;
                int at = s->rep.nbig < 8 ? s->rep.nbig : -1;
                if (at < 0) { int least = 0; for (int i = 1; i < 8; i++) if (s->rep.big[i].size < s->rep.big[least].size) least = i; if (s->rep.big[least].size < size) at = least; }
                if (at >= 0) {
                    if (at == s->rep.nbig) s->rep.nbig++;
                    char *w = s->rep.big[at].what;
                    const char *id = dom_attr(n, "id"), *cl = dom_attr(n, "class");
                    snprintf(w, sizeof s->rep.big[0].what, "<%s%s%.30s%s%.40s>", n->tag, id ? " id=" : "", id ? id : "", cl ? " class=" : "", cl ? cl : "");
                    static const char *other[] = { "display: none", "the hidden attribute", "a dialog that isn't open", "max-height: 0", "fixed, 2 pixels or less", "a closed <details>" };
                    if (why == CSS_HID_DISPLAY && n->hid_by) snprintf(s->rep.big[at].why, sizeof s->rep.big[0].why, "%s { display: none }", n->hid_by);
                    else if (why == CSS_HID_DISPLAY && n->hid_inline) snprintf(s->rep.big[at].why, sizeof s->rep.big[0].why, "its style=\"display: none\"");
                    else if (why == CSS_HID_DISPLAY) snprintf(s->rep.big[at].why, sizeof s->rep.big[0].why, "the Browser's own styles");
                    else snprintf(s->rep.big[at].why, sizeof s->rep.big[0].why, "%s", why >= 0 ? other[why] : "?");
                    s->rep.big[at].size = size;
                }
            }
        }
    }
}

/* part: only what the containers css_containers_moved marked can change: inside them, the elements some
   @container rule is about (cq_dep), and the children of any whose style came out different.
   (Ed10 V9) part 2: only what scripts changed (css_touch_attr and the rest marked it), and the children of
   any whose style came out different. */
/* Is it a box that's moved by transform, so something fixed in it moves along? */
static int moves(const struct css_style *st) {
    return (st->tx.unit || st->ty.unit) && st->display != D_ROW && st->display != D_ROW_GROUP && st->display != D_CELL && (st->display != D_INLINE || st->fixed);
}
static void touch_places(struct dom_node *up, int how);
/* (Ed10 V9) What came out the same is the same, though it was written anew: a class on <html> would otherwise have
   every element worked out again, since <html> has the page's variables and they'd be other ones. (Only for an
   element that's been here since all were worked out: what its old style points to is there.) */
static void keep_same(const struct css_style *was, struct css_style *st) {
    const struct css_var *a = was->vars, *b = st->vars;
    while (a != b && a && b && a->h == b->h && a->len == b->len && !memcmp(a->name, b->name, (size_t)a->len) && (a->value == b->value || (a->value && b->value && !strcmp(a->value, b->value)))) { a = a->up; b = b->up; }
    if (a == b) st->vars = was->vars;
#define SAME_TEXT(f) if (was->f && st->f && was->f != st->f && !strcmp(was->f, st->f)) st->f = was->f
    SAME_TEXT(bg_url); SAME_TEXT(content); SAME_TEXT(grid_areas); SAME_TEXT(mask_url);
#undef SAME_TEXT
}
static const struct dom_node *last_doc;
static int last_vw, last_vh;
static void compute(struct dom_node *doc, struct css_sheet *s, int vw, int vh, int part) {
    if (!defaults) {
        defaults = css_new();
        css_add(defaults, browser_sheet, sizeof browser_sheet - 1, vw);
    }
    static int found[2][512];
    static struct hit hits[1024];
    if (!part) {
        struct css_sheet *k = s ? s : defaults;
        if (s) { struct block **e = &k->tmp; while (*e) e = &(*e)->next; *e = k->old; k->old = k->tmp; } else { blocks_free(k->old); k->old = k->tmp; }   /* (Ed10 V9: until css_laid) */
        k->tmp = 0;
        for (struct css_var *v = k->props; v; v = v->up) { v->idx = 0; v->hits = 0; }   /* (made in the memory just freed, or freed next) */
        touched_all = 0; last_doc = doc; last_vw = vw; last_vh = vh;
    }
    computing = 1;
    report_sheet = s;
    vars_sheet = s ? s : defaults;
    unsigned long long T[6] = { 0 }, t0 = cycles(), t1, tstart = t0;
    tried = 0;
    long matched = 0;
    /* (Ed10 V2) The ancestor filter follows the walk: the path from the top
       to the element being styled. */
    depth = 0;
    memset(anc_count, 0, sizeof anc_count);
    anc_on = 1;
    style_run++;
    if (!part) for (struct dom_node *n = doc; n; n = dom_next(n, doc)) if (n->type == DOM_ELEMENT) { n->bits = element_bits(n); n->cq_dep = 0; n->redo = 0; }
    if (part == 2) for (struct dom_node *n = doc; n; n = dom_next(n, doc)) {     /* (their names first: a brother's or :has()'s answer needs them) */
        if (n->type != DOM_ELEMENT) continue;
        struct dom_node *up = n->parent && n->parent->type == DOM_ELEMENT ? n->parent : 0;
        if (n->redo & 12) { int how = n->redo; n->redo &= ~12; touch_places(n, how); }   /* (its children's: they come next) */
        n->cq_in = (up && up->cq_in) || (n->redo & 2) || !n->style;               /* (it, and all that's in it) */
        if (n->cq_in || n->redo) n->bits = element_bits(n);
    }
    int steps = 0;
    for (struct dom_node *n = doc; n; n = dom_next(n, doc)) {
        if (n->type != DOM_ELEMENT) continue;
        struct css_style before;
        if (css_breathe && !(++steps & (part ? 255 : 15))) css_breathe();       /* (no style is half done here) */
        if (part == 2) {
            struct dom_node *up = n->parent && n->parent->type == DOM_ELEMENT ? n->parent : 0;
            if (up && up->cq_in) n->cq_in = 2;
            int now = n->cq_in || n->redo || (up && up->cq_new);
            n->cq_new = 0; n->redo = 0;
            if (!now) continue;
            n->cq_dep = 0;
            if (n->style) memcpy(&before, n->style, sizeof before); else memset(&before, 0xA5, sizeof before);
        }
        if (part == 1) {
            struct dom_node *up = n->parent && n->parent->type == DOM_ELEMENT ? n->parent : 0;
            if (n->cq_moved) n->cq_used = 0;
            n->cq_in = !up ? 0 : up->cq_in == 2 ? 2 : up->cq_in || up->cq_moved;
            n->cq_new = 0;
            if (!n->cq_in || !n->style || (!n->cq_dep && !up->cq_new && n->cq_in != 2)) continue;
            memcpy(&before, n->style, sizeof before);
        }
        if (anc_on) {
            if (depth && path[depth - 1] != n->parent) while (depth && !within(n, path[depth - 1])) anc_element(path[--depth], -1);
            path_to(n->parent);
        }
        if (!n->style && !(n->style = malloc(sizeof *n->style))) continue;
        const struct css_style *parent = n->parent && n->parent->type == DOM_ELEMENT ? n->parent->style : 0;
        struct css_style *st = n->style;
        initial(st, parent);
        struct ctx c = { vw, vh, parent ? parent->size : 16, 16, vw, parent };
        int nf0 = 0, nf1 = 0;
        npe = 0;
        if (!part || (part == 2 && n->cq_in)) n->cq_used = 0;
        cq_vw = vw;
        t0 = cycles();
        match_rules(defaults, n, found[0], &nf0, 512);
        if (s) match_rules(s, n, found[1], &nf1, 512);
        matched += nf0 + nf1;
        t1 = cycles(); T[CSS_T_MATCH] += t1 - t0; t0 = t1;
        int nh = 0;
        for (int i = 0; i < nf0 && nh < 1024; i++) hits[nh++] = (struct hit){ &defaults->rules[found[0][i]], 0 };
        for (int i = 0; i < nf1 && nh < 1024; i++) hits[nh++] = (struct hit){ &s->rules[found[1][i]], 1 };
        for (int i = 1; i < nh; i++) {                                /* in order (few, so a simple sort) */
            struct hit h = hits[i];
            int j = i;
            while (j > 0 && hit_before(&h, &hits[j - 1])) { hits[j] = hits[j - 1]; j--; }
            hits[j] = h;
        }
        t1 = cycles(); T[CSS_T_SORT] += t1 - t0; t0 = t1;
        /* style="": parsed for this element only (kept in the page's sheet's memory) */
        struct decl *inl = 0;
        int ninl = 0;
        const char *sa = dom_attr(n, "style");
        if (sa && s) ninl = parse_decls(s, sa, sa + strlen(sa), &inl);
        t1 = cycles(); T[CSS_T_INLINE] += t1 - t0; t0 = t1;
        /* Custom properties first: everything else may use them. */
        for (int i = 0; i < nh; i++) add_vars(s ? s : defaults, st, hits[i].r->decls, hits[i].r->ndecls);
        if (ninl) add_vars(s, st, inl, ninl);
        t1 = cycles(); T[CSS_T_VARS] += t1 - t0; t0 = t1;
        const struct rule *hid_by = 0;                               /* (Ed10 V3) the rule that set display: none */
        int hid_inline = 0;
        for (int i = 0; i < nh; i++) {
            unsigned char d0 = st->display;
            page_decls = hits[i].sheet; apply_decls(s, st, hits[i].r->decls, hits[i].r->ndecls, 0, &c);
            if (st->display != d0) { hid_by = st->display == D_NONE ? hits[i].r : 0; hid_inline = 0; }
        }
        page_decls = 1;
        if (ninl) { unsigned char d0 = st->display; applying_inline = 1; apply_decls(s, st, inl, ninl, 0, &c); applying_inline = 0; if (st->display != d0) { hid_by = 0; hid_inline = st->display == D_NONE; } }
        /* (Ed10 V3) !important: layers the other way round (an earlier layer's wins) */
        int layered = 0;
        for (int i = 0; i < nh; i++) if (hits[i].r->layer != 255) layered = 1;
        if (layered) {
            static struct hit imp[1024];
            memcpy(imp, hits, (size_t)nh * sizeof *imp);
            for (int i = 1; i < nh; i++) {
                struct hit h = imp[i];
                int j = i;
                while (j > 0 && (h.sheet != imp[j - 1].sheet ? h.sheet < imp[j - 1].sheet
                                 : h.r->layer != imp[j - 1].r->layer ? h.r->layer > imp[j - 1].r->layer
                                 : hit_before(&h, &imp[j - 1]))) { imp[j] = imp[j - 1]; j--; }
                imp[j] = h;
            }
            for (int i = 0; i < nh; i++) { unsigned char d0 = st->display; page_decls = imp[i].sheet; apply_decls(s, st, imp[i].r->decls, imp[i].r->ndecls, 1, &c); if (st->display != d0) { hid_by = st->display == D_NONE ? imp[i].r : 0; hid_inline = 0; } }
        } else
        for (int i = 0; i < nh; i++) { unsigned char d0 = st->display; page_decls = hits[i].sheet; apply_decls(s, st, hits[i].r->decls, hits[i].r->ndecls, 1, &c); if (st->display != d0) { hid_by = st->display == D_NONE ? hits[i].r : 0; hid_inline = 0; } }
        page_decls = 1;
        if (ninl) { unsigned char d0 = st->display; applying_inline = 1; apply_decls(s, st, inl, ninl, 1, &c); applying_inline = 0; if (st->display != d0) { hid_by = 0; hid_inline = st->display == D_NONE; } }
        page_decls = 0;
        t1 = cycles(); T[CSS_T_APPLY] += t1 - t0; t0 = t1;
        int why = st->display == D_NONE ? CSS_HID_DISPLAY : -1;  /* (Ed10 V1) what hid it, for the report */
        /* Attributes that are really style. */
        if (!strcmp(n->tag, "font")) {
            const char *col = dom_attr(n, "color");
            unsigned cc;
            if (col && css_parse_color(col, &cc) == 1) st->color = cc;
        }
        const char *bg = dom_attr(n, "bgcolor");
        unsigned bc;
        if (bg && css_parse_color(bg, &bc) == 1) { st->background = bc; st->has_background = 1; st->bg_see = 0; }
        const char *al = dom_attr(n, "align");
        if (al && (!strcmp(n->tag, "td") || !strcmp(n->tag, "th") || !strcmp(n->tag, "div") || !strcmp(n->tag, "p") || !strcmp(n->tag, "tr")))
            st->align = ieq(al, "center") ? TA_CENTER : ieq(al, "right") ? TA_RIGHT : TA_LEFT;
        if (al && !strcmp(n->tag, "table") && ieq(al, "center")) st->margin_auto = 3;
        /* <img align=left|right>, <table align=left|right>: floats; <br clear=all> */
        if (al && !st->floating && (!strcmp(n->tag, "img") || !strcmp(n->tag, "table")))
            st->floating = ieq(al, "left") ? 1 : ieq(al, "right") ? 2 : 0;
        const char *ca = dom_attr(n, "clear");
        if (ca && !st->clear && !strcmp(n->tag, "br"))
            st->clear = ieq(ca, "left") ? 1 : ieq(ca, "right") ? 2 : (ieq(ca, "all") || ieq(ca, "both")) ? 3 : 0;
        const char *wa = dom_attr(n, "width");
        if (wa && st->width.unit == 0 && strcmp(n->tag, "img")) {
            struct css_len l = { 0 };
            struct ctx cc2 = c;
            if (parse_len(wa, &cc2, &l)) st->width = l;
        }
        if (dom_attr(n, "hidden")) { st->display = D_NONE; why = CSS_HID_ATTR; }
        if (!strcmp(n->tag, "dialog") && !dom_attr(n, "open")) { st->display = D_NONE; why = CSS_HID_DIALOG; }   /* (Ed9 V3.3) a dialog shows only when opened */
        if (st->contents && (st->display != D_INLINE || !strcmp(n->tag, "body") || !strcmp(n->tag, "html"))) {
            st->contents = 0;
            if (st->display == D_INLINE) st->display = D_BLOCK;
        }
        if (st->contents) no_box(st);
        /* (Ed10 V3) opacity: 0 (not animated): there, but not seen */
        if ((st->opacity0 || st->nil) && !st->animated) st->transparent = 1;
        /* (Ed10 V9) A fixed box a script has faded out is a closed pop-up, not something about to fade in. */
        if (st->fade0 && st->pos == POS_FIXED) st->transparent = 1;
        /* Something fixed in a box that's moved (transform) goes where that goes. */
        if (st->pos == POS_FIXED) for (const struct dom_node *p = n->parent; p && p->type == DOM_ELEMENT && p->style; p = p->parent)
            if (moves(p->style)) { st->pos = POS_ABSOLUTE; st->in_moved = 1; break; }   /* (transform doesn't move words in a line) */
        if (st->transparent) st->hidden = 1;
        /* (Ed10 V3) A closed <details>: only its first <summary> shows. */
        if (!strcmp(n->tag, "details") && !dom_attr(n, "open")) st->closed_details = 1;
        if (n->parent && n->parent->type == DOM_ELEMENT && !strcmp(n->parent->tag, "details") && !dom_attr(n->parent, "open")) {
            struct dom_node *first_summary = 0;
            for (struct dom_node *k = n->parent->first; k && !first_summary; k = k->next) if (k->type == DOM_ELEMENT && !strcmp(k->tag, "summary")) first_summary = k;
            if (n != first_summary) { st->display = D_NONE; why = CSS_HID_DETAILS; }
        }
        /* (Ed10 V9) A <video> shows its poster; one without, behind other things, would only cover them. */
        if (!strcmp(n->tag, "video") && (!dom_attr(n, "poster") || !*dom_attr(n, "poster")) && (st->pos == POS_ABSOLUTE || st->pos == POS_FIXED)) { st->display = D_NONE; why = CSS_HID_DISPLAY; }
        if (st->collapsed) { st->display = D_NONE; why = CSS_HID_FOLDED; }   /* (Ed9 V3.3) max-height: 0: folded away */
        /* (Ed9 V3.3) The page itself always scrolls: sites fix <body> in place while
           a cookie banner or menu is open, which here would freeze the page. */
        /* (Ed10 V9) They also keep it as wide as it was, in pixels, until the pop-up closes: here it would stay that
           wide when the window is made bigger. */
        if (sa && (!strcmp(n->tag, "body") || !strcmp(n->tag, "html")) && st->width.unit == 'p' && (st->pos == POS_FIXED || strstr(sa, "overflow"))) st->width.unit = 0;
        if (!strcmp(n->tag, "body") || !strcmp(n->tag, "html")) { st->pos = POS_STATIC; st->fixed = 0; st->cut = st->zset = 0; st->tx.unit = st->ty.unit = 0; }   /* (never a container either: see layout.c, placing_initial) */
        if (st->fixed && ((st->width.unit == 'p' && st->width.v <= 2) || (st->max_width.unit == 'p' && st->max_width.v <= 2) || (st->height.unit == 'p' && st->height.v <= 2 && st->bfc == 1))) { st->display = D_NONE; why = CSS_HID_TINY; }   /* (Ed10 V9: no height, but nothing cut off: a label over a picture's corner) */
        /* What a list item's marker looks like is passed down from its list. */
        if (!strcmp(n->tag, "ul") && st->list == LS_DECIMAL) st->list = LS_DISC;
        if (st->display == D_INLINE && st->floating && strcmp(n->tag, "img")) st->display = D_BLOCK;
        /* (Ed10 V9) box-sizing: border-box: a size given in px includes the padding and border. They're
           taken off here, so layout adds them back. (An <input>'s size is already its whole box.) */
        settle(st, n, parent);
        placeholder(s, n, st, vw, vh);
        generate(s, n, st, vw, vh);                                  /* (Ed10 V9) */
        (void)px_of;
        /* (Ed10 V1) The report counts the outermost of each hidden part of
           the page (not <head>, scripts and the like, which are never shown). */
        n->hid = (unsigned char)(why + 1); n->hid_by = hid_by ? hid_by->text : 0; n->hid_inline = (unsigned char)hid_inline;   /* (for the report) */
        if (part == 2 && !n->cq_in) keep_same(&before, st);
        if (part) n->cq_new = memcmp(&before, st, sizeof before) != 0;
        /* (what anything further down asks of it, not just its children) */
        if (part && n->cq_new && (moves(&before) != moves(st) || (before.opacity0 || before.fade0) != (st->opacity0 || st->fade0) || before.container != st->container || memcmp(before.cont_name, st->cont_name, sizeof st->cont_name))) n->cq_in = 2;
    }
    report_sheet = 0;
    computing = 0;
    anc_on = 0;
    if (!part) (s ? s : defaults)->kept = 0;                 /* (from here on: what the parts add) */
    if (s) {
        unsigned long long all = cycles() - tstart, known = 0;
        if (!part) { memset(s->rep.t, 0, sizeof s->rep.t); s->rep.tried = s->rep.matched = 0; }   /* (a part's are added to the whole's) */
        for (int i = 0; i < CSS_T_REST; i++) { s->rep.t[i] += T[i]; known += T[i]; }
        s->rep.t[CSS_T_REST] += all > known ? all - known : 0;
        s->rep.tried += tried; s->rep.matched += matched;
    }
}

void css_explain(struct css_sheet *s, struct dom_node *n, int pe, const char *props, char *out, int max) {
    int len = 0, nf = 0, was = n->cq_dep;
    static int found[512];
    if (max > 0) out[0] = 0;
    if (!s || max < 200) return;
    anc_on = 0; npe = 0;
    match_rules(s, n, found, &nf, 512);
    n->cq_dep = (unsigned char)was;
    if (pe) { nf = 0; for (int i = 0; i < npe; i++) if (pe_hits[i].sheet && pe_hits[i].r->pe == pe) found[nf++] = (int)(pe_hits[i].r - s->rules); }
    for (int i = 1; i < nf; i++) {                                    /* in the order they count */
        int k = found[i], j = i;
        while (j > 0) { struct hit a = { &s->rules[k], 1 }, b = { &s->rules[found[j - 1]], 1 }; if (!hit_before(&a, &b)) break; found[j] = found[j - 1]; j--; }
        found[j] = k;
    }
    const struct dom_node *styled = pe && n->gen[pe - 1] ? n->gen[pe - 1] : n;
    #define FITS if (len > max - 1) len = max - 1
    for (int i = 0; i < nf && len < max - 420; i++) {
        const struct rule *r = &s->rules[found[i]];
        int open = 0, from = len;
        for (int k = 0; k < r->ndecls && len < max - 420; k++) {
            char want[60];
            snprintf(want, sizeof want, " %.50s ", r->decls[k].prop);
            if (!strstr(props, want)) continue;
            if (!open) { len += snprintf(out + len, (size_t)(max - len), "%s%.150s {", len ? " " : "", r->text ? r->text : "?"); open = 1; FITS; }
            len += snprintf(out + len, (size_t)(max - len), " %.30s: %.90s%s", r->decls[k].prop, r->decls[k].value, r->decls[k].important ? " !important" : "");
            FITS;
            if (strstr(r->decls[k].value, "var(") && styled->style) {      /* (what it comes to here) */
                char to[100];
                var_missing = 0;
                substitute(r->decls[k].value, styled->style->vars, to, sizeof to, 0);
                len += snprintf(out + len, (size_t)(max - len), var_missing ? " [a var() in it isn't set]" : " [= %.90s]", to);
                FITS;
            }
            len += snprintf(out + len, (size_t)(max - len), ";");
            FITS;
        }
        if (open) { len += snprintf(out + len, (size_t)(max - len), " }"); FITS; }
        if (open && from) {                                           /* (CNN sends the same rules a dozen times over: each once) */
            int l = len - from;                                       /* (this one, with the space before it) */
            for (int k = 0; k + l <= from; k++) {
                if ((k && out[k] != ' ') || memcmp(out + k + (k != 0), out + from + 1, (size_t)l - 1) || (k + (k != 0) + l - 1 != from && out[k + (k != 0) + l - 1] != ' ')) continue;
                if (k && out[k - 1] != '}') continue;                 /* (inside another) */
                memmove(out + k, out + k + l, (size_t)(len - k - l) + 1);   /* the earlier one goes: the later one counts */
                len -= l;
                break;
            }
        }
    }
    const char *own = pe ? 0 : dom_attr(n, "style");
    #undef FITS
    if (own && *own && len < max - 160) snprintf(out + len, (size_t)(max - len), "%sstyle=\"%.*s\"", len ? " " : "", max - len - 20 < 400 ? max - len - 20 : 400, own);
}

void css_compute(struct dom_node *doc, struct css_sheet *s, int vw, int vh) { compute(doc, s, vw, vh, 0); }
void css_compute_moved(struct dom_node *doc, struct css_sheet *s, int vw, int vh) { compute(doc, s, vw, vh, 1); }
void css_report_hidden(struct dom_node *doc, struct css_sheet *s) { if (s) report_hidden(doc, s); }

/* ---------- (Ed10 V9) What scripts change ----------
   Working out a big page's styles takes a second or more, and a script that measures (a menu that hides
   entries until the rest fit) changes one element at a time and asks after each. So each change marks only
   the elements it can reach: redo 1 = it (its children follow if its style comes out different), 2 = it and
   all that's in it. What can't be told that way asks for everything (touched_all). */
void css_touch_all(void) { touched_all = 1; }
int css_touched_all(const struct dom_node *doc, const struct css_sheet *s, int vw, int vh) {
    return touched_all || !s || vars_sheet != s || last_doc != doc || last_vw != vw || last_vh != vh || !s->reach || s->reach->lost || s->kept > (6L << 20);
}
void css_compute_touched(struct dom_node *doc, struct css_sheet *s, int vw, int vh) { compute(doc, s, vw, vh, css_touched_all(doc, s, vw, vh) ? 0 : 2); }

static const struct reach *reach_of(int i) { return i ? (defaults ? defaults->reach : 0) : vars_sheet ? vars_sheet->reach : 0; }
#define REACH(f) ((reach_of(0) ? reach_of(0)->f : 1) || (reach_of(1) && reach_of(1)->f))
#define REACHED(f, h) ((reach_of(0) ? SAID(reach_of(0), f, h) : 1) || (reach_of(1) && SAID(reach_of(1), f, h)))
/* n's names, one after another: its tag, id, classes and attributes. ask(h, about) = 1 stops it. */
static int each_name(const struct dom_node *n, int (*ask)(unsigned, void *), void *about) {
    if (ask(hash32(n->tag, 't'), about)) return 1;
    const char *id = dom_attr(n, "id"), *c = dom_attr(n, "class");
    if (id && *id && ask(hash32(id, '#'), about)) return 1;
    while (c && *c) {
        while (sp(*c)) c++;
        const char *w = c;
        while (*c && !sp(*c)) c++;
        if (c > w && ask(hash32n(w, c - w, '.'), about)) return 1;
    }
    for (int i = 0; i < n->nattrs; i++) if (ask(hash32(n->attrs[i].name, '['), about)) return 1;
    return 0;
}
static int is_name(unsigned h, void *about) { return h == *(unsigned *)about; }
static int is_brokey(unsigned h, void *about) { (void)about; return REACHED(brokey, h); }
static int is_nthkey(unsigned h, void *about) { int how = *(int *)about; return ((how & 4) && REACHED(nthkey, h)) || ((how & 8) && REACHED(endkey, h)); }
static int is_placekey(unsigned h, void *about) { int d = *(int *)about; return REACHED(placekey[d], h); }
static int is_placeup(unsigned h, void *about) { int d = *(int *)about; return REACHED(placeup[d], h); }
/* Is some rule about k's place among its brothers? As bits: 1 about k itself, 2 what's in it, 4 its brothers after it. */
static int place_matters(const struct dom_node *k) {
    int how = 0;
    for (int d = 0; d < 3; d++) {
        int is = REACH(place_any[d]) || each_name(k, is_placekey, &d);
        for (const struct dom_node *p = k->parent; !is && p && p->type == DOM_ELEMENT; p = p->parent) is = each_name(p, is_placeup, &d);
        if (is) how |= 1 << d; else if (!d) break;             /* (what's not even in the first is in none) */
    }
    return how;
}
static void redo_after(struct dom_node *n) {
    if (REACH(last_of)) for (struct dom_node *k = n->prev; k; k = k->prev) if (k->type == DOM_ELEMENT) k->redo |= 2;   /* (":nth-last-child(1 of .x)" counts what comes after) */
    for (n = n->next; n; n = n->next) if (n->type == DOM_ELEMENT) n->redo |= 2;
}
static int has_token(const char *list, const char *w, long l) {
    while (list && *list) {
        while (sp(*list)) list++;
        const char *a = list;
        while (*list && !sp(*list)) list++;
        if (list - a == l && l && !memcmp(a, w, (size_t)l)) return 1;
    }
    return 0;
}
/* Something a :has() looks for came or went at n: the elements above it (or beside those) that ask. */
static void touch_asker(struct dom_node *a, const struct dep *d) {
    if (a->type != DOM_ELEMENT || (d->outer && !each_name(a, is_name, (void *)&d->outer))) return;
    a->redo |= 2;
    if (d->bro) redo_after(a);
}
static void touch_has(struct dom_node *n, unsigned h, int key) {
    for (int i = 0; i < 2; i++) {
        const struct reach *r = reach_of(i);
        for (int k = 0; r && k < r->ndeps; k++) {
            const struct dep *d = &r->deps[k];
            if (d->key != key || d->name != h) continue;
            for (struct dom_node *a = n; a; a = a->parent) {
                touch_asker(a, d);
                if (d->side) for (struct dom_node *b = a->prev; b; b = b->prev) touch_asker(b, d);
                if (d->side == 2) for (struct dom_node *b = a->next; b; b = b->next) touch_asker(b, d);     /* (a place it asks about may be further on) */
            }
        }
    }
}
/* One name of n's came or went. */
static void touch_name(struct dom_node *n, unsigned h) {
    if (!REACHED(any, h)) return;
    n->redo |= 2;
    if (REACHED(has, h)) touch_has(n, h, 0);
    if (REACHED(bro, h)) redo_after(n);
}
struct coming { struct dom_node *n; };
static int has_key(unsigned h, void *about) { if (REACHED(haskey, h)) touch_has(((struct coming *)about)->n, h, 1); return 0; }
static void touch_has_all(struct dom_node *n) {                         /* n itself comes or goes */
    struct coming c = { n };
    each_name(n, has_key, &c);
}
void css_touch_attr(struct dom_node *n, const char *name, const char *old, const char *now) {
    if (touched_all || n->type != DOM_ELEMENT) return;
    if (old && now && !strcmp(old, now)) return;
    n->redo |= 1;
    /* (the name's own selectors, [class*="icon"] and the like: only if one answers differently now. What was typed isn't the attribute.) */
    const char *own = dom_attr(n, name);
    for (int i = 0, told = 0; i < 2 && !told; i++) {
        const struct reach *r = reach_of(i);
        for (int k = 0; r && k < r->nats && !told; k++) if (r->ats[k]->name[0] == name[0] && !strcmp(r->ats[k]->name, name) && attr_is(own, r->ats[k]) != attr_is(now, r->ats[k])) told = 1;
        if (told) touch_name(n, hash32(name, '['));
    }
    if (!strcmp(name, "class")) {
        for (int side = 0; side < 2 && !touched_all; side++)
            for (const char *c = side ? now : old, *other = side ? old : now; c && *c; ) {
                while (sp(*c)) c++;
                const char *w = c;
                while (*c && !sp(*c)) c++;
                if (c > w && !has_token(other, w, c - w)) touch_name(n, hash32n(w, c - w, '.'));
            }
        return;
    }
    if (!strcmp(name, "id")) { if (old && *old) touch_name(n, hash32(old, '#')); if (now && *now) touch_name(n, hash32(now, '#')); return; }
    static const char *const state[] = { "type", "disabled", "checked", "selected", "value", "required", "readonly", "contenteditable", "placeholder", "open", "href", "-popover-open", "lang", 0 };
    for (int i = 0; state[i]; i++) if (!strcmp(name, state[i])) {
        n->redo |= 2;
        if (REACH(has_state)) touch_has(n, STATE_NAME, 0);
        if (REACH(bro_state)) redo_after(n);
        return;
    }
}
/* n is no longer empty, or is now. */
void css_touch_empty(struct dom_node *n) {
    if (touched_all || n->type != DOM_ELEMENT) return;
    n->redo |= 1;                                           /* (see settle: an empty box with opacity: 0) */
    if (!REACH(empty)) return;
    n->redo |= 2;
    if (REACH(has_any)) touch_has(n, 0, 1);
    if (REACH(bro_empty)) redo_after(n);
}
/* All in n is about to go, or has just come: only :has() can tell from further up. */
void css_touch_inside(struct dom_node *n) {
    if (touched_all) return;
    if (n->first && REACH(has_any)) touch_has(n->first, 0, 1);
    for (struct dom_node *k = dom_next(n, n); k; k = dom_next(k, n)) if (k->type == DOM_ELEMENT) touch_has_all(k);
}
/* k's place among its brothers changed (it's the first now, or not...). */
static void touch_place(struct dom_node *k) {
    int how = place_matters(k);
    if (!how) return;
    k->redo |= (unsigned char)(how & 3);
    if ((how & 4) && REACH(bro_place) && (REACH(bro_any) || each_name(k, is_brokey, 0))) redo_after(k);
}
static void touch_places(struct dom_node *up, int how) {               /* how: 4 counted from the start, 8 from the end */
    int all = ((how & 4) && REACH(nth_any)) || ((how & 8) && REACH(end_any));
    for (struct dom_node *k = up->first; k; k = k->next) if (k->type == DOM_ELEMENT && (all || each_name(k, is_nthkey, &how))) touch_place(k);
}
/* c, a child of its parent, has just come (come 1) or is about to go. */
void css_touch_child(struct dom_node *c, int come) {
    struct dom_node *up = c->parent;
    if (touched_all || !up) return;
    int alone = 1;
    for (struct dom_node *k = up->first; k && alone; k = k->next) if (k != c && (k->type == DOM_ELEMENT || (k->type == DOM_TEXT && k->text && k->text[0]))) alone = 0;
    if (up->type == DOM_ELEMENT && up->first == up->last) up->redo |= 1;
    if (alone && (c->type == DOM_ELEMENT || (c->type == DOM_TEXT && c->text && c->text[0]))) css_touch_empty(up);
    if (c->type != DOM_ELEMENT) return;
    if (up->type != DOM_ELEMENT) { touched_all = 1; return; }
    if (come) c->redo |= 2;
    if (REACH(has_any)) touch_has(c, 0, 1);
    touch_has_all(c);
    css_touch_inside(c);
    if (!strcmp(up->tag, "details") || !strcmp(up->tag, "select")) up->redo |= 2;
    struct dom_node *before = prev_element(c), *after = next_element(c);
    int next = reach_of(0) ? reach_of(0)->next : 8;
    for (struct dom_node *k = after; k && next > 0; k = next_element(k), next--) k->redo |= 2;
    if (after && REACH(first) && !before) touch_place(after);
    if (before && REACH(last) && !after) touch_place(before);
    if (after && (REACH(bro_any) || REACH(chain) || each_name(c, is_brokey, 0))) redo_after(c);
    if (REACH(of_type)) {
        for (struct dom_node *k = c->next; k; k = k->next) if (k->type == DOM_ELEMENT && !strcmp(k->tag, c->tag)) { touch_place(k); break; }
        for (struct dom_node *k = c->prev; k; k = k->prev) if (k->type == DOM_ELEMENT && !strcmp(k->tag, c->tag)) { touch_place(k); break; }
    }
    if (after && REACH(nth)) up->redo |= 4;                 /* (put last, it changes nobody's place from the start) */
    if (before && REACH(end)) up->redo |= 8;                          /* (once for them all, when the styles are worked out: rows may be coming by the thousand) */
}

/* ---------- (Ed8 V8) Selectors for JavaScript: matches(), querySelector() ---------- */
static struct css_sheet *qsheet;

/* Parses a selector list into qsheet's rules (0 if any part can't be). */
static int query_parse(const char *sel) {
    if (!qsheet && !(qsheet = css_new())) return 0;
    for (struct block *b = qsheet->mem, *n; b; b = n) { n = b->next; free(b); }
    qsheet->mem = 0;
    qsheet->nrules = 0;
    const char *end = sel + strlen(sel);
    for (const char *p = sel; p < end; ) {
        const char *q = p;
        int depth = 0;
        while (q < end && (depth || *q != ',')) { if (*q == '(' || *q == '[') depth++; else if ((*q == ')' || *q == ']') && depth) depth--; q++; }
        struct rule r;
        memset(&r, 0, sizeof r);
        if (!parse_selector(qsheet, p, q, &r, 0, 0)) return 0;
        if (qsheet->nrules == qsheet->rules_room) {
            int room = qsheet->rules_room ? qsheet->rules_room * 2 : 16;
            struct rule *m = realloc(qsheet->rules, (size_t)room * sizeof *m);
            if (!m) return 0;
            qsheet->rules = m; qsheet->rules_room = room;
        }
        qsheet->rules[qsheet->nrules++] = r;
        p = q < end ? q + 1 : q;
    }
    return qsheet->nrules > 0;
}

static int query_one(struct dom_node *n) {
    if (n->type != DOM_ELEMENT) return 0;
    for (int i = 0; i < qsheet->nrules; i++) {
        if (qsheet->rules[i].pe) continue;                           /* (Ed10 V9: ::before isn't an element) */
        match_budget = 200000;
        if (match_from(n, &qsheet->rules[i], qsheet->rules[i].nparts - 1)) return 1;
    }
    return 0;
}

int css_matches(struct dom_node *n, const char *sel) { return query_parse(sel) ? query_one(n) : -1; }

int css_query(struct dom_node *root, const char *sel, struct dom_node **out, int max) {
    if (!query_parse(sel)) return -1;
    int n = 0;
    for (struct dom_node *k = dom_next(root, root); k && n < max; k = dom_next(k, root))
        if (query_one(k)) out[n++] = k;
    return n;
}
