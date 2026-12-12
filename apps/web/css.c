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

struct attrsel { const char *name, *value; char op; };     /* op: 0 has, '=' '~' '^' '$' '*' '|' */
struct compound {
    const char *tag, *id;
    const char **cls; short ncls;
    struct attrsel *attrs; short nattrs;
    char comb;                                             /* how it relates to the part on its left: ' ' '>' '+' '~' */
    unsigned char first_child, last_child, root, link;
};
struct decl { const char *prop, *value; unsigned char important, noted, unknown, pid; };   /* unknown: (Ed10 V2) a property not understood: skipped */
struct rule { struct compound *parts; short nparts; int spec, order; struct decl *decls; short ndecls;
              unsigned anc[4]; unsigned char nanc; };     /* (Ed10 V2) what must be among the element's ancestors */

#define BUCKETS 2048
struct bucket { int *rules; int n, room; };
struct css_sheet {
    struct block *mem;
    struct rule *rules; int nrules, rules_room;
    struct bucket ids[BUCKETS], classes[BUCKETS], tags[BUCKETS], any;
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
        long size = n > 65536 ? n : 65536;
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
    for (int i = 0; i < BUCKETS; i++) { free(s->ids[i].rules); free(s->classes[i].rules); free(s->tags[i].rules); }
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
static int parse_selector(struct css_sheet *s, const char *a, const char *end, struct rule *r) {
    struct compound parts[16];
    int n = 0, ids = 0, classes = 0, tags = 0;
    char comb = 0;
    while (a < end && sp(*a)) a++;
    while (a < end) {
        if (n == 16) DROP("selector: too long", "", 0);
        struct compound *c = &parts[n];
        memset(c, 0, sizeof *c);
        c->comb = comb;
        const char *cls[8];
        struct attrsel at[4];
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
                t->op = 0; t->value = "";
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
                    while (a < end && *a != ']') a++;               /* (an " i" flag, ignored) */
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
                if (a < end && *a == '(') DROP(":", nm, l + 1);    /* :not(), :nth-child()... */
                if (l == 11 && istarts(nm, "first-child")) c->first_child = 1;
                else if (l == 10 && istarts(nm, "last-child")) c->last_child = 1;
                else if (l == 4 && istarts(nm, "root")) c->root = 1;
                else if (l == 4 && istarts(nm, "link")) c->link = 1;
                else if (l == 7 && istarts(nm, "visited")) DROP(":", nm, l);
                else if (l == 13 && istarts(nm, "first-of-type")) c->first_child = 1;
                else DROP(":", nm, l);                              /* :hover, :focus... (nothing is hovered at first) */
                classes++;
                continue;
            }
            if (ident_char(*a)) { c->tag = read_ident(s, &a, end); tags++; continue; }
            DROP("selector: character ", a, 1);
        }
        if (!any) return 0;
        if (c->ncls) { c->cls = arena(s, c->ncls * (long)sizeof *c->cls); if (!c->cls) return 0; memcpy(c->cls, cls, c->ncls * sizeof *cls); }
        if (c->nattrs) { c->attrs = arena(s, c->nattrs * (long)sizeof *c->attrs); if (!c->attrs) return 0; memcpy(c->attrs, at, c->nattrs * sizeof *at); }
        n++;
        while (a < end && sp(*a)) a++;
        comb = ' ';
        if (a < end && (*a == '>' || *a == '+' || *a == '~')) { comb = *a++; while (a < end && sp(*a)) a++; }
    }
    if (!n) return 0;
    r->parts = arena(s, n * (long)sizeof *r->parts);
    if (!r->parts) return 0;
    memcpy(r->parts, parts, n * sizeof *parts);
    r->nparts = (short)n;
    r->spec = ids * 10000 + classes * 100 + tags;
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
static int media_ok(const char *a, const char *end, int vw) {
    /* "screen and (min-width: 768px)", "print", "(max-width:600px)", "all", "only screen and ..." */
    char q[256];
    long n = end - a;
    if (n > 255) n = 255;
    for (long i = 0; i < n; i++) q[i] = lc(a[i]);
    q[n] = 0;
    if (strstr(q, "print") && !strstr(q, "screen")) return 0;
    if (strstr(q, "not ")) return 0;
    if (strstr(q, "prefers-color-scheme: dark") || strstr(q, "prefers-color-scheme:dark")) return 0;
    if (strstr(q, "hover") || strstr(q, "pointer: coarse") || strstr(q, "orientation: portrait")) return 0;
    for (char *c = q; *c; c++) {
        int min = !strncmp(c, "min-width", 9), max = !strncmp(c, "max-width", 9);
        if (!min && !max) continue;
        char *v = c + 9;
        while (*v == ' ' || *v == ':') v++;
        long px = strtol(v, &v, 10);
        if (*v == '.') { v++; while (*v >= '0' && *v <= '9') v++; }
        if (!strncmp(v, "em", 2) || !strncmp(v, "rem", 3)) px *= 16;
        if (min && vw < px) return 0;
        if (max && vw > px) return 0;
    }
    return 1;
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
    struct compound *last = &r->parts[r->nparts - 1];
    if (last->id) file(&s->ids[hash(last->id)], i);
    else if (last->ncls) file(&s->classes[hash(last->cls[0])], i);
    else if (last->tag) file(&s->tags[hash(last->tag)], i);
    else file(&s->any, i);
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
            if (*a == ';') { a++; continue; }                      /* @import, @charset: skipped */
            const char *body = a + 1, *after = skip_block(a, end);
            if (depth > 16) { a = after; continue; }
            if (istarts(at, "@media")) { if (media_ok(at + 6, a, vw)) parse_sheet(s, body, after - 1, vw, depth + 1); }
            else if (istarts(at, "@supports") || istarts(at, "@layer") || istarts(at, "@document")) parse_sheet(s, body, after - 1, vw, depth + 1);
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
        /* Each comma-separated selector is a rule of its own. */
        for (const char *p = sel; p < sel_end; ) {
            const char *q = p;
            int depth = 0;
            while (q < sel_end && (depth || *q != ',')) { if (*q == '(' || *q == '[') depth++; else if ((*q == ')' || *q == ']') && depth) depth--; q++; }
            struct rule r;
            memset(&r, 0, sizeof r);
            s->rep.selectors++;
            drop_kind = 0;
            if (parse_selector(s, p, q, &r)) { r.decls = decls; r.ndecls = (short)nd; r.order = order; add_rule(s, &r); }
            else { s->rep.dropped++; if (drop_kind) note(s, drop_kind, drop_name, drop_len); }   /* (Ed10 V1) */
            p = q < sel_end ? q + 1 : q;
        }
    }
}

void css_add(struct css_sheet *s, const char *text, long len, int viewport_w) {
    if (s) parse_sheet(s, text, text + len, viewport_w, 0);
}

/* ---------- Matching ---------- */
static struct dom_node *prev_element(struct dom_node *n) { for (n = n->prev; n; n = n->prev) if (n->type == DOM_ELEMENT) return n; return 0; }
static struct dom_node *next_element(struct dom_node *n) { for (n = n->next; n; n = n->next) if (n->type == DOM_ELEMENT) return n; return 0; }

static int attr_match(const struct dom_node *n, const struct attrsel *a) {
    const char *v = dom_attr(n, a->name);
    if (!v) return 0;
    size_t vl = strlen(v), al = strlen(a->value);
    switch (a->op) {
    case 0:   return 1;
    case '=': return !strcmp(v, a->value);
    case '^': return al && !strncmp(v, a->value, al);
    case '$': return al && vl >= al && !strcmp(v + vl - al, a->value);
    case '*': return al && strstr(v, a->value) != 0;
    case '|': return !strcmp(v, a->value) || (!strncmp(v, a->value, al) && v[al] == '-');
    case '~': {
        for (const char *c = v; *c; ) {
            while (sp(*c)) c++;
            const char *w = c;
            while (*c && !sp(*c)) c++;
            if ((size_t)(c - w) == al && !memcmp(w, a->value, al)) return 1;
        }
        return 0;
    }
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
    if (c->link && !(!strcmp(n->tag, "a") && dom_attr(n, "href"))) return 0;
    return 1;
}

/* Does part i of the selector (and everything left of it) match n? A
   budget of steps per element stops selectors built to take forever. */
static long match_budget;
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

/* A length in px (or %: unit '%'). 0 = not a length. */
static int parse_len(const char *v, const struct ctx *c, struct css_len *out) {
    while (sp(*v)) v++;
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
    int width = -1, style_none = 0;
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
        else if (css_parse_color(w, &cc) == 1) col = cc;
        else if (istarts(w, "solid") || istarts(w, "dashed") || istarts(w, "dotted") || istarts(w, "double")) { if (width < 0) width = 3; }
    }
    if (style_none) { st->border[i] = 0; return; }
    if (width >= 0) st->border[i] = (unsigned char)(width > 8 ? 8 : width);
    st->border_color[i] = col;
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
/* (Ed10 V2) The properties apply() understands, by number, so a
   declaration's property is looked up once, not compared name by name
   every time (P_OTHER: anything else). */
enum { P_NONE, P_color, P_background_color, P_background, P_display, P_visibility, P_font_weight, P_font_style, P_font_size, P_font, P_text_decoration, P_text_decoration_line, P_text_align, P_white_space, P_list_style_type, P_list_style, P_margin, P_padding, P_border, P_border_top, P_border_right, P_border_bottom, P_border_left, P_border_width, P_border_color, P_border_style, P_width, P_max_width, P_min_width, P_height, P_flex_direction, P_float, P_clear, P_overflow, P_overflow_y, P_grid_template_columns, P_grid_column, P_gap, P_grid_gap, P_column_gap, P_grid_column_gap, P_row_gap, P_grid_row_gap, P_clip, P_clip_path, P_aspect_ratio, P_object_fit, P_position, P_top, P_right, P_bottom, P_left, P_inset, P_max_height, P_flex_grow, P_flex, P_OTHER };
static const char *const prop_names[] = { "", "color", "background-color", "background", "display", "visibility", "font-weight", "font-style", "font-size", "font", "text-decoration", "text-decoration-line", "text-align", "white-space", "list-style-type", "list-style", "margin", "padding", "border", "border-top", "border-right", "border-bottom", "border-left", "border-width", "border-color", "border-style", "width", "max-width", "min-width", "height", "flex-direction", "float", "clear", "overflow", "overflow-y", "grid-template-columns", "grid-column", "gap", "grid-gap", "column-gap", "grid-column-gap", "row-gap", "grid-row-gap", "clip", "clip-path", "aspect-ratio", "object-fit", "position", "top", "right", "bottom", "left", "inset", "max-height", "flex-grow", "flex" };
static int prop_id(const char *p) {
    for (int i = 1; i < P_OTHER; i++) if (!strcmp(p, prop_names[i])) return i;
    return P_OTHER;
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
    if (pid == P_color) { if (css_parse_color(v, &col) == 1) st->color = col; }
    else if (pid == P_background_color || pid == P_background) {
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
    else if (pid == P_border_color) { if (css_parse_color(v, &col) == 1) for (int i = 0; i < 4; i++) st->border_color[i] = col; }
    else if (pid == P_border_style) { if (istarts(v, "none")) for (int i = 0; i < 4; i++) st->border[i] = 0; }
    else if (pid == P_width) { if (parse_len(v, c, &l)) st->width = l; }
    else if (pid == P_max_width) { if (parse_len(v, c, &l)) st->max_width = l; }
    else if (pid == P_min_width) { if (parse_len(v, c, &l)) st->min_width = l; }
    else if (pid == P_height) { if (parse_len(v, c, &l)) st->height = l; }
    else if (pid == P_flex_direction) st->flex_row = !istarts(v, "column");
    else if (pid == P_float) st->floating = istarts(v, "left") ? 1 : istarts(v, "right") ? 2 : 0;
    else if (pid == P_clear) st->clear = istarts(v, "left") ? 1 : istarts(v, "right") ? 2 : istarts(v, "both") ? 3 : 0;
    else if (pid == P_overflow || pid == P_overflow_y) st->bfc = (unsigned char)((st->bfc & ~1) | (istarts(v, "visible") ? 0 : 1));
    else if (pid == P_grid_template_columns) grid_columns(st, v, c);
    else if (pid == P_grid_column) grid_column(st, v);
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
            if (!strcmp(word, "auto")) { q[nq].unit = 0; q[nq].v = 0; nq++; }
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
    else if (pid == P_flex_grow) { int g = atoi(v); st->grow = (unsigned char)(g < 0 ? 0 : g > 99 ? 99 : g); }
    else if (pid == P_flex) {
        if (istarts(v, "none")) st->grow = 0;
        else if (istarts(v, "auto")) st->grow = 1;
        else if (*v >= '0' && *v <= '9') { int g = atoi(v); if (g == 0 && v[0] == '0' && v[1] == '.' && v[2] > '0') g = 1; st->grow = (unsigned char)(g > 99 ? 99 : g); }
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
    "button{padding:1px 6px}"
    "mark{background-color:yellow;color:black}"
    "summary{font-weight:bold}";

static struct css_sheet *defaults;

static void match_rules(struct css_sheet *s, struct dom_node *n, int *found, int *nfound, int max) {
    match_budget = 200000;
    struct bucket *lists[4 + 8];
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
    for (int i = 0; i < nl; i++)
        for (int j = 0; j < lists[i]->n && *nfound < max; j++) {
            int ri = lists[i]->rules[j];
            struct rule *r = &s->rules[ri];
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
    if (a->r->spec != b->r->spec) return a->r->spec < b->r->spec;
    return a->r->order < b->r->order;
}

static void initial(struct css_style *st, const struct css_style *parent) {
    memset(st, 0, sizeof *st);
    if (parent) {                                                     /* what children take from their parent */
        st->color = parent->color; st->bold = parent->bold; st->italic = parent->italic; st->align = parent->align;
        st->pre = parent->pre; st->nowrap = parent->nowrap; st->list = parent->list; st->size = parent->size; st->hidden = parent->hidden;
        st->underline = parent->underline; st->strike = parent->strike; st->vars = parent->vars;
    } else { st->color = 0x000000; st->size = 16; }
    st->display = D_INLINE;
    st->flex_row = 1;                                                 /* (flex-direction's default: row) */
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
    if (s) { s->rep.elements = 0; s->rep.hidden = 0; memset(s->rep.hid_why, 0, sizeof s->rep.hid_why); }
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
        for (int i = 0; i < nh; i++) { page_decls = hits[i].sheet; apply_decls(s, st, hits[i].r->decls, hits[i].r->ndecls, 0, &c); }
        page_decls = 1;
        if (ninl) apply_decls(s, st, inl, ninl, 0, &c);
        for (int i = 0; i < nh; i++) { page_decls = hits[i].sheet; apply_decls(s, st, hits[i].r->decls, hits[i].r->ndecls, 1, &c); }
        page_decls = 1;
        if (ninl) apply_decls(s, st, inl, ninl, 1, &c);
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
            if (st->display == D_NONE && !skip) { s->rep.hidden++; if (why >= 0) s->rep.hid_why[why]++; }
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
        if (!parse_selector(qsheet, p, q, &r)) return 0;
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
