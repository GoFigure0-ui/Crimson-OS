/* js.h — JavaScript for web pages (Edition 8 V8), with QuickJS
   (third_party/quickjs).

   Each page gets its own JavaScript world (a QuickJS "context"): its
   scripts see the page as `document` (dom.h), can change it, react to
   clicks and typing, set timers, and fetch from the network through the
   Browser (which applies its usual rules: no about: or file: pages, and
   cookies only for the page's own site). A script that runs too long is
   stopped; each world has a memory limit. Most of the familiar API
   (classList, events, localStorage, fetch...) is written in JavaScript
   itself, on a small core in C (js.c, js_prelude.h). */
#ifndef JS_H
#define JS_H

struct dom_node;
struct js_page;

/* What the Browser does for scripts. */
enum { JS_FETCH_COOKIES = 1, JS_FETCH_BLIND = 2, JS_FETCH_HOME = 4 };   /* credentials: "include"; mode: "no-cors", "same-origin" */
struct js_hooks {
    /* GET or POST `url`; 0 = got an answer (*text: malloc'd body). */
    /* how: JS_FETCH_... ; the answer 2: something came, but the script may not see it (mode "no-cors") */
    /* headers: a script's own ("name: value\n" each, "" = none), or 0 = it isn't a script asking, it's a <script src> */
    int  (*fetch)(const char *url, const char *method, const char *body, const char *headers, int how, char **text, long *len, int *status, char *type, int typemax);
    void (*alert)(const char *msg);
    int  (*confirm)(const char *msg);
    int  (*prompt)(const char *msg, char *answer, int max);
    void (*console)(int level, const char *msg);           /* 0 log, 1 warn, 2 error */
    int  (*stop)(void);                                     /* (Ed10 V5) asked now and then while a script runs: 1 = stop it (Esc) */
    int  (*rect)(struct dom_node *n, int r[8]);             /* where n is on the page: x, y, w, h; how far its contents go: w, h; its room inside: w, h (0 = not shown) */
    int  (*fresh)(int layout);                              /* (Ed10 V9) the page changed since it was laid out and a script measures it (or, layout 0, asks a style): work it out again, if there's time. 1 = done */
    void (*scroll)(int y);
    int  (*scroll_y)(void);
    void (*viewport)(int *w, int *h);
    void (*cookie_get)(char *out, int max);
    void (*cookie_set)(const char *value);
    void (*focus)(struct dom_node *n);                      /* (Ed10 V9) the page's focus is now n (0 = nothing) */
    void (*reading)(int on);                                /* (Ed10 V9) a script is being read (1), or was (0) */
    void (*submit)(struct dom_node *form, struct dom_node *by);   /* send this form (once the script is done); by: the button, or 0 */
};
extern struct js_hooks js_hooks;

/* A page's world: the document `doc` came from `url`. */
struct js_page *js_page_new(struct dom_node *doc, const char *url);
void js_page_free(struct js_page *p);                       /* before the page's tree is freed */

void js_run_scripts(struct js_page *p);                     /* its <script>s, in order; then the load events (all at once) */
/* (Ed10 V5) The same, a script at a time: begin, then js_run_next until it says 0. */
void js_scripts_begin(struct js_page *p);
int  js_run_next(struct js_page *p);                        /* 1 = more to run */
int  js_scripts_pending(struct js_page *p);
long js_script_ms(struct js_page *p);                       /* time its scripts took so far */
/* An event on node (click, input, change, submit...). 1 = a script cancelled what would happen next. */
int  js_dispatch(struct js_page *p, struct dom_node *node, const char *type);
/* (Ed10 V9) Keys and typing, to whatever has the page's focus. 1 = prevented. type: keydown, keypress, keyup;
   beforeinput, input (how: insertText, deleteContentBackward...; data may be 0). mods: 1 Shift, 2 Ctrl, 4 Alt. */
int  js_key(struct js_page *p, const char *type, const char *key, const char *code, int key_code, int char_code, int mods);
int  js_input(struct js_page *p, const char *type, const char *how, const char *data);
void js_focus(struct js_page *p, struct dom_node *n);       /* move the focus (0 = nothing), with its events; answers through js_hooks.focus */
int  js_click(struct js_page *p, struct dom_node *n, struct dom_node *at);   /* a click on the control n (at: the element in it under the mouse), with what it does; 1 = nothing left to do */
void js_submit(struct js_page *p, struct dom_node *form, struct dom_node *by);   /* the submit event, then js_hooks.submit */
void js_change(struct js_page *p);                          /* "change", if the box with the focus was typed in */
long js_next_timer(struct js_page *p);                     /* ms until a timer is due; -1 = none */
void js_run_timers(struct js_page *p);
const char *js_running(void);                               /* (Ed10 V9) the script running now, by its name ("" = none, or a timer) */

int  js_styles_changed(struct js_page *p);                   /* (Ed10 V5) its <style>s or stylesheet <link>s changed since last asked (clears it) */
void js_resized(struct js_page *p);                        /* (Ed10 V9) the window's size changed: resize events, media queries' listeners */
void js_measured(struct js_page *p);                       /* it was laid out just now: ResizeObservers look at what they watch */
void js_laid(struct js_page *p);                           /* the page was laid out just now, as it is */
void js_stale(struct js_page *p);                          /* the layout is out of date though no script changed the page (a picture arrived) */
int  js_changed(struct js_page *p);                         /* the page was changed since last asked (clears it) */
int  js_unsaid(struct js_page *p);                          /* (Ed10 V9) the same, asked in the middle of a script: it stays to be asked */
const char *js_navigation(struct js_page *p, int *replace);/* where a script sent the page (location = ...), or 0 */
struct dom_node *js_graveyard(struct js_page *p);           /* (where removed elements wait, for the tree's own freeing) */
int  js_errors(struct js_page *p);                          /* how many scripts went wrong */
long js_memory(void);                                       /* (Ed10 V5) bytes the script engine has, all pages together */

#endif
