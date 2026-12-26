/* dom.c — HTML into a tree (Edition 8 V8); see dom.h.

   A simplified version of what the HTML standard says browsers do: tags
   open and close elements; some close themselves (a new <p> ends the last
   one, a new <li> the last item); a stray closing tag is ignored; <script>,
   <style>, <textarea> and <title> hold plain text. Good enough for the
   pages real sites send, which are often far from tidy. */
#include <string.h>
#include <stdlib.h>
#include "web.h"
#include "dom.h"
#include "image.h"

static char lc(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static int starts_ci(const char *s, const char *end, const char *p) {
    while (*p) { if (s >= end || lc(*s++) != lc(*p++)) return 0; }
    return 1;
}
static int is_name(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == ':' || c == '_'; }
static int space(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f'; }

static char *copy(const char *s, long n) {
    char *c = malloc(n + 1);
    if (!c) return 0;
    memcpy(c, s, (size_t)n);
    c[n] = 0;
    return c;
}

/* ---------- Building blocks ---------- */
struct dom_node *dom_new(int type, const char *tag) {
    struct dom_node *n = calloc(1, sizeof *n);
    if (!n) return 0;
    n->type = type;
    n->checked = -1;
    if (tag) {
        int i = 0;
        for (; tag[i] && i < (int)sizeof n->tag - 1; i++) n->tag[i] = lc(tag[i]);
        n->tag[i] = 0;
    }
    return n;
}

struct dom_node *dom_new_text(const char *utf8, long len) {
    struct dom_node *n = dom_new(DOM_TEXT, 0);
    if (n && !(n->text = copy(utf8, len))) { free(n); return 0; }
    return n;
}

void dom_append(struct dom_node *p, struct dom_node *c) { dom_insert_before(p, c, 0); }

void dom_insert_before(struct dom_node *p, struct dom_node *c, struct dom_node *before) {
    if (!p || !c) return;
    if (before == c) before = c->next;       /* (Ed10 V8.1) before itself: it stays where it is (it became its own next: walking the page never ended) */
    if (c->parent) dom_remove(c);
    c->parent = p;
    if (!before || before->parent != p) {
        c->prev = p->last; c->next = 0;
        if (p->last) p->last->next = c; else p->first = c;
        p->last = c;
        return;
    }
    c->next = before; c->prev = before->prev;
    if (before->prev) before->prev->next = c; else p->first = c;
    before->prev = c;
}

void dom_remove(struct dom_node *c) {
    struct dom_node *p = c->parent;
    if (!p) return;
    if (c->prev) c->prev->next = c->next; else p->first = c->next;
    if (c->next) c->next->prev = c->prev; else p->last = c->prev;
    c->parent = c->next = c->prev = 0;
}

void dom_free(struct dom_node *n) {
    if (!n) return;
    if (n->parent) dom_remove(n);
    /* Without recursion (pages nest deeply): free the children first, one level at a time. */
    struct dom_node *c = n->first;
    while (c) {
        struct dom_node *next = c->next;
        c->parent = 0;
        if (c->first) {                                  /* splice its children into the list */
            struct dom_node *f = c->first, *l = c->last;
            c->first = c->last = 0;
            for (struct dom_node *k = f; k; k = k->next) k->parent = 0;
            l->next = next;
            next = f;
        }
        for (int i = 0; i < c->nattrs; i++) { free(c->attrs[i].name); free(c->attrs[i].value); }
        for (int i = 0; i < 2; i++) if (c->gen[i]) { c->gen[i]->parent = c->gen[i]->next = c->gen[i]->prev = 0; dom_free(c->gen[i]); c->gen[i] = 0; }   /* (Ed10 V9) */
        free(c->attrs); free(c->text); free(c->value); free(c->style); image_free(c->image);
        free(c);
        c = next;
    }
    for (int i = 0; i < n->nattrs; i++) { free(n->attrs[i].name); free(n->attrs[i].value); }
    free(n->attrs); free(n->text); free(n->value); free(n->style); image_free(n->image);
    free(n);
}

const char *dom_attr(const struct dom_node *n, const char *name) {
    for (int i = 0; n && i < n->nattrs; i++) if (!strcmp(n->attrs[i].name, name)) return n->attrs[i].value;
    return 0;
}

void dom_set_attr(struct dom_node *n, const char *name, const char *value) {
    for (int i = 0; i < n->nattrs; i++)
        if (!strcmp(n->attrs[i].name, name)) {
            char *v = copy(value, (long)strlen(value));
            if (v) { free(n->attrs[i].value); n->attrs[i].value = v; }
            return;
        }
    if (n->nattrs == n->attrs_room) {
        int room = n->attrs_room ? n->attrs_room * 2 : 4;
        struct dom_attr *a = realloc(n->attrs, (size_t)room * sizeof *a);
        if (!a) return;
        n->attrs = a; n->attrs_room = room;
    }
    char *k = copy(name, (long)strlen(name)), *v = copy(value, (long)strlen(value));
    if (!k || !v) { free(k); free(v); return; }
    for (char *c = k; *c; c++) *c = lc(*c);
    n->attrs[n->nattrs].name = k;
    n->attrs[n->nattrs].value = v;
    n->nattrs++;
}

void dom_remove_attr(struct dom_node *n, const char *name) {
    for (int i = 0; i < n->nattrs; i++)
        if (!strcmp(n->attrs[i].name, name)) {
            free(n->attrs[i].name); free(n->attrs[i].value);
            n->attrs[i] = n->attrs[--n->nattrs];
            return;
        }
}

int dom_has_class(const struct dom_node *n, const char *cls) {
    const char *c = dom_attr(n, "class");
    size_t l = strlen(cls);
    if (!c || !l) return 0;
    while (*c) {
        while (space(*c)) c++;
        const char *w = c;
        while (*c && !space(*c)) c++;
        if ((size_t)(c - w) == l && !memcmp(w, cls, l)) return 1;
    }
    return 0;
}

struct dom_node *dom_next(struct dom_node *n, struct dom_node *within) {
    if (n->first) return n->first;
    while (n && n != within) {
        if (n->next) return n->next;
        n = n->parent;
    }
    return 0;
}

struct dom_node *dom_find(struct dom_node *root, const char *tag) {
    for (struct dom_node *n = root; n; n = dom_next(n, root))
        if (n->type == DOM_ELEMENT && !strcmp(n->tag, tag)) return n;
    return 0;
}

struct dom_node *dom_by_id(struct dom_node *root, const char *id) {
    for (struct dom_node *n = root; n; n = dom_next(n, root)) {
        const char *v = n->type == DOM_ELEMENT ? dom_attr(n, "id") : 0;
        if (v && !strcmp(v, id)) return n;
    }
    return 0;
}

struct dom_node *dom_ancestor(struct dom_node *n, const char *tag) {
    for (; n; n = n->parent) if (n->type == DOM_ELEMENT && !strcmp(n->tag, tag)) return n;
    return 0;
}

char *dom_text_content(const struct dom_node *n) {
    long total = 0;
    struct dom_node *root = (struct dom_node *)n;
    for (struct dom_node *k = root; k; k = dom_next(k, root)) if (k->type == DOM_TEXT && k->text) total += (long)strlen(k->text);
    char *out = malloc(total + 1);
    if (!out) return 0;
    long at = 0;
    for (struct dom_node *k = root; k; k = dom_next(k, root))
        if (k->type == DOM_TEXT && k->text) { size_t l = strlen(k->text); memcpy(out + at, k->text, l); at += (long)l; }
    out[at] = 0;
    return out;
}

/* ---------- Text: entities and characters to UTF-8 ---------- */
struct buf { char *b; long n, room; };
static void add_byte(struct buf *b, char c) {
    if (b->n + 2 > b->room) {
        long room = b->room ? b->room * 2 : 256;
        char *m = realloc(b->b, (size_t)room);
        if (!m) return;
        b->b = m; b->room = room;
    }
    b->b[b->n++] = c;
    b->b[b->n] = 0;
}
static void add_cp(struct buf *b, unsigned cp) {                /* as UTF-8 */
    if (cp < 0x80) add_byte(b, (char)cp);
    else if (cp < 0x800) { add_byte(b, (char)(0xC0 | cp >> 6)); add_byte(b, (char)(0x80 | (cp & 63))); }
    else if (cp < 0x10000) { add_byte(b, (char)(0xE0 | cp >> 12)); add_byte(b, (char)(0x80 | (cp >> 6 & 63))); add_byte(b, (char)(0x80 | (cp & 63))); }
    else { add_byte(b, (char)(0xF0 | cp >> 18)); add_byte(b, (char)(0x80 | (cp >> 12 & 63))); add_byte(b, (char)(0x80 | (cp >> 6 & 63))); add_byte(b, (char)(0x80 | (cp & 63))); }
}
/* s..end as UTF-8 text, &entities; decoded (if `entities`). */
static void decode(struct buf *b, const char *s, const char *end, int entities) {
    while (s < end) {
        if (entities && *s == '&') {
            const char *e = s;
            unsigned cp = web_entity(&e, end);
            if (cp) { add_cp(b, cp); s = e; continue; }
        }
        add_cp(b, web_next_char((const unsigned char **)&s, (const unsigned char *)end));
    }
}

/* ---------- The parser ---------- */
static const char *const void_tags[] = { "area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta",
                                         "param", "source", "track", "wbr", "keygen", 0 };
static const char *const raw_tags[] = { "script", "style", "textarea", "title", "xmp", "noscript", "iframe", "noembed", 0 };
static const char *const closes_p[] = { "address", "article", "aside", "blockquote", "details", "div", "dl", "fieldset",
    "figcaption", "figure", "footer", "form", "h1", "h2", "h3", "h4", "h5", "h6", "header", "hr", "main", "menu", "nav",
    "ol", "p", "pre", "section", "table", "ul", "li", "dd", "dt", 0 };

static int in(const char *t, const char *const *list) { for (; *list; list++) if (!strcmp(t, *list)) return 1; return 0; }

#define DEPTH 512
struct parser { struct dom_node *stack[DEPTH]; int depth; };

static struct dom_node *current(struct parser *p) { return p->stack[p->depth - 1]; }
static int open_index(struct parser *p, const char *tag, const char *const *stop) {
    for (int i = p->depth - 1; i > 0; i--) {
        if (!strcmp(p->stack[i]->tag, tag)) return i;
        if (stop && in(p->stack[i]->tag, stop)) return -1;
    }
    return -1;
}
static void close_to(struct parser *p, int i) { if (i > 0) p->depth = i; }   /* closes stack[i] and everything above */

static void add_text(struct parser *p, const char *s, const char *end, int entities) {
    struct buf b = { 0, 0, 0 };
    decode(&b, s, end, entities);
    if (!b.n) { free(b.b); return; }
    struct dom_node *cur = current(p);
    if (cur->last && cur->last->type == DOM_TEXT) {              /* join with the text before */
        long l = cur->last->mmin > 0 ? cur->last->mmin : (long)strlen(cur->last->text);   /* (mmin: its length, while parsing) */
        char *m = realloc(cur->last->text, (size_t)(l + b.n + 1));
        if (m) { memcpy(m + l, b.b, (size_t)b.n + 1); cur->last->text = m; cur->last->mmin = (int)(l + b.n); }
        free(b.b);
        return;
    }
    struct dom_node *t = dom_new(DOM_TEXT, 0);
    if (!t) { free(b.b); return; }
    t->text = b.b;
    dom_append(cur, t);
}

/* Reads a tag's attributes into n; returns where it ended (after '>'); *self = "/>". */
static const char *read_attrs(const char *s, const char *end, struct dom_node *n, int *self) {
    *self = 0;
    while (s < end && *s != '>') {
        if (*s == '/' && s + 1 < end && s[1] == '>') { *self = 1; s++; continue; }
        if (space(*s) || *s == '/' || *s == '"' || *s == '\'' || *s == '=') { s++; continue; }
        const char *k = s;
        while (s < end && !space(*s) && *s != '=' && *s != '>' && !(*s == '/' && s + 1 < end && s[1] == '>')) s++;
        char name[64];
        long kl = s - k;
        if (kl > 63) kl = 63;
        for (long i = 0; i < kl; i++) name[i] = lc(k[i]);
        name[kl] = 0;
        while (s < end && space(*s)) s++;
        struct buf v = { 0, 0, 0 };
        if (s < end && *s == '=') {
            s++;
            while (s < end && space(*s)) s++;
            const char *vs, *ve;
            if (s < end && (*s == '"' || *s == '\'')) {
                char q = *s++;
                vs = s;
                while (s < end && *s != q) s++;
                ve = s;
                if (s < end) s++;
            } else {
                vs = s;
                while (s < end && !space(*s) && *s != '>') s++;
                ve = s;
            }
            decode(&v, vs, ve, 1);
        }
        if (name[0] && n->nattrs < 64 && !dom_attr(n, name)) dom_set_attr(n, name, v.b ? v.b : "");
        free(v.b);
    }
    return s < end ? s + 1 : s;
}

static void parse_into(struct dom_node *root, const char *html, long len) {
    static struct parser p;                       /* (large: kept out of the stack) */
    p.depth = 1;
    p.stack[0] = root;
    const char *s = html, *end = html + len, *text = s;
    while (s < end) {
        if (*s != '<') { s++; continue; }
        if (s + 1 >= end) break;
        char c1 = s[1];
        if (!(c1 == '/' || c1 == '!' || c1 == '?' || (c1 >= 'a' && c1 <= 'z') || (c1 >= 'A' && c1 <= 'Z'))) { s++; continue; }
        if (text < s) add_text(&p, text, s, 1);
        if (starts_ci(s, end, "<!--")) {
            const char *e = s + 4;
            while (e + 2 < end && !(e[0] == '-' && e[1] == '-' && e[2] == '>')) e++;
            struct dom_node *cm = dom_new_text(s + 4, (e + 2 < end ? e : end) - (s + 4));
            if (cm) { cm->type = DOM_COMMENT; dom_append(current(&p), cm); }
            s = text = e + 3 < end ? e + 3 : end;
            continue;
        }
        if (c1 == '!' || c1 == '?') {                         /* <!DOCTYPE>, <![CDATA[ ...  */
            while (s < end && *s != '>') s++;
            s = text = s < end ? s + 1 : end;
            continue;
        }
        int closing = c1 == '/';
        const char *t = s + 1 + closing;
        char tag[32];
        int k = 0;
        while (t < end && is_name(*t)) { if (k < (int)sizeof tag - 1) tag[k++] = lc(*t); t++; }
        tag[k] = 0;
        if (closing) {
            while (t < end && *t != '>') t++;
            s = text = t < end ? t + 1 : end;
            if (!k) continue;
            static const char *const table_stop[] = { "table", 0 };
            int i = open_index(&p, tag, (!strcmp(tag, "td") || !strcmp(tag, "th") || !strcmp(tag, "tr")) ? table_stop : 0);
            if (!strcmp(tag, "br")) { struct dom_node *br = dom_new(DOM_ELEMENT, "br"); if (br) dom_append(current(&p), br); }
            else if (i > 0) close_to(&p, i);
            continue;
        }
        if (!k) { s++; continue; }
        /* Some tags end what came before. */
        if (in(tag, closes_p)) { int i = open_index(&p, "p", (const char *const[]){ "button", "table", 0 }); if (i > 0) close_to(&p, i); }
        if (!strcmp(tag, "li")) { int i = open_index(&p, "li", (const char *const[]){ "ul", "ol", "menu", 0 }); if (i > 0) close_to(&p, i); }
        if (!strcmp(tag, "dt") || !strcmp(tag, "dd")) {
            int i = open_index(&p, "dd", (const char *const[]){ "dl", 0 });
            int j = open_index(&p, "dt", (const char *const[]){ "dl", 0 });
            if (j > i) i = j;
            if (i > 0) close_to(&p, i);
        }
        if (!strcmp(tag, "tr")) { int i = open_index(&p, "tr", (const char *const[]){ "table", 0 }); if (i > 0) close_to(&p, i); }
        if (!strcmp(tag, "td") || !strcmp(tag, "th") || !strcmp(tag, "tr")) {
            int i = open_index(&p, "td", (const char *const[]){ "table", "tr", 0 });
            int j = open_index(&p, "th", (const char *const[]){ "table", "tr", 0 });
            if (j > i) i = j;
            if (i > 0) close_to(&p, i);
        }
        if (!strcmp(tag, "option")) { int i = open_index(&p, "option", (const char *const[]){ "select", 0 }); if (i > 0) close_to(&p, i); }
        if (!strcmp(tag, "tbody") || !strcmp(tag, "thead") || !strcmp(tag, "tfoot")) {
            static const char *const st[] = { "table", 0 };
            int i = open_index(&p, "tbody", st), j = open_index(&p, "thead", st), m = open_index(&p, "tfoot", st);
            if (j > i) i = j;
            if (m > i) i = m;
            if (i > 0) close_to(&p, i);
        }
        if (!strcmp(tag, "a")) { int i = open_index(&p, "a", 0); if (i > 0) close_to(&p, i); }   /* links don't nest */
        struct dom_node *n = dom_new(DOM_ELEMENT, tag);
        if (!n) break;
        int self;
        s = read_attrs(t, end, n, &self);
        text = s;
        dom_append(current(&p), n);
        if (in(tag, raw_tags)) {                               /* plain text up to </tag> */
            char close[20] = "</";
            memcpy(close + 2, tag, strlen(tag) + 1);
            const char *e = s;
            while (e < end && !starts_ci(e, end, close)) e++;
            if (e > s) {
                struct buf b = { 0, 0, 0 };
                int ent = !strcmp(tag, "textarea") || !strcmp(tag, "title");
                if (ent) decode(&b, s, e, 1);
                else { b.b = copy(s, e - s); b.n = e - s; }
                if (b.b) {
                    struct dom_node *tn = dom_new(DOM_TEXT, 0);
                    if (tn) { tn->text = b.b; dom_append(n, tn); } else free(b.b);
                }
            }
            while (e < end && *e != '>') e++;
            s = text = e < end ? e + 1 : end;
            continue;
        }
        if (!self && !in(tag, void_tags) && p.depth < DEPTH) p.stack[p.depth++] = n;
    }
    if (text < end) add_text(&p, text, end, 1);
}

/* Pages without <html> or <body> (they're optional in HTML) get them, so
   styles for html and body have something to apply to. */
static void ensure_structure(struct dom_node *doc) {
    struct dom_node *html = 0, *body = 0;
    for (struct dom_node *c = doc->first; c; c = c->next) if (c->type == DOM_ELEMENT && !strcmp(c->tag, "html")) html = c;
    if (!html) {
        html = dom_new(DOM_ELEMENT, "html");
        if (!html) return;
        while (doc->first) { struct dom_node *c = doc->first; dom_remove(c); dom_append(html, c); }
        dom_append(doc, html);
    }
    for (struct dom_node *c = html->first; c; c = c->next) if (c->type == DOM_ELEMENT && !strcmp(c->tag, "body")) body = c;
    if (!body) {
        body = dom_new(DOM_ELEMENT, "body");
        if (!body) return;
        struct dom_node *c = html->first;
        while (c) {
            struct dom_node *next = c->next;
            if (!(c->type == DOM_ELEMENT && !strcmp(c->tag, "head"))) { dom_remove(c); dom_append(body, c); }
            c = next;
        }
        dom_append(html, body);
    }
}

struct dom_node *dom_parse(const char *html, long len) {
    struct dom_node *doc = dom_new(DOM_DOCUMENT, "#document");
    if (!doc) return 0;
    parse_into(doc, html, len);
    ensure_structure(doc);
    return doc;
}

void dom_set_inner_html(struct dom_node *parent, const char *html, long len, struct dom_node *graveyard) {
    while (parent->first) {
        struct dom_node *c = parent->first;
        dom_remove(c);
        if (graveyard) dom_append(graveyard, c); else dom_free(c);   /* (JavaScript may still hold it) */
    }
    parse_into(parent, html, len);
}

/* ---------- Back to HTML (innerHTML, outerHTML) ---------- */
static void out_str(struct buf *b, const char *s) { while (*s) add_byte(b, *s++); }
static void out_escaped(struct buf *b, const char *s, int attr) {
    for (; *s; s++) {
        if (*s == '&') out_str(b, "&amp;");
        else if (*s == '<' && !attr) out_str(b, "&lt;");
        else if (*s == '>' && !attr) out_str(b, "&gt;");
        else if (*s == '"' && attr) out_str(b, "&quot;");
        else add_byte(b, *s);
    }
}
static void serialize(struct buf *b, const struct dom_node *n, int depth) {
    if (depth > 400) return;
    if (n->type == DOM_TEXT) {
        const char *pt = n->parent ? n->parent->tag : "";
        if (!strcmp(pt, "script") || !strcmp(pt, "style")) out_str(b, n->text ? n->text : "");
        else out_escaped(b, n->text ? n->text : "", 0);
        return;
    }
    if (n->type == DOM_COMMENT) { out_str(b, "<!--"); out_str(b, n->text ? n->text : ""); out_str(b, "-->"); return; }
    if (n->type != DOM_ELEMENT) { for (const struct dom_node *c = n->first; c; c = c->next) serialize(b, c, depth + 1); return; }
    add_byte(b, '<'); out_str(b, n->tag);
    for (int i = 0; i < n->nattrs; i++) { add_byte(b, ' '); out_str(b, n->attrs[i].name); out_str(b, "=\""); out_escaped(b, n->attrs[i].value, 1); add_byte(b, '"'); }
    add_byte(b, '>');
    if (in(n->tag, void_tags)) return;
    for (const struct dom_node *c = n->first; c; c = c->next) serialize(b, c, depth + 1);
    out_str(b, "</"); out_str(b, n->tag); add_byte(b, '>');
}
char *dom_html(const struct dom_node *n, int outer) {
    struct buf b = { 0, 0, 0 };
    add_byte(&b, 0); b.n = 0;
    if (outer) serialize(&b, n, 0);
    else for (const struct dom_node *c = n->first; c; c = c->next) serialize(&b, c, 0);
    return b.b;
}
