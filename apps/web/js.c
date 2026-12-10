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
#include "web.h"
#include "dom.h"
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
    char nav[1100];
    int nav_replace;
    struct timer *timers; int ntimers, timers_room, next_id;
    struct dom_node **wrapped; int nwrapped, wrapped_room;
    JSValue proto;
};

static JSRuntime *rt;
static JSClassID node_class;
static long deadline;                        /* a script running past this is stopped */
#define SCRIPT_MS 4000

static int interrupt(JSRuntime *r, void *opaque) { (void)r; (void)opaque; return uptime_ms() > deadline; }

static struct js_page *page_of(JSContext *ctx) { return JS_GetContextOpaque(ctx); }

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
static void changed(JSContext *ctx) { page_of(ctx)->changed = 1; }

static JSValue str(JSContext *ctx, const char *s) { return JS_NewString(ctx, s ? s : ""); }

/* ---------- Properties ---------- */
static JSValue get_nodeType(JSContext *ctx, JSValueConst this_val) { THIS_NODE; return JS_NewInt32(ctx, n->type == DOM_ELEMENT ? 1 : n->type == DOM_TEXT ? 3 : 9); }
static JSValue get_nodeName(JSContext *ctx, JSValueConst this_val) {
    THIS_NODE;
    if (n->type == DOM_TEXT) return str(ctx, "#text");
    if (n->type == DOM_DOCUMENT) return str(ctx, "#document");
    char up[16];
    int i = 0;
    for (; n->tag[i] && i < 15; i++) up[i] = (n->tag[i] >= 'a' && n->tag[i] <= 'z') ? (char)(n->tag[i] - 32) : n->tag[i];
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
    if (n->type == DOM_TEXT) return str(ctx, n->text);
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
    const char *s = JS_ToCStringLen(ctx, &len, v);
    if (!s) return JS_EXCEPTION;
    if (n->type == DOM_TEXT) {
        char *c = malloc(len + 1);
        if (c) { memcpy(c, s, len + 1); free(n->text); n->text = c; }
    } else {
        drop_children(page_of(ctx), n);
        if (len) { struct dom_node *t = dom_new_text(s, (long)len); if (t) dom_append(n, t); }
    }
    JS_FreeCString(ctx, s);
    changed(ctx);
    return JS_UNDEFINED;
}
static JSValue get_innerHTML(JSContext *ctx, JSValueConst this_val) { THIS_NODE; char *h = dom_html(n, 0); JSValue v = str(ctx, h); free(h); return v; }
static JSValue get_outerHTML(JSContext *ctx, JSValueConst this_val) { THIS_NODE; char *h = dom_html(n, 1); JSValue v = str(ctx, h); free(h); return v; }
static JSValue set_innerHTML(JSContext *ctx, JSValueConst this_val, JSValueConst v) {
    THIS_NODE;
    size_t len;
    const char *s = JS_ToCStringLen(ctx, &len, v);
    if (!s) return JS_EXCEPTION;
    if (n->type == DOM_ELEMENT || n->type == DOM_DOCUMENT) dom_set_inner_html(n, s, (long)len, page_of(ctx)->graveyard);
    JS_FreeCString(ctx, s);
    changed(ctx);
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
    JS_FreeCString(ctx, s);
    changed(ctx);
    return JS_UNDEFINED;
}
static JSValue get_checked(JSContext *ctx, JSValueConst this_val) { THIS_NODE; return JS_NewBool(ctx, n->checked >= 0 ? n->checked : dom_attr(n, "checked") != 0); }
static JSValue set_checked(JSContext *ctx, JSValueConst this_val, JSValueConst v) { THIS_NODE; n->checked = JS_ToBool(ctx, v) > 0; changed(ctx); return JS_UNDEFINED; }
static JSValue get_data(JSContext *ctx, JSValueConst this_val) { THIS_NODE; return n->type == DOM_TEXT ? str(ctx, n->text) : JS_NULL; }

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
        dom_set_attr(n, low, v);
        if (!strcmp(low, "value") && !strcmp(n->tag, "input")) { free(n->value); n->value = 0; }
    }
    JS_FreeCString(ctx, k); JS_FreeCString(ctx, v);
    changed(ctx);
    return JS_UNDEFINED;
}
static JSValue fn_removeAttribute(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE; (void)argc;
    const char *k = JS_ToCString(ctx, argv[0]);
    if (k) { dom_remove_attr(n, k); JS_FreeCString(ctx, k); }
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
    if (c->type == DOM_ELEMENT && !strcmp(c->tag, "#fragment")) {    /* a fragment: its children move */
        while (c->first) { struct dom_node *k = c->first; dom_remove(k); dom_insert_before(parent, k, before); }
    } else dom_insert_before(parent, c, before);
    changed(ctx);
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
    dom_remove(c);
    dom_append(page_of(ctx)->graveyard, c);
    changed(ctx);
    return JS_DupValue(ctx, argv[0]);
}
static JSValue fn_replaceChild(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE;
    if (argc < 2) return JS_UNDEFINED;
    struct dom_node *old = node(argv[1]);
    if (!old || old->parent != n) return JS_ThrowTypeError(ctx, "not a child of this node");
    JSValue r = insert(ctx, n, argv[0], old);
    if (JS_IsException(r)) return r;
    JS_FreeValue(ctx, r);
    dom_remove(old);
    dom_append(page_of(ctx)->graveyard, old);
    return JS_DupValue(ctx, argv[1]);
}
static struct dom_node *clone(struct dom_node *n, int deep, int depth) {
    struct dom_node *c = n->type == DOM_TEXT ? dom_new_text(n->text ? n->text : "", n->text ? (long)strlen(n->text) : 0) : dom_new(n->type, n->tag);
    if (!c) return 0;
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
    int r[4] = { 0, 0, 0, 0 };
    if (js_hooks.rect) js_hooks.rect(n, r);
    int sy = js_hooks.scroll_y ? js_hooks.scroll_y() : 0;
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "x", JS_NewInt32(ctx, r[0]));
    JS_SetPropertyStr(ctx, o, "y", JS_NewInt32(ctx, r[1] - sy));
    JS_SetPropertyStr(ctx, o, "left", JS_NewInt32(ctx, r[0]));
    JS_SetPropertyStr(ctx, o, "top", JS_NewInt32(ctx, r[1] - sy));
    JS_SetPropertyStr(ctx, o, "width", JS_NewInt32(ctx, r[2]));
    JS_SetPropertyStr(ctx, o, "height", JS_NewInt32(ctx, r[3]));
    JS_SetPropertyStr(ctx, o, "right", JS_NewInt32(ctx, r[0] + r[2]));
    JS_SetPropertyStr(ctx, o, "bottom", JS_NewInt32(ctx, r[1] - sy + r[3]));
    return o;
}
static JSValue fn_computedDisplay(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    THIS_NODE; (void)argc; (void)argv;
    static const char *const names[] = { "inline", "block", "inline-block", "list-item", "table", "table-row-group", "table-row", "table-cell", "flex", "none" };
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
    JS_CGETSET_DEF("outerHTML", get_outerHTML, NULL),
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
static JSValue g_url(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { (void)this_val; (void)argc; (void)argv; return str(ctx, page_of(ctx)->url); }
static JSValue g_now(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { (void)this_val; (void)argc; (void)argv; return JS_NewFloat64(ctx, (double)uptime_ms()); }
static JSValue g_fetch(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    struct js_page *p = page_of(ctx);
    const char *u = JS_ToCString(ctx, argv[0]);
    const char *m = argc > 1 ? JS_ToCString(ctx, argv[1]) : 0;
    const char *b = argc > 2 && !JS_IsNull(argv[2]) && !JS_IsUndefined(argv[2]) ? JS_ToCString(ctx, argv[2]) : 0;
    JSValue out = JS_NULL;
    char to[1100];
    if (u && web_resolve(p->url, u, to, sizeof to) && starts_with_http(to) && js_hooks.fetch) {
        char *text = 0, type[100] = "";
        long len = 0;
        int status = 0;
        long left = deadline - uptime_ms();
        int r = js_hooks.fetch(to, m ? m : "GET", b, &text, &len, &status, type, sizeof type);
        deadline = uptime_ms() + left;
        out = JS_NewArray(ctx);
        JS_SetPropertyUint32(ctx, out, 0, JS_NewInt32(ctx, r ? 0 : status));
        JS_SetPropertyUint32(ctx, out, 1, text ? JS_NewStringLen(ctx, text, (size_t)len) : str(ctx, ""));
        JS_SetPropertyUint32(ctx, out, 2, str(ctx, type));
        JS_SetPropertyUint32(ctx, out, 3, str(ctx, to));
        free(text);
    }
    JS_FreeCString(ctx, u); JS_FreeCString(ctx, m); JS_FreeCString(ctx, b);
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
    if (argc > 0) { int32_t y = 0; JS_ToInt32(ctx, &y, argv[0]); if (js_hooks.scroll) js_hooks.scroll(y); return JS_UNDEFINED; }
    return JS_NewInt32(ctx, js_hooks.scroll_y ? js_hooks.scroll_y() : 0);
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
static JSValue g_changed(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { (void)this_val; (void)argc; (void)argv; changed(ctx); return JS_UNDEFINED; }

static const JSCFunctionListEntry global_funcs[] = {
    JS_CFUNC_DEF("__setTimer", 4, g_setTimer),
    JS_CFUNC_DEF("__clearTimer", 1, g_clearTimer),
    JS_CFUNC_DEF("__log", 2, g_log),
    JS_CFUNC_DEF("alert", 1, g_alert),
    JS_CFUNC_DEF("confirm", 1, g_confirm),
    JS_CFUNC_DEF("prompt", 2, g_prompt),
    JS_CFUNC_DEF("__navigate", 2, g_navigate),
    JS_CFUNC_DEF("__url", 0, g_url),
    JS_CFUNC_DEF("__now", 0, g_now),
    JS_CFUNC_DEF("__fetch", 3, g_fetch),
    JS_CFUNC_DEF("__cookie", 1, g_cookie),
    JS_CFUNC_DEF("__scroll", 1, g_scroll),
    JS_CFUNC_DEF("__viewport", 0, g_viewport),
    JS_CFUNC_DEF("__changed", 0, g_changed),
};

/* ---------- Running code ---------- */
static void report(JSContext *ctx, const char *where) {
    struct js_page *p = page_of(ctx);
    JSValue e = JS_GetException(ctx);
    const char *s = JS_ToCString(ctx, e);
    JSValue stack = JS_IsObject(e) ? JS_GetPropertyStr(ctx, e, "stack") : JS_UNDEFINED;
    const char *st = JS_IsUndefined(stack) ? 0 : JS_ToCString(ctx, stack);
    char m[600];
    snprintf(m, sizeof m, "%s: %s%s%.300s", where, s ? s : "error", st ? "\n" : "", st ? st : "");
    if (js_hooks.console) js_hooks.console(2, m);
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

static void run(struct js_page *p, const char *code, long len, const char *name) {
    deadline = uptime_ms() + SCRIPT_MS;
    JSValue v = JS_Eval(p->ctx, code, (size_t)len, name, JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(v)) report(p->ctx, name);
    JS_FreeValue(p->ctx, v);
    jobs(p->ctx);
}

/* Calls a function the prelude defined: f(args...). */
static JSValue call_global(struct js_page *p, const char *fname, int argc, JSValue *argv) {
    JSValue g = JS_GetGlobalObject(p->ctx);
    JSValue f = JS_GetPropertyStr(p->ctx, g, fname);
    JSValue r = JS_UNDEFINED;
    if (JS_IsFunction(p->ctx, f)) {
        deadline = uptime_ms() + SCRIPT_MS;
        r = JS_Call(p->ctx, f, g, argc, argv);
        if (JS_IsException(r)) { report(p->ctx, fname); r = JS_UNDEFINED; }
        jobs(p->ctx);
    }
    JS_FreeValue(p->ctx, f);
    JS_FreeValue(p->ctx, g);
    return r;
}

struct js_page *js_page_new(struct dom_node *doc, const char *url) {
    if (!rt) {
        rt = JS_NewRuntime();
        if (!rt) return 0;
        JS_SetMemoryLimit(rt, 256u << 20);
        JS_SetMaxStackSize(rt, 160 * 1024);
        JS_SetInterruptHandler(rt, interrupt, 0);
        JS_NewClassID(&node_class);
        JSClassDef def = { "Node", 0, 0, 0, 0 };
        JS_NewClass(rt, node_class, &def);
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
    JS_SetPropertyStr(p->ctx, g, "__NodeProto", JS_DupValue(p->ctx, p->proto));
    JS_FreeValue(p->ctx, g);
    run(p, js_prelude, (long)strlen(js_prelude), "the Browser's prelude");
    return p;
}

void js_page_free(struct js_page *p) {
    if (!p) return;
    for (int i = 0; i < p->ntimers; i++) { JS_FreeValue(p->ctx, p->timers[i].fn); JS_FreeValue(p->ctx, p->timers[i].args); }
    free(p->timers);
    for (int i = 0; i < p->nwrapped; i++) {
        struct dom_node *n = p->wrapped[i];
        JSValue *v = n->js;
        if (v) { JS_SetOpaque(*v, 0); JS_FreeValue(p->ctx, *v); free(v); n->js = 0; }
    }
    free(p->wrapped);
    JS_FreeValue(p->ctx, p->proto);
    JS_FreeContext(p->ctx);
    JS_RunGC(rt);
    dom_free(p->graveyard);
    free(p);
}

struct dom_node *js_graveyard(struct js_page *p) { return p ? p->graveyard : 0; }
int js_errors(struct js_page *p) { return p ? p->errors : 0; }
int js_changed(struct js_page *p) { if (!p) return 0; int c = p->changed; p->changed = 0; return c; }
const char *js_navigation(struct js_page *p, int *replace) {
    if (!p || !p->nav[0]) return 0;
    *replace = p->nav_replace;
    static char to[1100];
    snprintf(to, sizeof to, "%s", p->nav);
    p->nav[0] = 0;
    return to;
}

void js_run_scripts(struct js_page *p) {
    if (!p) return;
    /* The scripts, in page order (as a list first: scripts may change the page). */
    struct dom_node **list = 0;
    int n = 0, room = 0;
    for (struct dom_node *k = p->doc; k; k = dom_next(k, p->doc)) {
        if (k->type != DOM_ELEMENT || strcmp(k->tag, "script")) continue;
        const char *type = dom_attr(k, "type");
        if (type && *type && !strstr(type, "javascript") && !strstr(type, "ecmascript") && strcmp(type, "module")) continue;
        if (n == room) { room = room ? room * 2 : 32; struct dom_node **m = realloc(list, (size_t)room * sizeof *m); if (!m) break; list = m; }
        list[n++] = k;
    }
    JSValue g = JS_GetGlobalObject(p->ctx);
    for (int i = 0; i < n; i++) {
        struct dom_node *s = list[i];
        if (p->nav[0]) break;                                   /* it's going elsewhere */
        JS_SetPropertyStr(p->ctx, g, "__currentScript", wrap(p->ctx, s));
        const char *src = dom_attr(s, "src"), *type = dom_attr(s, "type");
        int module = type && !strcmp(type, "module");
        if (src && *src) {
            char to[1100];
            if (!web_resolve(p->url, src, to, sizeof to) || !starts_with_http(to) || !js_hooks.fetch) continue;
            char *text = 0, ctype[100];
            long len = 0;
            int status = 0;
            if (js_hooks.fetch(to, "GET", 0, &text, &len, &status, ctype, sizeof ctype) == 0 && status >= 200 && status < 300 && text) {
                if (module) { char m[200]; snprintf(m, sizeof m, "skipped a module script (%.120s)", to); if (js_hooks.console) js_hooks.console(1, m); }
                else run(p, text, len, to);
            }
            free(text);
        } else if (s->first && s->first->text && !module) {
            run(p, s->first->text, (long)strlen(s->first->text), "a script in the page");
        }
    }
    JS_SetPropertyStr(p->ctx, g, "__currentScript", JS_NULL);
    JS_FreeValue(p->ctx, g);
    free(list);
    call_global(p, "__loaded", 0, 0);
}

int js_dispatch(struct js_page *p, struct dom_node *n, const char *type) {
    if (!p || !n) return 0;
    JSValue args[2] = { wrap(p->ctx, n), JS_NewString(p->ctx, type) };
    JSValue r = call_global(p, "__dispatch", 2, args);
    JS_FreeValue(p->ctx, args[0]);
    JS_FreeValue(p->ctx, args[1]);
    int prevented = JS_ToBool(p->ctx, r) > 0;
    JS_FreeValue(p->ctx, r);
    return prevented;
}

long js_next_timer(struct js_page *p) {
    if (!p || !p->ntimers) return -1;
    long now = uptime_ms(), best = -1;
    for (int i = 0; i < p->ntimers; i++) { long d = p->timers[i].due - now; if (d < 0) d = 0; if (best < 0 || d < best) best = d; }
    return best;
}

void js_run_timers(struct js_page *p) {
    if (!p) return;
    long now = uptime_ms();
    for (int round = 0; round < 50; round++) {
        int i, found = -1;
        for (i = 0; i < p->ntimers; i++) if (p->timers[i].due <= now && (found < 0 || p->timers[i].due < p->timers[found].due)) found = i;
        if (found < 0) break;
        struct timer t = p->timers[found];
        if (t.every) { p->timers[found].due = now + t.every; t.fn = JS_DupValue(p->ctx, t.fn); t.args = JS_DupValue(p->ctx, t.args); }
        else p->timers[found] = p->timers[--p->ntimers];
        deadline = uptime_ms() + SCRIPT_MS;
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
