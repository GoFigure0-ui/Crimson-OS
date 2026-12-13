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
struct js_hooks {
    /* GET or POST `url`; 0 = got an answer (*text: malloc'd body). */
    int  (*fetch)(const char *url, const char *method, const char *body, char **text, long *len, int *status, char *type, int typemax);
    void (*alert)(const char *msg);
    int  (*confirm)(const char *msg);
    int  (*prompt)(const char *msg, char *answer, int max);
    void (*console)(int level, const char *msg);           /* 0 log, 1 warn, 2 error */
    int  (*stop)(void);                                     /* (Ed10 V5) asked now and then while a script runs: 1 = stop it (Esc) */
    int  (*rect)(struct dom_node *n, int r[4]);             /* where n is on the page: x, y, w, h (0 = not shown) */
    void (*scroll)(int y);
    int  (*scroll_y)(void);
    void (*viewport)(int *w, int *h);
    void (*cookie_get)(char *out, int max);
    void (*cookie_set)(const char *value);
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
long js_next_timer(struct js_page *p);                     /* ms until a timer is due; -1 = none */
void js_run_timers(struct js_page *p);

int  js_styles_changed(struct js_page *p);                   /* (Ed10 V5) its <style>s or stylesheet <link>s changed since last asked (clears it) */
int  js_changed(struct js_page *p);                         /* the page was changed since last asked (clears it) */
const char *js_navigation(struct js_page *p, int *replace);/* where a script sent the page (location = ...), or 0 */
struct dom_node *js_graveyard(struct js_page *p);           /* (where removed elements wait, for the tree's own freeing) */
int  js_errors(struct js_page *p);                          /* how many scripts went wrong */
long js_memory(void);                                       /* (Ed10 V5) bytes the script engine has, all pages together */

#endif
