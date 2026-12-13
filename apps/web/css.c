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
};
/* (Ed10 V3) Pseudo-classes beyond the simple ones. :is(), :where(),
   :not() and :has() hold a list of selectors (for :has(), each starts with
   an "anchor" part: the element being asked about). :nth-child() and its
   family count from the start or the end, among all brothers, those of
   the same tag, or those matching a list ("of S"). */
enum { PS_IS, PS_NOT, PS_HAS, PS_NTH, PS_EMPTY, PS_CHECKED, PS_DISABLED, PS_ENABLED, PS_LANG, PS_NEVER,
       PS_REQUIRED, PS_OPTIONAL, PS_READ_ONLY, PS_READ_WRITE, PS_PLACEHOLDER };
struct rule;
struct pseudo {
    unsigned char kind, from_end, of_type;
    int a, b;                                              /* :nth-...(an+b) */
    struct rule *list; short nlist;                        /* :is() and friends, "of S" */
    const char *arg;                                       /* :lang() */
};
struct decl { const char *prop, *value; unsigned char important, noted, unknown, pid; };   /* unknown: (Ed10 V2) a property not understood: skipped */
struct rule { struct compound *parts; short nparts; int spec, order; struct decl *decls; short ndecls;
              unsigned char layer;                         /* (Ed10 V3) its @layer (255: none) */
              unsigned stamp;                              /* (Ed10 V3) last element it was tried on (it may be in several buckets) */
              const char *text;                            /* (Ed10 V3) its selector as written (for the report) */
              unsigned anc[4]; unsigned char nanc; };     /* (Ed10 V2) what must be among the element's ancestors */

#define BUCKETS 2048
struct bucket { int *rules; int n, room; };
struct css_sheet {
    struct block *mem;
    struct rule *rules; int nrules, rules_room;
    const char *layers[255]; int nlayers;                  /* (Ed10 V3) @layer names, in order */
    struct bucket ids[BUCKETS], classes[BUCKETS], tags[BUCKETS], any;
    struct bucket attrs[BUCKETS];                          /* (Ed10 V3) rules ending in [attr] only, by its name */
    int order;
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

static void *arena(struct css_sheet *s, long n) {
    n = (n + 7) & ~7L;
    if (!s->mem || s->mem->used + n > s->mem->size) {
        long room = 65536 - (long)sizeof(struct block);  /* (Ed10 V5: header and all in 64 KB; 64 KB + header took a 128 KB block) */
        long size = n > room ? n : room;
        struct block *b = malloc(sizeof *b + size);
        if (!b) return 0;
        b->next = s->mem; b->used = 0; b->size = size;
        s->mem = b;
    }
    void *p = s->mem->data + s->mem->used;
    s->mem->used += n;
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

void css_free(struct css_sheet *s) {
    if (!s) return;
    for (struct block *b = s->mem, *n; b; b = n) { n = b->next; free(b); }
    free(s->rules);
    for (int i = 0; i < BUCKETS; i++) { free(s->ids[i].rules); free(s->classes[i].rules); free(s->tags[i].rules); free(s->attrs[i].rules); }   /* (Ed10 V5: attrs were left) */
    free(s->any.rules);
    free(s);
}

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
static unsigned hash(const char *k) { unsigned h = 5381; while (*k) h = h * 33 + (unsigned char)lc(*k++); return h % BUCKETS; }
static void file(struct bucket *b, int rule) {
    if (b->n == b->room) {
        int room = b->room ? b->room * 2 : 8;
        int *m = realloc(b->rules, (size_t)room * sizeof *m);
        if (!m) return;
        b->rules = m; b->room = room;
    }
    b->rules[b->n++] = rule;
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
                if (*nps >= 7) DROP("selector: too many pseudo-classes", "", 0);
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
        else if (IS("defined")) return 1;                       /* (every element is) */
        /* States nothing is in when a page is first shown (the pointer isn't
           over it, nothing has the focus...): they never match, so
           :not(:hover) does. */
        else if (IS("hover") || IS("active") || IS("focus") || IS("focus-visible") || IS("focus-within") || IS("visited")
                 || IS("target") || IS("target-within") || IS("fullscreen") || IS("modal") || IS("popover-open") || IS("open")
                 || IS("playing") || IS("paused") || IS("autofill") || IS("-webkit-autofill") || IS("indeterminate")
                 || IS("user-invalid") || IS("user-valid") || IS("picture-in-picture") || IS("closed")) p.kind = PS_NEVER;
        else DROP(":", nm, l);
    }
    if (*nps >= 8) DROP("selector: too many pseudo-classes", "", 0);
    ps[(*nps)++] = p;
    return 1;
#undef IS
}

/* depth: how deep in :is() and friends; relative: (for :has()) the
   selector starts at the anchor, maybe with a combinator first ("> img"). */
static int parse_selector(struct css_sheet *s, const char *a, const char *end, struct rule *r, int depth, int relative) {
    struct compound parts[16];
    struct pseudo pss[8];                                      /* (the compound being read's; copied when it ends) */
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
        const char *cls[8];
        struct attrsel at[4];
        int nps = 0;
        int any = 0;
        while (a < end && !sp(*a) && *a != '>' && *a != '+' && *a != '~') {
            any = 1;
            if (*a == '*') { a++; continue; }
            if (*a == '#') { a++; c->id = read_ident(s, &a, end); ids++; continue; }
            if (*a == '.') { a++; if (c->ncls == 8) DROP("selector: too many classes", "", 0); cls[c->ncls++] = read_ident(s, &a, end); classes++; continue; }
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
                if (a < end && *a == ':') { const char *pe = a + 1; while (pe < end && ident_char(*pe)) pe++; DROP("::", a + 1, pe - a - 1); }   /* ::before and friends make no boxes here */
                const char *nm = a;
                while (a < end && ident_char(*a)) a++;
                long l = a - nm;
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
        if (c->ncls) { c->cls = arena(s, c->ncls * (long)sizeof *c->cls); if (!c->cls) return 0; memcpy(c->cls, cls, c->ncls * sizeof *cls); }
        if (c->nattrs) { c->attrs = arena(s, c->nattrs * (long)sizeof *c->attrs); if (!c->attrs) return 0; memcpy(c->attrs, at, c->nattrs * sizeof *at); }
        if (nps) { c->ps = arena(s, nps * (long)sizeof *c->ps); if (!c->ps) return 0; memcpy(c->ps, pss, (size_t)nps * sizeof *c->ps); c->nps = (short)nps; }
        n++;
        while (a < end && sp(*a)) a++;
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
static int parse_decls(struct css_sheet *s, const char *a, const char *end, struct decl **out) {
    struct decl tmp[128];
    int n = 0;
    while (a < end && n < 128) {
        while (a < end && (sp(*a) || *a == ';')) a++;
        const char *p = a;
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
            else if (*a == '"' || *a == '\'') { char q = *a++; while (a < end && *a != q) a++; }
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
            if (pl > 63) pl = 63;
            for (long i = 0; i < pl; i++) name[i] = p[0] == '-' && p[1] == '-' ? p[i] : lc(p[i]);   /* (--names keep their case) */
            name[pl] = 0;
            tmp[n].prop = keep(s, name, pl);
            tmp[n].value = keep(s, v, ve - v);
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
        else if (*a == '"' || *a == '\'') { char q = *a++; while (a < end && *a != q) a++; }
    }
    return end;
}

/* Which bucket(s) a rule goes in, from the part that must match the
   element itself: its id, a class, its tag, an attribute's name, or
   (Ed10 V3) for ":is(.a, .b)" each alternative's (all must have one). */
static int compound_key(const struct compound *c) { return c->id || c->ncls || c->tag || c->nattrs; }
static void file_key(struct css_sheet *s, const struct compound *c, int i) {
    if (c->id) file(&s->ids[hash(c->id)], i);
    else if (c->ncls) file(&s->classes[hash(c->cls[0])], i);
    else if (c->tag) file(&s->tags[hash(c->tag)], i);
    else file(&s->attrs[hash(c->attrs[0].name)], i);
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
    file(&s->any, i);
}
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
    file_rule(s, &r->parts[r->nparts - 1], i, 0);
}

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
            while (a < end && *a != '{' && *a != ';') a++;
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
            if (istarts(at, "@media")) { if (media_ok(at + 6, a, vw)) parse_sheet(s, body, after - 1, vw, depth + 1); }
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
            else if (istarts(at, "@document")) parse_sheet(s, body, after - 1, vw, depth + 1);
            else { const char *e = at + 1; while (e < a && ident_char(*e)) e++; note(s, "skipped @", at + 1, e - at - 1); }   /* (Ed10 V1) */
            a = after;                                              /* @font-face, @keyframes...: skipped */
            continue;
        }
        const char *sel = a;
        while (a < end && *a != '{') {
            if (a + 1 < end && a[0] == '/' && a[1] == '*') { a += 2; while (a + 1 < end && !(a[0] == '*' && a[1] == '/')) a++; a++; }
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
                r.decls = decls; r.ndecls = (short)nd; r.order = order; r.layer = (unsigned char)layer;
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

void css_add(struct css_sheet *s, const char *text, long len, int viewport_w) {
    if (!s) return;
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
static int attr_match(const struct dom_node *n, const struct attrsel *a) {
    const char *v = dom_attr(n, a->name);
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
static int pseudo_match(struct dom_node *n, const struct pseudo *p) {
    switch (p->kind) {
    case PS_IS:  return list_match(n, p->list, p->nlist);
    case PS_NOT: return !list_match(n, p->list, p->nlist);
    case PS_HAS: {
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
    }
    return 0;
}

static int compound_match(const struct dom_node *n, const struct compound *c) {
    if (n->type != DOM_ELEMENT) return 0;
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
int css_parse_color(const char *v, unsigned *out) {
    while (sp(*v)) v++;
    if (*v == '#') {
        const char *h = v + 1;
        int n = 0;
        while (hexv(h[n]) >= 0) n++;
        if (n == 3 || n == 4) {
            if (n == 4 && hexv(h[3]) == 0) return 2;
            *out = (unsigned)(hexv(h[0]) * 17 << 16 | hexv(h[1]) * 17 << 8 | hexv(h[2]) * 17);
            return 1;
        }
        if (n == 6 || n == 8) {
            if (n == 8 && hexv(h[6]) == 0 && hexv(h[7]) == 0) return 2;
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
        if (*s && *s != ')') { const char *b = s; double a = num(&s); if (s != b) { if (*s == '%') a /= 100; if (a <= 0.05) return 2; } }
        *out = hsl(h, sat, l);
        return 1;
    }
    if (istarts(v, "transparent")) return 2;
    char w[24];
    int n = 0;
    while (v[n] && !sp(v[n]) && v[n] != ';' && n < 23) { w[n] = lc(v[n]); n++; }
    w[n] = 0;
    if (w[0] < 'a' || w[0] > 'z') return 0;                          /* (Ed10 V2) "1px", "0": not a name, so no need to look */
    for (unsigned i = 0; i < sizeof named / sizeof named[0]; i++) if (named[i].name[0] == w[0] && !strcmp(w, named[i].name)) { *out = named[i].rgb; return 1; }
    return 0;
}

struct ctx { int vw, vh, em, root_em, parent_w; };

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
static int parse_len(const char *v, const struct ctx *c, struct css_len *out) {
    while (sp(*v)) v++;
    out->add = 0;
    if (istarts(v, "calc(") || istarts(v, "-webkit-calc(") || istarts(v, "min(") || istarts(v, "max(") || istarts(v, "clamp(")) {
        const char *s = v;
        struct cval r = calc_factor(&s, c, 0);
        if (!r.ok || (r.number && r.px != 0)) return 0;
        double px = r.px < -20000 ? -20000 : r.px > 20000 ? 20000 : r.px;
        if (r.pct != 0) {
            out->unit = '%';
            out->v = (short)(r.pct > 1000 ? 1000 : r.pct < -1000 ? -1000 : r.pct);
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
    if (*s == '%') { out->v = (short)(n > 1000 ? 1000 : n < -1000 ? -1000 : n); out->unit = '%'; return 1; }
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
    if (l->unit == '%') return (short)(c->parent_w * l->v / 100);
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
            char tmp[512];
            if (val) substitute(val, vars, tmp, sizeof tmp, depth + 1);
            else if (fb) {
                char f[512];
                long fl = e - fb;
                if (fl > 511) fl = 511;
                memcpy(f, fb, (size_t)fl); f[fl] = 0;
                substitute(f, vars, tmp, sizeof tmp, depth + 1);
            } else tmp[0] = 0;
            for (char *t = tmp; *t && n < max - 1; t++) out[n++] = *t;
            v = *e ? e + 1 : e;
            continue;
        }
        out[n++] = *v++;
    }
    out[n] = 0;
}

/* ---------- Applying declarations ---------- */
static const char *word(const char *v, char *w, int max) {           /* the next space-separated word */
    while (sp(*v)) v++;
    int n = 0, depth = 0;
    while (*v && (depth || !sp(*v)) && n < max - 1) { if (*v == '(') depth++; else if (*v == ')') depth--; w[n++] = *v++; }
    w[n] = 0;
    return v;
}

static void box4(const char *v, const struct ctx *c, short out[4], unsigned char *autos) {
    char w[4][64];
    int n = 0;
    while (n < 4) { v = word(v, w[n], 64); if (!w[n][0]) break; n++; }
    if (!n) return;
    int idx[4][4] = { { 0, 0, 0, 0 }, { 0, 1, 0, 1 }, { 0, 1, 2, 1 }, { 0, 1, 2, 3 } };
    for (int i = 0; i < 4; i++) {
        const char *x = w[idx[n - 1][i]];
        struct css_len l;
        if (autos && istarts(x, "auto")) { if (i == 1) *autos |= 2; if (i == 3) *autos |= 1; out[i] = 0; continue; }
        if (parse_len(x, c, &l)) out[i] = px_of(&l, c);
    }
}

static void border_side(struct css_style *st, int i, const char *v, const struct ctx *c) {
    char w[64];
    unsigned col = st->color;
    int width = -1, style_none = 0, clear = (st->border_clear >> i) & 1, r;
    while (*v) {
        v = word(v, w, 64);
        if (!w[0]) break;
        struct css_len l;
        unsigned cc;
        if (istarts(w, "none") || istarts(w, "hidden")) style_none = 1;
        else if (istarts(w, "thin")) width = 1;
        else if (istarts(w, "medium")) width = 3;
        else if (istarts(w, "thick")) width = 5;
        else if (parse_len(w, c, &l) && l.unit == 'p') width = l.v;
        else if ((r = css_parse_color(w, &cc)) == 1) { col = cc; clear = 0; }
        else if (r == 2) clear = 1;                            /* (Ed10 V6) transparent */
        else if (istarts(w, "solid") || istarts(w, "dashed") || istarts(w, "dotted") || istarts(w, "double")) { if (width < 0) width = 3; }
    }
    if (style_none) { st->border[i] = 0; return; }
    if (width >= 0) st->border[i] = (unsigned char)(width > 8 ? 8 : width);
    st->border_color[i] = col;
    st->border_clear = (unsigned char)((st->border_clear & ~(1 << i)) | clear << i);
}

/* ---------- Grids ---------- */
/* One track size: "200px", "25%", "1fr", "auto", "minmax(a, b)" (as b; b = auto: 1fr). */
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
        if (out->unit == 'a') { out->unit = 'f'; out->v = 100; }
        return 1;
    }
    if (istarts(w, "auto") || istarts(w, "min-content") || istarts(w, "max-content") || istarts(w, "fit-content")) { out->unit = 'a'; out->v = 0; return 1; }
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
    st->grid_n = 0; st->grid_min = 0; st->grid_fit = 0;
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
                struct css_len one;
                const char *mm = t;
                if (istarts(t, "minmax(")) mm = t + 7;                    /* the minimum is the column's width */
                if (parse_len(mm, c, &one) && one.unit == 'p' && one.v > 0) {
                    st->grid_min = one.v; st->grid_n = 0; st->grid_fit = istarts(a, "auto-fit");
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
        struct css_len t;
        if (grid_track(w, c, &t)) grid_add(st, &t);
    }
}

/* grid-column: "span 2", "1 / 3", "1 / -1" (the whole row), "span 2 / auto". */
static void grid_column(struct css_style *st, const char *v) {
    while (sp(*v)) v++;
    st->grid_span = 0;
    if (istarts(v, "auto")) {                                         /* (Ed10 V4) "auto / span 12" */
        const char *q = v + 4;
        while (sp(*q)) q++;
        if (*q != '/') return;
        q++;
        while (sp(*q)) q++;
        if (istarts(q, "span")) { q += 4; int n = (int)num(&q); st->grid_span = (unsigned char)(n < 1 ? 1 : n > 254 ? 254 : n); }
        return;
    }
    if (istarts(v, "span")) { const char *q = v + 4; int n = (int)num(&q); st->grid_span = (unsigned char)(n < 1 ? 1 : n > 254 ? 254 : n); return; }
    const char *q = v;
    int a = (int)num(&q);
    if (q == v) return;
    while (sp(*q)) q++;
    if (*q != '/') return;
    q++;
    while (sp(*q)) q++;
    if (istarts(q, "span")) { q += 4; int n = (int)num(&q); st->grid_span = (unsigned char)(n < 1 ? 1 : n > 254 ? 254 : n); return; }
    const char *r = q;
    int b = (int)num(&r);
    if (r == q) return;
    if (b < 0 && a > 0) st->grid_span = 255;
    else if (b > a) st->grid_span = (unsigned char)(b - a > 254 ? 254 : b - a);
}

static void gap_len(const char *w, const struct ctx *c, short *out) {
    struct css_len l;
    if (istarts(w, "normal")) { *out = 0; return; }
    if (parse_len(w, c, &l) && l.unit == 'p') *out = l.v < 0 ? 0 : l.v;
}

static struct css_sheet *report_sheet;                   /* (Ed10 V1) the page's, while working out styles */
static struct decl *cur_decl;                            /* (and the declaration being applied) */
static int page_decls;                                   /* (1 while applying the page's own rules) */
static int applying_inline;                              /* (Ed10 V4) 1 while applying style="" */
/* (Ed10 V2) The properties apply() understands, by number, so a
   declaration's property is looked up once, not compared name by name
   every time (P_OTHER: anything else). */
enum { P_NONE, P_color, P_background_color, P_background, P_display, P_visibility, P_font_weight, P_font_style, P_font_size, P_font, P_text_decoration, P_text_decoration_line, P_text_align, P_white_space, P_list_style_type, P_list_style, P_margin, P_padding, P_border, P_border_top, P_border_right, P_border_bottom, P_border_left, P_border_width, P_border_color, P_border_style, P_width, P_max_width, P_min_width, P_height, P_flex_direction, P_float, P_clear, P_overflow, P_overflow_y, P_grid_template_columns, P_grid_column, P_gap, P_grid_gap, P_column_gap, P_grid_column_gap, P_row_gap, P_grid_row_gap, P_clip, P_clip_path, P_aspect_ratio, P_object_fit, P_position, P_top, P_right, P_bottom, P_left, P_inset, P_max_height, P_flex_grow, P_flex, P_opacity, P_animation, P_animation_name, P_transition, P_transition_property, P_transition_duration, P_margin_inline, P_margin_inline_start, P_margin_inline_end, P_margin_block, P_margin_block_start, P_margin_block_end, P_padding_inline, P_padding_inline_start, P_padding_inline_end, P_padding_block, P_padding_block_start, P_padding_block_end, P_inset_inline, P_inset_inline_start, P_inset_inline_end, P_inset_block, P_inset_block_start, P_inset_block_end, P_inline_size, P_block_size, P_min_inline_size, P_max_inline_size, P_min_block_size, P_max_block_size, P_grid_column_start, P_grid_column_end, P_flex_basis, P_flex_shrink, P_flex_wrap, P_flex_flow, P_order, P_justify_content, P_align_items, P_align_self, P_min_height, P_background_image, P_background_position, P_background_size, P_background_repeat, P_background_position_x, P_background_position_y, P_mask_image, P_webkit_mask_image, P_mask, P_webkit_mask, P_OTHER };
static const char *const prop_names[] = { "", "color", "background-color", "background", "display", "visibility", "font-weight", "font-style", "font-size", "font", "text-decoration", "text-decoration-line", "text-align", "white-space", "list-style-type", "list-style", "margin", "padding", "border", "border-top", "border-right", "border-bottom", "border-left", "border-width", "border-color", "border-style", "width", "max-width", "min-width", "height", "flex-direction", "float", "clear", "overflow", "overflow-y", "grid-template-columns", "grid-column", "gap", "grid-gap", "column-gap", "grid-column-gap", "row-gap", "grid-row-gap", "clip", "clip-path", "aspect-ratio", "object-fit", "position", "top", "right", "bottom", "left", "inset", "max-height", "flex-grow", "flex", "opacity", "animation", "animation-name", "transition", "transition-property", "transition-duration", "margin-inline", "margin-inline-start", "margin-inline-end", "margin-block", "margin-block-start", "margin-block-end", "padding-inline", "padding-inline-start", "padding-inline-end", "padding-block", "padding-block-start", "padding-block-end", "inset-inline", "inset-inline-start", "inset-inline-end", "inset-block", "inset-block-start", "inset-block-end", "inline-size", "block-size", "min-inline-size", "max-inline-size", "min-block-size", "max-block-size", "grid-column-start", "grid-column-end", "flex-basis", "flex-shrink", "flex-wrap", "flex-flow", "order", "justify-content", "align-items", "align-self", "min-height", "background-image", "background-position", "background-size", "background-repeat", "background-position-x", "background-position-y", "mask-image", "-webkit-mask-image", "mask", "-webkit-mask" };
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
    struct css_len got[2];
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
    struct css_len z = { 0, 0, 0 };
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
    struct css_len z = { 0, 0, 0 };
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
        struct css_len l; int ax;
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

static void apply(struct css_style *st, const char *prop, const char *raw, struct ctx *c) {
    if (prop[0] == '-' && prop[1] == '-') return;                    /* custom properties: handled earlier */
    char v[512];
    if (strstr(raw, "var(")) substitute(raw, st->vars, v, sizeof v, 0);
    else { size_t rl = strlen(raw); if (rl > sizeof v - 1) rl = sizeof v - 1; memcpy(v, raw, rl); v[rl] = 0; }
    const char *p = prop;
    /* (Ed10 V2) The property by number: worked out once for each declaration. */
    int pid = cur_decl ? (cur_decl->pid ? cur_decl->pid : (cur_decl->pid = (unsigned char)prop_id(p))) : prop_id(p);
    unsigned col;
    struct css_len l;
    /* (Ed10 V3) opacity, and whether it's animated */
    /* (Ed10 V4) opacity: 0 in an element's own style="" is where a script's
       fade-in starts (GitHub's front page: style="opacity:0", then faded in
       frame by frame). We don't run those, so it's taken as shown. */
    if (pid == P_opacity) { double o = numstr(v); if (strchr(v, '%')) o /= 100; st->opacity0 = !applying_inline && o <= 0.01 && (v[0] == '0' || v[0] == '.' || v[0] == '-'); }
    else if (pid == P_animation || pid == P_animation_name) st->animated = !istarts(v, "none") && !istarts(v, "initial") && !istarts(v, "unset");
    else if (pid == P_transition || pid == P_transition_property || pid == P_transition_duration) {
        if (!istarts(v, "none") && !istarts(v, "0s") && !istarts(v, "0ms") && !istarts(v, "initial") && !istarts(v, "all 0s") && strcmp(v, "0")) st->animated = 1;
    }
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
            if (r == 1) { st->background = col; st->has_background = 1; }
            else if (istarts(v, "none")) st->has_background = 0;
            return;
        }
        int r = 0;
        char w[64];
        const char *s = v;
        while (*s) { s = word(s, w, 64); if (!w[0]) break; if ((r = css_parse_color(w, &col)) != 0) break; }
        if (r == 1) { st->background = col; st->has_background = 1; }
        else if (r == 2) st->has_background = 0;
    }
    else if (pid == P_display) {
        st->grid = istarts(v, "grid") || istarts(v, "inline-grid");
        st->bfc = (unsigned char)((st->bfc & ~2) | (istarts(v, "flow-root") ? 2 : 0));
        if (istarts(v, "none")) st->display = D_NONE;
        else if (istarts(v, "inline-block") || istarts(v, "inline-flex") || istarts(v, "inline-table") || istarts(v, "inline-grid")) st->display = D_INLINE_BLOCK;
        else if (istarts(v, "inline")) st->display = D_INLINE;
        else if (istarts(v, "list-item")) st->display = D_LIST_ITEM;
        else if (istarts(v, "table-row-group") || istarts(v, "table-header-group") || istarts(v, "table-footer-group")) st->display = D_ROW_GROUP;
        else if (istarts(v, "table-row")) st->display = D_ROW;
        else if (istarts(v, "table-cell")) st->display = D_CELL;
        else if (istarts(v, "table")) st->display = D_TABLE;
        else if (istarts(v, "flex")) st->display = D_FLEX;
        else if (istarts(v, "block") || istarts(v, "grid") || istarts(v, "flow-root") || istarts(v, "contents")) st->display = D_BLOCK;
    }
    else if (pid == P_visibility) st->hidden = istarts(v, "hidden") || istarts(v, "collapse");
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
            if (l.unit == '%') st->size = (short)(c->em * l.v / 100);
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
    else if (pid == P_padding) box4(v, c, st->padding, 0);
    else if (!strncmp(p, "margin-", 7) || !strncmp(p, "padding-", 8)) {
        int pad = p[0] == 'p';
        const char *side = p + (pad ? 8 : 7);
        int i = !strcmp(side, "top") ? 0 : !strcmp(side, "right") ? 1 : !strcmp(side, "bottom") ? 2 : !strcmp(side, "left") ? 3 :
                !strcmp(side, "inline-start") ? 3 : !strcmp(side, "inline-end") ? 1 : !strcmp(side, "block-start") ? 0 : !strcmp(side, "block-end") ? 2 : -1;
        if (i < 0) {
            if (!strcmp(side, "inline") || !strcmp(side, "block")) {
                short two[4] = { 0, 0, 0, 0 };
                unsigned char au = 0;
                box4(v, c, two, pad ? 0 : &au);
                short *t = pad ? st->padding : st->margin;
                if (side[0] == 'i') { t[3] = two[0]; t[1] = two[1]; if (!pad) st->margin_auto = au ? 3 : 0; }
                else { t[0] = two[0]; t[2] = two[1]; }
            }
            return;
        }
        if (!pad && istarts(v, "auto")) { if (i == 1) st->margin_auto |= 2; if (i == 3) st->margin_auto |= 1; return; }
        if (parse_len(v, c, &l)) (pad ? st->padding : st->margin)[i] = px_of(&l, c);
    }
    else if (pid == P_border) { for (int i = 0; i < 4; i++) border_side(st, i, v, c); }
    else if (pid == P_border_top) border_side(st, 0, v, c);
    else if (pid == P_border_right) border_side(st, 1, v, c);
    else if (pid == P_border_bottom) border_side(st, 2, v, c);
    else if (pid == P_border_left) border_side(st, 3, v, c);
    else if (pid == P_border_width) { short w[4] = { -1, -1, -1, -1 }; box4(v, c, w, 0); for (int i = 0; i < 4; i++) if (w[i] >= 0) st->border[i] = (unsigned char)(w[i] > 8 ? 8 : w[i]); }
    else if (pid == P_border_color) {
        int r = css_parse_color(v, &col);
        if (r == 1) { for (int i = 0; i < 4; i++) st->border_color[i] = col; st->border_clear = 0; }
        else if (r == 2) st->border_clear = 15;                         /* (Ed10 V6) transparent */
    }
    else if (pid == P_border_style) { if (istarts(v, "none")) for (int i = 0; i < 4; i++) st->border[i] = 0; }
    else if (pid == P_width) { if (parse_len(v, c, &l)) st->width = l; }
    else if (pid == P_max_width) { if (parse_len(v, c, &l)) st->max_width = l; }
    else if (pid == P_min_width) { if (parse_len(v, c, &l)) st->min_width = l; }
    else if (pid == P_min_height) { if (parse_len(v, c, &l)) st->min_height = l; }   /* (Ed10 V6) */
    else if (pid == P_background_image) bg_image(st, v);
    else if (pid >= P_mask_image && pid <= P_webkit_mask) st->mask_url = strstr(v, "url(") ? css_url(v) : 0;   /* (Ed10 V6) */
    else if (pid == P_background_position) bg_position(st, v, c);
    else if (pid == P_background_position_x) { struct css_len q; int ax; if (bg_pos_word(v, c, &q, &ax)) st->bg_x = q; }
    else if (pid == P_background_position_y) { struct css_len q; int ax; if (bg_pos_word(v, c, &q, &ax)) st->bg_y = q; }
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
    else if (pid == P_overflow || pid == P_overflow_y) st->bfc = (unsigned char)((st->bfc & ~1) | (istarts(v, "visible") ? 0 : 1));
    else if (pid == P_grid_template_columns) grid_columns(st, v, c);
    else if (pid == P_grid_column) grid_column(st, v);
    /* (Ed10 V4) The two halves: only "span N" (and "-1": to the row's end) matter here. */
    else if (pid == P_grid_column_end) {
        const char *q = v;
        while (sp(*q)) q++;
        if (istarts(q, "span")) { q += 4; int n = (int)num(&q); st->grid_span = (unsigned char)(n < 1 ? 1 : n > 254 ? 254 : n); }
        else if (q[0] == '-' && q[1] == '1') st->grid_span = 255;
    }
    else if (pid == P_grid_column_start) { }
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
        if (istarts(v, "auto")) st->off[k].unit = 0;
        else if (parse_len(v, c, &l)) st->off[k] = l;
    }
    else if (pid == P_inset) {                  /* inset: 1 to 4 lengths, like margin */
        struct css_len q[4];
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
    else if (pid == P_max_height) { if (parse_len(v, c, &l)) st->collapsed = l.v == 0 && l.unit != 0; else st->collapsed = 0; }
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
            st->basis.unit = '%'; st->basis.v = 0; st->basis.add = 0;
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
    "math,canvas,audio,video,select option,[hidden]{display:none}"   /* (Ed9 V3.3: svg is drawn now) */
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
    "button{padding:1px 6px;border:1px solid #767676;background:#e9e9ed;color:#000;text-align:center}"   /* (Ed10 V6: drawn from CSS, so a page can restyle it) */
    "mark{background-color:yellow;color:black}"
    "summary{font-weight:bold}";

static struct css_sheet *defaults;

static void match_rules(struct css_sheet *s, struct dom_node *n, int *found, int *nfound, int max) {
    match_budget = 200000;
    struct bucket *lists[4 + 8 + 16];
    int nl = 0;
    const char *id = dom_attr(n, "id");
    if (id) lists[nl++] = &s->ids[hash(id)];
    const char *cls = dom_attr(n, "class");
    if (cls) {
        char w[64];
        for (const char *c = cls; *c && nl < 10; ) {
            while (sp(*c)) c++;
            int k = 0;
            while (*c && !sp(*c)) { if (k < 63) w[k++] = *c; c++; }
            w[k] = 0;
            if (k) {
                struct bucket *b = &s->classes[hash(w)];
                int dup = 0;
                for (int i = 0; i < nl; i++) if (lists[i] == b) dup = 1;
                if (!dup) lists[nl++] = b;
            }
        }
    }
    lists[nl++] = &s->tags[hash(n->tag)];
    lists[nl++] = &s->any;
    for (int k = 0; k < n->nattrs && nl < (int)(sizeof lists / sizeof lists[0]); k++) {   /* (Ed10 V3) by attribute name */
        struct bucket *b = &s->attrs[hash(n->attrs[k].name)];
        if (!b->n) continue;
        int dup = 0;
        for (int i = 0; i < nl; i++) if (lists[i] == b) dup = 1;
        if (!dup) lists[nl++] = b;
    }
    static unsigned stamp;
    if (++stamp == 0) { for (int i = 0; i < s->nrules; i++) s->rules[i].stamp = 0; stamp = 1; }
    for (int i = 0; i < nl; i++)
        for (int j = 0; j < lists[i]->n && *nfound < max; j++) {
            int ri = lists[i]->rules[j];
            struct rule *r = &s->rules[ri];
            if (r->stamp == stamp) continue;                         /* (Ed10 V3) in two buckets: tried once */
            r->stamp = stamp;
            if (anc_on && r->nanc) {                                 /* (Ed10 V2) can't match: skip */
                int ok = 1;
                for (int k = 0; k < r->nanc && ok; k++) ok = anc_has(r->anc[k]);
                if (!ok) continue;
            }
            tried++;
            if (match_from(n, r, r->nparts - 1)) found[(*nfound)++] = ri;
        }
}

struct hit { struct rule *r; int sheet; };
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
        st->transparent = parent->transparent;                       /* (Ed10 V3) */
    } else { st->color = 0x000000; st->size = 16; }
    st->display = D_INLINE;
    st->flex_row = 1;                                                 /* (flex-direction's default: row) */
    st->fshrink = 100;                                                /* (Ed10 V4) flex-shrink: 1 */
    st->align_items = FA_STRETCH;
    st->bg_repeat = 3;                                                /* (Ed10 V6) background-repeat: repeat */
    for (int i = 0; i < 4; i++) st->border_color[i] = st->color;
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

void css_compute(struct dom_node *doc, struct css_sheet *s, int vw, int vh) {
    if (!defaults) {
        defaults = css_new();
        css_add(defaults, browser_sheet, sizeof browser_sheet - 1, vw);
    }
    static int found[2][512];
    static struct hit hits[1024];
    report_sheet = s;
    vars_sheet = s ? s : defaults;
    unsigned long long T[6] = { 0 }, t0 = cycles(), t1, tstart = t0;
    tried = 0;
    long matched = 0;
    if (s) { s->rep.elements = 0; s->rep.hidden = 0; s->rep.nbig = 0; memset(s->rep.hid_why, 0, sizeof s->rep.hid_why); }
    /* (Ed10 V2) The ancestor filter follows the walk: the path from the top
       to the element being styled. */
    static struct dom_node **path;
    static int path_room;
    int depth = 0;
    memset(anc_count, 0, sizeof anc_count);
    anc_on = 1;
    for (struct dom_node *n = doc; n; n = dom_next(n, doc)) {
        if (n->type != DOM_ELEMENT) continue;
        if (anc_on) {
            while (depth > 0 && path[depth - 1] != n->parent) anc_element(path[--depth], -1);
            if (depth == path_room) {
                int room = path_room ? path_room * 2 : 256;
                struct dom_node **m = realloc(path, (size_t)room * sizeof *m);
                if (m) { path = m; path_room = room; }
                else anc_on = 0;                                    /* (no memory: every rule is tried, as before) */
            }
        }
        if (!n->style && !(n->style = malloc(sizeof *n->style))) { if (anc_on) { path[depth++] = n; anc_element(n, 1); } continue; }
        const struct css_style *parent = n->parent && n->parent->type == DOM_ELEMENT ? n->parent->style : 0;
        struct css_style *st = n->style;
        initial(st, parent);
        struct ctx c = { vw, vh, parent ? parent->size : 16, 16, vw };
        int nf0 = 0, nf1 = 0;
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
        if (bg && css_parse_color(bg, &bc) == 1) { st->background = bc; st->has_background = 1; }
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
            struct css_len l;
            struct ctx cc2 = c;
            if (parse_len(wa, &cc2, &l)) st->width = l;
        }
        if (dom_attr(n, "hidden")) { st->display = D_NONE; why = CSS_HID_ATTR; }
        if (!strcmp(n->tag, "dialog") && !dom_attr(n, "open")) { st->display = D_NONE; why = CSS_HID_DIALOG; }   /* (Ed9 V3.3) a dialog shows only when opened */
        /* (Ed10 V3) opacity: 0 (not animated): there, but not seen */
        if (st->opacity0 && !st->animated) st->transparent = 1;
        if (st->transparent) st->hidden = 1;
        /* (Ed10 V3) A closed <details>: only its first <summary> shows. */
        if (!strcmp(n->tag, "details") && !dom_attr(n, "open")) st->closed_details = 1;
        if (n->parent && n->parent->type == DOM_ELEMENT && !strcmp(n->parent->tag, "details") && !dom_attr(n->parent, "open")) {
            struct dom_node *first_summary = 0;
            for (struct dom_node *k = n->parent->first; k && !first_summary; k = k->next) if (k->type == DOM_ELEMENT && !strcmp(k->tag, "summary")) first_summary = k;
            if (n != first_summary) { st->display = D_NONE; why = CSS_HID_DETAILS; }
        }
        if (st->collapsed) { st->display = D_NONE; why = CSS_HID_FOLDED; }   /* (Ed9 V3.3) max-height: 0: folded away */
        /* (Ed9 V3.3) The page itself always scrolls: sites fix <body> in place while
           a cookie banner or menu is open, which here would freeze the page. */
        if (!strcmp(n->tag, "body") || !strcmp(n->tag, "html")) { st->pos = POS_STATIC; st->fixed = 0; }   /* (never a container either: see layout.c, placing_initial) */
        if (st->fixed && ((st->width.unit == 'p' && st->width.v <= 2) || (st->height.unit == 'p' && st->height.v <= 2))) { st->display = D_NONE; why = CSS_HID_TINY; }
        /* What a list item's marker looks like is passed down from its list. */
        if (!strcmp(n->tag, "ul") && st->list == LS_DECIMAL) st->list = LS_DISC;
        if (st->display == D_INLINE && st->floating && strcmp(n->tag, "img")) st->display = D_BLOCK;
        (void)px_of;
        /* (Ed10 V1) The report counts the outermost of each hidden part of
           the page (not <head>, scripts and the like, which are never shown). */
        if (anc_on) { path[depth++] = n; anc_element(n, 1); }       /* (Ed10 V2) its children have it above them */
        if (s) {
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
                    if (why == CSS_HID_DISPLAY && hid_by && hid_by->text) snprintf(s->rep.big[at].why, sizeof s->rep.big[0].why, "%s { display: none }", hid_by->text);
                    else if (why == CSS_HID_DISPLAY && hid_inline) snprintf(s->rep.big[at].why, sizeof s->rep.big[0].why, "its style=\"display: none\"");
                    else if (why == CSS_HID_DISPLAY && !hid_by) snprintf(s->rep.big[at].why, sizeof s->rep.big[0].why, "the Browser's own styles");
                    else snprintf(s->rep.big[at].why, sizeof s->rep.big[0].why, "%s", why >= 0 ? other[why] : "?");
                    s->rep.big[at].size = size;
                }
            }
        }
    }
    report_sheet = 0;
    anc_on = 0;
    if (s) {
        unsigned long long all = cycles() - tstart, known = 0;
        for (int i = 0; i < CSS_T_REST; i++) { s->rep.t[i] = T[i]; known += T[i]; }
        s->rep.t[CSS_T_REST] = all > known ? all - known : 0;
        s->rep.tried = tried; s->rep.matched = matched;
    }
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
