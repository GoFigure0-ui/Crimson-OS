/* js.c — JavaScript for web pages (Edition 8 V8); see js.h.

   The C core: page-tree nodes as JavaScript objects (one object per node,
   kept for the page's life, so a script always gets the same one back),
   their basic properties and methods, timers, and the ways out to the
   Browser. The rest of the web's API is JavaScript, in js_prelude.h, run
   in every page's world before the page's own scripts. */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "myos.h"
#include "quickjs.h"
#include "cutils.h"
#include "libunicode.h"
#include "web.h"
#include "dom.h"
#include "image.h"
#include "css.h"
#include "js.h"
#include "js_prelude.h"

struct js_hooks js_hooks;

static int starts_with_http(const char *u) { return !strncmp(u, "http://", 7) || !strncmp(u, "https://", 8); }

struct timer { int id; long due, every; JSValue fn, args; };
struct js_page {
    JSContext *ctx;
    struct dom_node *doc, *graveyard;
    char url[1100];
    int changed, errors;
    long laid, styled;                       /* the version last laid out for a measurement; whose styles were last worked out */
    long version, nodes, tree, classes;      /* go up with: any change / nodes coming, going or moving / the same, elements only / a class= changing: live lists look again */
    int styles;                              /* (Ed10 V5) a <style> or <link> came, went or changed */
    char nav[1100];
    int nav_replace;
    struct timer *timers; int ntimers, timers_room, next_id;
    struct dom_node **wrapped; int nwrapped, wrapped_room;
    JSValue proto, error;                    /* (error: Error, as it was before the page's scripts) */
    char **im_key, **im_val; int nim;        /* (Ed10 V5) the page's import map: "react" -> an address */
    struct dom_node **queue; int nq, at;     /* (Ed10 V5) its scripts, run one at a time */
    int started, loaded, inline_n;
    struct dom_node **coded; int ncoded;     /* (Ed10 V9) the page's own scripts by number ("script 12 in the page") */
    long script_ms;                          /* (time spent in them, the network's not counted) */
};

static JSRuntime *rt;
static JSClassID node_class;
static long deadline;                        /* a script running past this is stopped */
#define SCRIPT_MS 30000                      /* (Ed10 V5: 30 s, was 4: the page shows meanwhile, and Esc stops one sooner) */
static int stop_now;                         /* (Ed10 V5) Esc: stop this script and the ones after it */
static long asked_at;
static const char *now_code, *now_name;      /* the script running now (for show_place) */
static long now_len;

/* (Ed10 V9) The first times, it's an error the script can catch: one that starts a page's parts in turn, each
   in a try (CNN's does), goes on with the next, where all of them used to be lost with it. */
#define MORE_MS 5000
#define SECOND_CHANCES 3
static int chances;
static void late(void);
static int interrupt(JSRuntime *r, void *opaque) {
    (void)r; (void)opaque;
    long now = uptime_ms();
    if (stop_now) return 1;
    if (now > deadline) {
        if (chances <= 0) return 1;
        chances--;
        late();
        deadline = uptime_ms() + MORE_MS;
        return 2;
    }
    if (js_hooks.stop && now - asked_at >= 50) {
        int stop = js_hooks.stop();
        asked_at = uptime_ms();
        deadline += asked_at - now;                             /* (Ed10 V9: your scrolling isn't the script's time) */
        if (stop) { stop_now = 1; return 1; }
    }
    return 0;
}

const char *js_running(void) { return now_name ? now_name : ""; }
static struct js_page *page_of(JSContext *ctx) { return JS_GetContextOpaque(ctx); }

/* ---------- The scripts' own stack (Ed10 V5) ----------
   A program's stack is 256 KB, and the engine could use 160 KB of it:
   React's deep trees (GitHub) ran out ("stack overflow"). Scripts now run
   on a stack of their own, 8 MB reserved and given a page at a time as
   it's used (Ed9 V7's growing stacks). Every way into the engine from
   outside goes through on_js_stack. */
#define JS_STACK (8L << 20)
static unsigned long js_stack_lo, js_stack_top;
void js_switch_stack(unsigned long top, void (*fn)(void *), void *arg);
__asm__(".pushsection .text\n"
        ".globl js_switch_stack\n"
        "js_switch_stack:\n"                       /* (top, fn, arg): fn(arg) with the stack at top */
        "    push %rbp\n"
        "    mov %rsp, %rbp\n"
        "    mov %rdi, %rsp\n"
        "    and $-16, %rsp\n"
        "    mov %rdx, %rdi\n"
        "    call *%rsi\n"
        "    mov %rbp, %rsp\n"
        "    pop %rbp\n"
        "    ret\n"
        ".popsection\n");
static int scroll_seen;                                    /* (Ed10 V9) how far the page is scrolled, as scripts see it: the same until they're done, though you may scroll it meanwhile */
static void on_js_stack(void (*fn)(void *), void *arg) {
    if (!js_stack_top && !js_stack_lo) {                    /* (the first time: make it) */
        long base = vm_alloc(0, JS_STACK, VM_RESERVE | VM_STACK_REGION, VM_READ_WRITE);
        if (base >= 0 && vm_alloc((unsigned long)base + JS_STACK - 65536, 65536, VM_COMMIT, VM_READ_WRITE) >= 0) {
            js_stack_lo = (unsigned long)base;
            js_stack_top = (unsigned long)base + JS_STACK - 64;
        } else js_stack_lo = 1;                             /* (couldn't: the program's own stack, and the old limit) */
    }
    char here;
    unsigned long sp = (unsigned long)&here;
    if (js_hooks.scroll_y && !(js_stack_top && sp >= js_stack_lo && sp < js_stack_top)) scroll_seen = js_hooks.scroll_y();
    if (!js_stack_top || (sp >= js_stack_lo && sp < js_stack_top)) fn(arg);   /* (already on it: called back from inside a script) */
    else js_switch_stack(js_stack_top, fn, arg);
}

/* ---------- Nodes as objects ---------- */
static JSValue wrap(JSContext *ctx, struct dom_node *n) {
    if (!n) return JS_NULL;
    if (n->js) return JS_DupValue(ctx, *(JSValue *)n->js);
    struct js_page *p = page_of(ctx);
    JSValue obj = JS_NewObjectProtoClass(ctx, p->proto, node_class);
    if (JS_IsException(obj)) return obj;
    JS_SetOpaque(obj, n);
    JSValue *keep = malloc(sizeof *keep);
    if (!keep) return obj;
    *keep = JS_DupValue(ctx, obj);
    n->js = keep;
    if (p->nwrapped == p->wrapped_room) {
        int room = p->wrapped_room ? p->wrapped_room * 2 : 256;
        struct dom_node **m = realloc(p->wrapped, (size_t)room * sizeof *m);
        if (m) { p->wrapped = m; p->wrapped_room = room; }
    }
    if (p->nwrapped < p->wrapped_room) p->wrapped[p->nwrapped++] = n;
    return obj;
}
static struct dom_node *node(JSValueConst v) { return JS_GetOpaque(v, node_class); }
#define THIS_NODE struct dom_node *n = node(this_val); if (!n) return JS_ThrowTypeError(ctx, "not a node")
static void changed(JSContext *ctx) { page_of(ctx)->changed = 1; page_of(ctx)->version++; }
/* Is n in the page? (What isn't has no style to work out.) */
static int in_page(JSContext *ctx, const struct dom_node *n) { const struct dom_node *doc = page_of(ctx)->doc; while (n && n != doc) n = n->parent; return n != 0; }
static void moved(JSContext *ctx, int elements) { struct js_page *p = page_of(ctx); p->nodes++; if (elements) p->tree++; changed(ctx); }
/* (Ed10 V5) Is a <style> or stylesheet <link> in n (or n in a <style>)? Then
   the Browser reads the page's styles again. */
static int styling(struct dom_node *n) {
    if (!n) return 0;
    if (n->type == DOM_TEXT) return n->parent && n->parent->type == DOM_ELEMENT && !strcmp(n->parent->tag, "style");
    int seen = 0;
    for (struct dom_node *k = n; k && seen < 5000; k = dom_next(k, n), seen++)
        if (k->type == DOM_ELEMENT && (!strcmp(k->tag, "style") || !strcmp(k->tag, "link"))) return 1;
    return 0;
}
static void styles_maybe(JSContext *ctx, struct dom_node *n) { if (styling(n)) page_of(ctx)->styles = 1; }

static JSValue str(JSContext *ctx, const char *s) { return JS_NewString(ctx, s ? s : ""); }

/* ---------- Properties ---------- */
static JSValue get_nodeType(JSContext *ctx, JSValueConst this_val) { THIS_NODE; return JS_NewInt32(ctx, n->type == DOM_ELEMENT ? 1 : n->type == DOM_TEXT ? 3 : n->type == DOM_COMMENT ? 8 : 9); }
static JSValue get_nodeName(JSContext *ctx, JSValueConst this_val) {
    THIS_NODE;
    if (n->type == DOM_TEXT) return str(ctx, "#text");
    if (n->type == DOM_COMMENT) return str(ctx, "#comment");
    if (n->type == DOM_DOCUMENT) return str(ctx, "#document");
    char up[32];
    int i = 0;
    for (; n->tag[i] && i < 31; i++) up[i] = (n->tag[i] >= 'a' && n->tag[i] <= 'z') ? (char)(n->tag[i] - 32) : n->tag[i];
    up[i] = 0;
    return str(ctx, up);
}
static JSValue get_parentNode(JSContext *ctx, JSValueConst this_val) {
    THIS_NODE;
    struct js_page *p = page_of(ctx);
    return n->parent && n->parent != p->graveyard ? wrap(ctx, n->parent) : JS_NULL;
}
static JSValue get_firstChild(JSContext *ctx, JSValueConst this_val) { THIS_NODE; return wrap(ctx, n->first); }
static JSValue get_lastChild(JSContext *ctx, JSValueConst this_val) { THIS_NODE; return wrap(ctx, n->last); }
static JSValue get_nextSibling(JSContext *ctx, JSValueConst this_val) { THIS_NODE; return n->parent == page_of(ctx)->graveyard ? JS_NULL : wrap(ctx, n->next); }
static JSValue get_previousSibling(JSContext *ctx, JSValueConst this_val) { THIS_NODE; return n->parent == page_of(ctx)->graveyard ? JS_NULL : wrap(ctx, n->prev); }

static JSValue get_textContent(JSContext *ctx, JSValueConst this_val) {
    THIS_NODE;
    if (n->type == DOM_TEXT || n->type == DOM_COMMENT) return str(ctx, n->text);
    char *t = dom_text_content(n);
    JSValue v = str(ctx, t);
    free(t);
    return v;
}
static void drop_children(struct js_page *p, struct dom_node *n) {
    while (n->first) { struct dom_node *c = n->first; dom_remove(c); dom_append(p->graveyard, c); }
}
static JSValue set_textContent(JSContext *ctx, JSValueConst this_val, JSValueConst v) {
    THIS_NODE;
    size_t len;
    int had = 0;                                     /* elements among what goes? */
    const char *s = JS_ToCStringLen(ctx, &len, v);
    if (!s) return JS_EXCEPTION;
    if (n->type == DOM_TEXT || n->type == DOM_COMMENT) {
        char *c = malloc(len + 1);
        if (c && n->type == DOM_TEXT && n->parent && !len != !(n->text && n->text[0]) && in_page(ctx, n)) css_touch_empty(n->parent);
        if (c) { memcpy(c, s, len + 1); if (n->text == now_code) now_code = 0; free(n->text); n->text = c; }
    } else {
        styles_maybe(ctx, n);
        for (struct dom_node *k = n->first; k && !had; k = k->next) had = k->type == DOM_ELEMENT;
        if (in_page(ctx, n)) { if (had) css_touch_inside(n); css_touch_empty(n); }
        drop_children(page_of(ctx), n);
        if (len) { struct dom_node *t = dom_new_text(s, (long)len); if (t) dom_append(n, t); }
    }
    if (n->type == DOM_TEXT) styles_maybe(ctx, n);
    JS_FreeCString(ctx, s);
    if (n->type == DOM_TEXT) changed(ctx); else moved(ctx, had);
    return JS_UNDEFINED;
}
static JSValue get_innerHTML(JSContext *ctx, JSValueConst this_val) { THIS_NODE; char *h = dom_html(n, 0); JSValue v = str(ctx, h); free(h); return v; }
static JSValue get_outerHTML(JSContext *ctx, JSValueConst this_val) { THIS_NODE; char *h = dom_html(n, 1); JSValue v = str(ctx, h); free(h); return v; }
static JSValue set_innerHTML(JSContext *ctx, JSValueConst this_val, JSValueConst v) {
    THIS_NODE;
    size_t len;
    const char *s = JS_ToCStringLen(ctx, &len, v);
    if (!s) return JS_EXCEPTION;
    if (n->type == DOM_ELEMENT || n->type == DOM_DOCUMENT) {
        int shown = in_page(ctx, n);
        styles_maybe(ctx, n);                                   /* (what goes) */
        if (shown) css_touch_inside(n);
        dom_set_inner_html(n, s, (long)len, page_of(ctx)->graveyard);
        styles_maybe(ctx, n);                                   /* (what comes) */
        if (shown) { css_touch_inside(n); css_touch_empty(n); }
    }
    JS_FreeCString(ctx, s);
    moved(ctx, 1);
    return JS_UNDEFINED;
}
static JSValue get_value(JSContext *ctx, JSValueConst this_val) {
    THIS_NODE;
    if (n->value) return str(ctx, n->value);
    if (!strcmp(n->tag, "textarea")) { char *t = dom_text_content(n); JSValue v = str(ctx, t); free(t); return v; }
    if (!strcmp(n->tag, "select")) {
        struct dom_node *pick = 0, *first = 0;
        for (struct dom_node *o = n; o; o = dom_next(o, n))
            if (o->type == DOM_ELEMENT && !strcmp(o->tag, "option")) {
                if (!first) first = o;
                if (o->checked > 0 || (o->checked < 0 && dom_attr(o, "selected"))) pick = o;
            }
        if (!pick) pick = first;
        if (!pick) return str(ctx, "");
        if (dom_attr(pick, "value")) return str(ctx, dom_attr(pick, "value"));
        char *t = dom_text_content(pick); JSValue v = str(ctx, t); free(t); return v;
    }
    const char *t = dom_attr(n, "type");
    if (!dom_attr(n, "value") && t && (!strcmp(t, "checkbox") || !strcmp(t, "radio"))) return str(ctx, "on");   /* (Ed10 V5, as browsers do) */
    return str(ctx, dom_attr(n, "value"));
}
static JSValue set_value(JSContext *ctx, JSValueConst this_val, JSValueConst v) {
    THIS_NODE;
    const char *s = JS_ToCString(ctx, v);
    if (!s) return JS_EXCEPTION;
    if (!strcmp(n->tag, "select")) {
        for (struct dom_node *o = n; o; o = dom_next(o, n))
            if (o->type == DOM_ELEMENT && !strcmp(o->tag, "option")) {
                const char *ov = dom_attr(o, "value");
                char *t = ov ? 0 : dom_text_content(o);
                o->checked = !strcmp(ov ? ov : t ? t : "", s);
                free(t);
            }
    } else { free(n->value); n->value = malloc(strlen(s) + 1); if (n->value) strcpy(n->value, s); }
    if (in_page(ctx, n)) css_touch_attr(n, "value", 0, s);      /* (:placeholder-shown, :checked of its options) */
    JS_FreeCString(ctx, s);
    changed(ctx);
    return JS_UNDEFINED;
}
static JSValue get_checked(JSContext *ctx, JSValueConst this_val) { THIS_NODE; return JS_NewBool(ctx, n->checked >= 0 ? n->checked : dom_attr(n, "checked") != 0); }
static JSValue set_checked(JSContext *ctx, JSValueConst this_val, JSValueConst v) { THIS_NODE; n->checked = JS_ToBool(ctx, v) > 0; if (in_page(ctx, n)) css_touch_attr(n, "checked", 0, ""); changed(ctx); return JS_UNDEFINED; }
static JSValue get_data(JSContext *ctx, JSValueConst this_val) { THIS_NODE; return n->type == DOM_TEXT || n->type == DOM_COMMENT ? str(ctx, n->text) : JS_NULL; }

/* ---------- Attributes ---------- */
static JSValue fn_getAttribute(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE;
    (void)argc;
    const char *k = JS_ToCString(ctx, argv[0]);
    if (!k) return JS_EXCEPTION;
    char low[64];
    int i = 0;
    for (; k[i] && i < 63; i++) low[i] = (k[i] >= 'A' && k[i] <= 'Z') ? (char)(k[i] + 32) : k[i];
    low[i] = 0;
    JS_FreeCString(ctx, k);
    const char *v = dom_attr(n, low);
    return v ? str(ctx, v) : JS_NULL;
}
static JSValue fn_setAttribute(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE;
    if (argc < 2 || n->type != DOM_ELEMENT) return JS_UNDEFINED;
    const char *k = JS_ToCString(ctx, argv[0]), *v = JS_ToCString(ctx, argv[1]);
    if (k && v && *k) {
        char low[64];
        int i = 0;
        for (; k[i] && i < 63; i++) low[i] = (k[i] >= 'A' && k[i] <= 'Z') ? (char)(k[i] + 32) : k[i];
        low[i] = 0;
        if (in_page(ctx, n)) css_touch_attr(n, low, n->value && !strcmp(low, "value") ? 0 : dom_attr(n, low), v);   /* (what was typed goes too) */
        dom_set_attr(n, low, v);
        if (!strcmp(low, "class")) page_of(ctx)->classes++;
        if (!strcmp(n->tag, "link") || !strcmp(n->tag, "style")) page_of(ctx)->styles = 1;
        if (!strcmp(low, "value") && !strcmp(n->tag, "input")) { free(n->value); n->value = 0; }
    }
    JS_FreeCString(ctx, k); JS_FreeCString(ctx, v);
    changed(ctx);
    return JS_UNDEFINED;
}
static JSValue fn_removeAttribute(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE; (void)argc;
    const char *k = JS_ToCString(ctx, argv[0]);
    if (k) { if (dom_attr(n, k) && in_page(ctx, n)) css_touch_attr(n, k, dom_attr(n, k), 0); dom_remove_attr(n, k); page_of(ctx)->classes++; JS_FreeCString(ctx, k); }
    changed(ctx);
    return JS_UNDEFINED;
}
static JSValue fn_attrNames(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE; (void)argc; (void)argv;
    JSValue a = JS_NewArray(ctx);
    for (int i = 0; i < n->nattrs; i++) JS_SetPropertyUint32(ctx, a, (uint32_t)i, str(ctx, n->attrs[i].name));
    return a;
}

/* ---------- The tree ---------- */
static int is_ancestor(struct dom_node *a, struct dom_node *n) { for (; n; n = n->parent) if (n == a) return 1; return 0; }

static JSValue insert(JSContext *ctx, struct dom_node *parent, JSValueConst childv, struct dom_node *before) {
    struct dom_node *c = node(childv);
    if (!c) return JS_ThrowTypeError(ctx, "not a node");
    if (is_ancestor(c, parent)) return JS_ThrowTypeError(ctx, "can't put a node inside itself");
    styles_maybe(ctx, c);
    if (parent->type == DOM_ELEMENT && !strcmp(parent->tag, "style")) page_of(ctx)->styles = 1;      /* (Ed10 V9: text put in one that's there) */
    int shown = in_page(ctx, parent);
    if (c->type == DOM_ELEMENT && !strcmp(c->tag, "#fragment")) {    /* a fragment: its children move */
        while (c->first) { struct dom_node *k = c->first; dom_remove(k); dom_insert_before(parent, k, before); if (shown) css_touch_child(k, 1); }
    } else {
        if (c->parent && in_page(ctx, c)) css_touch_child(c, 0);
        dom_insert_before(parent, c, before);
        if (shown) css_touch_child(c, 1);
    }
    moved(ctx, c->type == DOM_ELEMENT);
    return JS_DupValue(ctx, childv);
}
static JSValue fn_appendChild(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { THIS_NODE; (void)argc; return insert(ctx, n, argv[0], 0); }
static JSValue fn_insertBefore(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE;
    struct dom_node *before = argc > 1 ? node(argv[1]) : 0;
    if (before && before->parent != n) before = 0;
    return insert(ctx, n, argv[0], before);
}
static JSValue fn_removeChild(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE; (void)argc;
    struct dom_node *c = node(argv[0]);
    if (!c || c->parent != n) return JS_ThrowTypeError(ctx, "not a child of this node");
    styles_maybe(ctx, c);
    if (in_page(ctx, c)) css_touch_child(c, 0);
    dom_remove(c);
    dom_append(page_of(ctx)->graveyard, c);
    moved(ctx, c->type == DOM_ELEMENT);
    return JS_DupValue(ctx, argv[0]);
}
static JSValue fn_replaceChild(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE;
    if (argc < 2) return JS_UNDEFINED;
    struct dom_node *old = node(argv[1]);
    if (!old || old->parent != n) return JS_ThrowTypeError(ctx, "not a child of this node");
    if (node(argv[0]) == old) return JS_DupValue(ctx, argv[1]);          /* (Ed10 V8.1) by itself: nothing changes */
    JSValue r = insert(ctx, n, argv[0], old);
    if (JS_IsException(r)) return r;
    JS_FreeValue(ctx, r);
    styles_maybe(ctx, old);
    if (in_page(ctx, old)) css_touch_child(old, 0);
    dom_remove(old);
    dom_append(page_of(ctx)->graveyard, old);
    moved(ctx, 1);
    return JS_DupValue(ctx, argv[1]);
}
static struct dom_node *clone(struct dom_node *n, int deep, int depth) {
    int words = n->type == DOM_TEXT || n->type == DOM_COMMENT;
    struct dom_node *c = words ? dom_new_text(n->text ? n->text : "", n->text ? (long)strlen(n->text) : 0) : dom_new(n->type, n->tag);
    if (!c) return 0;
    c->type = n->type;
    for (int i = 0; i < n->nattrs; i++) dom_set_attr(c, n->attrs[i].name, n->attrs[i].value);
    if (deep && depth < 200) for (struct dom_node *k = n->first; k; k = k->next) { struct dom_node *kc = clone(k, 1, depth + 1); if (kc) dom_append(c, kc); }
    return c;
}
static JSValue fn_cloneNode(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE;
    struct dom_node *c = clone(n, argc > 0 && JS_ToBool(ctx, argv[0]) > 0, 0);
    if (!c) return JS_ThrowOutOfMemory(ctx);
    dom_append(page_of(ctx)->graveyard, c);
    return wrap(ctx, c);
}
static JSValue fn_contains(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE; (void)argc;
    struct dom_node *o = node(argv[0]);
    return JS_NewBool(ctx, o && is_ancestor(n, o));
}

/* ---------- Live lists: children, childNodes, getElementsBy... ----------
   The standard's HTMLCollection and NodeList: they always show the page as it
   is now. Found again only when the page changed since (js_page.version). */
enum { LIVE_CHILDREN, LIVE_NODES, LIVE_TAG, LIVE_CLASS };
struct live { struct dom_node *n; int kind; char *sel; long version; struct dom_node **list; int len, room; };
static JSClassID live_class;
/* Has n the tag (or all the classes, with spaces between) that l asks for? */
static int live_is(const struct dom_node *n, const struct live *l) {
    if (l->kind == LIVE_TAG) return !strcmp(l->sel, "*") || !strcmp(l->sel, n->tag);
    const char *s = l->sel;
    int any = 0;
    while (*s) {
        while (*s == ' ' || (*s >= '\t' && *s <= '\r')) s++;
        char w[128];
        int k = 0;
        for (; *s && *s != ' ' && !(*s >= '\t' && *s <= '\r'); s++) if (k < 127) w[k++] = *s;
        w[k] = 0;
        if (k) { any = 1; if (!dom_has_class(n, w)) return 0; }
    }
    return any;
}
static struct live *live_now(JSContext *ctx, JSValueConst v) {
    struct live *l = JS_GetOpaque(v, live_class);
    struct js_page *p = page_of(ctx);
    long now = !l ? 0 : l->kind == LIVE_NODES ? p->nodes : l->kind == LIVE_CLASS ? p->tree + p->classes : p->tree;
    if (!l || l->version == now) return l;
    l->len = 0;
    int deep = l->kind >= LIVE_TAG;
    for (struct dom_node *c = l->n->first; c; c = deep ? dom_next(c, l->n) : c->next) {
        if (l->kind != LIVE_NODES && c->type != DOM_ELEMENT) continue;
        if (deep && !live_is(c, l)) continue;
        if (l->len == l->room) { int room = l->room ? l->room * 2 : 8; struct dom_node **m = realloc(l->list, (size_t)room * sizeof *m); if (!m) return l; l->list = m; l->room = room; }
        l->list[l->len++] = c;
    }
    l->version = now;
    return l;
}
#define ATOM_INT (1u << 31)                  /* (QuickJS: an atom that is a number, 0 to 2^31-1) */
static int live_own(JSContext *ctx, JSPropertyDescriptor *d, JSValueConst obj, JSAtom prop) {
    if (!(prop & ATOM_INT)) return 0;
    struct live *l = live_now(ctx, obj);
    uint32_t i = prop & ~ATOM_INT;
    if (!l || i >= (uint32_t)l->len) return 0;
    if (d) { d->flags = JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE; d->value = wrap(ctx, l->list[i]); d->getter = d->setter = JS_UNDEFINED; }
    return 1;
}
static int live_names(JSContext *ctx, JSPropertyEnum **tab, uint32_t *n, JSValueConst obj) {
    struct live *l = live_now(ctx, obj);
    int len = l ? l->len : 0;
    JSPropertyEnum *t = js_mallocz(ctx, (size_t)(len ? len : 1) * sizeof *t);
    if (!t) return -1;
    for (int i = 0; i < len; i++) { t[i].atom = JS_NewAtomUInt32(ctx, (uint32_t)i); t[i].is_enumerable = 1; }
    *tab = t; *n = (uint32_t)len;
    return 0;
}
static JSClassExoticMethods live_exotic = { .get_own_property = live_own, .get_own_property_names = live_names };
static void live_free(JSRuntime *r, JSValue v) { struct live *l = JS_GetOpaque(v, live_class); (void)r; if (l) { free(l->list); free(l->sel); free(l); } }
static const JSClassDef live_def = { "HTMLCollection", .finalizer = live_free, .exotic = &live_exotic };
/* __live(node, kind, selector, prototype) */
static JSValue g_live(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    struct dom_node *n = argc > 3 ? node(argv[0]) : 0;
    if (!n) return JS_ThrowTypeError(ctx, "not a node");
    int32_t kind = 0;
    JS_ToInt32(ctx, &kind, argv[1]);
    struct live *l = calloc(1, sizeof *l);
    if (!l) return JS_ThrowOutOfMemory(ctx);
    l->n = n; l->kind = kind; l->version = -1;
    if (kind >= LIVE_TAG) {
        const char *s = JS_ToCString(ctx, argv[2]);
        if (s && (l->sel = malloc(strlen(s) + 1))) strcpy(l->sel, s);
        JS_FreeCString(ctx, s);
        if (!l->sel) { free(l); return JS_ThrowOutOfMemory(ctx); }
    }
    JSValue o = JS_NewObjectProtoClass(ctx, argv[3], live_class);
    if (JS_IsException(o)) { free(l->sel); free(l); return o; }
    JS_SetOpaque(o, l);
    return o;
}
static JSValue g_liveLength(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc;
    struct live *l = live_now(ctx, argv[0]);
    return JS_NewInt32(ctx, l ? l->len : 0);
}
static JSValue get_childElementCount(JSContext *ctx, JSValueConst this_val) {
    THIS_NODE;
    int k = 0;
    for (struct dom_node *c = n->first; c; c = c->next) k += c->type == DOM_ELEMENT;
    return JS_NewInt32(ctx, k);
}
/* el.outerHTML = "...": what's in the string takes the element's place. */
static JSValue set_outerHTML(JSContext *ctx, JSValueConst this_val, JSValueConst v) {
    THIS_NODE;
    struct js_page *p = page_of(ctx);
    if (!n->parent || n->parent == p->graveyard) return JS_UNDEFINED;
    if (n->parent->type == DOM_DOCUMENT) return JS_ThrowTypeError(ctx, "can't replace the page's top element");
    size_t len;
    const char *s = JS_ToCStringLen(ctx, &len, v);
    if (!s) return JS_EXCEPTION;
    struct dom_node *t = dom_new(DOM_ELEMENT, n->parent->tag);
    if (t) {
        dom_set_inner_html(t, s, (long)len, p->graveyard);
        styles_maybe(ctx, n); styles_maybe(ctx, t);
        int shown = in_page(ctx, n);
        while (t->first) { struct dom_node *k = t->first; dom_remove(k); dom_insert_before(n->parent, k, n); if (shown) css_touch_child(k, 1); }
        dom_free(t);
        if (shown) css_touch_child(n, 0);
        dom_remove(n);
        dom_append(p->graveyard, n);
    }
    JS_FreeCString(ctx, s);
    moved(ctx, 1);
    return JS_UNDEFINED;
}

/* ---------- Selectors ---------- */
static JSValue fn_matches(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE; (void)argc;
    const char *s = JS_ToCString(ctx, argv[0]);
    if (!s) return JS_EXCEPTION;
    int r = css_matches(n, s);
    JS_FreeCString(ctx, s);
    return JS_NewBool(ctx, r == 1);
}
static JSValue fn_querySelectorAll(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE; (void)argc;
    const char *s = JS_ToCString(ctx, argv[0]);
    if (!s) return JS_EXCEPTION;
    static struct dom_node *found[20000];
    int k = css_query(n, s, found, 20000);
    JS_FreeCString(ctx, s);
    JSValue a = JS_NewArray(ctx);
    for (int i = 0; i < k; i++) JS_SetPropertyUint32(ctx, a, (uint32_t)i, wrap(ctx, found[i]));
    return a;
}
static JSValue fn_querySelector(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE; (void)argc;
    const char *s = JS_ToCString(ctx, argv[0]);
    if (!s) return JS_EXCEPTION;
    struct dom_node *found[1];
    int k = css_query(n, s, found, 1);
    JS_FreeCString(ctx, s);
    return k > 0 ? wrap(ctx, found[0]) : JS_NULL;
}
static JSValue fn_rect(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE; (void)argc; (void)argv;
    int r[8] = { 0 };                                          /* (the box; how far what's drawn in it goes; the room inside its border and padding) */
    struct js_page *p = page_of(ctx);
    if (js_hooks.fresh && p->version != p->laid && js_hooks.fresh(1)) p->laid = p->styled = p->version;
    if (js_hooks.rect) js_hooks.rect(n, r);
    int sy = scroll_seen;
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "x", JS_NewInt32(ctx, r[0]));
    JS_SetPropertyStr(ctx, o, "y", JS_NewInt32(ctx, r[1] - sy));
    JS_SetPropertyStr(ctx, o, "left", JS_NewInt32(ctx, r[0]));
    JS_SetPropertyStr(ctx, o, "top", JS_NewInt32(ctx, r[1] - sy));
    JS_SetPropertyStr(ctx, o, "width", JS_NewInt32(ctx, r[2]));
    JS_SetPropertyStr(ctx, o, "height", JS_NewInt32(ctx, r[3]));
    JS_SetPropertyStr(ctx, o, "__w", JS_NewInt32(ctx, r[4]));
    JS_SetPropertyStr(ctx, o, "__h", JS_NewInt32(ctx, r[5]));
    JS_SetPropertyStr(ctx, o, "__cw", JS_NewInt32(ctx, r[6]));
    JS_SetPropertyStr(ctx, o, "__ch", JS_NewInt32(ctx, r[7]));
    JS_SetPropertyStr(ctx, o, "right", JS_NewInt32(ctx, r[0] + r[2]));
    JS_SetPropertyStr(ctx, o, "bottom", JS_NewInt32(ctx, r[1] - sy + r[3]));
    return o;
}
static JSValue fn_computedDisplay(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE; (void)argc; (void)argv;
    static const char *const names[] = { "inline", "block", "inline-block", "list-item", "table", "table-row-group", "table-row", "table-cell", "flex", "none" };
    struct js_page *p = page_of(ctx);
    if (js_hooks.fresh && p->version != p->laid && p->version != p->styled && js_hooks.fresh(0)) p->styled = p->version;
    if (!n->style) return str(ctx, "inline");
    int d = n->style->display;
    return str(ctx, d >= 0 && d <= 9 ? names[d] : "block");
}

/* document.createElement and friends (on the document node) */
static JSValue fn_createElement(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc;
    const char *t = JS_ToCString(ctx, argv[0]);
    if (!t) return JS_EXCEPTION;
    struct dom_node *n = dom_new(DOM_ELEMENT, t);
    JS_FreeCString(ctx, t);
    if (!n) return JS_ThrowOutOfMemory(ctx);
    dom_append(page_of(ctx)->graveyard, n);
    return wrap(ctx, n);
}
static JSValue fn_createTextNode(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc;
    size_t len;
    const char *t = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!t) return JS_EXCEPTION;
    struct dom_node *n = dom_new_text(t, (long)len);
    JS_FreeCString(ctx, t);
    if (!n) return JS_ThrowOutOfMemory(ctx);
    dom_append(page_of(ctx)->graveyard, n);
    return wrap(ctx, n);
}
static JSValue fn_createComment(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    JSValue v = fn_createTextNode(ctx, this_val, argc, argv);
    struct dom_node *n = JS_IsObject(v) ? node(v) : 0;
    if (n) n->type = DOM_COMMENT;
    return v;
}
static JSValue fn_getElementById(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE; (void)argc;
    const char *id = JS_ToCString(ctx, argv[0]);
    if (!id) return JS_EXCEPTION;
    struct dom_node *f = dom_by_id(n, id);
    JS_FreeCString(ctx, id);
    return wrap(ctx, f);
}

static const JSCFunctionListEntry node_funcs[] = {
    JS_CGETSET_DEF("nodeType", get_nodeType, NULL),
    JS_CGETSET_DEF("nodeName", get_nodeName, NULL),
    JS_CGETSET_DEF("tagName", get_nodeName, NULL),
    JS_CGETSET_DEF("parentNode", get_parentNode, NULL),
    JS_CGETSET_DEF("firstChild", get_firstChild, NULL),
    JS_CGETSET_DEF("lastChild", get_lastChild, NULL),
    JS_CGETSET_DEF("nextSibling", get_nextSibling, NULL),
    JS_CGETSET_DEF("previousSibling", get_previousSibling, NULL),
    JS_CGETSET_DEF("textContent", get_textContent, set_textContent),
    JS_CGETSET_DEF("innerHTML", get_innerHTML, set_innerHTML),
    JS_CGETSET_DEF("outerHTML", get_outerHTML, set_outerHTML),
    JS_CGETSET_DEF("childElementCount", get_childElementCount, NULL),
    JS_CGETSET_DEF("value", get_value, set_value),
    JS_CGETSET_DEF("checked", get_checked, set_checked),
    JS_CGETSET_DEF("data", get_data, set_textContent),
    JS_CGETSET_DEF("nodeValue", get_data, set_textContent),
    JS_CFUNC_DEF("getAttribute", 1, fn_getAttribute),
    JS_CFUNC_DEF("setAttribute", 2, fn_setAttribute),
    JS_CFUNC_DEF("removeAttribute", 1, fn_removeAttribute),
    JS_CFUNC_DEF("__attrNames", 0, fn_attrNames),
    JS_CFUNC_DEF("appendChild", 1, fn_appendChild),
    JS_CFUNC_DEF("insertBefore", 2, fn_insertBefore),
    JS_CFUNC_DEF("removeChild", 1, fn_removeChild),
    JS_CFUNC_DEF("replaceChild", 2, fn_replaceChild),
    JS_CFUNC_DEF("cloneNode", 1, fn_cloneNode),
    JS_CFUNC_DEF("contains", 1, fn_contains),
    JS_CFUNC_DEF("matches", 1, fn_matches),
    JS_CFUNC_DEF("querySelectorAll", 1, fn_querySelectorAll),
    JS_CFUNC_DEF("querySelector", 1, fn_querySelector),
    JS_CFUNC_DEF("getBoundingClientRect", 0, fn_rect),
    JS_CFUNC_DEF("__display", 0, fn_computedDisplay),
    JS_CFUNC_DEF("createElement", 1, fn_createElement),
    JS_CFUNC_DEF("createTextNode", 1, fn_createTextNode),
    JS_CFUNC_DEF("createComment", 1, fn_createComment),
    JS_CFUNC_DEF("getElementById", 1, fn_getElementById),
};

/* ---------- The world outside: timers, dialogs, network ---------- */
static JSValue g_setTimer(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    struct js_page *p = page_of(ctx);
    if (argc < 3) return JS_UNDEFINED;
    int32_t ms = 0, repeat = 0;
    JS_ToInt32(ctx, &ms, argv[1]);
    JS_ToInt32(ctx, &repeat, argv[2]);
    if (ms < 0) ms = 0;
    if (repeat && ms < 10) ms = 10;
    if (p->ntimers == p->timers_room) {
        int room = p->timers_room ? p->timers_room * 2 : 16;
        struct timer *m = realloc(p->timers, (size_t)room * sizeof *m);
        if (!m) return JS_ThrowOutOfMemory(ctx);
        p->timers = m; p->timers_room = room;
    }
    if (p->ntimers >= 5000) return JS_NewInt32(ctx, 0);       /* (a page making endless timers) */
    struct timer *t = &p->timers[p->ntimers++];
    t->id = ++p->next_id;
    t->due = uptime_ms() + ms;
    t->every = repeat ? ms : 0;
    t->fn = JS_DupValue(ctx, argv[0]);
    t->args = argc > 3 ? JS_DupValue(ctx, argv[3]) : JS_UNDEFINED;
    return JS_NewInt32(ctx, t->id);
}
static JSValue g_clearTimer(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc;
    struct js_page *p = page_of(ctx);
    int32_t id = 0;
    JS_ToInt32(ctx, &id, argv[0]);
    for (int i = 0; i < p->ntimers; i++)
        if (p->timers[i].id == id) {
            JS_FreeValue(ctx, p->timers[i].fn); JS_FreeValue(ctx, p->timers[i].args);
            p->timers[i] = p->timers[--p->ntimers];
            break;
        }
    return JS_UNDEFINED;
}
static JSValue g_log(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    int32_t level = 0;
    if (argc > 1) JS_ToInt32(ctx, &level, argv[0]);
    const char *s = JS_ToCString(ctx, argv[argc > 1 ? 1 : 0]);
    if (s && js_hooks.console) js_hooks.console(level, s);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}
static JSValue g_alert(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    const char *s = argc ? JS_ToCString(ctx, argv[0]) : 0;
    long left = deadline - uptime_ms();
    if (js_hooks.alert) js_hooks.alert(s ? s : "");
    deadline = uptime_ms() + left;                          /* (time spent answering doesn't count) */
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}
static JSValue g_confirm(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    const char *s = argc ? JS_ToCString(ctx, argv[0]) : 0;
    long left = deadline - uptime_ms();
    int r = js_hooks.confirm ? js_hooks.confirm(s ? s : "") : 0;
    deadline = uptime_ms() + left;
    JS_FreeCString(ctx, s);
    return JS_NewBool(ctx, r);
}
static JSValue g_prompt(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    const char *s = argc ? JS_ToCString(ctx, argv[0]) : 0, *d = argc > 1 ? JS_ToCString(ctx, argv[1]) : 0;
    char answer[256];
    snprintf(answer, sizeof answer, "%s", d ? d : "");
    long left = deadline - uptime_ms();
    int r = js_hooks.prompt ? js_hooks.prompt(s ? s : "", answer, sizeof answer) : 0;
    deadline = uptime_ms() + left;
    JS_FreeCString(ctx, s); JS_FreeCString(ctx, d);
    return r ? str(ctx, answer) : JS_NULL;
}
static JSValue g_navigate(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    struct js_page *p = page_of(ctx);
    const char *u = JS_ToCString(ctx, argv[0]);
    if (!u) return JS_EXCEPTION;
    char to[1100];
    if (web_resolve(p->url, u, to, sizeof to) && (starts_with_http(to))) {
        snprintf(p->nav, sizeof p->nav, "%s", to);
        p->nav_replace = argc > 1 && JS_ToBool(ctx, argv[1]) > 0;
    }
    JS_FreeCString(ctx, u);
    return JS_UNDEFINED;
}
/* (Ed10 V9) */
static JSValue g_focusHere(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)ctx;
    if (js_hooks.focus) js_hooks.focus(argc > 0 && JS_IsObject(argv[0]) ? node(argv[0]) : 0);
    return JS_UNDEFINED;
}
static JSValue g_submitForm(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)ctx;
    struct dom_node *f = argc > 0 && JS_IsObject(argv[0]) ? node(argv[0]) : 0;
    if (f && js_hooks.submit) js_hooks.submit(f, argc > 1 && JS_IsObject(argv[1]) ? node(argv[1]) : 0);
    return JS_UNDEFINED;
}
static JSValue g_url(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { (void)this_val; (void)argc; (void)argv; return str(ctx, page_of(ctx)->url); }
/* (Ed10 V9) __picture(img): [has it finished loading, its width, its height] */
static JSValue g_picture(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    struct dom_node *n = argc > 0 ? node(argv[0]) : 0;
    const char *src = n ? dom_attr(n, "src") : 0;
    JSValue a = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, a, 0, JS_NewBool(ctx, n && (n->image_state >= 2 || ((!src || !*src) && !dom_attr(n, "srcset")))));
    JS_SetPropertyUint32(ctx, a, 1, JS_NewInt32(ctx, n && n->image ? n->image->width : 0));
    JS_SetPropertyUint32(ctx, a, 2, JS_NewInt32(ctx, n && n->image ? n->image->height : 0));
    return a;
}
static JSValue g_now(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { (void)this_val; (void)argc; (void)argv; return JS_NewFloat64(ctx, (double)uptime_ms()); }
static JSValue g_fetch(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    struct js_page *p = page_of(ctx);
    const char *u = JS_ToCString(ctx, argv[0]);
    const char *m = argc > 1 ? JS_ToCString(ctx, argv[1]) : 0;
    const char *b = argc > 2 && !JS_IsNull(argv[2]) && !JS_IsUndefined(argv[2]) ? JS_ToCString(ctx, argv[2]) : 0;
    const char *h = argc > 3 && JS_IsString(argv[3]) ? JS_ToCString(ctx, argv[3]) : 0;   /* (Ed10 V9) "name: value\n"... */
    JSValue out = JS_NULL;
    char to[1100];
    if (u && web_resolve(p->url, u, to, sizeof to) && starts_with_http(to) && js_hooks.fetch) {
        char *text = 0, type[100] = "";
        long len = 0;
        int status = 0;
        long left = deadline - uptime_ms();
        int how = 0;
        if (argc > 4) JS_ToInt32(ctx, &how, argv[4]);
        int r = js_hooks.fetch(to, m ? m : "GET", b, h ? h : "", how, &text, &len, &status, type, sizeof type);
        deadline = uptime_ms() + left;
        out = JS_NewArray(ctx);
        JS_SetPropertyUint32(ctx, out, 0, JS_NewInt32(ctx, r ? 0 : status));
        JS_SetPropertyUint32(ctx, out, 1, text ? JS_NewStringLen(ctx, text, (size_t)len) : str(ctx, ""));
        JS_SetPropertyUint32(ctx, out, 2, str(ctx, type));
        JS_SetPropertyUint32(ctx, out, 3, str(ctx, to));
        JS_SetPropertyUint32(ctx, out, 4, JS_NewBool(ctx, r == 2));
        free(text);
    }
    JS_FreeCString(ctx, u); JS_FreeCString(ctx, m); JS_FreeCString(ctx, b); JS_FreeCString(ctx, h);
    return out;
}
static JSValue g_cookie(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (argc > 0) {
        const char *v = JS_ToCString(ctx, argv[0]);
        if (v && js_hooks.cookie_set) js_hooks.cookie_set(v);
        JS_FreeCString(ctx, v);
        return JS_UNDEFINED;
    }
    char c[4096] = "";
    if (js_hooks.cookie_get) js_hooks.cookie_get(c, sizeof c);
    return str(ctx, c);
}
static JSValue g_scroll(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (argc > 0) {
        int32_t y = 0;
        JS_ToInt32(ctx, &y, argv[0]);
        if (js_hooks.scroll && y != scroll_seen) { js_hooks.scroll(y); if (js_hooks.scroll_y) scroll_seen = js_hooks.scroll_y(); }   /* (putting it back where it was isn't undoing yours) */
        return JS_UNDEFINED;
    }
    return JS_NewInt32(ctx, scroll_seen);
}
static JSValue g_viewport(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    int w = 800, h = 600;
    if (js_hooks.viewport) js_hooks.viewport(&w, &h);
    JSValue a = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, a, 0, JS_NewInt32(ctx, w));
    JS_SetPropertyUint32(ctx, a, 1, JS_NewInt32(ctx, h));
    return a;
}
/* (Ed10 V5) for crypto.getRandomValues: n random bytes, as an array of numbers */
static JSValue g_randomBytes(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc;
    int32_t n = 0;
    JS_ToInt32(ctx, &n, argv[0]);
    if (n < 0 || n > 65536) return JS_ThrowRangeError(ctx, "at most 65536 random bytes at once");
    unsigned char *b = malloc((size_t)n + 1);
    if (!b) return JS_ThrowOutOfMemory(ctx);
    static int warned;
    for (int at = 0; at < n; at += 4096) {             /* (4096 at a time) */
        int k = n - at < 4096 ? n - at : 4096;
        if (random_bytes(b + at, k) < 0) {             /* no generator in this CPU: a weak stand-in, and a warning */
            for (int i = 0; i < k; i++) b[at + i] = (unsigned char)(random_number() ^ (unsigned)uptime_ms());
            if (!warned && js_hooks.console) { warned = 1; js_hooks.console(1, "This computer's CPU has no random number generator: crypto.getRandomValues isn't secure here."); }
        }
    }
    JSValue a = JS_NewArray(ctx);
    for (int i = 0; i < n; i++) JS_SetPropertyUint32(ctx, a, (uint32_t)i, JS_NewInt32(ctx, b[i]));
    free(b);
    return a;
}
/* Does a media query hold? The same answer the stylesheets get. */
static JSValue g_media(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc;
    const char *q = JS_ToCString(ctx, argv[0]);
    if (!q) return JS_EXCEPTION;
    int w = 1280, h = 720;
    if (js_hooks.viewport) js_hooks.viewport(&w, &h);
    int ok = css_media(q, w);
    JS_FreeCString(ctx, q);
    return JS_NewBool(ctx, ok);
}
static JSValue g_changed(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { (void)this_val; (void)argc; (void)argv; css_touch_all(); changed(ctx); return JS_UNDEFINED; }

/* ---------- (Ed10 V9) Which word comes first: localeCompare and Intl.Collator ----------
   As other browsers have it for most languages: punctuation, then digits, then letters; capitals and accents
   count only if the words are otherwise the same (a, A, á, b). The engine's own went by the characters'
   numbers (B before a), and was slow: CNN's page compares hundreds of thousands of dates. */
enum { CMP_NO_ACCENT = 1, CMP_NO_CASE = 2, CMP_NUMERIC = 4, CMP_UPPER = 8 };
static const char accented[] = "AAAAAAACEEEEIIIIDNOOOOO\1OUUUUYTsaaaaaaaceeeeiiiidnooooo\1ouuuuyty"      /* U+00C0 on: the letter under the accent */
    "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiIiJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
static unsigned next_code(const unsigned char **p, const unsigned char *e) {
    unsigned c = *(*p)++;
    int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (more) c &= 0x3Fu >> more;
    while (more-- && *p < e && (**p & 0xC0) == 0x80) c = c << 6 | (*(*p)++ & 0x3Fu);
    return c;
}
/* A character's place: its letter (0: an accent on its own), its accent, a capital or not. */
static int is_mark(unsigned c) { return c >= 0x300 && c < 0x370; }
static unsigned place_of(unsigned c, unsigned *accent, unsigned *upper) {
    static unsigned char first[128];
    if (!first['a']) {
        static const char order[] = " _-,;:!?.'\"()[]{}@*/\\&#%`^+<=>|~$0123456789";
        for (int i = 0; i < 128; i++) first[i] = (unsigned char)(i < 32 ? i + 1 : 127);
        for (int i = 0; order[i]; i++) first[(int)order[i]] = (unsigned char)(i < 33 ? 33 + i : 47 + i);
        for (int i = 0; i < 26; i++) first['a' + i] = first['A' + i] = (unsigned char)(90 + i);
    }
    *accent = *upper = 0;
    if (is_mark(c)) { *accent = c; return 0; }
    if (c == 0xA0) c = ' ';                                     /* the signs of typeset words: with the plain ones they stand for */
    else if (c == 0x2018 || c == 0x2019) c = '\'';
    else if (c == 0x201C || c == 0x201D || c == 0xAB || c == 0xBB) c = '"';
    else if (c >= 0x2010 && c <= 0x2015) c = '-';
    else if ((c > 0xA0 && c < 0xC0 && c != 0xAA && c != 0xB5 && c != 0xBA) || (c >= 0x2000 && c < 0x2070)) return 79;     /* (before the digits) */
    if (c >= 0xC0 && c < 0x180 && accented[c - 0xC0] > 1) { *accent = c; c = (unsigned char)accented[c - 0xC0]; if (c >= 'A' && c <= 'Z') *accent = *accent == 0x178 ? 0xFF : *accent + (*accent < 0x100 ? 32 : 1); }   /* (as the small one's) */
    if (c >= 0x180) {                                           /* Greek, Cyrillic and the rest: by their numbers, small and capital together */
        uint32_t small[3];
        if (lre_case_conv(small, c, 1) == 1 && small[0] != c) { *upper = 1; c = small[0]; }
    }
    if (c >= 0x80) return 1000 + c;
    *upper = c >= 'A' && c <= 'Z';
    return first[c];
}
static int compare_words(const char *x, size_t xl, const char *y, size_t yl, int how) {
    const unsigned char *a = (const unsigned char *)x, *ae = a + xl, *b = (const unsigned char *)y, *be = b + yl;
    if (xl == yl && !memcmp(x, y, xl)) return 0;
    int accents = 0, capitals = 0;                              /* the first difference of each kind */
    for (;;) {
        unsigned pa = 0, pb = 0, ca = 0, cb = 0, ua = 0, ub = 0, t, u;
        for (const unsigned char *k = a; k < ae && *k >= 0xCC && *k <= 0xCD && is_mark(t = next_code(&k, ae)); a = k) ca = ca * 31 + t;   /* accents on the letter before */
        for (const unsigned char *k = b; k < be && *k >= 0xCC && *k <= 0xCD && is_mark(t = next_code(&k, be)); b = k) cb = cb * 31 + t;
        if (!accents && ca != cb) accents = ca < cb ? -1 : 1;
        ca = cb = 0;
        if ((how & CMP_NUMERIC) && a < ae && b < be && *a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {   /* "10" after "9" */
            while (a < ae && *a == '0') a++;
            while (b < be && *b == '0') b++;
            const unsigned char *as = a, *bs = b;
            while (a < ae && *a >= '0' && *a <= '9') a++;
            while (b < be && *b >= '0' && *b <= '9') b++;
            if (a - as != b - bs) return a - as < b - bs ? -1 : 1;
            int d = memcmp(as, bs, (size_t)(a - as));
            if (d) return d < 0 ? -1 : 1;
            continue;
        }
        while (a < ae && !(pa = place_of(*a < 0x80 ? *a++ : next_code(&a, ae), &t, &u))) ca = ca * 31 + t;       /* (accents before the first letter) */
        if (pa) { ca = ca * 31 + t; ua = u; }
        while (b < be && !(pb = place_of(*b < 0x80 ? *b++ : next_code(&b, be), &t, &u))) cb = cb * 31 + t;
        if (pb) { cb = cb * 31 + t; ub = u; }
        if (pa != pb) return pa < pb ? -1 : 1;                  /* (0: the end) */
        if (!accents && ca != cb) accents = ca < cb ? -1 : 1;
        if (!capitals && ua != ub) capitals = (ua < ub) == !(how & CMP_UPPER) ? -1 : 1;
        if (!pa) break;
    }
    return accents && !(how & CMP_NO_ACCENT) ? accents : how & CMP_NO_CASE ? 0 : capitals;
}
/* What Collator's options say: numeric, sensitivity (base, accent, case, variant), caseFirst. */
static int compare_how(JSContext *ctx, JSValueConst o) {
    int how = 0;
    if (!JS_IsObject(o)) return 0;
    JSValue v = JS_GetPropertyStr(ctx, o, "numeric");
    if (JS_IsException(v)) return -1;
    if (JS_ToBool(ctx, v) > 0) how |= CMP_NUMERIC;
    JS_FreeValue(ctx, v);
    static const char *const names[] = { "sensitivity", "caseFirst" };
    for (int i = 0; i < 2; i++) {
        v = JS_GetPropertyStr(ctx, o, names[i]);
        if (JS_IsException(v)) return -1;
        const char *s = JS_IsUndefined(v) ? 0 : JS_ToCString(ctx, v);
        if (s) how |= i ? (!strcmp(s, "upper") ? CMP_UPPER : 0) : !strcmp(s, "base") ? CMP_NO_ACCENT | CMP_NO_CASE : !strcmp(s, "accent") ? CMP_NO_CASE : !strcmp(s, "case") ? CMP_NO_ACCENT : 0;
        int bad = !s && !JS_IsUndefined(v);
        JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, v);
        if (bad) return -1;
    }
    return how;
}
/* Letters with their accents apart (as a Mac names files) put together, so both ways of writing them are the
   same. 0 = nothing to do (or no memory); else a new string, to be freed. */
static void *plain_realloc(void *o, void *p, size_t n) { (void)o; if (n) return realloc(p, n); free(p); return 0; }
static char *joined(const char *s, size_t *l) {
    const unsigned char *p = (const unsigned char *)s, *e = p + *l;
    int marks = 0, n = 0;
    for (const unsigned char *k = p; k + 1 < e && !marks; k++) marks = *k == 0xCC || (*k == 0xCD && k[1] < 0xB0);
    if (!marks || *l > 1000000) return 0;
    uint32_t *in = malloc(*l * sizeof *in), *out = 0;
    if (!in) return 0;
    while (p < e) in[n++] = next_code(&p, e);
    int m = unicode_normalize(&out, in, n, UNICODE_NFC, 0, plain_realloc);
    char *to = m > 0 ? malloc((size_t)m * 4 + 1) : 0;
    size_t at = 0;
    for (int i = 0; to && i < m; i++) {
        unsigned c = out[i];
        if (c < 0x80) to[at++] = (char)c;
        else if (c < 0x800) { to[at++] = (char)(0xC0 | c >> 6); to[at++] = (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { to[at++] = (char)(0xE0 | c >> 12); to[at++] = (char)(0x80 | (c >> 6 & 63)); to[at++] = (char)(0x80 | (c & 63)); }
        else { to[at++] = (char)(0xF0 | (c >> 18 & 7)); to[at++] = (char)(0x80 | (c >> 12 & 63)); to[at++] = (char)(0x80 | (c >> 6 & 63)); to[at++] = (char)(0x80 | (c & 63)); }
    }
    free(in); free(out);
    if (to) *l = at;
    return to;
}
static JSValue compare_values(JSContext *ctx, JSValueConst x, JSValueConst y, int how) {
    size_t al, bl;
    const char *a = JS_ToCStringLen(ctx, &al, x);
    if (!a) return JS_EXCEPTION;
    const char *b = JS_ToCStringLen(ctx, &bl, y);
    if (!b) { JS_FreeCString(ctx, a); return JS_EXCEPTION; }
    char *a2 = joined(a, &al), *b2 = joined(b, &bl);
    int d = compare_words(a2 ? a2 : a, al, b2 ? b2 : b, bl, how);
    free(a2); free(b2);
    JS_FreeCString(ctx, a); JS_FreeCString(ctx, b);
    return JS_NewInt32(ctx, d);
}
static JSValue s_localeCompare(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (JS_IsNull(this_val) || JS_IsUndefined(this_val)) return JS_ThrowTypeError(ctx, "localeCompare of nothing");
    int how = argc > 2 ? compare_how(ctx, argv[2]) : 0;
    if (how < 0) return JS_EXCEPTION;
    return compare_values(ctx, this_val, argc > 0 ? argv[0] : JS_UNDEFINED, how);
}
/* __collate(options) says how; __collate(a, b, how) compares. */
static JSValue g_collate(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    int how = 0;
    if (argc < 3) { how = argc > 0 ? compare_how(ctx, argv[0]) : 0; return how < 0 ? JS_EXCEPTION : JS_NewInt32(ctx, how); }
    if (JS_ToInt32(ctx, &how, argv[2])) return JS_EXCEPTION;
    return compare_values(ctx, argv[0], argv[1], how);
}

static const JSCFunctionListEntry global_funcs[] = {
    JS_CFUNC_DEF("__setTimer", 4, g_setTimer),
    JS_CFUNC_DEF("__live", 4, g_live),
    JS_CFUNC_DEF("__liveLength", 1, g_liveLength),
    JS_CFUNC_DEF("__clearTimer", 1, g_clearTimer),
    JS_CFUNC_DEF("__log", 2, g_log),
    JS_CFUNC_DEF("alert", 1, g_alert),
    JS_CFUNC_DEF("confirm", 1, g_confirm),
    JS_CFUNC_DEF("prompt", 2, g_prompt),
    JS_CFUNC_DEF("__navigate", 2, g_navigate),
    JS_CFUNC_DEF("__url", 0, g_url),
    JS_CFUNC_DEF("__focusHere", 1, g_focusHere),
    JS_CFUNC_DEF("__submitForm", 2, g_submitForm),
    JS_CFUNC_DEF("__now", 0, g_now),
    JS_CFUNC_DEF("__picture", 1, g_picture),
    JS_CFUNC_DEF("__fetch", 5, g_fetch),
    JS_CFUNC_DEF("__cookie", 1, g_cookie),
    JS_CFUNC_DEF("__scroll", 1, g_scroll),
    JS_CFUNC_DEF("__viewport", 0, g_viewport),
    JS_CFUNC_DEF("__media", 1, g_media),
    JS_CFUNC_DEF("__collate", 0, g_collate),
    JS_CFUNC_DEF("__changed", 0, g_changed),
    JS_CFUNC_DEF("__randomBytes", 1, g_randomBytes),
};

/* ---------- Running code ---------- */
/* Where a stopped script was: the source around its innermost two places in
   the running script, so about:console shows the loop itself. */
static void show_place(struct js_page *p, const char *stack) {
    if (!js_hooks.console) return;
    const char *code = now_code, *name = now_name;
    long len = now_len;
    char page_name[40];
    if (!code) {                                               /* (Ed10 V9) a timer or an event: which of the page's own scripts is it in? */
        const char *f = strstr(stack, "(script ");
        int k = f ? atoi(f + 8) : 0;
        struct dom_node *s = k > 0 && k <= p->ncoded ? p->coded[k - 1] : 0;
        if (!s || !s->first || !s->first->text) return;
        snprintf(page_name, sizeof page_name, "script %d in the page", k);
        code = s->first->text; len = (long)strlen(code); name = page_name;
    }
    size_t nl = strlen(name);
    int shown = 0;
    for (const char *s = stack; s && shown < 2; s = strchr(s, '\n'), s = s ? s + 1 : 0) {
        const char *e = strchr(s, '\n'), *f = strstr(s, name);          /* "    at name (file:line:column)" */
        if (!f || (e && f > e) || f == s || f[-1] != '(' || f[nl] != ':') continue;
        char *q;
        long line = strtol(f + nl + 1, &q, 10), col = *q == ':' ? strtol(q + 1, 0, 10) : 1, at = 0;
        for (long k = 1; k < line && at < len; at++) if (code[at] == '\n') k++;
        for (long k = 1; k < col && at < len && code[at] != '\n'; k++)      /* (columns count characters, not bytes) */
            do at++; while (at < len && ((unsigned char)code[at] & 0xC0) == 0x80);
        long a = at > 300 ? at - 300 : 0, b = at + 300 < len ? at + 300 : len;
        while (a < at && ((unsigned char)code[a] & 0xC0) == 0x80) a++;
        while (b > at && b < len && ((unsigned char)code[b] & 0xC0) == 0x80) b--;
        char m[680];
        int n = snprintf(m, sizeof m, "  its code at %ld:%ld: ", line, col);
        for (long i = a; i < b && n < (int)sizeof m - 8; i++) {
            if (i == at) { memcpy(m + n, ">>>", 3); n += 3; }
            m[n++] = (unsigned char)code[i] < ' ' ? ' ' : code[i];
        }
        m[n] = 0;
        js_hooks.console(0, m);
        shown++;
    }
}
/* A script ran past its time: say so, and where (it may catch the error and say nothing). */
static JSContext *running;
static void late(void) {
    if (!running || !js_hooks.console) return;
    JSContext *ctx = running;
    JSValue e = JS_CallConstructor(ctx, page_of(ctx)->error, 0, 0);    /* (one made this way knows where it is) */
    if (JS_IsException(e)) JS_FreeValue(ctx, JS_GetException(ctx));
    JSValue stack = JS_IsObject(e) ? JS_GetPropertyStr(ctx, e, "stack") : JS_UNDEFINED;
    const char *st = JS_IsUndefined(stack) ? 0 : JS_ToCString(ctx, stack);
    char m[1000];
    snprintf(m, sizeof m, "a script took too long, and was stopped at%s%.900s", st ? "\n" : "", st ? st : " (not known)");
    js_hooks.console(2, m);
    if (st) show_place(page_of(ctx), st);
    JS_FreeCString(ctx, st);
    JS_FreeValue(ctx, stack); JS_FreeValue(ctx, e);
}
/* Its time starts now. */
static void start_clock(JSContext *ctx) { running = ctx; deadline = uptime_ms() + SCRIPT_MS; chances = SECOND_CHANCES; }
static void report(JSContext *ctx, const char *where) {
    struct js_page *p = page_of(ctx);
    JSValue e = JS_GetException(ctx);
    const char *s = JS_ToCString(ctx, e);
    JSValue stack = JS_IsObject(e) ? JS_GetPropertyStr(ctx, e, "stack") : JS_UNDEFINED;
    const char *st = JS_IsUndefined(stack) ? 0 : JS_ToCString(ctx, stack);
    char m[1400];
    snprintf(m, sizeof m, "%s: %s%s%.900s", where, s ? s : "error", st ? "\n" : "", st ? st : "");
    if (js_hooks.console) js_hooks.console(2, m);
    if (st && s && strstr(s, "interrupted")) show_place(p, st);
    JS_FreeCString(ctx, s); JS_FreeCString(ctx, st);
    JS_FreeValue(ctx, stack); JS_FreeValue(ctx, e);
    p->errors++;
}

static void jobs(JSContext *ctx) {
    JSContext *c;
    for (int i = 0; i < 100000; i++) {
        int r = JS_ExecutePendingJob(rt, &c);
        if (r <= 0) { if (r < 0) report(c, "a promise"); break; }
    }
    (void)ctx;
}

/* A script, read (not run yet: JS_EvalFunction does that). */
static JSValue compiled(JSContext *ctx, const char *code, long len, const char *name, int type) {
    if (js_hooks.reading) js_hooks.reading(1);
    JSValue v = JS_Eval(ctx, code, (size_t)len, name, type | JS_EVAL_FLAG_COMPILE_ONLY);
    if (js_hooks.reading) js_hooks.reading(0);
    return v;
}
static void run(struct js_page *p, const char *code, long len, const char *name) {
    long t0 = uptime_ms();
    start_clock(p->ctx);
    now_code = code; now_len = len; now_name = name;
    JSValue v = compiled(p->ctx, code, len, name, JS_EVAL_TYPE_GLOBAL);
    if (!JS_IsException(v)) v = JS_EvalFunction(p->ctx, v);
    if (JS_IsException(v)) report(p->ctx, name);
    JS_FreeValue(p->ctx, v);
    jobs(p->ctx);
    now_code = now_name = 0;
    long took = uptime_ms() - t0;
    if (took >= 500 && js_hooks.console) {             /* (Ed10 V5) which scripts are slow */
        char m[300];
        snprintf(m, sizeof m, "%ld ms, %ld KB: %.200s", took, len / 1024, name);
        js_hooks.console(1, m);
    }
}

/* ---------- Module scripts (Ed10 V5) ---------- */
/* import "x": x found from the importing script's address (or the page's). */
static char *mod_normalize(JSContext *ctx, const char *base, const char *name, void *opaque) {
    (void)opaque;
    struct js_page *p = page_of(ctx);
    /* The import map first: an exact name, or the longest "prefix/". */
    int best = -1;
    size_t best_len = 0;
    for (int i = 0; i < p->nim; i++) {
        size_t kl = strlen(p->im_key[i]);
        if (!strcmp(name, p->im_key[i])) { best = i; best_len = kl; break; }
        if (kl && p->im_key[i][kl - 1] == '/' && !strncmp(name, p->im_key[i], kl) && kl > best_len) { best = i; best_len = kl; }
    }
    if (best >= 0) {
        char mapped[1100], to[1100];
        snprintf(mapped, sizeof mapped, "%s%s", p->im_val[best], name + best_len);
        if (web_resolve(p->url, mapped, to, sizeof to) && starts_with_http(to)) return js_strdup(ctx, to);
    }
    if (!(name[0] == '/' || !strncmp(name, "./", 2) || !strncmp(name, "../", 3) || starts_with_http(name))) {
        JS_ThrowTypeError(ctx, "can't import \"%.200s\": a bare name (import maps aren't supported)", name);
        return 0;
    }
    char to[1100];
    if (!web_resolve(base && starts_with_http(base) ? base : p->url, name, to, sizeof to) || !starts_with_http(to)) {
        JS_ThrowTypeError(ctx, "can't import \"%.200s\"", name);
        return 0;
    }
    return js_strdup(ctx, to);
}
static void set_meta(JSContext *ctx, JSValueConst fn, const char *url) {
    JSModuleDef *m = JS_VALUE_GET_PTR(fn);
    JSValue meta = JS_GetImportMeta(ctx, m);
    if (JS_IsObject(meta)) JS_SetPropertyStr(ctx, meta, "url", JS_NewString(ctx, url));
    JS_FreeValue(ctx, meta);
}
static JSModuleDef *mod_load(JSContext *ctx, const char *name, void *opaque) {
    (void)opaque;
    char *text = 0, ctype[100];
    long len = 0;
    int status = 0;
    long left = deadline - uptime_ms();
    int r = js_hooks.fetch ? js_hooks.fetch(name, "GET", 0, 0, 0, &text, &len, &status, ctype, sizeof ctype) : -1;
    deadline = uptime_ms() + left;                      /* (waiting for the network doesn't count) */
    if (r || status < 200 || status >= 300 || !text) {
        free(text);
        JS_ThrowTypeError(ctx, "couldn't fetch the module %.300s", name);
        return 0;
    }
    JSValue fn = compiled(ctx, text, len, name, JS_EVAL_TYPE_MODULE);
    free(text);
    if (JS_IsException(fn)) return 0;
    set_meta(ctx, fn, name);
    JSModuleDef *m = JS_VALUE_GET_PTR(fn);
    JS_FreeValue(ctx, fn);
    return m;
}
/* <script type="importmap">{"imports": {...}}</script> (its "scopes" aren't used). */
static void import_map(struct js_page *p, const char *text) {
    JSValue j = JS_ParseJSON(p->ctx, text, strlen(text), "the import map");
    if (JS_IsException(j)) { report(p->ctx, "the page's import map"); return; }
    JSValue im = JS_GetPropertyStr(p->ctx, j, "imports");
    JSPropertyEnum *props = 0;
    uint32_t np = 0;
    if (JS_IsObject(im) && JS_GetOwnPropertyNames(p->ctx, &props, &np, im, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
        for (uint32_t i = 0; i < np && p->nim < 2000; i++) {
            const char *k = JS_AtomToCString(p->ctx, props[i].atom);
            JSValue v = JS_GetProperty(p->ctx, im, props[i].atom);
            const char *vs = JS_IsString(v) ? JS_ToCString(p->ctx, v) : 0;
            if (k && vs) {
                char **mk = realloc(p->im_key, (size_t)(p->nim + 1) * sizeof *mk), **mv = mk ? realloc(p->im_val, (size_t)(p->nim + 1) * sizeof *mv) : 0;
                if (mk) p->im_key = mk;
                if (mv) {
                    p->im_val = mv;
                    p->im_key[p->nim] = malloc(strlen(k) + 1); p->im_val[p->nim] = malloc(strlen(vs) + 1);
                    if (p->im_key[p->nim] && p->im_val[p->nim]) { strcpy(p->im_key[p->nim], k); strcpy(p->im_val[p->nim], vs); p->nim++; }
                    else { free(p->im_key[p->nim]); free(p->im_val[p->nim]); }
                }
            }
            JS_FreeCString(p->ctx, k); JS_FreeCString(p->ctx, vs); JS_FreeValue(p->ctx, v);
        }
        JS_FreePropertyEnum(p->ctx, props, np);
    }
    JS_FreeValue(p->ctx, im);
    JS_FreeValue(p->ctx, j);
}

/* A module script: compiled, its imports fetched, then run. */
static void run_module(struct js_page *p, const char *code, long len, const char *name, const char *url) {
    long t0 = uptime_ms();
    start_clock(p->ctx);
    JSValue fn = compiled(p->ctx, code, len, name, JS_EVAL_TYPE_MODULE);
    if (JS_IsException(fn)) { report(p->ctx, url); return; }
    set_meta(p->ctx, fn, url);
    JSValue r = JS_EvalFunction(p->ctx, fn);
    if (JS_IsException(r)) report(p->ctx, url);
    else {
        jobs(p->ctx);
        if (JS_IsObject(r) && JS_PromiseState(p->ctx, r) == JS_PROMISE_REJECTED) {
            JS_Throw(p->ctx, JS_PromiseResult(p->ctx, r));
            report(p->ctx, url);
        }
    }
    JS_FreeValue(p->ctx, r);
    long took = uptime_ms() - t0;
    if (took >= 500 && js_hooks.console) {
        char m[300];
        snprintf(m, sizeof m, "%ld ms (a module and its imports): %.200s", took, url);
        js_hooks.console(1, m);
    }
}

/* Calls a function the prelude defined: f(args...). */
static JSValue call_global(struct js_page *p, const char *fname, int argc, JSValue *argv) {
    JSValue g = JS_GetGlobalObject(p->ctx);
    JSValue f = JS_GetPropertyStr(p->ctx, g, fname);
    JSValue r = JS_UNDEFINED;
    if (JS_IsFunction(p->ctx, f)) {
        start_clock(p->ctx);
        r = JS_Call(p->ctx, f, g, argc, argv);
        if (JS_IsException(r)) { report(p->ctx, fname); r = JS_UNDEFINED; }
        jobs(p->ctx);
    }
    JS_FreeValue(p->ctx, f);
    JS_FreeValue(p->ctx, g);
    return r;
}

static struct js_page *js_page_new_here(struct dom_node *doc, const char *url) {
    if (!rt) {
        rt = JS_NewRuntime();
        if (!rt) return 0;
        JS_SetMemoryLimit(rt, 256u << 20);
        JS_UpdateStackTop(rt);                          /* (on the scripts' own stack, if it was made: see on_js_stack) */
        JS_SetMaxStackSize(rt, js_stack_top ? JS_STACK - (512L << 10) : 160 * 1024);
        JS_SetInterruptHandler(rt, interrupt, 0);
        JS_SetModuleLoaderFunc(rt, mod_normalize, mod_load, 0);
        JS_NewClassID(&node_class);
        JSClassDef def = { "Node", 0, 0, 0, 0 };
        JS_NewClass(rt, node_class, &def);
        JS_NewClassID(&live_class);
        JS_NewClass(rt, live_class, &live_def);
    }
    struct js_page *p = calloc(1, sizeof *p);
    if (!p) return 0;
    p->ctx = JS_NewContext(rt);
    if (!p->ctx) { free(p); return 0; }
    JS_SetContextOpaque(p->ctx, p);
    p->doc = doc;
    p->graveyard = dom_new(DOM_ELEMENT, "#graveyard");
    snprintf(p->url, sizeof p->url, "%s", url);
    p->proto = JS_NewObject(p->ctx);
    JS_SetPropertyFunctionList(p->ctx, p->proto, node_funcs, sizeof node_funcs / sizeof node_funcs[0]);
    JS_SetClassProto(p->ctx, node_class, JS_DupValue(p->ctx, p->proto));
    JSValue g = JS_GetGlobalObject(p->ctx);
    JS_SetPropertyFunctionList(p->ctx, g, global_funcs, sizeof global_funcs / sizeof global_funcs[0]);
    JS_SetPropertyStr(p->ctx, g, "__document", wrap(p->ctx, doc));
    p->error = JS_GetPropertyStr(p->ctx, g, "Error");
    {
        JSValue S = JS_GetPropertyStr(p->ctx, g, "String"), sp = JS_GetPropertyStr(p->ctx, S, "prototype");
        JS_DefinePropertyValueStr(p->ctx, sp, "localeCompare", JS_NewCFunction(p->ctx, s_localeCompare, "localeCompare", 1), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        JS_FreeValue(p->ctx, sp); JS_FreeValue(p->ctx, S);
    }
    JS_SetPropertyStr(p->ctx, g, "__NodeProto", JS_DupValue(p->ctx, p->proto));
    JS_FreeValue(p->ctx, g);
    run(p, js_prelude, (long)strlen(js_prelude), "the Browser's prelude");
    return p;
}

static void js_page_free_here(struct js_page *p) {
    if (!p) return;
    if (running == p->ctx) running = 0;
    for (int i = 0; i < p->ntimers; i++) { JS_FreeValue(p->ctx, p->timers[i].fn); JS_FreeValue(p->ctx, p->timers[i].args); }
    free(p->timers);
    for (int i = 0; i < p->nwrapped; i++) {
        struct dom_node *n = p->wrapped[i];
        JSValue *v = n->js;
        if (v) { JS_SetOpaque(*v, 0); JS_FreeValue(p->ctx, *v); free(v); n->js = 0; }
    }
    free(p->wrapped); free(p->coded);
    for (int i = 0; i < p->nim; i++) { free(p->im_key[i]); free(p->im_val[i]); }
    free(p->im_key); free(p->im_val);
    JS_FreeValue(p->ctx, p->proto); JS_FreeValue(p->ctx, p->error);
    JS_FreeContext(p->ctx);
    JS_RunGC(rt);
    dom_free(p->graveyard);
    free(p);
}

struct dom_node *js_graveyard(struct js_page *p) { return p ? p->graveyard : 0; }
long js_memory(void) { if (!rt) return 0; JSMemoryUsage u; JS_ComputeMemoryUsage(rt, &u); return (long)u.malloc_size; }
int js_errors(struct js_page *p) { return p ? p->errors : 0; }
int js_styles_changed(struct js_page *p) { if (!p) return 0; int c = p->styles; p->styles = 0; return c; }
int js_changed(struct js_page *p) { if (!p) return 0; int c = p->changed; p->changed = 0; return c; }
int js_unsaid(struct js_page *p) { return p && p->changed; }
const char *js_navigation(struct js_page *p, int *replace) {
    if (!p || !p->nav[0]) return 0;
    *replace = p->nav_replace;
    static char to[1100];
    snprintf(to, sizeof to, "%s", p->nav);
    p->nav[0] = 0;
    return to;
}

/* (Ed10 V5) The page's scripts, one at a time: js_scripts_begin makes the
   list, and the Browser calls js_run_next between the things you do, so the
   page is shown and usable while its scripts run. */
static void js_scripts_begin_here(struct js_page *p) {
    if (!p) return;
    /* The scripts, in page order (as a list first: scripts may change the page):
       classic ones, then the modules, which wait for the page like defer. */
    int room = 0;
    for (int pass = 0; pass < 2; pass++)
    for (struct dom_node *k = p->doc; k; k = dom_next(k, p->doc)) {
        if (k->type != DOM_ELEMENT || strcmp(k->tag, "script")) continue;
        const char *type = dom_attr(k, "type");
        if (type && !strcmp(type, "importmap")) { if (!pass && k->first && k->first->text) import_map(p, k->first->text); continue; }
        if (type && *type && !strstr(type, "javascript") && !strstr(type, "ecmascript") && strcmp(type, "module")) continue;
        if (dom_attr(k, "nomodule")) continue;                  /* (modules run, so their stand-ins needn't) */
        if ((type && !strcmp(type, "module")) != pass) continue;
        if (p->nq == room) { room = room ? room * 2 : 32; struct dom_node **m = realloc(p->queue, (size_t)room * sizeof *m); if (!m) break; p->queue = m; }
        p->queue[p->nq++] = k;
    }
    p->started = 1;
}
int js_scripts_pending(struct js_page *p) { return p && p->started && !p->loaded; }
long js_script_ms(struct js_page *p) { return p ? p->script_ms : 0; }

/* Runs the next script (or, after the last, the load events). 1 = there's more. */
static int js_run_next_here(struct js_page *p) {
    if (!js_scripts_pending(p)) return 0;
    long t0 = uptime_ms();
    if (p->at >= p->nq || p->nav[0] || stop_now) {
        if (!stop_now && !p->nav[0]) call_global(p, "__loaded", 0, 0);
        stop_now = 0;
        p->loaded = 1;
        free(p->queue); p->queue = 0;
        p->script_ms += uptime_ms() - t0;
        return 0;
    }
    struct dom_node *s = p->queue[p->at++];
    JSValue g = JS_GetGlobalObject(p->ctx);
    const char *src = dom_attr(s, "src"), *type = dom_attr(s, "type");
    int module = type && !strcmp(type, "module");
    JS_SetPropertyStr(p->ctx, g, "__currentScript", module ? JS_NULL : wrap(p->ctx, s));
    if (src && *src) {
        char to[1100];
        if (web_resolve(p->url, src, to, sizeof to) && starts_with_http(to) && js_hooks.fetch) {
            char *text = 0, ctype[100];
            long len = 0, f0 = uptime_ms();
            int status = 0;
            int r = js_hooks.fetch(to, "GET", 0, 0, 0, &text, &len, &status, ctype, sizeof ctype);
            t0 += uptime_ms() - f0;                             /* (the network's time isn't the script's) */
            if (r == 0 && status >= 200 && status < 300 && text) {
                if (module) run_module(p, text, len, to, to);
                else run(p, text, len, to);
            }
            free(text);
        }
    } else if (s->first && s->first->text) {
        if (module) {
            char name[1200];                                    /* (each its own name: modules are kept by name) */
            snprintf(name, sizeof name, "%s#module-in-page-%d", p->url, ++p->inline_n);
            run_module(p, s->first->text, (long)strlen(s->first->text), name, p->url);
        } else {
            char name[40];                                      /* (numbered, so show_place finds the right one) */
            snprintf(name, sizeof name, "script %d in the page", ++p->inline_n);
            struct dom_node **mc = p->inline_n < 2000 ? realloc(p->coded, (size_t)p->inline_n * sizeof *mc) : 0;
            if (mc) { p->coded = mc; while (p->ncoded < p->inline_n) mc[p->ncoded++] = 0; mc[p->inline_n - 1] = s; }
            run(p, s->first->text, (long)strlen(s->first->text), name);
        }
    }
    JS_SetPropertyStr(p->ctx, g, "__currentScript", JS_NULL);
    JS_FreeValue(p->ctx, g);
    p->script_ms += uptime_ms() - t0;
    return 1;
}

void js_run_scripts(struct js_page *p) {
    js_scripts_begin(p);
    while (js_run_next(p)) {}
}

static int js_dispatch_here(struct js_page *p, struct dom_node *n, const char *type) {
    if (!p || !n) return 0;
    if (!js_scripts_pending(p)) stop_now = 0;
    JSValue args[2] = { wrap(p->ctx, n), JS_NewString(p->ctx, type) };
    JSValue r = call_global(p, "__dispatch", 2, args);
    JS_FreeValue(p->ctx, args[0]);
    JS_FreeValue(p->ctx, args[1]);
    int prevented = JS_ToBool(p->ctx, r) > 0;
    JS_FreeValue(p->ctx, r);
    return prevented;
}

/* (Ed10 V9) Calls one of the prelude's functions. what: a letter for each argument, n a node (or 0), s text (or 0), i a number. */
struct js_arg { struct dom_node *n; const char *s; int i; };
static int js_ask_here(struct js_page *p, const char *fname, const char *what, const struct js_arg *a) {
    if (!js_scripts_pending(p)) stop_now = 0;
    JSValue args[8];
    int argc = 0;
    for (; what[argc] && argc < 8; argc++)
        args[argc] = what[argc] == 'n' ? wrap(p->ctx, a[argc].n) : what[argc] == 'i' ? JS_NewInt32(p->ctx, a[argc].i) : a[argc].s ? JS_NewString(p->ctx, a[argc].s) : JS_NULL;
    JSValue r = call_global(p, fname, argc, args);
    for (int k = 0; k < argc; k++) JS_FreeValue(p->ctx, args[k]);
    int yes = JS_ToBool(p->ctx, r) > 0;
    JS_FreeValue(p->ctx, r);
    return yes;
}

long js_next_timer(struct js_page *p) {
    if (!p || !p->ntimers || js_scripts_pending(p)) return -1;   /* (timers wait for the page's scripts) */
    long now = uptime_ms(), best = -1;
    for (int i = 0; i < p->ntimers; i++) { long d = p->timers[i].due - now; if (d < 0) d = 0; if (best < 0 || d < best) best = d; }
    return best;
}

static void js_run_timers_here(struct js_page *p) {
    if (!p) return;
    stop_now = 0;                                   /* (an Esc earlier was for something else) */
    long now = uptime_ms();
    for (int round = 0; round < 50; round++) {
        if (round && !stop_now && uptime_ms() - now >= 100) break;   /* (Ed10 V9: the rest in a moment: you, and what these changed, come first) */
        int i, found = -1;
        for (i = 0; i < p->ntimers; i++) if (p->timers[i].due <= now && (found < 0 || p->timers[i].due < p->timers[found].due || (p->timers[i].due == p->timers[found].due && p->timers[i].id < p->timers[found].id))) found = i;   /* (those due at once: in the order they were set) */
        if (found < 0) break;
        struct timer t = p->timers[found];
        if (t.every) { p->timers[found].due = now + t.every; t.fn = JS_DupValue(p->ctx, t.fn); t.args = JS_DupValue(p->ctx, t.args); }
        else p->timers[found] = p->timers[--p->ntimers];
        start_clock(p->ctx);
        JSValue r;
        if (JS_IsFunction(p->ctx, t.fn)) {
            JSValue g = JS_GetGlobalObject(p->ctx);
            int argc = 0;
            JSValue argv[8];
            if (JS_IsArray(p->ctx, t.args)) {
                for (; argc < 8; argc++) {
                    JSValue a = JS_GetPropertyUint32(p->ctx, t.args, (uint32_t)argc);
                    if (JS_IsUndefined(a)) break;
                    argv[argc] = a;
                }
            }
            r = JS_Call(p->ctx, t.fn, g, argc, argv);
            for (int k = 0; k < argc; k++) JS_FreeValue(p->ctx, argv[k]);
            JS_FreeValue(p->ctx, g);
        } else {
            const char *code = JS_ToCString(p->ctx, t.fn);
            r = code ? JS_Eval(p->ctx, code, strlen(code), "a timer", JS_EVAL_TYPE_GLOBAL) : JS_UNDEFINED;
            JS_FreeCString(p->ctx, code);
        }
        if (JS_IsException(r)) report(p->ctx, "a timer");
        JS_FreeValue(p->ctx, r);
        JS_FreeValue(p->ctx, t.fn);
        JS_FreeValue(p->ctx, t.args);
        jobs(p->ctx);
    }
}

/* ---------- The ways in, each on the scripts' stack (Ed10 V5) ---------- */
struct js_call { struct js_page *p; struct dom_node *n; const char *s; long r; };
static void c_new(void *a) { struct js_call *c = a; c->p = js_page_new_here(c->n, c->s); }
static void c_free(void *a) { js_page_free_here(((struct js_call *)a)->p); }
static void c_begin(void *a) { js_scripts_begin_here(((struct js_call *)a)->p); }
static void c_next(void *a) { struct js_call *c = a; c->r = js_run_next_here(c->p); }
static void c_dispatch(void *a) { struct js_call *c = a; c->r = js_dispatch_here(c->p, c->n, c->s); }
static void c_timers(void *a) { js_run_timers_here(((struct js_call *)a)->p); }
struct js_ask { struct js_page *p; const char *f, *what; const struct js_arg *a; int r; };
static void c_ask(void *a) { struct js_ask *k = a; k->r = js_ask_here(k->p, k->f, k->what, k->a); }
static int ask(struct js_page *p, const char *f, const char *what, const struct js_arg *a) {
    struct js_ask k = { p, f, what, a, 0 };
    if (!p) return 0;
    on_js_stack(c_ask, &k);
    return k.r;
}
int js_key(struct js_page *p, const char *type, const char *key, const char *code, int key_code, int char_code, int mods) {
    struct js_arg a[6] = { { .s = type }, { .s = key }, { .s = code }, { .i = key_code }, { .i = char_code }, { .i = mods } };
    return ask(p, "__key", "sssiii", a);
}
int js_input(struct js_page *p, const char *type, const char *how, const char *data) {
    struct js_arg a[3] = { { .s = type }, { .s = how }, { .s = data } };
    return ask(p, "__input", "sss", a);
}
void js_focus(struct js_page *p, struct dom_node *n) { struct js_arg a = { .n = n }; ask(p, "__focusTo", "n", &a); }
int  js_click(struct js_page *p, struct dom_node *n, struct dom_node *at) { struct js_arg a[2] = { { .n = n }, { .n = at } }; return ask(p, "__click", "nn", a); }
void js_submit(struct js_page *p, struct dom_node *form, struct dom_node *by) { struct js_arg a[2] = { { .n = form }, { .n = by } }; ask(p, "__send", "nn", a); }
void js_change(struct js_page *p) { ask(p, "__changeNow", "", 0); }
struct js_page *js_page_new(struct dom_node *doc, const char *url) { struct js_call c = { 0, doc, url, 0 }; on_js_stack(c_new, &c); return c.p; }
void js_page_free(struct js_page *p) { struct js_call c = { p, 0, 0, 0 }; if (p) on_js_stack(c_free, &c); }
void js_scripts_begin(struct js_page *p) { struct js_call c = { p, 0, 0, 0 }; if (p) on_js_stack(c_begin, &c); }
int  js_run_next(struct js_page *p) { struct js_call c = { p, 0, 0, 0 }; if (!p) return 0; on_js_stack(c_next, &c); return (int)c.r; }
int  js_dispatch(struct js_page *p, struct dom_node *n, const char *type) { struct js_call c = { p, n, type, 0 }; if (!p || !n) return 0; on_js_stack(c_dispatch, &c); return (int)c.r; }
void js_run_timers(struct js_page *p) { struct js_call c = { p, 0, 0, 0 }; if (p) on_js_stack(c_timers, &c); }

void js_resized(struct js_page *p) { js_stale(p); ask(p, "__resized", "", 0); }
void js_measured(struct js_page *p) { ask(p, "__measured", "", 0); }
void js_laid(struct js_page *p) { if (p && !p->changed) p->laid = p->styled = p->version; }
void js_stale(struct js_page *p) { if (p) p->laid = p->styled = -1; }
