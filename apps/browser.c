/* browser.c — the Browser (Edition 8 V5; tabs and the rest in V6; downloads
   in V7; pages as they're meant to look in V8).

     browser [address]

   A page is read into a tree (apps/web/dom.c), given its styles (css.c:
   the page's own stylesheets, fetched as well), laid out (layout.c) and
   drawn (paint.c): colours, headings, columns, tables, pictures (PNG, GIF,
   JPEG, loaded as they come into view) and form controls. Pages come over
   http or https (web.c, with Mbed TLS: a secure site must prove who it is,
   or the page is refused). Cookies (cookies.c) let sites keep you signed in.

   Tabs: as many as you like. One you haven't looked at for a while (20
   minutes, or as Settings says) falls asleep: its page is let go to save
   memory, and it's loaded again when you come back to it. The tab on
   screen never sleeps, and nor does one with a form you've typed into.

   The menu (top right) has saved sites, history, all tabs, downloads,
   cookies, programs, find, and settings, which are kept in /browser. Its
   pages are the Browser's own ("about:..."), and a web page can't open
   them, or files on this computer.

   Mouse: click a link to follow it, Ctrl+click to open it in a new tab;
          the wheel scrolls; drag in the address to select.
   Keys:  arrows, Page Up/Down, Space, Home/End scroll; Tab picks the next
          link or box and Enter uses it; Backspace goes back; Ctrl+L types
          an address (or something to search for); Ctrl+R loads the page
          again; Esc stops loading; Ctrl+T / Ctrl+W open / close a tab;
          Ctrl+D saves the site; Ctrl+F finds; Ctrl+S saves the page. */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "myos.h"
#include "web.h"
#include "dom.h"
#include "css.h"
#include "layout.h"
#include "paint.h"
#include "svg.h"
#include <ctype.h>
#include "image.h"
#include "cookies.h"
#include "js.h"

#define BAR_H     34
#define TABS_Y    36
#define TABS_H    24
#define TOP_Y     (TABS_Y + TABS_H + 4)
#define STATUS_H  22
#define SCROLL_W  10
#define TAB_MIN   110
#define TAB_MAX   220
#define MENU_W    300
#define ITEM_H    24
#define DIR       "/browser"
#define DOWNLOADS "/downloads"
#define LINK_COLOUR 0xFF5577

static struct picture pic;
static const unsigned char *font;
static struct web_page pg, res;            /* pages; their pictures and stylesheets */

/* ---------- Tabs ---------- */
struct kept_sheet { char *url, *text; long len; };   /* (Ed10 V5) a linked stylesheet, as it came */
struct tab {
    char url[1100], title[160], base[1100];
    struct dom_node *dom;
    struct css_sheet *css, **css_old; int ncss_old;   /* (Ed10 V9) old: the ones before, which what's laid out may still point to */
    struct layout lay;
    int laid_w, awake, edited, internal, images;
    long scroll, keep;                     /* keep: where it was scrolled to, while asleep */
    long script_bytes;
    int ads, pics_ok, pics_bad;
    int restyle_due, relayout_due;         /* (a script changed the page / a picture's shape: redo when there's time) */
    long restyled_at, restyle_cost;        /* (when, and how long it took, in ms) */
    struct js_page *js;                    /* its scripts' world (0 = none) */
    struct kept_sheet *kept; int nkept;    /* (Ed10 V5) its linked stylesheets, to read again without fetching */
    int sheets_due;                        /* (Ed10 V5) a script changed a <style> or <link>: read the styles again */
    char load_status[300];                 /* (Ed10 V5) the bottom line as loading left it, while scripts run */
    int refer;                             /* (Ed10 V9) how far its requests may say they're for this page (web_referrer) */
    long gen;                              /* (Ed10 V7) which page this is (new each time one is freed) */
    long pic_ms, pic_kb;
    char **hist; int hist_n, hist_at, hist_room;
    long seen;
    char status[300]; int bad;
    /* (Ed10 V8) In the Browser: the process showing this tab (its channel; 0 = none), the
       site it's kept to ("about" for the Browser's own pages, "file" for files), and what it said. */
    int chan, loading, crashed, sleeping;
    char site[160];
    long mem_kb, js_kb, taken_kb;
    long ping_at;                          /* (Ed10 V8) when it was asked to answer (0 = it has) */
    int stopped_by_you;                    /* (Ed10 V8) you stopped it: it wasn't answering */
#define KEYS_KEPT 64
    int keys[KEYS_KEPT], nkeys, key_turn;  /* (Ed10 V9) the keys passed to it lately, and how often it has given them back (typing with nothing chosen: the address bar's) */
};
static struct tab **tabs;
static int ntabs, cur, first_tab;
#define T (tabs[cur])

/* ---------- Settings (kept in /browser/settings) ---------- */
static const struct { const char *name, *url; } engines[] = {
    { "DuckDuckGo", "https://html.duckduckgo.com/html/?q=" },
    { "Wikipedia",  "https://en.wikipedia.org/w/index.php?search=" },
    { "Mojeek",     "https://www.mojeek.com/search?q=" } };
#define ENGINES 3
static struct { char home[1100]; int engine, ads, big, sleep_min, history, dark, pictures, cookies, scripts; } set =
    { "about:start", 0, 1, 0, 20, 1, 0, 1, 1, 1 };

/* ---------- What has the keys, and what's going on ---------- */
enum { F_PAGE, F_ADDRESS, F_FIELD, F_FIND };
static int focus;
static struct text_box address;
static int addr_drag, addr_press_x;
static struct dom_node *field;            /* the form control being typed in */
static struct dom_node *hover;            /* the link (<a>) or control under the mouse */
static struct dom_node *chosen;           /* Tab's link or control */
static int menu_open, loading, refresh_hops;
static char find_text[64];
static struct paint_mark *finds;          /* every match: item and place */
static int nfinds, finds_room, find_at = -1;
static struct event stash;
static int stashed;                       /* an event that stopped a picture loading, to handle next */

/* (Ed10 V8) This process: the Browser (the window, the tabs, your files), or one
   tab's page in a sandbox of its own (`browser --tab`), drawing in the part of the
   Browser's window lent to it. In a tab, the page starts at the top of its picture. */
static int as_tab;
static int page_y = TOP_Y;
static int shown = 1;                     /* (a tab) on screen now; a hidden one only waits */
struct tab;
static void lend_to(struct tab *t);
static void hide(struct tab *t);
static void stop_process(struct tab *t);
static void send_settings(struct tab *t);
static void tab_ended(int chan, int how);

static int zoom(void) { return set.big ? 2 : 1; }
static int starts_ci(const char *s, const char *p) {
    for (; *p; s++, p++) { char x = *s; if (x >= 'A' && x <= 'Z') x += 32; if (x != *p) return 0; }
    return 1;
}
static int ends_with(const char *s, const char *e) { size_t a = strlen(s), b = strlen(e); return a >= b && starts_ci(s + a - b, e); }
static int is_web(const char *u) { return !starts_ci(u, "about:") && !starts_ci(u, "file:"); }
static char *strdup_(const char *s) { size_t n = strlen(s); char *c = malloc((long)n + 1); if (c) memcpy(c, s, n + 1); return c; }

/* ---------- Where things are ---------- */
static int view_w(void) { return pic.width - SCROLL_W - 2; }
static int view_h(void) { int h = pic.height - STATUS_H - page_y; return h < 20 ? 20 : h; }
static int btn_x(int i) { return 6 + i * 34; }
static int menu_x(void)  { return pic.width - 6 - 30; }
static int go_x(void)    { return menu_x() - 6 - 40; }
static int clear_x(void) { return go_x() - 6 - 22; }
static int addr_x(void)  { return btn_x(3) + 2; }
static int addr_w(void)  { return clear_x() - 2 - addr_x(); }
static int plus_x(void)  { return pic.width - 6 - 26; }

static void strip(int *x0, int *tw, int *fit, int *arrows) {
    int room = plus_x() - 4 - 6;
    if (ntabs * TAB_MIN <= room) {
        int w = room / (ntabs ? ntabs : 1);
        *tw = w > TAB_MAX ? TAB_MAX : w;
        *x0 = 6; *fit = ntabs; *arrows = 0;
        first_tab = 0;
        return;
    }
    *arrows = 1;
    *x0 = 6 + 20;
    *tw = TAB_MIN;
    *fit = (room - 40) / TAB_MIN;
    if (*fit < 1) *fit = 1;
    if (cur < first_tab) first_tab = cur;
    if (cur >= first_tab + *fit) first_tab = cur - *fit + 1;
    if (first_tab > ntabs - *fit) first_tab = ntabs - *fit;
    if (first_tab < 0) first_tab = 0;
}

/* ---------- (Ed10 V8) The messages between the Browser and its tabs ----------
   Each is a header and its bytes (strings end with 0). One bigger than a
   channel message goes as pieces (M_PART) and is put together again. */
struct msg { int type, a, b, c; long len; };
#define MSG_DATA(m) ((char *)((m) + 1))
enum {
    /* the Browser -> a tab */
    M_OPEN = 1,    /* a remember, b scroll to; url \0 form (or nothing) */
    M_HTML,        /* the Browser's own page: url \0 status \0 html */
    M_FILE,        /* a: 0 html, 1 text, 2 picture; url \0 its bytes */
    M_SIZE,        /* a w, b h: the part lent to it */
    M_SHOW,        /* a: 1 on screen, 0 not */
    M_EVENT,       /* a struct event, its place in the lent part */
    M_SET,         /* the settings (set), then layoutlog */
    M_STATUS,      /* a bad; the bottom line */
    M_FIND,        /* start finding */
    M_LOCAL,       /* one of the page's own about: pages (about:source) */
    M_REPLY,       /* c the question; a and the answer */
    M_SLEEP,       /* tell your scroll, then end */
    M_REDRAW,
    M_CRASH,       /* (for testing: about:crashtab) crash on purpose */
    M_PING,        /* answer at once (T_PONG): are you still answering? */
    M_HANG,        /* (for testing: about:hangtab) stop answering on purpose */
    /* a tab -> the Browser */
    T_NAV = 40,    /* a remember, b a web page came; url \0 title */
    T_GO,          /* a remember, b new tab; url \0 form: somewhere this tab can't go itself */
    T_BACK, T_FORWARD,
    T_ADDRKEY,     /* a the key: you started typing an address */
    T_OFFER,       /* a program (0, 1 Crimson, 2 Windows), b KB; url \0 type: not a page */
    T_COOKIE_GET,  /* c the question; url */
    T_COOKIE_SET,  /* url \0 Set-Cookie value */
    T_CLIP_GET,    /* c the question */
    T_ALERT, T_CONFIRM, T_PROMPT,   /* c the question; the message */
    T_LOADING,     /* a 1/0 */
    T_TITLE,       /* the title */
    T_MEMORY,      /* a KB in use, b of it the script engine's */
    T_CONSOLE,     /* a level; the line */
    T_REPORT,      /* about:page, as HTML */
    T_SCROLLSTAT,  /* a draws, b ms in all, c the slowest */
    T_EDITED,      /* a form was typed in: don't let it sleep */
    T_SCROLL,      /* a: where it was scrolled to (before sleeping) */
    T_PONG,        /* the answer to M_PING */
    M_PART = 90    /* a piece: a the real type, b 2 the first (its header), 1 the last, 0 between */
};
#define PIECE (CHAN_MSG_MAX - (long)sizeof(struct msg))
static unsigned char msgbuf[CHAN_MSG_MAX];

/* Sends one message; pieces if it's big. 0 = sent; -1 = the other side is gone (or never took it). */
static void tab_pump(void);
static int send_raw(int ch, const void *m, long len) {
    for (int tries = 0; tries < 2500; tries++) {                  /* (5 s) */
        long r = chan_send(ch, m, len);
        if (r == 0) return 0;
        if (r != CHAN_FULL) return -1;
        if (as_tab) tab_pump();                                    /* (take ours meanwhile: the Browser may be waiting on us) */
        sleep_ms(2);
    }
    return -1;
}
static int send_msg(int ch, int type, int a, int b, int c, const void *data, long len) {
    static unsigned char out[CHAN_MSG_MAX];
    struct msg *h = (struct msg *)out;
    if (len <= PIECE) {
        h->type = type; h->a = a; h->b = b; h->c = c; h->len = len;
        if (len) memcpy(out + sizeof *h, data, (size_t)len);
        return send_raw(ch, out, (long)sizeof *h + len);
    }
    struct msg whole = { type, a, b, c, len };
    h->type = M_PART; h->a = type; h->b = 2; h->c = 0; h->len = sizeof whole;
    memcpy(out + sizeof *h, &whole, sizeof whole);
    if (send_raw(ch, out, (long)sizeof *h + (long)sizeof whole)) return -1;
    for (long at = 0; at < len; at += PIECE) {
        long n = len - at < PIECE ? len - at : PIECE;
        h->type = M_PART; h->a = type; h->b = at + n >= len; h->c = 0; h->len = n;
        memcpy(out + sizeof *h, (const char *)data + at, (size_t)n);
        if (send_raw(ch, out, (long)sizeof *h + n)) return -1;
    }
    return 0;
}
static int send_text(int ch, int type, int a, int b, int c, const char *s) { return send_msg(ch, type, a, b, c, s, (long)strlen(s) + 1); }
/* Two strings, one after the other (each ending with 0). */
static int send_two(int ch, int type, int a, int b, int c, const char *s1, const char *s2) {
    long l1 = (long)strlen(s1) + 1, l2 = (long)strlen(s2) + 1;
    char *d = malloc((size_t)(l1 + l2));
    if (!d) return -1;
    memcpy(d, s1, (size_t)l1); memcpy(d + l1, s2, (size_t)l2);
    int r = send_msg(ch, type, a, b, c, d, l1 + l2);
    free(d);
    return r;
}

/* The next whole message on channel ch (malloc'd; free it), or 0 if none yet.
   *gone = 1 if the other side has ended. */
#define ASSEMBLY 48
static struct { struct msg *m; long at; } asm_[ASSEMBLY];
static struct msg *get_msg(int ch, int *gone) {
    *gone = 0;
    for (;;) {
        long n = chan_recv(ch, msgbuf, sizeof msgbuf);
        if (n == CHAN_GONE) { *gone = 1; return 0; }
        if (n < (long)sizeof(struct msg)) return 0;
        struct msg *h = (struct msg *)msgbuf;
        if (h->len < 0 || (long)sizeof *h + h->len > n) continue;   /* (not a whole message: dropped) */
        if (h->type != M_PART) {
            struct msg *m = malloc(sizeof *m + (size_t)h->len + 1);
            if (!m) continue;
            memcpy(m, msgbuf, sizeof *m + (size_t)h->len);
            MSG_DATA(m)[m->len] = 0;
            return m;
        }
        int k = ch >= 0 && ch < ASSEMBLY ? ch : 0;
        if (h->b == 2) {                                           /* the first: the real header */
            struct msg whole;
            memcpy(&whole, msgbuf + sizeof *h, sizeof whole);
            free(asm_[k].m); asm_[k].m = 0;
            if (whole.len < 0 || whole.len > (64L << 20)) continue;
            asm_[k].m = malloc(sizeof whole + (size_t)whole.len + 1);
            if (asm_[k].m) { *asm_[k].m = whole; asm_[k].at = 0; }
            continue;
        }
        struct msg *m = asm_[k].m;
        if (!m || asm_[k].at + h->len > m->len) { free(m); asm_[k].m = 0; continue; }
        memcpy(MSG_DATA(m) + asm_[k].at, msgbuf + sizeof *h, (size_t)h->len);
        asm_[k].at += h->len;
        if (h->b == 1) { asm_[k].m = 0; MSG_DATA(m)[m->len] = 0; return m; }
    }
}
/* The second string of a message holding two. */
static const char *second(struct msg *m) { long l = (long)strlen(MSG_DATA(m)); return l + 1 < m->len ? MSG_DATA(m) + l + 1 : ""; }

/* ---------- (Ed10 V8) A tab's messages from the Browser, kept in order ---------- */
struct queued { struct msg *m; struct queued *next; };
static struct queued *q_first, *q_last;
static void q_add(struct msg *m) {
    struct queued *e = malloc(sizeof *e);
    if (!e) { free(m); return; }
    e->m = m; e->next = 0;
    if (q_last) q_last->next = e; else q_first = e;
    q_last = e;
}
static struct msg *q_take(void) {
    struct queued *e = q_first;
    if (!e) return 0;
    q_first = e->next;
    if (!q_first) q_last = 0;
    struct msg *m = e->m;
    free(e);
    return m;
}
/* Takes out the first waiting message that `want` says yes to. */
static struct msg *q_take_if(int (*want)(struct msg *)) {
    struct queued **pp = &q_first, *prev = 0;
    for (struct queued *e = q_first; e; prev = e, e = e->next) {
        if (!want(e->m)) { pp = &e->next; continue; }
        *pp = e->next;
        if (q_last == e) q_last = prev;
        struct msg *m = e->m;
        free(e);
        return m;
    }
    return 0;
}
/* (Ed10 V9) What the page was doing while it couldn't answer you, for about:page. work(what) says what comes
   next, and returns what it was; tab_pump, which hears you, closes the account. */
enum { W_REST, W_SCRIPT, W_READ, W_STYLE, W_LAYOUT, W_SHEETS, W_DRAW, W_NET, W_N };
static const char *const work_names[W_N] = { "other things", "running scripts", "reading scripts", "working out styles", "laying out", "reading stylesheets", "drawing", "waiting for the network" };
static int working; static long work_at, work_ms[W_N], work_all[W_N], heard_at;
static struct deaf { long ms, at; long did[W_N]; char who[100]; } deafs[4];
static long wheel_worst, wheel_late, wheel_n;           /* a turn of the wheel: how long the slowest waited; how many waited over 1/4 s; of how many */
static int work(int what) {
    int was = working;
    long now = uptime_ms();
    work_ms[was] += now - work_at; work_all[was] += now - work_at;
    working = what; work_at = now;
    return was;
}
static long page_at;                                                  /* the page came */
static long size_at, size_heard, size_shown, size_styled, size_told, size_done, size_work[W_N];   /* the window's last new size: when it was given, and what came of it */
static int style_all, style_some, sheets_all, sheets_new; static long style_all_ms, style_some_ms;   /* how often styles were worked out, and stylesheets read */
static void deafs_none(void) { style_all = style_some = sheets_all = sheets_new = 0; style_all_ms = style_some_ms = 0; page_at = uptime_ms(); size_at = 0; memset(deafs, 0, sizeof deafs); memset(work_all, 0, sizeof work_all); wheel_worst = wheel_late = wheel_n = 0; }
static void heard(void) {
    work(working);
    long ms = 0;
    for (int i = 1; i < W_N; i++) ms += work_ms[i];
    if (ms >= 200) {
        int k = 0;
        for (int i = 1; i < 4; i++) if (deafs[i].ms < deafs[k].ms) k = i;
        if (ms > deafs[k].ms) {
            deafs[k].ms = ms; deafs[k].at = work_at;
            memcpy(deafs[k].did, work_ms, sizeof work_ms);
            snprintf(deafs[k].who, sizeof deafs[k].who, "%s", js_running());
        }
    }
    memset(work_ms, 0, sizeof work_ms);
    heard_at = work_at;
}
static void wheel_took(struct msg *m) {
    long ms = (long)(unsigned)((unsigned)uptime_ms() - (unsigned)m->b);
    wheel_n++;
    if (ms > 250) wheel_late++;
    if (ms > wheel_worst) wheel_worst = ms;
}
static void tab_pump(void) {
    int gone;
    heard();
    struct msg *m;
    while ((m = get_msg(0, &gone))) {
        if (m->type == M_PING) { struct msg pong = { T_PONG, 0, 0, 0, 0 }; chan_send(0, &pong, (long)sizeof pong); free(m); continue; }   /* (at once: loading, scripts, anywhere) */
        q_add(m);
    }
    if (gone) exit(0);                                              /* (the Browser has ended) */
}
/* Is something you did waiting (not just a reply)? */
static int is_input(struct msg *m) { return m->type != M_REPLY; }
static int input_waiting(void) {
    tab_pump();
    for (struct queued *e = q_first; e; e = e->next) if (is_input(e->m)) return 1;
    return 0;
}
static int is_escape(struct msg *m) {
    if (m->type != M_EVENT || m->len < (long)sizeof(struct event)) return 0;
    struct event *e = (struct event *)MSG_DATA(m);
    return e->type == EVENT_KEY && e->key == KEY_ESCAPE;
}
/* Esc waiting? (It's taken.) */
static int escape_waiting(void) {
    tab_pump();
    struct msg *m = q_take_if(is_escape);
    if (m) { free(m); return 1; }
    return 0;
}

/* (Ed10 V9) A wheel's steps, waiting to be scrolled. What you turned while the page couldn't answer goes no
   further than a screen: it used to be gone through all at once. */
static int is_wheel(struct msg *m) { return m->type == M_EVENT && m->len >= (long)sizeof(struct event) && ((struct event *)MSG_DATA(m))->type == EVENT_WHEEL; }
static int is_first_wheel(struct msg *m) { static int blocked; if (m == q_first->m) blocked = 0; if (blocked) return 0;
    if (is_wheel(m)) return 1;
    int t = m->type == M_EVENT && m->len >= (long)sizeof(struct event) ? ((struct event *)MSG_DATA(m))->type : -1;
    if (m->type != M_REPLY && t != EVENT_MOUSE_MOVE && t != EVENT_MOUSE_UP) blocked = 1;     /* (a click before it is for the page as it stands) */
    return 0; }
static long wheel_waiting(void) {
    long steps = 0;
    for (struct msg *m; q_first && (m = q_take_if(is_first_wheel)); ) { steps += ((struct event *)MSG_DATA(m))->key; wheel_took(m); free(m); }
    return steps;
}

/* (Ed10 V9) Only where the mouse is now matters, not each place it passed: on a busy page, whose timers run between
   one thing you do and the next, a click waited behind them all (17 s, once). */
static int is_move(struct msg *m) { return m->type == M_EVENT && m->len >= (long)sizeof(struct event) && ((struct event *)MSG_DATA(m))->type == EVENT_MOUSE_MOVE; }
static struct msg *newest_move(struct msg *m) {
    while (is_move(m) && q_first && is_move(q_first->m)) { free(m); m = q_take(); }
    return m;
}
/* Is a click or a key next? */
static int press_next(void) {
    for (struct queued *e = q_first; e; e = e->next) if (is_input(e->m) && !is_move(e->m) && !is_wheel(e->m)) return 1;
    return 0;
}

/* A question to the Browser, and its answer (into out, at most max; its a in *a). -1: no answer. */
static int rpc_seq, rpc_want;
static int is_my_reply(struct msg *m) { return m->type == M_REPLY && m->c == rpc_want; }
static long rpc(int type, int a, const char *text, char *out, long max, int *ra) {
    int id = ++rpc_seq;
    if (send_text(0, type, a, 0, id, text ? text : "")) exit(0);
    rpc_want = id;
    long until = uptime_ms() + 60000;
    while (uptime_ms() < until) {
        tab_pump();
        struct msg *m = q_take_if(is_my_reply);
        if (m) {
            long n = m->len < max - 1 ? m->len : max - 1;
            if (n < 0) n = 0;
            if (out && max > 0) { memcpy(out, MSG_DATA(m), (size_t)n); out[n] = 0; }
            if (ra) *ra = m->a;
            free(m);
            return n;
        }
        struct event e;
        wait_event(&e, 100);                                        /* (woken by the reply) */
    }
    return -1;
}

/* ---------- Drawing the Browser's own parts ---------- */
static void block(int x, int y, int w, int h, unsigned c) { fill_rect(&pic, x, y, w, h, c); }
/* (Ed10 V8) Showing what's drawn: a tab, in the part of the Browser's window lent to it. */
static void show_part(int x, int y, int w, int h) { if (as_tab) { if (shown) tab_show(&pic, x, y, w, h); } else window_show_part(&pic, x, y, w, h); }

static void text_at(int x, int y, const char *s, unsigned fg, int max_chars) {
    for (int i = 0; s[i] && i < max_chars; i++) {
        const unsigned char *g = font + (unsigned char)s[i] * 16;
        for (int r = 0; r < 16; r++)
            for (int b = 0; b < 8; b++)
                if (g[r] & (0x80 >> b)) {
                    int px = x + i * 8 + b, py = y + r;
                    if (px >= 0 && py >= 0 && px < pic.width && py < pic.height) pic.pixels[(long)py * pic.width + px] = fg;
                }
    }
}

static long max_scroll(void) { long m = (long)T->lay.height + 16 - view_h(); return m < 0 ? 0 : m; }
static void keep_in_range(void) { if (T->scroll > max_scroll()) T->scroll = max_scroll(); if (T->scroll < 0) T->scroll = 0; }

static void draw_scrollbar(void);
static int breathing;                                      /* (Ed10 V9) in the middle of other work (breathe) */
static long drawn_scroll; static unsigned lays, drawn_lay;   /* (Ed10 V9) what the picture shows: which layout, scrolled how far */
static void draw_page(void) {
    int was = work(W_DRAW);
    keep_in_range();
    drawn_scroll = T->scroll; drawn_lay = lays;
    struct paint_target t = { pic.width, pic.height, pic.pixels };
    struct paint_view v;
    memset(&v, 0, sizeof v);
    v.x = 0; v.y = page_y; v.w = view_w(); v.h = view_h(); v.scroll = (int)T->scroll; v.font = font;
    v.hover = hover; v.focus = focus == F_FIELD ? field : 0; v.chosen = chosen; v.dark = set.dark; v.still = breathing;
    if (focus == F_FIND) { v.marks = finds; v.nmarks = nfinds; }
    if (T->awake && T->dom) paint_page(&t, &T->lay, &v);
    else { block(0, page_y, view_w(), view_h(), set.dark ? 0 : 0xFFFFFF); text_at(12, page_y + 8, "Loading...", 0x888888, 20); }
    draw_scrollbar();
    work(was);
}

static void draw_scrollbar(void) {
    int x = pic.width - SCROLL_W - 2, h = view_h();
    block(x, page_y, SCROLL_W + 2, h, 0x101010);
    long total = T->lay.height + 16;
    if (total > h) {
        int th = (int)((long)h * h / total);
        if (th < 20) th = 20;
        int ty = page_y + (int)((long)(h - th) * T->scroll / (total - h));
        block(x + 2, ty, SCROLL_W - 2, th, 0x5F5E5A);
    }
}

static void draw_status(void) {
    int y = pic.height - STATUS_H;
    block(0, y, pic.width, STATUS_H, 0x111111);
    block(0, y, pic.width, 1, 0x333333);
    int room = (pic.width - 16) / 8;
    if (focus == F_FIND) {
        char m[200];
        if (!find_text[0]) snprintf(m, sizeof m, "Find: _   (type a word; Enter: next; Esc: close)");
        else if (!nfinds) snprintf(m, sizeof m, "Find: %s_   not on this page", find_text);
        else snprintf(m, sizeof m, "Find: %s_   %d of %d   (Enter: next; Esc: close)", find_text, find_at + 1, nfinds);
        text_at(8, y + 4, m, find_text[0] && !nfinds ? UI_RED : UI_WHITE, room);
        return;
    }
    char right[80] = "";
    int rn = 0;
    if (T->pics_ok || T->pics_bad) rn += snprintf(right + rn, sizeof right - (size_t)rn, "%d picture%s%s (%ld KB %ld ms)  ", T->pics_ok, T->pics_ok == 1 ? "" : "s", T->images ? "..." : "", T->pic_kb, T->pic_ms);
    if (T->ads && !hover) snprintf(right + rn, sizeof right - (size_t)rn, "%d advert%s left out", T->ads, T->ads == 1 ? "" : "s");
    int rl = (int)strlen(right);
    if (rl) text_at(pic.width - 8 - rl * 8, y + 4, right, UI_DIM, rl);
    char msg[1200];
    unsigned fg = T->bad ? UI_RED : UI_FG;
    if (hover && strcmp(hover->tag, "a")) {
        const char *ty = dom_attr(hover, "type");
        int button = !strcmp(hover->tag, "button") || (ty && (!strcmp(ty, "submit") || !strcmp(ty, "image")));
        snprintf(msg, sizeof msg, "%s", button ? (dom_ancestor(hover, "form") ? "A button: click it to send the form." : "A button.") :
                 !strcmp(hover->tag, "select") ? "A list: click it to pick the next choice." :
                 ty && (!strcmp(ty, "checkbox") || !strcmp(ty, "radio")) ? "Click to tick or untick it." :
                 "A box to type in: click it, type, and Enter sends the form.");
        fg = UI_WHITE;
    } else if (hover) {
        const char *href = dom_attr(hover, "href");
        if (!href) href = "";
        if (starts_ci(href, "about:")) snprintf(msg, sizeof msg, "%s", href);
        else if (!web_resolve(T->base[0] ? T->base : T->url, href, msg, sizeof msg)) snprintf(msg, sizeof msg, "%s", href);
        fg = UI_WHITE;
    } else snprintf(msg, sizeof msg, "%s", T->status);
    text_at(8, y + 4, msg, fg, room - (rl ? rl + 2 : 0));
}

static void draw_tabs(void) {
    block(0, TABS_Y, pic.width, TOP_Y - TABS_Y, UI_BG);
    block(0, TOP_Y - 2, pic.width, 1, 0x333333);
    int x0, tw, fit, arrows;
    strip(&x0, &tw, &fit, &arrows);
    if (arrows) {
        ui_button(&pic, 6, TABS_Y, 16, TABS_H, "\x11", cur > 0 ? UI_NORMAL : UI_OFF);
        ui_button(&pic, plus_x() - 4 - 16, TABS_Y, 16, TABS_H, "\x10", cur < ntabs - 1 ? UI_NORMAL : UI_OFF);
    }
    for (int k = 0; k < fit && first_tab + k < ntabs; k++) {
        int i = first_tab + k, x = x0 + k * tw, w = tw - 4;
        struct tab *t = tabs[i];
        int on = i == cur;
        block(x, TABS_Y, w, TABS_H, on ? 0x2A0F18 : UI_BG);
        if (on) block(x, TABS_Y, w, 2, UI_RED);
        else draw_rect(&pic, x, TABS_Y, w, TABS_H, 0x333333);
        char title[40];
        const char *name = on && t->loading ? "Loading..." : t->title[0] ? t->title : (t->url[0] && strcmp(t->url, "about:start")) ? t->url : "New tab";
        int fitc = (w - 8 - 16) / 8;
        if (fitc > 39) fitc = 39;
        if (fitc < 1) fitc = 1;
        int n = 0;
        while (name[n] && n < fitc) { title[n] = name[n]; n++; }
        if (name[n] && n > 2) { title[n - 1] = '.'; title[n - 2] = '.'; }
        title[n] = 0;
        text_at(x + 6, TABS_Y + 4, title, on ? UI_WHITE : t->awake ? UI_FG : UI_DIM, fitc);
        text_at(x + w - 13, TABS_Y + 4, "x", on ? UI_FG : UI_DIM, 1);
    }
    ui_button(&pic, plus_x(), TABS_Y, 26, TABS_H, "+", UI_NORMAL);
}

static void draw_bar(void) {
    block(0, 0, pic.width, BAR_H + 2, UI_BG);
    ui_button(&pic, btn_x(0), 6, 30, 24, "\x1B", T->hist_at > 0 ? UI_NORMAL : UI_OFF);
    ui_button(&pic, btn_x(1), 6, 30, 24, "\x1A", T->hist_at < T->hist_n - 1 ? UI_NORMAL : UI_OFF);
    ui_button(&pic, btn_x(2), 6, 30, 24, T->loading ? "X" : "R", T->loading ? UI_ACTIVE : UI_NORMAL);
    text_box_draw(&pic, &address, addr_x(), 7, addr_w(), focus == F_ADDRESS);
    ui_button(&pic, clear_x(), 7, 22, 22, "x", address.len ? UI_NORMAL : UI_OFF);
    ui_button(&pic, go_x(), 6, 40, 24, "Go", UI_NORMAL);
    ui_button(&pic, menu_x(), 6, 30, 24, "\xF0", menu_open ? UI_ACTIVE : UI_NORMAL);
}

static const char *const menu_items[][2] = {
    { "New tab", "Ctrl+T" }, { "Save this site", "Ctrl+D" }, { "Saved sites", "" }, { "History", "" },
    { "All tabs", "" }, { "Downloads", "" }, { "Save page to Downloads", "Ctrl+S" }, { "Find on page", "Ctrl+F" },
    { "Home page", "" }, { "Make this the home page", "" }, { "Settings", "" }, { "Programs", "" }, { "Cookies", "" } };
#define MENU_N 13
static int menu_left(void) { return pic.width - 6 - MENU_W; }
static int menu_h(void) { return MENU_N * ITEM_H + 8; }

static void draw_menu(void) {
    int x = menu_left(), y = BAR_H;
    block(x, y, MENU_W, menu_h(), 0x161616);
    draw_rect(&pic, x, y, MENU_W, menu_h(), UI_FG);
    for (int i = 0; i < MENU_N; i++) {
        int iy = y + 4 + i * ITEM_H;
        text_at(x + 12, iy + 4, menu_items[i][0], UI_WHITE, 30);
        int kl = (int)strlen(menu_items[i][1]);
        text_at(x + MENU_W - 12 - kl * 8, iy + 4, menu_items[i][1], UI_DIM, kl);
    }
}

static void parent_draw_all(void);
static void draw_all(void) {
    if (!as_tab) { parent_draw_all(); return; }
    if (!shown || !pic.pixels) return;
    draw_page();
    draw_status();
    show_part(0, 0, 0, 0);
}

/* (Ed10 V7) After a scroll from `was`: what's already drawn is moved, and only
   the newly shown strip is painted (a page with fixed parts is drawn whole:
   they stay put while the rest moves). */
static void draw_scrolled(void) {
    long dy = T->scroll - drawn_scroll;                         /* (a script may have moved it, or had the page laid out, since) */
    int h = view_h(), w = view_w();
    if (!dy && lays == drawn_lay) return;
    int whole = lays != drawn_lay || !T->awake || !T->dom || focus == F_FIND || dy >= h || -dy >= h;
    for (int i = 0; !whole && i < T->lay.n; i++) {
        const struct layout_item *it = &T->lay.items[i];
        if ((it->flags & LF_FIXED) && !it->gone && !it->unseen && it->w > 0 && it->h > 0 && it->kind != LI_CLIP && !(it->kind == LI_RECT && it->color >> 24 == 255)) whole = 1;
    }
    if (whole) { draw_page(); show_part(0, page_y, pic.width, h); return; }
    drawn_scroll = T->scroll;
    int d = (int)(dy < 0 ? -dy : dy);
    unsigned *px = pic.pixels;
    if (dy > 0) for (int r = 0; r < h - d; r++) memcpy(px + (long)(page_y + r) * pic.width, px + (long)(page_y + r + d) * pic.width, (size_t)w * 4);
    else for (int r = h - 1; r >= d; r--) memcpy(px + (long)(page_y + r) * pic.width, px + (long)(page_y + r - d) * pic.width, (size_t)w * 4);
    struct paint_target t = { pic.width, pic.height, pic.pixels };
    struct paint_view v;
    memset(&v, 0, sizeof v);
    v.x = 0; v.w = w; v.font = font;
    v.hover = hover; v.focus = focus == F_FIELD ? field : 0; v.chosen = chosen; v.dark = set.dark; v.still = breathing;
    if (dy > 0) { v.y = page_y + h - d; v.h = d; v.scroll = (int)(T->scroll + h - d); }
    else { v.y = page_y; v.h = d; v.scroll = (int)T->scroll; }
    paint_page(&t, &T->lay, &v);
    draw_scrollbar();
    show_part(0, page_y, pic.width, h);
}

static int wholes;                                         /* how often all of them were worked out since the page was laid out (each time's are kept until then: css_laid) */
static int js_stop(void);
extern void (*js_read_breathe)(void);                      /* (third_party/quickjs) */
static long scroll_draws, scroll_page_ms, scroll_worst;  /* (Ed10 V7) scrolling's draws, for about:page */
static void scroll_steps(long steps) {
    long most = view_h() / (54 * zoom());
    if (most < 1) most = 1;
    if (steps > most) steps = most;
    if (steps < -most) steps = -most;
    T->scroll += steps * 54 * zoom();
    keep_in_range();
    T->images = set.pictures;
    long t0 = uptime_ms();
    draw_scrolled();
    long took = uptime_ms() - t0;
    scroll_draws++; scroll_page_ms += took; if (took > scroll_worst) scroll_worst = took;
    send_msg(0, T_SCROLLSTAT, (int)scroll_draws, (int)scroll_page_ms, (int)scroll_worst, 0, 0);
}
/* (Ed10 V9) Asked now and then while a script runs, or waits for what it asked for: Esc stops it (1). And the
   page can be scrolled meanwhile, as it was last laid out. */
static int pointing;                                       /* a click is on its way: it's for the page as it stands */
static void scroll_meanwhile(void) {
    if (!shown || !T->awake || !T->dom || !pic.pixels || !T->lay.n || pointing) return;
    long steps = wheel_waiting();
    if (steps) { int was = work(W_DRAW); scroll_steps(steps); work(was); }
}
/* A new size (and being shown, or asked to draw) is heard at once too: a page's scripts can go on for a long time. */
static void tab_control(struct msg *m);
static int is_window(struct msg *m) {
    static int blocked;
    if (m == q_first->m) blocked = 0;
    if (blocked) return 0;
    if (m->type == M_SIZE || m->type == M_SHOW || m->type == M_REDRAW) return 1;
    int t = m->type == M_EVENT && m->len >= (long)sizeof(struct event) ? ((struct event *)MSG_DATA(m))->type : -1;
    if (m->type != M_REPLY && t != EVENT_MOUSE_MOVE && t != EVENT_MOUSE_UP && t != EVENT_WHEEL) blocked = 1;
    return 0;
}
static int fetching;                                       /* a script's request is on its way: no stylesheets can be fetched now */
static int meanwhile(void) {
    int stop = escape_waiting();                                /* (hears what's new, too) */
    if (stop) return stop;
    if (T->awake && T->dom && T->css && !pointing && !breathing && !fetching && q_first)
        for (struct msg *m; q_first && (m = q_take_if(is_window)); ) {
            int was = work(W_REST);
            if (js_unsaid(T->js)) T->restyle_due = 1;           /* (what this script changed so far may have a style from long ago: see relayout) */
            tab_control(m);
            work(was);
            free(m);
        }
    scroll_meanwhile();
    return 0;
}
/* The same from the middle of working out styles, laying out, reading a stylesheet or a script: only scrolling
   (Esc, a new size and the rest wait), with the pictures there are (paint_missed: some have to be drawn anew after). */
static void breathe(void) {
    static long last;
    if (!as_tab || breathing) return;
    long now = uptime_ms();
    if (now - last < 40) return;
    breathing = 1;
    tab_pump();
    scroll_meanwhile();
    breathing = 0;
    last = uptime_ms();
}

static void parent_status(void);
static void show_status(void) { if (!as_tab) { parent_status(); return; } draw_status(); show_part(0, pic.height - STATUS_H, pic.width, STATUS_H); }
static void say(const char *m, int bad) { snprintf(T->status, sizeof T->status, "%s", m); T->bad = bad; show_status(); }
static void loading_note(const char *m) { say(m, 0); }
/* (Ed10 V8) A tab tells the Browser what the Browser shows for it. */
static int edited_told;
static void mark_edited(void) { T->edited = 1; if (as_tab && !edited_told) { edited_told = 1; send_msg(0, T_EDITED, 0, 0, 0, 0, 0); } }
static void set_loading(int v) { loading = v; if (as_tab) send_msg(0, T_LOADING, v, 0, 0, 0, 0); }
static void send_memory(void) {
    long taken = 0, waiting = 0, held = 0;
    malloc_stats(&taken, &waiting, &held);
    if (as_tab) send_msg(0, T_MEMORY, (int)((taken - waiting - held) >> 10), (int)(js_memory() >> 10), (int)(taken >> 10), 0, 0);
}
/* The site this tab is kept to ("" until its first page; then it may load only
   pages there itself: anything else, it asks the Browser to open). */
static char my_site[160];
static int tab_can_open(const char *url) {
    struct web_url u;
    return my_site[0] && is_web(url) && web_parse_url(url, &u) && web_in_site(u.host, my_site);
}
static int tab_follow_ok(const char *url) { return tab_can_open(url); }
static void set_title(void) {
    if (as_tab) { send_text(0, T_TITLE, 0, 0, 0, T->title); return; }       /* (Ed10 V8) the Browser shows it */
    char t[200]; snprintf(t, sizeof t, "%s", T->title[0] ? T->title : "Browser"); window_title(t, "Browser");
}

/* ---------- A page: tree, styles, layout ---------- */
static long page_gens;
static int size_ready;                                       /* (Ed10 V9) the page is as it should be at its new size: its scripts can hear of it */
static long resized_at;                                      /* (Ed10 V9) the window got wider or narrower then, and the styles for that aren't in yet (0: they are) */
static int measure_due, resize_due;                          /* (Ed10 V9) tell the page's scripts: it was laid out; the window has another size */
static void old_sheets_free(struct tab *t) {
    for (int i = 0; i < t->ncss_old; i++) css_free(t->css_old[i]);
    free(t->css_old); t->css_old = 0; t->ncss_old = 0;
}
static void free_page(struct tab *t) {
    t->gen = ++page_gens;                  /* (Ed10 V7: a picture decoded for the old page isn't for this one) */
    /* (Ed10 V5) Forget the old page's elements first: the bottom line is
       drawn while the next page loads, and it read hover's freed element
       (the Browser's crashes since Ed10 V1, e.g. DuckDuckGo's captcha). */
    if (t == T) {
        hover = chosen = field = 0;
        if (focus == F_FIELD) focus = F_PAGE;
    }
    layout_free(&t->lay);
    js_page_free(t->js);
    t->js = 0;
    css_free(t->css); old_sheets_free(t);
    dom_free(t->dom);
    t->css = 0; t->dom = 0;
    for (int i = 0; i < t->nkept; i++) { free(t->kept[i].url); free(t->kept[i].text); }
    free(t->kept); t->kept = 0; t->nkept = 0; t->sheets_due = 0;
    if (t == T) { resize_due = measure_due = 0; resized_at = 0; }
    t->laid_w = 0;
}

/* (Ed9 V3.3) For working on the page engine: about:set?layoutlog=1 writes
   the first screen's big pieces to about:console after each layout. */
static int layoutlog;
static void js_console(int level, const char *text);

static int rects_ok;                                       /* (Ed10 V9) where each element's drawn things are has been worked out since the last layout (js_rect) */
/* (Ed10 V9) Styles: only what changed, if that can be told (css_touch_...). */
static int styled_w, styled_h;                             /* (not 0: they're still for a window of that size; tab_resize) */
static void styles_now(struct tab *t) {
    int w = styled_w ? styled_w : view_w() / zoom(), h = styled_h ? styled_h : view_h() / zoom();
    int was = work(W_STYLE), all = css_touched_all(t->dom, t->css, w, h);
    long a = uptime_ms();
    if (all) { wholes++; style_all++; } else style_some++;
    css_compute_touched(t->dom, t->css, w, h);
    *(all ? &style_all_ms : &style_some_ms) += uptime_ms() - a;
    work(was);
}
static void relayout(struct tab *t) {
    if (!t->dom) return;
    /* (Ed10 V6.1) Elements a script added since the last restyle have no style yet;
       laying them out read a null style (the Browser's crash of 2026-12-13, 23:28).
       Then their styles are worked out first. */
    /* (Ed10 V9) The same if a restyle is due: what a script took out and put back has a style from before,
       and what that points to (its grid areas, its variables) may be gone. */
    if (t->restyle_due && t->css) styles_now(t);
    else for (struct dom_node *n = t->dom; n; n = dom_next(n, t->dom))
        if (n->type == DOM_ELEMENT && !n->style && t->css) { styles_now(t); break; }
    layout_set_view_height(view_h());               /* (Ed9 V3.3) for position: fixed */
    /* (Ed10 V9) Beside the old one, which can be scrolled until this is done. */
    struct layout now, old = t->lay;
    memset(&now, 0, sizeof now);
    int was = work(W_LAYOUT);
    layout_page(&now, t->dom, view_w(), set.dark, zoom());
    work(was);
    t->lay = now;
    layout_free(&old);
    css_laid(t->css); old_sheets_free(t);
    rects_ok = 0; wholes = 0; lays++;
    if (layoutlog && t == T) {
        int shown = 0;
        for (int i = 0; i < t->lay.n && shown < 20; i++) {
            struct layout_item *it = &t->lay.items[i];
            if (it->y > 700 || (it->kind == LI_TEXT && it->w < 200) || (long)it->w * it->h < 30000) continue;
            char line[200];
            const char *cl = dom_attr(it->node, "class");
            snprintf(line, sizeof line, "#%d kind %d at %d,%d %dx%d %s.%.60s%s", i, it->kind, it->x, it->y, it->w, it->h,
                     it->node->tag, cl ? cl : "", (it->flags & LF_FIXED) ? " FIXED" : "");
            js_console(0, line);
            shown++;
        }
    }
    t->laid_w = view_w();
    if (t == T) keep_in_range();
}

static long report_at; static int report_due;   /* (Ed10 V9) about:page is sent again after the page has changed, at most every 5 s */
static long t_parse, t_style, t_layout;     /* (timings, for the bottom line while testing) */
static long t_scripts;
static int page_refer;                                       /* (Ed10 V9) the next page's Referrer-Policy header */
static void stylesheets(struct tab *t, int fetch);
static long whole_ms;                                        /* (Ed10 V9) what working out all the styles took, the last time */
static int sheets_poll(void) { int stop = escape_waiting(); if (!stop) breathe(); return stop; }   /* (Ed10 V9) */
static void restyle(struct tab *t) {
    if (!t->dom) return;
    long a = uptime_ms();
    if (t->sheets_due) {                    /* (Ed10 V5) scripts changed the styles themselves */
        char was[300];
        int was_bad = t->bad;
        snprintf(was, sizeof was, "%s", t->status);
        int doing = work(W_SHEETS);
        int (*polled)(void) = web_poll;
        web_poll = as_tab ? sheets_poll : 0;
        stylesheets(t, !t->internal && is_web(t->url));
        web_poll = polled;
        work(doing);
        t->sheets_due = 0;
        snprintf(t->status, sizeof t->status, "%s", was);   /* (not "Getting the page's styles..." for good) */
        t->bad = was_bad;
    }
    int whole = css_touched_all(t->dom, t->css, view_w() / zoom(), view_h() / zoom());
    styles_now(t);
    if (whole) whole_ms = uptime_ms() - a;
    t->restyle_due = 0;                     /* (relayout would do it again) */
    long styles = uptime_ms() - a, b = uptime_ms();
    relayout(t);
    long layout = uptime_ms() - b;
    for (int again = 0; again < 2; again++) {               /* (Ed10 V9) @container rules: now that the widths are known */
        b = uptime_ms();
        int moved = css_containers_moved(t->dom, t->css);
        if (moved) css_compute_moved(t->dom, t->css, view_w() / zoom(), view_h() / zoom());
        styles += uptime_ms() - b;
        if (!moved) break;
        b = uptime_ms();
        relayout(t);
        layout += uptime_ms() - b;
    }
    t_style = styles; t_layout = layout;
    t->restyled_at = uptime_ms(); t->restyle_cost = t->restyled_at - a;
    t->restyle_due = t->relayout_due = 0;
    report_due = measure_due = 1;
    if (t == T) { js_laid(t->js); size_ready = 1; }
}

/* Elements that plainly hold an advert: taken out of the tree. */
static int remove_ads(struct dom_node *doc) {
    int n = 0;
    struct dom_node *k = doc;
    while (k) {
        if (k->type == DOM_ELEMENT && strcmp(k->tag, "body") && strcmp(k->tag, "html")) {
            char cid[400];
            const char *c = dom_attr(k, "class"), *i = dom_attr(k, "id");
            snprintf(cid, sizeof cid, "%s %s", c ? c : "", i ? i : "");
            if ((c || i) && web_looks_like_ad(cid)) {
                struct dom_node *next = k->next ? k->next : 0;
                struct dom_node *up = k->parent;
                dom_free(k);
                n++;
                if (next) { k = next; continue; }
                while (up && up != doc && !up->next) up = up->parent;
                k = up && up != doc ? up->next : 0;
                continue;
            }
        }
        k = dom_next(k, doc);
    }
    return n;
}

/* (Ed10 V3) Up to 48 linked stylesheets, 16 MB in all (it was 16
   sheets: GitHub has 16 in its <head> and its header's in the <body>). */
#define SHEETS_MAX 48
#define SHEETS_BYTES (16L << 20)
static int sheets_got, sheets_failed, sheets_skipped;
/* (Ed10 V6) A linked sheet's url(...)s made whole, from the sheet's own address
   (they're relative to it, not to the page). A new string, or 0. */
static char *sheet_urls(const char *css, long len, const char *sheet_url) {
    long room = len * 2 + 1024, n = 0;
    char *out = malloc((size_t)room);
    if (!out) return 0;
    for (long i = 0; i < len; ) {
        if (i + 4 <= len && (css[i] == 'u' || css[i] == 'U') && !strncmp(css + i + 1, "rl(", 3) && (i == 0 || !isalnum((unsigned char)css[i - 1]))) {
            long j = i + 4;
            while (j < len && (css[j] == ' ' || css[j] == '\t')) j++;
            char q = j < len && (css[j] == '"' || css[j] == '\'') ? css[j++] : 0;
            long s0 = j;
            while (j < len && (q ? css[j] != q : (css[j] != ')' && css[j] != ' '))) j++;
            char u[1100], abs[1100];
            long ul = j - s0;
            if (ul > 0 && ul < (long)sizeof u) {
                memcpy(u, css + s0, (size_t)ul); u[ul] = 0;
                if (!starts_ci(u, "data:") && u[0] != '#' && web_resolve(sheet_url, u, abs, sizeof abs)) {
                    long al = (long)strlen(abs);
                    if (n + al + 8 + (len - i) >= room) { room = (n + al + 8 + (len - i)) * 2; char *m = realloc(out, (size_t)room); if (!m) { free(out); return 0; } out = m; }
                    memcpy(out + n, "url(", 4); n += 4;
                    if (q) out[n++] = q;
                    memcpy(out + n, abs, (size_t)al); n += al;
                    i = j;                                         /* (the rest: closing quote, bracket) */
                    continue;
                }
            }
        }
        if (n + 2 >= room) { room *= 2; char *m = realloc(out, (size_t)room); if (!m) { free(out); return 0; } out = m; }
        out[n++] = css[i++];
    }
    out[n] = 0;
    return out;
}

/* (Ed10 V9) First all the texts, in the page's order; then only what's new among them is read, if that can be
   done (css_update), or all of it, for a new css_sheet. */
#define STYLES_MAX 4096
static struct css_text *texts; static char **texts_own; static int ntexts, texts_room;
static void text_add(const char *text, char *own, long len) {
    if (ntexts == texts_room && ntexts < STYLES_MAX) {
        int room = texts_room ? texts_room * 2 : 64;
        struct css_text *a = realloc(texts, (size_t)room * sizeof *a);
        if (a) texts = a;
        char **b = realloc(texts_own, (size_t)room * sizeof *b);
        if (b) texts_own = b;
        if (a && b) texts_room = room;
    }
    if (ntexts == texts_room) { free(own); return; }
    texts_own[ntexts] = own;
    texts[ntexts++] = (struct css_text){ text, len };
}
static void stylesheets(struct tab *t, int fetch) {
    const int linked = fetch;
    ntexts = 0;
    int w = view_w() / zoom(), got = 0, tried = 0;
    long bytes = 0;
    sheets_got = sheets_failed = sheets_skipped = 0;
    for (struct dom_node *n = t->dom; n; n = dom_next(n, t->dom)) {
        if (n->type != DOM_ELEMENT) continue;
        if (!strcmp(n->tag, "style") && n->first) {
            const char *media = dom_attr(n, "media");
            if (media && strstr(media, "print")) continue;
            if (!n->first->next) { if (n->first->text) text_add(n->first->text, 0, (long)strlen(n->first->text)); }
            else { char *all = dom_text_content(n); if (all) text_add(all, all, (long)strlen(all)); }  /* (a rule per text node, from scripts) */
        }
        if (linked && !strcmp(n->tag, "link")) {
            const char *rel = dom_attr(n, "rel"), *href = dom_attr(n, "href"), *media = dom_attr(n, "media");
            if (!rel || !href || !strstr(rel, "stylesheet") || strstr(rel, "alternate") || (media && strstr(media, "print"))) continue;
            if (tried >= SHEETS_MAX || bytes >= SHEETS_BYTES) { sheets_skipped++; continue; }
            char url[1100], m[200];
            if (!web_resolve(t->base[0] ? t->base : t->url, href, url, sizeof url) || !is_web(url)) continue;
            tried++;
            int k = 0;
            while (k < t->nkept && strcmp(t->kept[k].url, url)) k++;
            if (k < t->nkept) {                                  /* (had it already) */
                if (t->kept[k].text) { text_add(t->kept[k].text, 0, t->kept[k].len); got++; bytes += t->kept[k].len; }
                else sheets_failed++;
                continue;
            }
            if (!fetch) { sheets_failed++; continue; }
            snprintf(m, sizeof m, "Getting the page's styles (%d)...  (Esc stops)", tried);
            say(m, 0);
            web_referrer = t->refer;
            int doing = work(W_NET);
            int ok = web_resource(url, t->url, &res, "text/css,*/*", 2L << 20) == 0;
            work(doing);
            if (!ok && res.stopped) { fetch = 0; continue; }     /* (Esc: no more are fetched; those that are here still count) */
            /* (Ed10 V6) its url()s made whole from its own address; kept to read again later */
            char *text = ok ? sheet_urls(res.body, res.body_len, url) : 0;
            long tl = text ? (long)strlen(text) : 0;
            if (ok) {
                if (text) { char *own = malloc((size_t)tl + 1); if (own) { memcpy(own, text, (size_t)tl + 1); text_add(own, own, tl); } }
                got++; bytes += tl;
            } else sheets_failed++;
            struct kept_sheet *ks = realloc(t->kept, (size_t)(t->nkept + 1) * sizeof *ks);
            char *ku = ks ? strdup_(url) : 0;
            if (ks) t->kept = ks;
            if (ks && ku) {
                ks = &t->kept[t->nkept++];
                ks->url = ku; ks->text = text; ks->len = text ? tl : 0;     /* (text 0: it failed, or no memory) */
                text = 0;
            } else free(ku);
            free(text);
        }
    }
    sheets_got = got;
    if (t->css && css_update(t->css, t->dom, texts, ntexts, w)) sheets_new++;
    else {
        struct css_sheet *s = css_new();
        css_fill(s, texts, ntexts, w);
        struct css_sheet **m = t->css ? realloc(t->css_old, (size_t)(t->ncss_old + 1) * sizeof *m) : 0;
        if (m) { t->css_old = m; m[t->ncss_old++] = t->css; }  /* (no memory for that: it's left, not freed under what's drawn) */
        t->css = s;
        sheets_all++;
    }
    for (int i = 0; i < ntexts; i++) free(texts_own[i]);
    ntexts = 0;
}

static void page_title(void);

/* The page's tree from HTML, styled and laid out. */
static long mem_between;                    /* (Ed10 V5) memory in use once the last page was freed (for the console) */
static struct dom_node *tab_from;                             /* where Tab goes on from when nothing has the focus (only compared, never read) */
static void find_all(void);
static void build_page(const char *html, long len, int internal) {
    free_page(T);
    deafs_none();
    { long tk = 0, fr = 0, hd = 0; malloc_stats(&tk, &fr, &hd); mem_between = tk - fr - hd; }
    T->internal = internal;
    long t0 = uptime_ms();
    T->dom = dom_parse(html, len);
    t_parse = uptime_ms() - t0;
    if (!T->dom) T->dom = dom_parse("<p>Not enough memory for this page.", 33);
    T->refer = page_refer; page_refer = 0;                     /* (Ed10 V9) from its headers, or <meta name="referrer"> */
    for (struct dom_node *m = T->dom; m; m = dom_next(m, T->dom)) {
        const char *k = m->type == DOM_ELEMENT && !strcmp(m->tag, "meta") ? dom_attr(m, "name") : 0, *v = k && strlen(k) == 8 && starts_ci(k, "referrer") ? dom_attr(m, "content") : 0;
        if (v) T->refer = web_referrer_policy(v);
    }
    T->ads = set.ads && !internal ? remove_ads(T->dom) : 0;
    /* Scripts: web pages only, if allowed. (Ed10 V5) They run after the page is
       shown, one at a time from the main loop (run_one_script). */
    t_scripts = 0;
    T->load_status[0] = 0;
    if (!internal && set.scripts && is_web(T->url)) {
        T->js = js_page_new(T->dom, T->url);
        js_scripts_begin(T->js);
    }
    page_title();
    struct dom_node *base = dom_find(T->dom, "base");
    if (base && dom_attr(base, "href")) web_resolve(T->url, dom_attr(base, "href"), T->base, sizeof T->base);
    else T->base[0] = 0;
    T->script_bytes = 0;
    for (struct dom_node *n = T->dom; n; n = dom_next(n, T->dom))
        if (n->type == DOM_ELEMENT && !strcmp(n->tag, "script") && n->first && n->first->text) T->script_bytes += (long)strlen(n->first->text);
    stylesheets(T, !internal && is_web(T->url));
    js_styles_changed(T->js);                       /* (read just now: clears it) */
    T->awake = 1;
    T->edited = 0;
    T->scroll = 0;
    T->keep = 0;
    T->images = set.pictures;
    T->pics_ok = T->pics_bad = 0;
    hover = chosen = field = tab_from = 0;
    find_at = -1; nfinds = 0;
    if (focus == F_FIELD) focus = F_PAGE;                      /* (not from Find: the new page could take the keys) */
    restyle(T);
    if (focus == F_FIND && find_text[0]) find_all();
    set_title();
}

/* The page's <title>, in the screen's characters. */
static void page_title(void) {
    T->title[0] = 0;
    struct dom_node *title = dom_find(T->dom, "title");
    if (title) {
        char *t = dom_text_content(title);
        if (t) {
            int n = 0, sp = 0;
            const unsigned char *p = (const unsigned char *)t, *e = p + strlen(t);
            while (p < e && n < (int)sizeof T->title - 4) {
                unsigned cp = web_next_char(&p, e);
                if (cp == ' ' || cp == '\n' || cp == '\t' || cp == '\r') { sp = n > 0; continue; }
                char one[2];
                const char *s = web_spell(cp, one);
                if (*s && sp) { T->title[n++] = ' '; sp = 0; }
                while (*s && n < (int)sizeof T->title - 4) T->title[n++] = *s++;
            }
            T->title[n] = 0;
            free(t);
        }
    }
}

/* ---------- Pages the Browser writes itself ---------- */
static char *ab;
static long ab_len, ab_room;
static void ab_add(const char *s) {
    long n = (long)strlen(s);
    if (ab_len + n + 1 > ab_room) {
        long room = ab_room ? ab_room * 2 : 16384;
        while (room < ab_len + n + 1) room *= 2;
        char *b = realloc(ab, (size_t)room);
        if (!b) return;
        ab = b; ab_room = room;
    }
    memcpy(ab + ab_len, s, (size_t)n + 1);
    ab_len += n;
}
static void ab_esc(const char *s) {
    char one[2] = { 0, 0 };
    for (; *s; s++) {
        if (*s == '&') ab_add("&amp;"); else if (*s == '<') ab_add("&lt;"); else if (*s == '>') ab_add("&gt;");
        else if (*s == '"') ab_add("&quot;"); else if (*s == '\n') ab_add("<br>");
        else { one[0] = *s; ab_add(one); }
    }
}
static void ab_link(const char *href, const char *text) { ab_add("<a href=\""); ab_esc(href); ab_add("\">"); ab_esc(text); ab_add("</a>"); }
static void ab_start(void) {
    ab_len = 0;
    if (ab) ab[0] = 0;
    ab_add("<style>html,body{background:#000;color:#C2C3C7}body{margin:14px 18px}a{color:#FF5577}"
           "h1,h2,b{color:#FFFFFF}h1{font-size:1.5em}h2{font-size:1em;margin-top:1.4em}li{margin:2px 0}"
           ".dim{color:#888}</style>");
}
static int internal_due;                    /* (Ed10 V8, the Browser) a page of its own to send to the tab */
static const char *internal_site = "about";
static void ab_show(void) { if (!as_tab) { internal_due = 1; return; } build_page(ab ? ab : "", ab_len, 1); }

static void show_problem(const char *heading, const char *message) {
    ab_start();
    ab_add("<title>"); ab_esc(heading); ab_add("</title><h1>"); ab_esc(heading); ab_add("</h1><p>");
    ab_esc(message); ab_add("</p>");
    ab_show();
}

/* A text file (or a text/plain page): shown as it is. */
static void show_text(const char *s, long len) {
    ab_len = 0;
    if (ab) ab[0] = 0;
    ab_add("<pre style=\"margin:8px\">");
    char buf[2] = { 0, 0 };
    for (long i = 0; i < len; i++) {
        char c = s[i];
        if (c == '&') ab_add("&amp;"); else if (c == '<') ab_add("&lt;"); else if (c == '>') ab_add("&gt;");
        else if (c) { buf[0] = c; ab_add(buf); }
    }
    ab_add("</pre>");
    build_page(ab, ab_len, 0);
}

/* ---------- Files in /browser ---------- */
static char *read_all(const char *path, long *len) {
    long size = file_size(path);
    *len = 0;
    if (size < 0) return 0;
    char *b = malloc(size + 1);
    if (!b) return 0;
    long got = size ? file_read(path, 0, b, size) : 0;
    if (got < 0) got = 0;
    b[got] = 0;
    *len = got;
    return b;
}

static void save_settings(void) {
    char b[1400];
    int n = snprintf(b, sizeof b, "engine=%d\nads=%d\nbig=%d\nsleep=%d\nhistory=%d\ndark=%d\npictures=%d\ncookies=%d\nscripts=%d\nhome=%s\n",
                     set.engine, set.ads, set.big, set.sleep_min, set.history, set.dark, set.pictures, set.cookies, set.scripts, set.home);
    make_folder(DIR);
    long r = file_write(DIR "/settings", b, n);
    if (r < 0) { char m[200]; snprintf(m, sizeof m, "Couldn't keep the settings: %s", error_text(r)); say(m, 1); }
}

static void load_settings(void) {
    long len;
    char *b = read_all(DIR "/settings", &len);
    if (!b) return;
    for (char *l = b; *l; ) {
        char *e = strchr(l, '\n');
        if (e) *e = 0;
        char *eq = strchr(l, '=');
        if (eq) {
            *eq = 0;
            const char *v = eq + 1;
            if (!strcmp(l, "engine")) { set.engine = atoi(v); if (set.engine < 0 || set.engine >= ENGINES) set.engine = 0; }
            else if (!strcmp(l, "ads")) set.ads = atoi(v) != 0;
            else if (!strcmp(l, "big")) set.big = atoi(v) != 0;
            else if (!strcmp(l, "sleep")) { set.sleep_min = atoi(v); if (set.sleep_min < 0) set.sleep_min = 0; }
            else if (!strcmp(l, "history")) set.history = atoi(v) != 0;
            else if (!strcmp(l, "dark")) set.dark = atoi(v) != 0;
            else if (!strcmp(l, "pictures")) set.pictures = atoi(v) != 0;
            else if (!strcmp(l, "cookies")) set.cookies = atoi(v) != 0;
            else if (!strcmp(l, "scripts")) set.scripts = atoi(v) != 0;
            else if (!strcmp(l, "home") && *v) snprintf(set.home, sizeof set.home, "%s", v);
        }
        if (!e) break;
        l = e + 1;
    }
    free(b);
}

struct item { char *url, *title; };
static int read_list(const char *path, struct item **out, char **buf) {
    long len;
    *out = 0;
    *buf = read_all(path, &len);
    if (!*buf) return 0;
    int n = 0, room = 64;
    struct item *e = malloc(room * (long)sizeof *e);
    if (!e) return 0;
    for (char *l = *buf; *l; ) {
        char *nl = strchr(l, '\n');
        if (nl) *nl = 0;
        char *tab = strchr(l, '\t');
        if (tab) *tab = 0;
        if (*l) {
            if (n == room) { struct item *m = realloc(e, (size_t)(room * 2) * sizeof *e); if (!m) break; e = m; room *= 2; }
            e[n].url = l; e[n].title = tab ? tab + 1 : l; n++;
        }
        if (!nl) break;
        l = nl + 1;
    }
    *out = e;
    return n;
}

static int write_list(const char *path, struct item *e, int n, int skip) {
    long room = 64;
    for (int i = 0; i < n; i++) room += (long)strlen(e[i].url) + (long)strlen(e[i].title) + 2;
    char *b = malloc(room);
    if (!b) return -1;
    long len = 0;
    for (int i = 0; i < n; i++) if (i != skip) len += snprintf(b + len, (size_t)(room - len), "%s\t%s\n", e[i].url, e[i].title);
    make_folder(DIR);
    long r = file_write(path, b, len);
    free(b);
    return r < 0 ? -1 : 0;
}

static void clean_title(char *t) { for (; *t; t++) if (*t == '\t' || *t == '\n' || *t == '\r') *t = ' '; }

static void remember_visit(void) {
    if (!set.history || !is_web(T->url)) return;
    char line[1400], title[160];
    snprintf(title, sizeof title, "%s", T->title[0] ? T->title : T->url);
    clean_title(title);
    int n = snprintf(line, sizeof line, "%s\t%s\n", T->url, title);
    make_folder(DIR);
    file_append(DIR "/history", line, n);
    if (file_size(DIR "/history") > 256 * 1024) {
        struct item *e; char *b;
        int k = read_list(DIR "/history", &e, &b);
        if (k > 2) write_list(DIR "/history", e + k / 2, k - k / 2, -1);
        free(e); free(b);
    }
}

static void toggle_saved(void) {
    if (!is_web(T->url)) { say("Only web pages can be saved as sites.", 1); return; }
    struct item *e; char *b;
    int n = read_list(DIR "/saved", &e, &b), at = -1;
    for (int i = 0; i < n; i++) if (!strcmp(e[i].url, T->url)) { at = i; break; }
    if (at >= 0) { write_list(DIR "/saved", e, n, at); say("Taken out of your saved sites.", 0); }
    else {
        char line[1400], title[160];
        snprintf(title, sizeof title, "%s", T->title[0] ? T->title : T->url);
        clean_title(title);
        int len = snprintf(line, sizeof line, "%s\t%s\n", T->url, title);
        make_folder(DIR);
        long r = file_append(DIR "/saved", line, len);
        say(r < 0 ? "Couldn't save it." : "Saved: it's on the start page and under Saved sites. (Ctrl+D again takes it out.)", r < 0);
    }
    free(e); free(b);
}

/* ---------- The Browser's own pages ---------- */
static void page_start(void) {
    ab_start();
    ab_add("<title>New tab</title><h1>Crimson Browser</h1>"
           "<p>Type an address above, or anything you'd like to search for, and press Enter.</p>");
    struct item *e; char *b;
    int n = read_list(DIR "/saved", &e, &b);
    if (n) {
        ab_add("<h2>Your saved sites</h2><ul>");
        for (int i = 0; i < n; i++) { ab_add("<li>"); ab_link(e[i].url, e[i].title); ab_add("</li>"); }
        ab_add("</ul>");
    }
    free(e); free(b);
    ab_add("<h2>Some places to start</h2><ul>"
        "<li><a href=\"http://info.cern.ch/\">info.cern.ch</a> - the first website there ever was (1991)</li>"
        "<li><a href=\"https://lite.cnn.com/\">lite.cnn.com</a> - CNN's news in plain text, without the adverts</li>"
        "<li><a href=\"https://text.npr.org/\">text.npr.org</a> - NPR's news in plain text</li>"
        "<li><a href=\"https://en.wikipedia.org/wiki/Special:Random\">A random Wikipedia article</a></li>"
        "<li><a href=\"https://es.wikipedia.org/wiki/Espa%C3%B1a\">Espa&ntilde;a</a> on the Spanish Wikipedia (to see the accents)</li>"
        "<li><a href=\"https://news.ycombinator.com/\">Hacker News</a></li>"
        "</ul>"
        "<h2>How it works</h2>"
        "<p>Pages are shown with their own colours, layout and pictures (Settings can switch to Crimson's dark colours). "
        "Adverts are left out where they're plain to see. "
        "A secure site (https) must prove who it is with a certificate, or Crimson OS won't show it. "
        "The bottom line says which pages are secure.</p>"
        "<h2>Keys</h2><ul>"
        "<li>Click a link to follow it; Ctrl+click opens it in a new tab. The mouse wheel scrolls.</li>"
        "<li>Tab picks the next link or box; Enter uses it. Backspace goes back.</li>"
        "<li>Ctrl+L types an address. Ctrl+R loads the page again; Esc stops a page that's loading.</li>"
        "<li>Ctrl+T opens a tab, Ctrl+W closes it. Ctrl+D saves the site. Ctrl+F finds a word. Ctrl+S saves the page.</li>"
        "<li>The menu (top right) has your saved sites, history, tabs, downloads, cookies and settings.</li></ul>");
    ab_show();
}

static void page_saved(void) {
    ab_start();
    ab_add("<title>Saved sites</title><h1>Saved sites</h1>");
    struct item *e; char *b;
    int n = read_list(DIR "/saved", &e, &b);
    if (!n) ab_add("<p>None yet. To save a site, open it and press Ctrl+D (or use the menu).</p>");
    else {
        ab_add("<ul>");
        for (int i = 0; i < n; i++) {
            char rm[40];
            snprintf(rm, sizeof rm, "about:unsave?n=%d", i);
            ab_add("<li>"); ab_link(e[i].url, e[i].title); ab_add(" <span class=dim>"); ab_esc(e[i].url); ab_add("</span> ");
            ab_link(rm, "(take out)"); ab_add("</li>");
        }
        ab_add("</ul>");
    }
    free(e); free(b);
    ab_show();
}

static void page_history(void) {
    ab_start();
    ab_add("<title>History</title><h1>History</h1>");
    if (!set.history) ab_add("<p>History is off (see Settings), so pages you visit aren't written down.</p>");
    struct item *e; char *b;
    int n = read_list(DIR "/history", &e, &b);
    if (!n) ab_add("<p>Nothing here.</p>");
    else {
        ab_add("<p><a href=\"about:clearhistory\">Clear all history</a></p><p>Newest first:</p><ul>");
        for (int i = n - 1, shown = 0; i >= 0 && shown < 300; i--, shown++) {
            ab_add("<li>"); ab_link(e[i].url, e[i].title); ab_add(" <span class=dim>"); ab_esc(e[i].url); ab_add("</span></li>");
        }
        ab_add("</ul>");
    }
    free(e); free(b);
    ab_show();
}

static void page_tabs(void) {
    ab_start();
    char m[120];
    snprintf(m, sizeof m, "<title>All tabs</title><h1>All tabs (%d)</h1><ul>", ntabs);
    ab_add(m);
    int asleep = 0;
    for (int i = 0; i < ntabs; i++) {
        struct tab *t = tabs[i];
        char go[40], shut[40];
        snprintf(go, sizeof go, "about:tab?n=%d", i);
        snprintf(shut, sizeof shut, "about:closetab?n=%d", i);
        ab_add("<li>");
        ab_link(go, t->title[0] ? t->title : t->url);
        if (i == cur) ab_add(" (this one)");
        else { if (!t->awake) { ab_add(" <span class=dim>(asleep)</span>"); asleep++; } ab_add(" "); ab_link(shut, "(close)"); }
        ab_add("</li>");
    }
    ab_add("</ul>");
    if (asleep) ab_add("<p>An asleep tab has let go of its page to save memory; it loads again when you open it.</p>");
    ab_show();
}

static void page_downloads(void) {
    ab_start();
    ab_add("<title>Downloads</title><h1>Downloads</h1><p>Files you download, and pages you save (Ctrl+S), go in the folder " DOWNLOADS ".</p><ul>");
    struct entry ent;
    long c = 0;
    int n = 0;
    while (list_folder(DOWNLOADS, &c, &ent) == 1) {
        if (ent.is_dir) continue;
        char path[200], del[200], size[40];
        snprintf(path, sizeof path, "file:" DOWNLOADS "/%s", ent.name);
        snprintf(del, sizeof del, "about:delete?name=%s", ent.name);
        snprintf(size, sizeof size, " (%ld KB) ", (ent.size + 1023) / 1024);
        ab_add("<li>"); ab_link(path, ent.name); ab_add(size);
        if (ends_with(ent.name, ".crimson") || ends_with(ent.name, ".exe")) { char inst[200]; snprintf(inst, sizeof inst, "about:install?file=%s", ent.name); ab_link(inst, "(install)"); ab_add(" "); }
        ab_link(del, "(delete)"); ab_add("</li>");
        n++;
    }
    ab_add("</ul>");
    if (!n) ab_add("<p>Nothing saved yet.</p>");
    ab_show();
}

static void choice(const char *href, const char *text, int on) {
    ab_add("<li>");
    if (on) { ab_add("<b>"); ab_esc(text); ab_add(" (chosen)</b>"); }
    else ab_link(href, text);
    ab_add("</li>");
}

static void page_settings(void) {
    ab_start();
    ab_add("<title>Settings</title><h1>Settings</h1><h2>Home page</h2><p>");
    ab_esc(strcmp(set.home, "about:start") ? set.home : "The start page");
    ab_add("</p><p>To change it, open the page you'd like and choose \"Make this the home page\" in the menu.</p><ul>");
    choice("about:set?home=start", "Use the start page", !strcmp(set.home, "about:start"));
    ab_add("</ul><h2>Colours</h2><ul>");
    choice("about:set?dark=0", "Each site's own colours", !set.dark);
    choice("about:set?dark=1", "Crimson's dark colours for every site", set.dark);
    ab_add("</ul><h2>Pictures</h2><ul>");
    choice("about:set?pictures=1", "Show pictures (they load as they come into view)", set.pictures);
    choice("about:set?pictures=0", "Don't load pictures (faster)", !set.pictures);
    ab_add("</ul><h2>Searching</h2><p>What you type in the address bar that isn't an address is looked up with:</p><ul>");
    char h[60];
    for (int i = 0; i < ENGINES; i++) { snprintf(h, sizeof h, "about:set?engine=%d", i); choice(h, engines[i].name, set.engine == i); }
    ab_add("</ul><h2>JavaScript</h2><p>Pages' own programs: menus, buttons, search-as-you-type... They run in the "
           "Browser's sandbox, can't reach the Browser's own pages or your files, and are stopped if they run too long.</p><ul>");
    choice("about:set?scripts=1", "Run pages' scripts", set.scripts);
    choice("about:set?scripts=0", "Don't (faster, and some sites still work)", !set.scripts);
    ab_add("</ul><p><a href=\"about:console\">What scripts said</a> (their messages and errors). "
           "<a href=\"about:page\">Page report</a> (the last page: what took time, what wasn't understood)</p><h2>Adverts</h2><ul>");
    choice("about:set?ads=1", "Leave out what's plainly an advert", set.ads);
    choice("about:set?ads=0", "Show everything", !set.ads);
    ab_add("</ul><h2>Cookies</h2><p>Cookies are how sites keep you signed in. Only a page's own site can keep them "
           "(never adverts or trackers from other sites on it).</p><ul>");
    choice("about:set?cookies=1", "Let sites keep cookies", set.cookies);
    choice("about:set?cookies=0", "No cookies at all", !set.cookies);
    ab_add("</ul><p><a href=\"about:cookies\">See and clear cookies</a></p><h2>Text size</h2><ul>");
    choice("about:set?big=0", "Normal", !set.big);
    choice("about:set?big=1", "Large", set.big);
    ab_add("</ul><h2>Sleeping tabs</h2><p>A tab you haven't looked at for a while lets go of its page to save memory, "
           "and loads it again when you come back. The tab on screen, and one with a form you've typed into, never sleep.</p><ul>");
    static const int mins[] = { 5, 20, 60, 0 };
    int listed = 0;
    for (int i = 0; i < 4; i++) {
        char t[40];
        snprintf(h, sizeof h, "about:set?sleep=%d", mins[i]);
        if (mins[i]) snprintf(t, sizeof t, "After %d minutes", mins[i]); else snprintf(t, sizeof t, "Never");
        choice(h, t, set.sleep_min == mins[i]);
        if (set.sleep_min == mins[i]) listed = 1;
    }
    if (!listed) { char t[60]; snprintf(t, sizeof t, "After %d minute%s", set.sleep_min, set.sleep_min == 1 ? "" : "s"); choice("", t, 1); }
    ab_add("</ul><h2>History</h2><ul>");
    choice("about:set?history=1", "Write down the pages I visit", set.history);
    choice("about:set?history=0", "Don't", !set.history);
    ab_add("</ul><p><a href=\"about:clearhistory\">Clear all history</a></p>"
           "<p class=dim>Settings, saved sites and history are kept in the folder " DIR "; cookies in /private/browser, "
           "which only the Browser can open.</p>");
    ab_show();
}

static void page_cookies(void) {
    ab_start();
    ab_add("<title>Cookies</title><h1>Cookies</h1>");
    if (!set.cookies) ab_add("<p>Cookies are off (see Settings): no site can keep any.</p>");
    static char sites[300][64];
    static int counts[300];
    int n = cookies_sites(sites, counts, 300);
    if (!n) ab_add("<p>No site has any cookies.</p>");
    else {
        ab_add("<p><a href=\"about:forgetcookies\">Forget all cookies</a> (you'll be signed out of every site)</p><ul>");
        for (int i = 0; i < n; i++) {
            char f[120], bl[120], c[40];
            snprintf(f, sizeof f, "about:forgetcookies?site=%s", sites[i]);
            snprintf(bl, sizeof bl, "about:blockcookies?site=%s", sites[i]);
            snprintf(c, sizeof c, " (%d) ", counts[i]);
            ab_add("<li><b>"); ab_esc(sites[i]); ab_add("</b>"); ab_add(c); ab_link(f, "(forget)"); ab_add(" "); ab_link(bl, "(block)"); ab_add("</li>");
        }
        ab_add("</ul>");
    }
    ab_add("<p class=dim>Blocked sites can't keep cookies: they forget you every time.</p>");
    ab_show();
}

/* ---------- (Ed10 V1) The page report: about:page ----------
   For the page loaded last (a web page, not the Browser's own): how long
   each part took, what its styles asked for that the engine didn't
   understand, how many elements the styles hid, script errors, and
   pictures that couldn't be shown and why. It's what decides what the
   Browser learns next. */
struct page_report {
    char url[1100];
    long ask_ms, moves_ms, moves, receive_ms, unpack_ms;
    long net_ms, kb, wire_kb, connect_ms, wait_ms, parse_ms, script_ms, style_ms, layout_ms;
    int js_errors, rules;
    int sheets_got, sheets_failed, sheets_skipped;            /* (Ed10 V3) linked stylesheets */
    struct css_report css;
    int pics_ok, pics_bad;
    char bad_why[8][60]; int bad_n[8], nbad;
    struct { char url[160], why[120]; int status; } asked[8]; int nasked, asked_bad;   /* (Ed10 V9) what scripts asked for and didn't get */
};
static struct page_report rep;
static void report_bad_picture(const char *why) {
    if (strcmp(rep.url, T->url)) return;
    rep.pics_bad++;
    for (int i = 0; i < rep.nbad; i++) if (!strcmp(rep.bad_why[i], why)) { rep.bad_n[i]++; return; }
    if (rep.nbad == 8) return;
    snprintf(rep.bad_why[rep.nbad], sizeof rep.bad_why[0], "%s", why);
    rep.bad_n[rep.nbad++] = 1;
}
static char *rep_html;                      /* (Ed10 V8, the Browser) about:page as the tab last sent it */
static void report_html(void);
#define CONSOLE_N 100
static char console_lines[CONSOLE_N][700];
static int console_n, console_at;
/* (Ed10 V9) Its scripts' last errors, for the report (so one screenshot tells both). */
static void report_errors(void) {
    const char *said[8], *code[3];
    int n = 0, more = 0, nc = 0;
    for (int i = 0; i < console_n; i++) {
        const char *l = console_lines[(console_at + CONSOLE_N - 1 - i) % CONSOLE_N];   /* (the newest first) */
        const char *at = strstr(l, "its code at ");
        if (at && nc < 3 && (nc == 0 || strcmp(code[0], at)) && (nc < 2 || strcmp(code[1], at))) code[nc++] = at;   /* (where a stopped script was) */
        if (strncmp(l, "ERROR: ", 7)) continue;
        int again = 0;
        for (int k = 0; k < n; k++) again |= !strcmp(said[k], l);
        if (again) continue;
        if (n < 8) said[n++] = l; else more++;
    }
    if (!n) return;
    ab_add("<h2>What scripts said</h2><ul>");
    for (int i = 0; i < n; i++) { char b[640]; snprintf(b, sizeof b, "%s", said[i] + 7); ab_add("<li>"); ab_esc(b); ab_add("</li>"); }
    if (more) { char b[60]; snprintf(b, sizeof b, "<li>and %d more</li>", more); ab_add(b); }
    for (int i = nc - 1; i >= 0; i--) { ab_add("<li class=dim>"); ab_esc(code[i]); ab_add("</li>"); }
    ab_add("</ul>");
}
static void page_report(void) {
    if (!as_tab) {                                     /* (Ed10 V8) as the page's tab made it */
        internal_site = "report";                      /* (written by a tab: shown where it can't ask for the Browser's actions) */
        ab_start();
        if (!rep_html) ab_add("<h1>Page report</h1><p>No web page has been opened yet.</p>");
        else {                                         /* (the latest scrolling figures where the tab left room for them) */
            char line[300];
            snprintf(line, sizeof line, "<p class=dim>(Ed10 V7) Scrolling: %ld moves drawn, on average %ld ms each (moving, painting the new strip and showing it); the slowest %ld ms.</p>",
                     scroll_draws, scroll_draws ? scroll_page_ms / scroll_draws : 0, scroll_worst);
            char *mark = strstr(rep_html, "<!--scrolling-->");
            if (mark) { *mark = 0; ab_add(rep_html); ab_add(line);
                char *c = strstr(mark + 16, "<!--console-->");
                if (c) { *c = 0; ab_add(mark + 16); report_errors(); ab_add(c + 14); *c = '<'; } else ab_add(mark + 16);
                *mark = '<'; }
            else { ab_add(rep_html); ab_add(line); }
        }
        ab_show();
        return;
    }
    report_html();
    ab_show();
}
/* (Ed10 V9) An element, as the report names it. */
static void report_tag(const struct dom_node *n) {
    char b[200];
    const char *id = dom_attr(n, "id"), *cl = dom_attr(n, "class");
    snprintf(b, sizeof b, "<%.20s%s%.40s%s%.80s>", n->tag, id ? " id=" : "", id ? id : "", cl ? " class=" : "", cl ? cl : "");
    ab_add("<b>"); ab_esc(b); ab_add("</b>");
}
/* The element, and up to `up` around it, each with the rules that decide those properties. */
static void report_why(struct dom_node *n, int up, int narrow, struct dom_node *until, const char *props) {
    static char why[3000];
    ab_add("<ul>");
    for (int i = 0, wide = 0; n && n->type == DOM_ELEMENT && i <= up && !wide && strcmp(n->tag, "body"); i++, n = n->parent) {
        wide = i > 0 && narrow && n->box_w > 300 * zoom();         /* (the first box with room enough is the last one shown) */
        struct dom_node *el = n->generated ? n->parent : n;
        int pe = !n->generated ? 0 : n == el->gen[0] ? 1 : 2;
        ab_add(i ? "<li>in " : "<li>"); report_tag(el);
        if (pe) ab_add(pe == 1 ? "::before" : "::after");
        if (n->box_w) { snprintf(why, sizeof why, " %d x %d", n->box_w, n->box_h); ab_add(why); }
        css_explain(T->css, el, pe, props, why, sizeof why);
        if (why[0]) { ab_add("<br><span class=dim>"); ab_esc(why); ab_add("</span>"); }
        ab_add("</li>");
        if (n == until) break;
    }
    ab_add("</ul>");
}
/* Things that are surely not as the page means them: sheets left out (layout.c, empty_sheets), and text in a
   box narrower than its words. */
#define BOX_PROPS " display position left right inset width inline-size min-width max-width flex flex-basis flex-grow flex-shrink flex-flow flex-direction flex-wrap justify-content justify-items justify-self align-items align-self grid-template-columns grid-template-areas grid-template grid-column grid-column-start grid-column-end grid-row grid-row-start grid-row-end grid-area grid-auto-flow grid-auto-columns order float padding padding-left padding-right padding-inline margin margin-left margin-right margin-inline container container-type contain column-gap columns column-count "
/* (Ed10 V9) What of a piece of text shows, in the page's own places; 0: none of it. */
static int text_shows(const struct layout_item *it, int r[4]) {
    if (it->kind != LI_TEXT || it->gone || it->unseen || it->len < 1 || !it->node) return 0;
    r[0] = it->x; r[1] = it->y; r[2] = it->x + it->w; r[3] = it->y + it->h;
    if (it->clip && it->clip <= T->lay.nclips) {
        const struct layout_cut *k = &T->lay.clips[it->clip - 1];
        if (k->x0 > r[0]) r[0] = k->x0;
        if (k->y0 > r[1]) r[1] = k->y0;
        if (k->x1 < r[2]) r[2] = k->x1;
        if (k->y1 < r[3]) r[3] = k->y1;
    }
    return r[2] > r[0] && r[3] > r[1];
}
static void report_words(const struct layout_item *it) {
    char b[40];
    int n = 0;
    for (int i = 0; i < it->len && n < 30; i++) b[n++] = it->text[i] >= ' ' && it->text[i] < 127 ? (char)it->text[i] : '?';
    b[n] = 0;
    ab_add(" \""); ab_esc(b); ab_add(it->len > 30 ? "...\"" : "\"");
}
static struct dom_node *box_of(struct dom_node *n) { while (n && n->type == DOM_ELEMENT && !n->box_w) n = n->parent; return n && n->type == DOM_ELEMENT ? n : 0; }
static struct dom_node *both_in(struct dom_node *a, struct dom_node *b) {
    for (; a; a = a->parent) for (struct dom_node *k = b; k; k = k->parent) if (k == a) return a;
    return 0;
}
/* Words printed over other words, text that's off the side of the window, and big boxes with nothing in them. */
static int report_laid(void) {
    const struct layout *l = &T->lay;
    int found = 0, *idx = malloc((size_t)(l->n + 1) * sizeof *idx), nt = 0, ra[4], rb[4];
    if (!idx) return 0;
    for (int i = 0; i < l->n && nt < 20000; i++) if (text_shows(&l->items[i], ra) && !(l->items[i].len == 1 && l->items[i].text[0] == ' ')) idx[nt++] = i;
    for (int i = 1; i < nt; i++) {                                 /* from the top down (they nearly are already) */
        int k = idx[i], j = i;
        while (j > 0 && l->items[idx[j - 1]].y > l->items[k].y) { idx[j] = idx[j - 1]; j--; }
        idx[j] = k;
    }
    struct dom_node *seen[3];
    int over = 0;
    long tries = 300000;                                           /* (a page can have thousands of words in one place) */
    for (int i = 0; i < nt && over < 3 && tries > 0; i++) {
        const struct layout_item *a = &l->items[idx[i]];
        if ((a->flags & LF_FIXED) || !text_shows(a, ra)) continue;
        for (int j = i + 1; j < nt && l->items[idx[j]].y < ra[3] - 4 && --tries > 0; j++) {
            const struct layout_item *b = &l->items[idx[j]];
            if ((b->flags & LF_FIXED) || b->node == a->node || !text_shows(b, rb)) continue;
            int w = (ra[2] < rb[2] ? ra[2] : rb[2]) - (ra[0] > rb[0] ? ra[0] : rb[0]), h = (ra[3] < rb[3] ? ra[3] : rb[3]) - (ra[1] > rb[1] ? ra[1] : rb[1]);
            if (w < 12 || h < 6) continue;
            struct dom_node *in = both_in(a->node, b->node), *ba = box_of(a->node), *bb = box_of(b->node);
            int dup = !in || !ba || !bb;
            for (int k = 0; k < over; k++) dup |= seen[k] == in;
            if (dup) continue;
            seen[over++] = in; found++;
            char line[120];
            ab_add("<li>Words over other words:"); report_words(a);
            snprintf(line, sizeof line, " at %d, %d, over", a->x, a->y); ab_add(line);
            report_words(b);
            snprintf(line, sizeof line, " at %d, %d. The first is in:", b->x, b->y); ab_add(line);
            report_why(ba, 9, 0, in, BOX_PROPS);
            ab_add("and the second in:");
            report_why(bb, 9, 0, in, BOX_PROPS);
            ab_add("</li>");
            break;
        }
    }
    int off = 0;                                                   /* off the right or the left of the window: can't be scrolled to */
    struct dom_node *first = 0;
    for (int i = 0; i < nt; i++) {
        const struct layout_item *a = &l->items[idx[i]];
        if (!text_shows(a, ra) || (ra[0] < l->width && ra[2] > 0)) continue;
        if (!off++) first = box_of(a->node);
    }
    if (off) {
        char line[120];
        found++;
        snprintf(line, sizeof line, "<li>%d piece%s of text off the side of the window (it can't be scrolled to). The first:", off, off == 1 ? "" : "s");
        ab_add(line);
        if (first) report_why(first, 4, 0, 0, BOX_PROPS " transform translate overflow overflow-x ");
        ab_add("</li>");
    }
    int empty = 0;                                                 /* a big box with a colour and nothing in it: something that never came */
    for (int i = 0; i < l->n && empty < 3; i++) {
        const struct layout_item *s = &l->items[i];
        if (s->kind != LI_RECT || s->gone || (s->color >> 24) || s->w < 300 * zoom() || s->h < 150 * zoom() || (s->flags & LF_FIXED) || !s->node || (s->color & 0xFFFFFF) == (l->background & 0xFFFFFF)) continue;
        if (s->node->type != DOM_ELEMENT || !strcmp(s->node->tag, "body") || !strcmp(s->node->tag, "html")) continue;
        int any = 0;
        if ((tries -= l->n) < -3000000) break;
        for (int j = 0; j < l->n && !any; j++) {
            const struct layout_item *t = &l->items[j];
            if (j == i || t->gone || t->kind == LI_CLIP || (t->kind == LI_RECT && (t->w < 4 || t->h < 4 || t->color == s->color))) continue;
            any = t->x < s->x + s->w && t->x + t->w > s->x && t->y < s->y + s->h && t->y + t->h > s->y;
        }
        if (any) continue;
        empty++; found++;
        ab_add("<li>A big box with a colour and nothing in it:");
        report_why(s->node, 2, 0, 0, " display background background-color height min-height aspect-ratio padding-top padding-bottom ");
        ab_add("</li>");
    }
    free(idx);
    return found;
}
static void report_odd(void) {
    if (!as_tab || !T->awake || !T->dom || !T->css || strcmp(rep.url, T->url)) return;
    struct dom_node *seen[4];
    int n = 0, sheets = 0;
    ab_add("<h2>Things that look wrong</h2><ul>");
    for (int i = 0; i < T->lay.n && sheets < 3; i++) if (T->lay.items[i].gone == 2) {
        sheets++;
        ab_add("<li>A see-through sheet over everything, with nothing on it (left out):");
        report_why(T->lay.items[i].node, 3, 0, 0, " display position visibility opacity background background-color transform translate scale top right bottom left inset width height max-width max-height z-index animation transition clip-path pointer-events ");
        ab_add("</li>");
    }
    for (int i = 0; i < T->lay.n && n < 4; i++) {
        const struct layout_item *it = &T->lay.items[i];
        if (it->kind != LI_TEXT || it->gone || !it->node || it->len < 2) continue;
        struct dom_node *b = it->node;
        while (b && b->type == DOM_ELEMENT && !b->box_w) b = b->parent;
        if (!b || b->type != DOM_ELEMENT || b->box_w >= it->w || b->box_w > 60 * zoom()) continue;
        int dup = 0;
        for (int k = 0; k < n; k++) dup |= seen[k] == b || seen[k]->parent == b->parent;
        if (dup) continue;
        seen[n++] = b;
        ab_add("<li>Text in a box narrower than its words:");
        report_why(b, 12, 1, 0, BOX_PROPS);
        ab_add("</li>");
    }
    int laid = report_laid();
    for (int i = 0; i < rep.nasked; i++) {
        char line[80];
        ab_add(i ? "<li>" : "<li>Things its scripts asked for and didn't get:<ul><li>");
        if (rep.asked[i].status) snprintf(line, sizeof line, "%d", rep.asked[i].status); else snprintf(line, sizeof line, "%s", rep.asked[i].why[0] ? "refused" : "no answer");
        ab_add("<b>"); ab_add(line); ab_add("</b> "); ab_esc(rep.asked[i].url);
        if (rep.asked[i].why[0]) { ab_add(" <span class=dim>("); ab_esc(rep.asked[i].why); ab_add(")</span>"); }
        ab_add("</li>");
    }
    if (rep.nasked) {
        char line[60];
        if (rep.asked_bad > rep.nasked) { snprintf(line, sizeof line, "<li>and %d more</li>", rep.asked_bad - rep.nasked); ab_add(line); }
        ab_add("</ul></li>");
    }
    if (!n && !sheets && !rep.nasked && !laid) ab_add("<li>Nothing.</li>");
    ab_add("</ul><!--console-->");                             /* (the Browser puts its scripts' errors here) */
    /* How wide the page is: from <body> down its biggest boxes, each that's narrower than the one around it. */
    struct dom_node *b = dom_find(T->dom, "body");
    int shown_w = b ? b->box_w : 0, shown = 0;
    if (b && b->box_w && b->box_w < view_w() - 40 * zoom()) {
        char line[80];
        snprintf(line, sizeof line, "<h2>How wide it is</h2><ul><li>In a window of %d, %d pixels:", view_w(), b->box_w);
        ab_add(line);
        report_why(b, 1, 0, 0, BOX_PROPS);
        ab_add("</li>");
        shown++;
    }
    for (int depth = 0; b && depth < 60 && shown < 5; depth++) {
        struct dom_node *big = 0;
        for (struct dom_node *c = b->first; c; c = c->next)
            if (c->type == DOM_ELEMENT && c->box_w && (!big || (long)c->box_w * c->box_h > (long)big->box_w * big->box_h)) big = c;
        if (!big) for (struct dom_node *c = b->first; c && !big; c = c->next) if (c->type == DOM_ELEMENT && c->first && c->style && c->style->contents) big = c;
        if (!big) break;
        if (big->box_w && big->box_w < shown_w - 40 * zoom()) {
            if (!shown++) ab_add("<h2>How wide it is</h2><ul>");
            char line[80];
            snprintf(line, sizeof line, "<li>From %d to %d pixels:", shown_w, big->box_w);
            ab_add(line);
            report_why(big, 1, 0, 0, BOX_PROPS);
            ab_add("</li>");
            shown_w = big->box_w;
        }
        b = big;
    }
    if (shown) ab_add("</ul>");
}
/* (Ed10 V9) When the page couldn't answer you, and what kept it. */
static void what_kept(const long *did) {
    char b[80];
    int order[W_N], n = 0;
    for (int i = 1; i < W_N; i++) if (did[i] >= 20) order[n++] = i;
    for (int i = 1; i < n; i++) { int k = order[i], j = i; while (j > 0 && did[order[j - 1]] < did[k]) { order[j] = order[j - 1]; j--; } order[j] = k; }
    for (int i = 0; i < n; i++) { snprintf(b, sizeof b, "%s%s %ld ms", i ? ", " : "", work_names[order[i]], did[order[i]]); ab_add(b); }
}
static void report_waits(void) {
    char b[300];
    ab_add("<h2>When it couldn't answer you</h2><ul>");
    int done[4] = { 0 };
    for (int r = 0; r < 4; r++) {
        int k = -1;
        for (int i = 0; i < 4; i++) if (!done[i] && deafs[i].ms && (k < 0 || deafs[i].ms > deafs[k].ms)) k = i;
        if (k < 0) break;
        done[k] = 1;
        snprintf(b, sizeof b, "<li>%ld ms, at %ld.%ld s: ", deafs[k].ms, (deafs[k].at - page_at) / 1000, (deafs[k].at - page_at) / 100 % 10);
        ab_add(b);
        what_kept(deafs[k].did);
        if (deafs[k].who[0]) { ab_add(" <span class=dim>("); ab_esc(deafs[k].who); ab_add(")</span>"); }
        ab_add("</li>");
    }
    snprintf(b, sizeof b, "<li>Turns of the wheel: %ld, of which %ld waited over 1/4 s, the longest %ld ms</li>", wheel_n, wheel_late, wheel_worst);
    ab_add(b);
    snprintf(b, sizeof b, "<li>Styles: all of them worked out %d times (%ld ms), some of them %d times (%ld ms); stylesheets all read %d times, only new ones %d times</li>", style_all, style_all_ms, style_some, style_some_ms, sheets_all, sheets_new);
    ab_add(b);
    ab_add("<li>In all: "); what_kept(work_all); ab_add("</li>");
    if (size_at) {
        snprintf(b, sizeof b, "<li>The window's last new size: heard after %ld ms, shown after %ld, in the right styles after %ld, its scripts told after %ld and done after %ld", size_heard - size_at, size_shown ? size_shown - size_at : -1, size_styled ? size_styled - size_at : -1, size_told ? size_told - size_at : -1, size_done ? size_done - size_at : -1);
        ab_add(b);
        ab_add("; since then: "); { long d[W_N]; for (int i = 0; i < W_N; i++) d[i] = work_all[i] - size_work[i]; what_kept(d); }
        ab_add("</li>");
    }
    ab_add("</ul>");
}
/* The page report's HTML (in ab). */
static void report_html(void) {
    char line[700];
    ab_start();
    ab_add("<title>Page report</title><h1>Page report</h1>");
    if (!rep.url[0]) { ab_add("<p>No web page has been opened yet.</p>"); return; }
    ab_add("<p class=dim>For the last page opened: what took time, and what the Browser didn't understand.</p><p><b>");
    ab_esc(rep.url);
    ab_add("</b></p><h2>Time</h2><ul>");
    char moved[80] = "", asked[80] = "";
    if (rep.moves) snprintf(moved, sizeof moved, "sent on %ld time%s %ld ms, ", rep.moves, rep.moves == 1 ? "" : "s", rep.moves_ms);
    if (rep.ask_ms) snprintf(asked, sizeof asked, " (and before that %ld ms waiting for your answer)", rep.ask_ms);
    snprintf(line, sizeof line, "<li>Arriving: %ld ms (%ld KB; %ld KB on the way): %sconnecting %ld ms, the first byte %ld ms later, the rest %ld ms (%ld KB a second), unpacking %ld ms%s</li><li>Reading the HTML: %ld ms</li><li>Scripts: %ld ms (%d errors: see <a href=\"about:console\">what scripts said</a>)</li>"
             "<li>Styles: %ld ms (%d rules)</li><li>Layout: %ld ms</li></ul>",
             rep.net_ms, rep.kb, rep.wire_kb, moved, rep.connect_ms, rep.wait_ms, rep.receive_ms, rep.receive_ms > 0 ? rep.wire_kb * 1000 / rep.receive_ms : 0, rep.unpack_ms, asked, rep.parse_ms, rep.script_ms, rep.js_errors, rep.style_ms, rep.rules, rep.layout_ms);
    ab_add(line);
    snprintf(line, sizeof line, "<p class=dim>Stylesheets: %d loaded, %d couldn't be, %d left out (past 48, or 16 MB).</p>", rep.sheets_got, rep.sheets_failed, rep.sheets_skipped);
    ab_add(line);
    if (as_tab) report_waits();
    ab_add("<!--scrolling-->");                                      /* (Ed10 V8: the Browser puts its latest scrolling figures here) */
    {                                                                /* (Ed10 V2) where the styles' time went */
        unsigned long long all = 0;
        for (int i = 0; i < 6; i++) all += rep.css.t[i];
        if (all) {
            static const char *tn[] = { "finding the rules", "putting them in order", "style=\"\" attributes", "custom properties (--x)", "applying declarations", "the rest" };
            snprintf(line, sizeof line, "<p class=dim>Styles, the last time they were worked out (%ld rules tried, %ld matched, %ld styles shared):</p><ul>",
                     rep.css.tried, rep.css.matched, rep.css.shared);
            ab_add(line);
            for (int i = 0; i < 6; i++) { snprintf(line, sizeof line, "<li>%s: %d%%</li>", tn[i], (int)(rep.css.t[i] * 100 / all)); ab_add(line); }
            ab_add("</ul>");
        }
    }
    report_odd();
    snprintf(line, sizeof line, "<h2>Elements</h2><ul><li>%d elements; %d part%s of the page %s hidden (each with everything in it)%s</li><ul>",
             rep.css.elements, rep.css.hidden, rep.css.hidden == 1 ? "" : "s", rep.css.hidden == 1 ? "is" : "are", rep.css.hidden ? ":" : ".");
    ab_add(line);
    if (rep.css.nbig) {                                              /* (Ed10 V3) the biggest hidden parts, and what hid them */
        ab_add("<li>The biggest (how many elements in each, and what hid it):</li><ul>");
        int order[8];
        for (int i = 0; i < rep.css.nbig; i++) order[i] = i;
        for (int i = 1; i < rep.css.nbig; i++) { int k = order[i], j = i; while (j > 0 && rep.css.big[order[j - 1]].size < rep.css.big[k].size) { order[j] = order[j - 1]; j--; } order[j] = k; }
        for (int i = 0; i < rep.css.nbig; i++) {
            snprintf(line, sizeof line, "<li>%d: ", rep.css.big[order[i]].size); ab_add(line);
            ab_esc(rep.css.big[order[i]].what); ab_add(" &mdash; "); ab_esc(rep.css.big[order[i]].why); ab_add("</li>");
        }
        ab_add("</ul>");
    }
    static const char *hid_names[] = { "display: none", "the hidden attribute", "a dialog that isn't open", "max-height: 0 (folded away)", "fixed in place and 2 pixels or less", "inside a closed &lt;details&gt;" };
    for (int i = 0; i < 6; i++) if (rep.css.hid_why[i]) { snprintf(line, sizeof line, "<li>%d &times; %s</li>", rep.css.hid_why[i], hid_names[i]); ab_add(line); }
    ab_add("</ul></ul>");
    snprintf(line, sizeof line, "<h2>Pictures</h2><ul><li>%d shown, %d couldn't be</li>", T->pics_ok, rep.pics_bad);
    ab_add(line);
    for (int i = 0; i < rep.nbad; i++) { snprintf(line, sizeof line, "<li>%d &times; ", rep.bad_n[i]); ab_add(line); ab_esc(rep.bad_why[i]); ab_add("</li>"); }
    ab_add("</ul>");
    snprintf(line, sizeof line, "<h2>Styles not understood</h2><p class=dim>%d of %d selectors were dropped. Below, how many rules used each thing (a property counts only in rules that matched something), most first:</p><ul>",
             rep.css.dropped, rep.css.selectors);
    ab_add(line);
    int order[CSS_REPORT_ITEMS], n = rep.css.nitems;
    for (int i = 0; i < n; i++) order[i] = i;
    for (int i = 1; i < n; i++) {                                    /* (by count, most first) */
        int k = order[i], j = i;
        while (j > 0 && rep.css.item[order[j - 1]].n < rep.css.item[k].n) { order[j] = order[j - 1]; j--; }
        order[j] = k;
    }
    for (int i = 0; i < n; i++) {
        snprintf(line, sizeof line, "<li>%d &times; ", rep.css.item[order[i]].n);
        ab_add(line);
        ab_esc(rep.css.item[order[i]].what);
        ab_add("</li>");
    }
    if (rep.css.others) { snprintf(line, sizeof line, "<li class=dim>and %d more kinds</li>", rep.css.others); ab_add(line); }
    if (!n) ab_add("<li>Nothing: every rule was understood.</li>");
    ab_add("</ul>");
}
static void send_report(void) { if (!as_tab) return; report_at = uptime_ms(); report_due = 0; report_html(); send_msg(0, T_REPORT, 0, 0, 0, ab ? ab : "", ab ? ab_len + 1 : 1); }

/* What scripts said (console.log, errors): the last 100 things.
   (Ed10 V5: longer lines, so an error's whole place in the script shows.) */
/* (Ed10 V5) about:memory: where the Browser's memory is. */
static void page_memory(void) {
    long taken = 0, waiting = 0, held = 0;
    malloc_stats(&taken, &waiting, &held);
    char line[400];
    ab_start();
    ab_add("<title>Memory</title><h1>The Browser's memory</h1><ul>");
    snprintf(line, sizeof line, "<li>Taken from Crimson OS: %ld MB</li><li>In use: %ld MB</li><li>Freed, waiting to be used again: %ld MB</li>",
             taken >> 20, (taken - waiting - held) >> 20, waiting >> 20);
    ab_add(line);
    if (held) { snprintf(line, sizeof line, "<li>Held back by --check-memory: %ld MB</li>", held >> 20); ab_add(line); }
    int awake = 0;
    for (int i = 0; i < ntabs; i++) awake += tabs[i]->chan != 0;
    snprintf(line, sizeof line, "<li>Tabs: %d (%d awake, each in a process of its own)</li></ul><h2>Each awake tab</h2><ul>", ntabs, awake);
    ab_add(line);
    for (int i = 0; i < ntabs; i++) {                  /* (Ed10 V8) as each tab last said */
        struct tab *t = tabs[i];
        if (!t->chan) continue;
        ab_add("<li>"); ab_esc(t->title[0] ? t->title : t->url);
        snprintf(line, sizeof line, ": %ld MB in use (scripts %ld MB), %ld MB taken from Crimson OS</li>", t->mem_kb >> 10, t->js_kb >> 10, t->taken_kb >> 10);
        ab_add(line);
    }
    ab_add("</ul><p class=dim>Freed memory is kept for blocks of its own size, so \"taken\" doesn't go down when a page is left; "
           "when a tab's process ends, all of its memory goes back to Crimson OS.</p>");
    ab_show();
}

static void page_console(void) {
    ab_start();
    ab_add("<title>Console</title><h1>What scripts said</h1><p class=dim>Newest last. Errors are a page's own problems, or "
           "something the Browser doesn't do yet.</p><pre style=\"white-space:pre-wrap\">");
    for (int i = 0; i < console_n; i++) { ab_esc(console_lines[(console_at + CONSOLE_N - console_n + i) % CONSOLE_N]); ab_add("\n"); }
    if (!console_n) ab_add("Nothing yet.");
    ab_add("</pre>");
    ab_show();
}

static void js_console(int level, const char *m);
static const char *const trust_text[] = { "signed by Crimson OS", "NOT signed: trusted fully", "NOT signed: mild sandbox",
                                          "NOT signed: internet only", "NOT signed: strict sandbox" };
static void page_programs(void) {
    ab_start();
    ab_add("<title>Programs</title><h1>Your programs</h1><p>Programs you've installed. Crimson OS's own programs aren't listed.</p><ul>");
    struct program_info info;
    int n = 0;
    for (int i = 0; program_info(i, &info) == 1; i++, n++) {
        char line[400], rm[80];
        info.name[31] = info.publisher[63] = info.about[127] = 0;
        ab_add("<li><b>"); ab_esc(info.name); ab_add("</b> - ");
        ab_esc(info.trust >= 0 && info.trust <= 4 ? trust_text[info.trust] : "?");
        snprintf(line, sizeof line, ", %u KB%s", (info.size + 1023) / 1024, info.windowed ? ", has a window" : "");
        ab_esc(line);
        ab_add("<br>from "); ab_esc(info.publisher[0] ? info.publisher : "?"); ab_add(": "); ab_esc(info.about);
        snprintf(rm, sizeof rm, "about:uninstall?name=%s", info.name);
        ab_add(" "); ab_link(rm, "(remove)"); ab_add("</li>");
    }
    ab_add("</ul>");
    if (!n) ab_add("<p>None yet. When a link leads to a program (a .crimson file, or a Windows .exe), the Browser offers to download and install it.</p>");
    ab_add("<p>To change how far an unsigned program is trusted, type  trust &lt;name&gt; full|mild|net|strict  in a terminal.</p>");
    ab_show();
}

/* ---------- Tabs ---------- */
static struct tab *make_tab(const char *url) {
    struct tab *t = calloc(1, sizeof *t);
    if (!t) return 0;
    snprintf(t->url, sizeof t->url, "%s", url);
    t->hist_at = -1;
    t->seen = uptime_ms();
    return t;
}

static int add_tab(struct tab *t, int at) {
    struct tab **m = realloc(tabs, (size_t)(ntabs + 1) * sizeof *m);
    if (!m) return -1;
    tabs = m;
    for (int i = ntabs; i > at; i--) tabs[i] = tabs[i - 1];
    tabs[at] = t;
    ntabs++;
    return at;
}

static void hist_push(struct tab *t, const char *url, int replace) {
    if (replace && t->hist_at >= 0) { free(t->hist[t->hist_at]); t->hist[t->hist_at] = strdup_(url); return; }
    if (t->hist_at >= 0 && t->hist[t->hist_at] && !strcmp(t->hist[t->hist_at], url)) return;
    for (int i = t->hist_at + 1; i < t->hist_n; i++) free(t->hist[i]);
    t->hist_n = t->hist_at + 1;
    if (t->hist_n == t->hist_room) {
        int room = t->hist_room ? t->hist_room * 2 : 16;
        char **h = realloc(t->hist, (size_t)room * sizeof *h);
        if (!h) return;
        t->hist = h; t->hist_room = room;
    }
    t->hist[t->hist_n] = strdup_(url);
    t->hist_at = t->hist_n++;
}

static void free_tab(struct tab *t) {
    if (!as_tab) stop_process(t);                   /* (Ed10 V8) */
    free_page(t);
    for (int i = 0; i < t->hist_n; i++) free(t->hist[i]);
    free(t->hist);
    free(t);
}

/* ---------- Loading ---------- */
static int poll_events(void) {
    if (as_tab) return escape_waiting();                        /* (Ed10 V8) Esc (or the X) comes as a message */
    struct event e;
    while (wait_event(&e, 0)) {
        if (e.type == EVENT_CLOSE) { cookies_save(); exit(0); }
        if (e.type == EVENT_KEY && e.key == KEY_ESCAPE) return 1;
        if (e.type == EVENT_MOUSE_DOWN && ui_inside(e.x, e.y, btn_x(2), 6, 30, 24)) return 1;
        if (e.type == EVENT_RESIZE) { window_resize(&pic, e.x, e.y); if (T->awake) relayout(T); lend_to(T); draw_all(); }
        if (EVENT_KIND(&e) == EVENT_TAB_ENDED) tab_ended(e.x, e.key);   /* (Ed10 V8) */
        if (EVENT_KIND(&e) == EVENT_MESSAGE) break;                       /* (a tab's: heard after this) */
    }
    return 0;
}

/* While a picture loads: anything you do stops it (and is then done). (Ed11 V3) But not just moving the
   mouse or scrolling, for the first 2 s: a stopped picture's connection can't be used again, so moving the
   mouse over a page with slow pictures opened ten a second, and the watchdog took it for an attack.
   Scrolling goes on meanwhile (breathe). */
static long picture_since;
static int is_moving(struct msg *m) {
    if (m->type != M_EVENT || m->len < (long)sizeof(struct event)) return 0;
    int t = ((struct event *)MSG_DATA(m))->type;
    return t == EVENT_MOUSE_MOVE || t == EVENT_WHEEL;
}
static int idle_poll(void) {
    if (as_tab) {
        if (uptime_ms() - picture_since > 2000) return input_waiting();
        breathe();
        tab_pump();
        for (struct queued *e = q_first; e; e = e->next) if (is_input(e->m) && !is_moving(e->m)) return 1;
        return 0;
    }
    if (stashed) return 1;
    if (wait_event(&stash, 0)) { stashed = 1; return 1; }
    return 0;
}

static long visible_chars(void) {
    long n = 0;
    for (int i = 0; i < T->lay.n; i++) if (T->lay.items[i].kind == LI_TEXT) n += T->lay.items[i].len;
    return n;
}

static void unwrap(char *u) {                  /* a DuckDuckGo result goes to the site directly */
    if (!strstr(u, "duckduckgo.com/l/?")) return;
    char *p = strstr(u, "uddg=");
    if (!p) return;
    p += 5;
    char out[1100];
    int n = 0;
    while (*p && *p != '&' && n < (int)sizeof out - 1) {
        if (*p == '%' && p[1] && p[2]) { char hex[3] = { p[1], p[2], 0 }; out[n++] = (char)strtol(hex, 0, 16); p += 3; }
        else { out[n++] = *p == '+' ? ' ' : *p; p++; }
    }
    out[n] = 0;
    if (starts_ci(out, "http://") || starts_ci(out, "https://")) strcpy(u, out);
}

/* ---------- Downloads (Ed8 V7) ---------- */
static char offer_url[1100], offer_type[100];
static long offer_seq, pg_seq;

/* 1: a Crimson OS program; 2: (Ed9 V3) a Windows program (.exe), by its
   name, the type the site gives, or (for a plain "file" type) its first
   bytes; 0: neither. */
static int is_program(const char *url, const char *type) {
    char u[1100];
    snprintf(u, sizeof u, "%s", url);
    char *q = strchr(u, '?');
    if (q) *q = 0;
    if (ends_with(u, ".crimson") || starts_ci(type, "application/x-crimson-program")) return 1;
    if (ends_with(u, ".exe") || ends_with(u, ".EXE") || starts_ci(type, "application/vnd.microsoft.portable-executable") ||
        starts_ci(type, "application/x-msdownload") || starts_ci(type, "application/x-dosexec") ||
        starts_ci(type, "application/x-msdos-program")) return 2;
    return 0;
}
static int is_program_body(const char *url, const char *type, const char *body, long len) {
    int k = is_program(url, type);
    if (!k && starts_ci(type, "application/octet-stream") && len >= 2 && body[0] == 'M' && body[1] == 'Z') k = 2;
    return k;
}

static void file_name_of(const char *url, char *out, int max, int program) {
    char u[1100];
    snprintf(u, sizeof u, "%s", url);
    char *q = strchr(u, '?');
    if (q) *q = 0;
    const char *last = strrchr(u, '/');
    last = last ? last + 1 : u;
    int n = 0;
    for (const char *c = last; *c && n < max - 10 && n < 50; c++) {
        char ch = *c;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.') out[n++] = ch;
        else if (n && out[n - 1] != '-') out[n++] = '-';
    }
    out[n] = 0;
    if (!n || out[0] == '.') snprintf(out, (size_t)max, "%s", program == 2 ? "program.exe" : program ? "program.crimson" : "download");
    else if (program == 2 && !ends_with(out, ".exe") && !ends_with(out, ".EXE") && n < max - 5) snprintf(out + n, (size_t)(max - n), ".exe");
}

static void offer_download(int program) {
    if (as_tab) { send_two(0, T_OFFER, program, (int)((pg.body_len + 1023) / 1024), 0, T->url, pg.type); return; }   /* (Ed10 V8) */
    snprintf(offer_url, sizeof offer_url, "%s", T->url);
    snprintf(offer_type, sizeof offer_type, "%s", pg.type);
    offer_seq = pg_seq;
    char name[80], m[200];
    file_name_of(T->url, name, sizeof name, program);
    ab_start();
    ab_add("<title>"); ab_esc(name); ab_add("</title>");
    if (program == 2) {
        ab_add("<h1>A Windows program</h1><p>");
        ab_esc(name);
        snprintf(m, sizeof m, " (%ld KB) is a Windows program.", (pg.body_len + 1023) / 1024);
        ab_add(m);
        ab_add("</p><p><a href=\"about:download\">Download it</a> to " DOWNLOADS ", and then you can install it. "
               "Crimson OS runs Windows programs from elsewhere in a sandbox: it will ask you which one. "
               "Simple terminal programs work; many others don't yet.</p>");
    } else if (program) {
        ab_add("<h1>A Crimson OS program</h1><p>");
        ab_esc(name);
        snprintf(m, sizeof m, " (%ld KB) is a program you can install.", (pg.body_len + 1023) / 1024);
        ab_add(m);
        ab_add("</p><p><a href=\"about:download\">Download it</a> to " DOWNLOADS ", and then you can install it. "
               "Crimson OS itself will tell you whether it's signed, and ask you how far to trust it if it isn't.</p>");
    } else {
        ab_add("<h1>Not a page</h1><p>");
        ab_esc(name);
        snprintf(m, sizeof m, " is a \"%.60s\" file (%ld KB), and the Browser shows only pages, text and pictures.", pg.type, (pg.body_len + 1023) / 1024);
        ab_esc(m);
        ab_add("</p><p><a href=\"about:download\">Download it</a> to " DOWNLOADS ".</p>");
    }
    ab_show();
}

static void download_offer(void) {
    if (!offer_url[0]) { show_problem("Nothing to download", "Open the file's link again."); return; }
    int program = is_program_body(offer_url, offer_type, offer_seq == pg_seq ? pg.body : "", offer_seq == pg_seq ? pg.body_len : 0);
    if (offer_seq != pg_seq) {
        web_poll = 0;
        if (web_get(offer_url, &pg, loading_note)) { show_problem("Couldn't download it", pg.error); return; }
        pg_seq++;
    }
    char name[80], path[200];
    file_name_of(offer_url, name, sizeof name, program);
    make_folder(DOWNLOADS);
    snprintf(path, sizeof path, DOWNLOADS "/%s", name);
    char base[80];
    snprintf(base, sizeof base, "%s", name);
    char *dot = strrchr(base, '.');
    const char *ext = "";
    if (dot) { ext = strrchr(name, '.'); *dot = 0; }
    for (int k = 2; file_size(path) >= 0 && k < 100; k++) snprintf(path, sizeof path, DOWNLOADS "/%s-%d%s", base, k, ext);
    long w = file_write(path, pg.body, pg.body_len);
    if (w < 0) { show_problem("Couldn't save it", error_text(w)); return; }
    const char *file = strrchr(path, '/') + 1;
    ab_start();
    ab_add("<title>Downloaded</title><h1>Downloaded</h1><p>Saved in ");
    ab_esc(path);
    ab_add(".</p>");
    if (program) {
        char inst[200];
        snprintf(inst, sizeof inst, "about:install?file=%s", file);
        ab_add("<p>"); ab_link(inst, "Install it"); ab_add(" - Crimson OS will check its signature and ask you.</p>");
    }
    ab_add("<p><a href=\"about:downloads\">All downloads</a></p>");
    ab_show();
    snprintf(T->status, sizeof T->status, "Saved in %s.", path);
}

static void install_file(const char *file) {
    if (!file[0] || strchr(file, '/')) { show_problem("Can't install that", "Only files in " DOWNLOADS " can be installed from here."); return; }
    char path[200];
    snprintf(path, sizeof path, DOWNLOADS "/%s", file);
    say("Crimson OS is checking it, and will ask you...", 0);
    int r = install_program(path);
    ab_start();
    if (r == 0) {
        ab_add("<title>Installed</title><h1>Installed</h1><p>");
        ab_esc(file);
        if (ends_with(file, ".exe") || ends_with(file, ".EXE"))        /* (Ed9 V3) */
            ab_add(" is installed. To run it, type its name in a terminal, without \".exe\" (in small letters; "
                   "<a href=\"about:programs\">your programs</a> shows the exact name).</p>");
        else
            ab_add(" is installed. To run it, type its name in a terminal; if it opens a window, it's also under apps in the sidebar.</p>"
                   "<p><a href=\"about:programs\">Your programs</a></p>");
    } else {
        ab_add("<title>Not installed</title><h1>Not installed</h1><p>");
        ab_esc(error_text(r));
        ab_add(".</p><p><a href=\"about:downloads\">Downloads</a></p>");
    }
    ab_show();
    snprintf(T->status, sizeof T->status, r == 0 ? "Installed." : "Not installed: %s.", error_text(r));
    T->bad = r != 0 && r != -40;
}

/* A picture opened by itself: a page showing just it. */
static void show_picture(void) {
    char why[120];
    struct web_image *im = image_decode((const unsigned char *)pg.body, pg.body_len, why, sizeof why);
    if (!im) { char m[200]; snprintf(m, sizeof m, "This picture couldn't be shown: %s.", why); show_problem("Can't show it", m); return; }
    char title[160];
    file_name_of(T->url, title, sizeof title, 0);
    ab_len = 0;
    if (ab) ab[0] = 0;
    ab_add("<title>"); ab_esc(title); ab_add("</title><body style=\"background:#222;margin:0;text-align:center\"><img src=\"#\"></body>");
    build_page(ab, ab_len, 0);
    struct dom_node *img = dom_find(T->dom, "img");
    if (img) { img->image = im; img->image_state = 2; relayout(T); } else image_free(im);
    char m[160];
    snprintf(m, sizeof m, "A picture, %d x %d.", im->width, im->height);
    snprintf(T->status, sizeof T->status, "%s", m);
}

static void about(const char *want);
static void switch_to(int i);
static void close_tab(int i);


static void navigate(const char *where, const char *post, int remember, long scroll_to);
/* (Ed10 V8) A tab tells the Browser where it is now (the Browser keeps the history). */
static void nav_done(int remember, int web_ok) {
    if (as_tab) send_two(0, T_NAV, remember, web_ok, 0, T->url, T->title);
    else if (remember) hist_push(T, T->url, remember == 2);
}
static void open_page(const char *where, const char *post, int remember) {
    if (!as_tab) { navigate(where, post, remember, 0); return; }   /* (Ed10 V8) the Browser: in the tab's process */
    char want[1100];
    snprintf(want, sizeof want, "%s", where);
    unwrap(want);
    if (!tab_can_open(want)) {                                      /* another site, a file, the Browser's own page: the Browser opens it */
        send_two(0, T_GO, remember, 0, post != 0, want, post ? post : "");
        return;
    }
    int outer = refresh_hops == 0;
    menu_open = 0;
    if (focus != F_FIND) focus = F_PAGE;
    T->status[0] = 0;
    T->bad = 0;
    T->seen = uptime_ms();
    if (!want[0] || starts_ci(want, "about:")) {
        about(want[0] ? want : "about:start");
        nav_done(remember, 0);
    } else if (starts_ci(want, "file:")) {
        const char *path = want + 5;
        long size = file_size(path);
        snprintf(T->url, sizeof T->url, "%s", want);
        if (size < 0) {
            char m[300];
            snprintf(m, sizeof m, "%s: %s", path, error_text(size));
            show_problem("Can't open that file", m);
            snprintf(T->status, sizeof T->status, "That file couldn't be read.");
            T->bad = 1;
        } else {
            if (!pg.data) pg.data = malloc(WEB_PAGE_MAX);
            if (size > WEB_PAGE_MAX - 1) size = WEB_PAGE_MAX - 1;
            long got = pg.data ? file_read(path, 0, pg.data, size) : -1;
            if (got < 0) show_problem("Can't open that file", "It couldn't be read.");
            else if (ends_with(path, ".html") || ends_with(path, ".htm")) build_page(pg.data, got, 0);
            else if (ends_with(path, ".png") || ends_with(path, ".jpg") || ends_with(path, ".jpeg") || ends_with(path, ".gif")) {
                pg.body = pg.data; pg.body_len = got; show_picture();
            } else show_text(pg.data, got);
            snprintf(T->url, sizeof T->url, "%s", want);
            snprintf(T->status, sizeof T->status, "A file on this computer.");
        }
        nav_done(remember, 0);
    } else {
        set_loading(1);
        draw_all();
        web_poll = poll_events;
        web_hide_ads = set.ads;
        cookies_enabled = set.cookies;
        int r = web_send(want, post, &pg, loading_note);
        pg_seq++;
        if (r && pg.moved) {                                        /* (Ed10 V8) moved to another site: the Browser opens it there */
            web_poll = 0; set_loading(0);
            send_two(0, T_GO, remember ? remember : 2, 0, 0, pg.url, "");
            return;
        }
        if (r && pg.stopped) {
            web_poll = 0; set_loading(0);
            if (!T->awake) show_problem("Stopped", "The page was stopped before it came. Click R above (or press Ctrl+R) to try again.");
            snprintf(T->status, sizeof T->status, "Stopped.");
            text_box_set(&address, T->url);
            draw_all();
            return;
        }
        if (r) {
            web_poll = 0; set_loading(0);
            snprintf(T->url, sizeof T->url, "%s", pg.url[0] ? pg.url : want);
            show_problem(pg.refused == 2 ? "Is the clock right?" : pg.refused ? "Not a safe site" : "Can't open this page", pg.error);
            snprintf(T->status, sizeof T->status, "%s", pg.refused == 2 ? "REFUSED: the site's certificate doesn't fit this computer's date." : pg.refused ? "REFUSED: the site couldn't prove who it is." : "The page couldn't be loaded.");
            T->bad = 1;
        } else {
            snprintf(T->url, sizeof T->url, "%s", pg.url);
            int program = is_program_body(T->url, pg.type, pg.body, pg.body_len);
            int html = !program && (starts_ci(pg.type, "text/html") || starts_ci(pg.type, "application/xhtml") || !pg.type[0]);
            page_refer = web_referrer_policy(pg.referrer);
            if (html) build_page(pg.body, pg.body_len, 0);         /* (fetches its stylesheets too) */
            else if (!program && starts_ci(pg.type, "text/")) show_text(pg.body, pg.body_len);
            else if (!program && starts_ci(pg.type, "image/")) show_picture();
            else { web_poll = 0; set_loading(0); offer_download(program); return; }
            web_poll = 0;
            set_loading(0);
            if (!as_tab) cookies_save();
            /* Built by JavaScript, with nothing to read: say so. */
            if (html && T->script_bytes > 30000 && visible_chars() < 200 && !set.scripts) {
                char title[160], host[300], kb[200];
                snprintf(title, sizeof title, "%s", T->title[0] ? T->title : "This site");
                struct web_url u;
                web_parse_url(T->url, &u);
                snprintf(host, sizeof host, "%s", u.host);
                snprintf(kb, sizeof kb, " (%ld KB of them on this page)", T->script_bytes / 1024);
                ab_start();
                ab_add("<title>"); ab_esc(title); ab_add("</title><h1>This site needs JavaScript</h1><p>");
                ab_esc(host); ab_add(" builds its pages with JavaScript programs"); ab_add(kb);
                ab_add(", and JavaScript is off in Settings, so there's almost nothing here to show.</p>"
                       "<p>Many sites have a plain version that works well. For news, try "
                       "<a href=\"https://lite.cnn.com/\">lite.cnn.com</a> or <a href=\"https://text.npr.org/\">text.npr.org</a>.</p>");
                ab_show();
            }
            char head[120] = "";
            if (pg.status != 200) snprintf(head, sizeof head, " - the site answered %d", pg.status);
            if (pg.cut) snprintf(head + strlen(head), sizeof head - strlen(head), " - it stopped before the end");
            long kb = (pg.body_len + 1023) / 1024;
            if (pg.secure[0]) {
                char version[40];
                int n = 0;
                while (pg.secure[n] && pg.secure[n] != ',' && n < 39) { version[n] = pg.secure[n]; n++; }
                version[n] = 0;
                const char *by = strstr(pg.secure, "issued by ");
                const char *o = by ? strstr(by, "O=") : 0;
                char org[60] = "";
                if (o) { int k = 0; o += 2; while (*o && *o != ',' && k < 59) org[k++] = *o++; org[k] = 0; }
                snprintf(T->status, sizeof T->status, "Secure (%s%s%s), %ld KB in %ld ms%s", version, org[0] ? ", vouched for by " : "", org, kb, pg.ms, head);
            } else
                snprintf(T->status, sizeof T->status, "Not encrypted (http): others on the network could read or change it. %ld KB in %ld ms%s", kb, pg.ms, head);
            char tm[1400];                                     /* (how long each part took: on the console page) */
            long mem_taken = 0, mem_free = 0, mem_held = 0;
            malloc_stats(&mem_taken, &mem_free, &mem_held);
            snprintf(tm, sizeof tm, "%s: reading %ld ms, styles %ld ms (%d rules), layout %ld ms; memory %ld MB in use of %ld (%ld between pages)%s",
                     T->url, t_parse, t_style, css_rule_count(T->css), t_layout, (mem_taken - mem_free - mem_held) >> 20, mem_taken >> 20, mem_between >> 20,
                     js_scripts_pending(T->js) ? "; its scripts run next" : "");
            js_console(0, tm);
            /* (Ed10 V1) For about:page. */
            memset(&rep, 0, sizeof rep);
            snprintf(rep.url, sizeof rep.url, "%s", T->url);
            rep.ask_ms = pg.ask_ms; rep.moves = pg.moves; rep.moves_ms = pg.moves_ms; rep.receive_ms = pg.receive_ms; rep.unpack_ms = pg.unpack_ms; rep.net_ms = pg.ms; rep.kb = kb; rep.wire_kb = (pg.len + 1023) / 1024; rep.connect_ms = pg.connect_ms; rep.wait_ms = pg.wait_ms; rep.parse_ms = t_parse; rep.script_ms = t_scripts; rep.js_errors = js_errors(T->js);
            rep.style_ms = t_style; rep.layout_ms = t_layout; rep.rules = css_rule_count(T->css);
            rep.sheets_got = sheets_got; rep.sheets_failed = sheets_failed; rep.sheets_skipped = sheets_skipped;
            css_report_hidden(T->dom, T->css);
            const struct css_report *cr = css_report_of(T->css);
            if (cr) rep.css = *cr;
        }
        nav_done(remember, !r);
        if (!r) { send_report(); send_memory(); }
        /* <meta http-equiv="refresh">: go on to where it says (a few times at most). */
        struct dom_node *meta = 0;
        for (struct dom_node *n = T->dom; !r && n; n = dom_next(n, T->dom)) {
            const char *he = n->type == DOM_ELEMENT && !strcmp(n->tag, "meta") ? dom_attr(n, "http-equiv") : 0;
            if (he && starts_ci(he, "refresh")) { meta = n; break; }
        }
        if (meta && refresh_hops < 3 && !T->internal) {
            const char *c = dom_attr(meta, "content");
            const char *u = c ? c : "";
            while (*u && !starts_ci(u, "url=")) u++;
            if (*u) {
                char target[1100], to[1100];
                u += 4;
                while (*u == ' ' || *u == '\'' || *u == '"') u++;
                int k = 0;
                while (u[k] && u[k] != '\'' && u[k] != '"' && k < (int)sizeof target - 1) { target[k] = u[k]; k++; }
                target[k] = 0;
                if (web_resolve(T->url, target, to, sizeof to) && is_web(to)) {
                    refresh_hops++;
                    open_page(to, 0, remember ? 2 : 0);
                    if (outer) refresh_hops = 0;
                    return;
                }
            }
        }
    }
    if (outer) refresh_hops = 0;
    text_box_set(&address, T->url);
    draw_all();
}

/* ---------- Pictures in a page, as they come into view ---------- */
static double atof_(const char *s) {                  /* (Crimson's libc has no atof) "12.5" -> 12.5 */
    double v = 0, f = 0.1;
    int neg = 0;
    while (*s == ' ') s++;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    if (*s == '.') for (s++; *s >= '0' && *s <= '9'; s++, f /= 10) v += (*s - '0') * f;
    return neg ? -v : v;
}
/* (Ed10 V6) The width a picture will be shown at, from sizes="(max-width: 600px) 100vw, 50vw"
   (the first whose media query holds; the last has none); 100vw without it. */
static int sizes_width(const char *sizes) {
    int vw = view_w() / zoom();
    if (!sizes || !*sizes) return vw;
    const char *p = sizes;
    while (*p) {
        while (*p == ' ' || *p == ',') p++;
        const char *q = p;
        int depth = 0;
        while (*q && (depth || *q != ',')) { if (*q == '(') depth++; else if (*q == ')' && depth) depth--; q++; }
        /* this entry is [p, q): an optional "(...)" query, then a length (the last word) */
        const char *len = q;
        while (len > p && len[-1] == ' ') len--;
        const char *end = len;
        while (len > p && len[-1] != ' ' && len[-1] != ')') len--;
        char cond[300];
        int cl = (int)(len - p);
        if (cl >= (int)sizeof cond) cl = sizeof cond - 1;
        memcpy(cond, p, (size_t)cl); cond[cl] = 0;
        int has_cond = 0;
        for (int i = 0; i < cl; i++) if (cond[i] != ' ') has_cond = 1;
        if (!has_cond || css_media(cond, vw)) {
            double v = atof_(len);
            int u = (int)(end - len);
            if (u >= 2 && !strncmp(end - 2, "vw", 2)) return (int)(vw * v / 100);
            if (u >= 2 && !strncmp(end - 2, "px", 2)) return (int)v;
            if (u >= 3 && !strncmp(end - 3, "rem", 3)) return (int)(v * 16);
            if (u >= 2 && !strncmp(end - 2, "em", 2)) return (int)(v * 16);
            return vw;                                             /* (calc() and the like: the window) */
        }
        p = q;
    }
    return vw;
}
/* (Ed10 V6) The best of srcset="a.jpg 400w, b.jpg 800w" (or "1x, 2x") for a picture
   shown slot_w wide: the smallest at least that wide (else the widest); for x, 1x. */
static int pick_srcset(const char *ss, int slot_w, char *buf, int max) {
    int best_w = -1, best_over = 0, got = 0;
    double best_x = 0;
    const char *p = ss;
    while (*p) {
        while (*p == ' ' || *p == ',' || *p == '\n' || *p == '\t') p++;
        if (!*p) break;
        const char *u = p;
        while (*p && *p != ' ' && *p != '\n' && *p != '\t') p++;
        const char *ue = p;
        int no_desc = 0;
        while (ue > u && ue[-1] == ',') { ue--; no_desc = 1; }      /* "a.jpg, b.jpg" */
        double w = 0, x = 0;
        if (!no_desc) {
            while (*p && *p != ',') {
                while (*p == ' ') p++;
                const char *d = p;
                while (*p && *p != ' ' && *p != ',') p++;
                if (p > d && (p[-1] == 'w' || p[-1] == 'W')) w = atof_(d);
                else if (p > d && (p[-1] == 'x' || p[-1] == 'X')) x = atof_(d);
            }
        }
        if (!w && !x) x = 1;
        int take = 0;
        if (w > 0) {
            int over = w >= slot_w;
            if (best_w < 0 || (over && (!best_over || w < best_w)) || (!over && !best_over && w > best_w)) { take = 1; best_w = (int)w; best_over = over; }
        } else if (best_w < 0) {
            double d = x - 1, bd = best_x - 1;
            if (!got || (d >= 0 && (bd < 0 || d < bd)) || (d < 0 && bd < 0 && x > best_x)) { take = 1; best_x = x; }
        }
        if (take && ue > u) {
            int k = (int)(ue - u);
            if (k > max - 1) k = max - 1;
            memcpy(buf, u, (size_t)k); buf[k] = 0;
            got = 1;
        }
    }
    return got;
}
static int picture_type_ok(const char *t) {                     /* (<source type>: kinds we can decode) */
    return !t || !*t || starts_ci(t, "image/png") || starts_ci(t, "image/jpeg") || starts_ci(t, "image/jpg") || starts_ci(t, "image/gif") ||
           starts_ci(t, "image/svg") || starts_ci(t, "image/webp");
}

static const char *picture_src(struct dom_node *n, char *buf, int max) {
    if (!strcmp(n->tag, "video")) { const char *p = dom_attr(n, "poster"); return p && *p ? p : 0; }   /* (Ed10 V9) */
    /* (Ed10 V6) <picture>: its first <source> whose media and type suit us */
    if (n->parent && n->parent->type == DOM_ELEMENT && !strcmp(n->parent->tag, "picture")) {
        for (struct dom_node *c = n->parent->first; c && c != n; c = c->next) {
            if (c->type != DOM_ELEMENT || strcmp(c->tag, "source")) continue;
            const char *media = dom_attr(c, "media"), *ss = dom_attr(c, "srcset");
            if (!ss) ss = dom_attr(c, "data-srcset");
            if (!ss || !picture_type_ok(dom_attr(c, "type")) || (media && *media && !css_media(media, view_w() / zoom()))) continue;
            const char *sz = dom_attr(c, "sizes");
            if (!sz) sz = dom_attr(n, "sizes");
            if (pick_srcset(ss, sizes_width(sz), buf, max)) return buf;
        }
    }
    /* (Ed10 V6) srcset: the size that suits, as browsers choose it over src */
    {
        const char *ss = dom_attr(n, "srcset");
        if (!ss || !*ss) ss = dom_attr(n, "data-srcset");
        if (ss && *ss && pick_srcset(ss, sizes_width(dom_attr(n, "sizes")), buf, max)) return buf;
    }
    const char *s = dom_attr(n, "src");
    const char *lazy = dom_attr(n, "data-src");
    if (!lazy) lazy = dom_attr(n, "data-original");
    if (!lazy) lazy = dom_attr(n, "data-lazy-src");
    if ((!s || !*s || starts_ci(s, "data:image/gif") || starts_ci(s, "data:image/svg")) && lazy && *lazy) s = lazy;
    if (!s || !*s) {                                           /* srcset="a.jpg 1x, b.jpg 2x": the first */
        const char *ss = dom_attr(n, "srcset");
        if (!ss) ss = dom_attr(n, "data-srcset");
        if (ss) {
            while (*ss == ' ') ss++;
            int k = 0;
            while (ss[k] && ss[k] != ' ' && ss[k] != ',' && k < max - 1) { buf[k] = ss[k]; k++; }
            buf[k] = 0;
            s = buf;
        }
    }
    return s;
}

static int unbase64(const char *s, unsigned char *out, long max) {
    long n = 0;
    unsigned v = 0;
    int bits = 0;
    for (; *s && n < max; s++) {
        int c = *s >= 'A' && *s <= 'Z' ? *s - 'A' : *s >= 'a' && *s <= 'z' ? *s - 'a' + 26 : *s >= '0' && *s <= '9' ? *s - '0' + 52 :
                *s == '+' || *s == '-' ? 62 : *s == '/' || *s == '_' ? 63 : -1;
        if (c < 0) continue;
        v = v << 6 | (unsigned)c;
        bits += 6;
        if (bits >= 8) { bits -= 8; out[n++] = (unsigned char)(v >> bits); }
    }
    return (int)n;
}

/* A big picture is kept smaller (no wider than the screen could show). */
static struct web_image *shrink(struct web_image *im) {
    int f = 1;
    while (im->width / f > 1600 || (long)(im->width / f) * (im->height / f) > 1600L * 1200) f++;
    if (f == 1) return im;
    int w = im->width / f, h = im->height / f;
    struct web_image *s = malloc(sizeof *s);
    if (!s) return im;
    s->width = w; s->height = h;
    s->pixels = malloc((long)w * h * 4);
    if (!s->pixels) { free(s); return im; }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            unsigned a = 0, r = 0, g = 0, b = 0;
            for (int dy = 0; dy < f; dy++)
                for (int dx = 0; dx < f; dx++) {
                    unsigned p = im->pixels[(long)(y * f + dy) * im->width + x * f + dx];
                    a += p >> 24; r += p >> 16 & 255; g += p >> 8 & 255; b += p & 255;
                }
            unsigned n = (unsigned)(f * f);
            s->pixels[(long)y * w + x] = (a / n) << 24 | (r / n) << 16 | (g / n) << 8 | (b / n);
        }
    image_free(im);
    return s;
}

/* Loads one picture that's on screen (or nearly). 1 = did something. */
/* A picture (decoded, or 0 if it couldn't be) put where it belongs. */
static struct web_image *shrink(struct web_image *im);
static int pic_events;                      /* (Ed10 V9) a picture's script ran: see what it changed */
static void picture_event(struct dom_node *n, const char *type) {
    if (!T->js || strcmp(n->tag, "img")) return;
    js_dispatch(T->js, n, type);
    pic_events = 1;
}
static void put_picture(struct dom_node *want, int want_bg, struct web_image *im, const char *why) {
    if (!im) { T->pics_bad++; report_bad_picture(why && why[0] ? why : "not a picture the Browser can read"); if (!want_bg) picture_event(want, "error"); return; }
    T->pics_ok++;
    want->image = im;
    want->image_state = 2;
    if (want_bg) return;                                       /* (a background: its box keeps its shape) */
    const char *aw = dom_attr(want, "width"), *ah = dom_attr(want, "height");
    long w = aw ? atoi(aw) : 0, h = ah ? atoi(ah) : 0;
    long said = w > 0 && h > 0 ? w * 1000 / h : 0, real = want->image->height ? (long)want->image->width * 1000 / want->image->height : 0;
    if (!said || real * 50 < said * 49 || real * 50 > said * 51) { T->relayout_due = 1; js_stale(T->js); }     /* (its box may change shape) */
    picture_event(want, "load");
}

/* (Ed10 V7) Pictures are decoded on a thread of their own, so a big one
   doesn't hold up scrolling and clicking. The Browser fetches a picture
   (that can be stopped by anything you do), hands it over, and carries
   on; when it's done, load_one_picture puts it in place, if its page is
   still the one in the tab. One picture at a time. */
enum { DEC_IDLE, DEC_BUSY, DEC_DONE };
static volatile unsigned dec_state;
static unsigned char *dec_data;
static long dec_len;
static struct web_image *dec_out;
static char dec_why[120];
static struct dom_node *dec_node;
static int dec_bg;
static struct tab *dec_tab;
static long dec_gen;
static int dec_started;
static void decoder_thread(void *arg) {
    (void)arg;
    for (;;) {
        unsigned st = dec_state;
        if (st != DEC_BUSY) { wait_addr(&dec_state, st, 1000); continue; }
        dec_why[0] = 0;
        struct web_image *im = image_decode(dec_data, dec_len, dec_why, sizeof dec_why);
        free(dec_data); dec_data = 0;
        dec_out = im ? shrink(im) : 0;
        __sync_synchronize();
        dec_state = DEC_DONE;
    }
}
/* 1 = handed over (data is copied); 0 = decode it here */
static int decoder_take(struct dom_node *want, int want_bg, const char *data, long len) {
    if (!dec_started) { dec_started = thread_new(decoder_thread, 0) >= 0 ? 1 : -1; }
    if (dec_started < 0 || dec_state != DEC_IDLE) return 0;
    unsigned char *copy = malloc((size_t)len);
    if (!copy) return 0;
    memcpy(copy, data, (size_t)len);
    dec_data = copy; dec_len = len; dec_node = want; dec_bg = want_bg; dec_tab = T; dec_gen = T->gen;
    want->image_state = 1;                                     /* (being decoded) */
    __sync_synchronize();
    dec_state = DEC_BUSY;
    wake_addr(&dec_state);
    return 1;
}
static int decoding(void) { return dec_state != DEC_IDLE; }

static int load_one_picture(void) {
    if (dec_state == DEC_DONE) {                               /* (Ed10 V7) a picture decoded meanwhile */
        __sync_synchronize();
        struct web_image *im = dec_out;
        dec_out = 0;
        if (dec_tab == T && dec_gen == T->gen && T->awake) put_picture(dec_node, dec_bg, im, dec_why);
        else if (im) image_free(im);                           /* (its page is gone) */
        dec_state = DEC_IDLE;
        return 1;
    }
    if (dec_state == DEC_BUSY) return 0;                       /* (one at a time) */
    if (!T->awake || !T->dom || !set.pictures) { T->images = 0; return 0; }
    long top = T->scroll - 300, bottom = T->scroll + view_h() + 900;
    struct dom_node *want = 0;
    int want_bg = 0;
    for (int i = 0; i < T->lay.n; i++) {
        struct layout_item *it = &T->lay.items[i];
        if ((it->kind != LI_IMAGE && it->kind != LI_BGIMAGE) || it->gone || it->node->image_state || !strcmp(it->node->tag, "svg")) continue;   /* (<svg>: drawn by paint) */
        if (it->y + it->h < top || it->y > bottom) continue;
        want = it->node;
        want_bg = it->kind == LI_BGIMAGE ? ((it->flags & LF_MASK) ? 2 : 1) : 0;
        break;
    }
    if (!want) { T->images = 0; return 0; }
    char buf[1100], url[1100], why[120];
    why[0] = 0;
    const char *src = want_bg ? (want->style ? (want_bg == 2 ? want->style->mask_url : want->style->bg_url) : 0) : picture_src(want, buf, sizeof buf);   /* (Ed10 V6: or its background, or mask) */
    want->image_state = 3;
    if (!src || !*src) return 1;
    struct web_image *im = 0;
    if (starts_ci(src, "data:")) {
        const char *comma = strchr(src, ',');
        if (comma && strstr(src, ";base64")) {
            long room = (long)strlen(comma) * 3 / 4 + 4;
            unsigned char *d = malloc(room);
            if (d) {
                int n = unbase64(comma + 1, d, room);
                im = image_decode(d, n, why, sizeof why);
                if (!im && svg_is_svg((const char *)d, n)) im = svg_decode((const char *)d, n, 1024);   /* (Ed9 V3.3) */
                free(d);
            }
        } else if (comma && strstr(src, "svg")) {
            /* (Ed9 V3.3) data:image/svg+xml,<svg ...> with %-escapes */
            long len = (long)strlen(comma + 1);
            char *d = malloc(len + 1);
            if (d) {
                long k = 0;
                for (const char *c = comma + 1; *c; c++) {
                    if (*c == '%' && isxdigit((unsigned char)c[1]) && isxdigit((unsigned char)c[2])) {
                        char hx[3] = { c[1], c[2], 0 };
                        d[k++] = (char)strtol(hx, 0, 16);
                        c += 2;
                    } else d[k++] = *c;
                }
                d[k] = 0;
                im = svg_decode(d, k, 1024);
                free(d);
            }
        }
    } else {
        if (!web_resolve(T->base[0] ? T->base : T->url, src, url, sizeof url) || !is_web(url)) return 1;
        web_poll = idle_poll;
        cookies_enabled = set.cookies;
        long t0 = picture_since = uptime_ms();
        web_referrer = T->refer;
        int r = web_resource(url, T->url, &res, "image/webp,image/png,image/jpeg,image/gif,image/svg+xml,image/*;q=0.5", 6L << 20);
        web_poll = 0;
        if (r && res.stopped) { want->image_state = 0; return 1; }   /* you did something: try again later */
        long t1 = uptime_ms();
        T->pic_ms = t1 - t0; T->pic_kb = r ? 0 : res.body_len / 1024;
        if (!r && svg_is_svg(res.body, res.body_len)) im = svg_decode(res.body, res.body_len, 1024);   /* (Ed9 V3.3) */
        else if (!r && decoder_take(want, want_bg, res.body, res.body_len)) return 1;   /* (Ed10 V7: decoded on its own thread) */
        else if (!r) im = image_decode((const unsigned char *)res.body, res.body_len, why, sizeof why);
    }
    put_picture(want, want_bg, im ? shrink(im) : 0, why);
    return 1;
}

/* ---------- Typing an address ---------- */
static int looks_like_address(const char *s) {
    if (starts_ci(s, "about:") || starts_ci(s, "file:") || starts_ci(s, "http://") || starts_ci(s, "https://")) return 1;
    if (strchr(s, ' ')) return 0;
    if (!strcmp(s, "localhost") || starts_ci(s, "localhost:") || starts_ci(s, "localhost/")) return 1;
    return strchr(s, '.') != 0;
}

static void put_encoded(char *out, int *n, int max, const char *s) {
    for (; *s && *n < max - 4; s++) {
        unsigned char ch = (unsigned char)*s;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || strchr("-_.~", ch)) out[(*n)++] = (char)ch;
        else if (ch == ' ') out[(*n)++] = '+';
        else *n += snprintf(out + *n, (size_t)(max - *n), "%%%02X", ch);
    }
    out[*n] = 0;
}

static void go_typed(const char *typed) {
    char t[1100];
    while (*typed == ' ') typed++;
    snprintf(t, sizeof t, "%s", typed);
    int n = (int)strlen(t);
    while (n && t[n - 1] == ' ') t[--n] = 0;
    if (!n) return;
    if (looks_like_address(t)) { open_page(t, 0, 1); return; }
    char url[1400];
    int k = snprintf(url, sizeof url, "%s", engines[set.engine].url);
    put_encoded(url, &k, sizeof url, t);
    open_page(url, 0, 1);
}

/* ---------- The Browser's own pages, and what their links do ---------- */
static long arg_num(const char *want, const char *key) { const char *p = strstr(want, key); return p ? strtol(p + strlen(key), 0, 10) : -1; }

static void about(const char *want) {
    char name[24];
    const char *s = want + 6;
    int n = 0;
    while (s[n] && s[n] != '?' && n < 23) { name[n] = s[n]; n++; }
    name[n] = 0;
    const char *page = 0;
    if (!strcmp(name, "set")) {
        const char *q = strchr(want, '?');
        if (q) {
            q++;
            const char *eq = strchr(q, '=');
            const char *v = eq ? eq + 1 : "";
            int restyle_all = 0;
            if (starts_ci(q, "engine=")) { int e = atoi(v); if (e >= 0 && e < ENGINES) set.engine = e; }
            else if (starts_ci(q, "ads=")) set.ads = atoi(v) != 0;
            else if (starts_ci(q, "big=")) { set.big = atoi(v) != 0; restyle_all = 1; }
            else if (starts_ci(q, "dark=")) { set.dark = atoi(v) != 0; restyle_all = 1; }
            else if (starts_ci(q, "pictures=")) set.pictures = atoi(v) != 0;
            else if (starts_ci(q, "cookies=")) { set.cookies = atoi(v) != 0; cookies_enabled = set.cookies; }
            else if (starts_ci(q, "scripts=")) set.scripts = atoi(v) != 0;
            else if (starts_ci(q, "layoutlog=")) layoutlog = atoi(v) != 0;
            else if (starts_ci(q, "sleep=")) { set.sleep_min = atoi(v); if (set.sleep_min < 0) set.sleep_min = 0; }
            else if (starts_ci(q, "history=")) set.history = atoi(v) != 0;
            else if (starts_ci(q, "home=start")) snprintf(set.home, sizeof set.home, "about:start");
            save_settings();
            (void)restyle_all;
            for (int i = 0; i < ntabs; i++) send_settings(tabs[i]);   /* (Ed10 V8) each tab restyles itself if it must */
        }
        page = "settings";
    } else if (!strcmp(name, "unsave")) {
        struct item *e; char *b;
        int k = read_list(DIR "/saved", &e, &b);
        long i = arg_num(want, "n=");
        if (i >= 0 && i < k) write_list(DIR "/saved", e, k, (int)i);
        free(e); free(b);
        page = "saved";
    } else if (!strcmp(name, "clearhistory")) { file_delete(DIR "/history"); page = "history"; }
    else if (!strcmp(name, "tab")) {
        long i = arg_num(want, "n=");
        if (i >= 0 && i < ntabs && i != cur) { switch_to((int)i); return; }
        page = "tabs";
    } else if (!strcmp(name, "closetab")) {
        long i = arg_num(want, "n=");
        if (i >= 0 && i < ntabs && i != cur) close_tab((int)i);
        page = "tabs";
    } else if (!strcmp(name, "delete")) {
        const char *q = strstr(want, "name=");
        if (q && !strchr(q + 5, '/') && q[5]) { char path[200]; snprintf(path, sizeof path, DOWNLOADS "/%s", q + 5); file_delete(path); }
        page = "downloads";
    } else if (!strcmp(name, "forgetcookies")) {
        const char *q = strstr(want, "site=");
        cookies_forget(q ? q + 5 : 0);
        page = "cookies";
    } else if (!strcmp(name, "blockcookies")) {
        const char *q = strstr(want, "site=");
        if (q) cookies_block(q + 5, 1);
        page = "cookies";
    } else if (!strcmp(name, "download")) {
        download_offer();
        snprintf(T->url, sizeof T->url, "about:downloaded");
        return;
    } else if (!strcmp(name, "install")) {
        const char *q = strstr(want, "file=");
        install_file(q ? q + 5 : "");
        snprintf(T->url, sizeof T->url, "about:installed");
        return;
    } else if (!strcmp(name, "uninstall")) {
        const char *q = strstr(want, "name=");
        if (q) {
            int r = uninstall_program(q + 5);
            snprintf(T->url, sizeof T->url, "about:programs");
            page_programs();
            snprintf(T->status, sizeof T->status, "%s", r == 0 ? "Removed." : r == -40 ? "Kept." : error_text(r));
            return;
        }
        page = "programs";
    } else if (!strcmp(name, "hangtab") && !as_tab) {      /* (Ed10 V8, for testing) this tab stops answering */
        if (T->chan) send_msg(T->chan, M_HANG, 0, 0, 0, 0, 0);
        return;
    } else if (!strcmp(name, "crashtab") && !as_tab) {     /* (Ed10 V8, for testing) this tab's process crashes; the rest carry on */
        if (T->chan) send_msg(T->chan, M_CRASH, 0, 0, 0, 0, 0);
        return;
    } else if (!strcmp(name, "source") && !as_tab && T->chan && strcmp(T->site, "about") && strcmp(T->site, "file") && strcmp(T->site, "report")) {
        send_text(T->chan, M_LOCAL, 0, 0, 0, "about:source");   /* (Ed10 V8) the page's own tab shows it */
        snprintf(T->url, sizeof T->url, "about:source");
        return;
    } else if (!strcmp(name, "source")) {          /* (Ed10 V6) the page as it is now (scripts' changes too), as HTML */
        char *h = T->dom && !T->internal ? dom_html(T->dom, 0) : 0;
        char from[1100];
        snprintf(from, sizeof from, "%s", T->url);
        ab_start();
        ab_add("<title>Source</title><p class=dim>");
        ab_esc(from);
        ab_add(" as it is now, with its scripts' changes:</p><pre style=\"white-space:pre-wrap\">");
        if (h) ab_esc(h); else ab_add("(No web page in this tab.)");
        ab_add("</pre>");
        free(h);
        ab_show();
        snprintf(T->url, sizeof T->url, "about:source");
        snprintf(T->status, sizeof T->status, "The Browser's own page.");
        return;
    } else page = name[0] ? name : "start";

    snprintf(T->url, sizeof T->url, "about:%s", page);
    if (!strcmp(page, "start") || !strcmp(page, "blank") || !strcmp(page, "home")) { snprintf(T->url, sizeof T->url, "about:start"); page_start(); }
    else if (!strcmp(page, "saved")) page_saved();
    else if (!strcmp(page, "history")) page_history();
    else if (!strcmp(page, "tabs")) page_tabs();
    else if (!strcmp(page, "downloads")) page_downloads();
    else if (!strcmp(page, "settings")) page_settings();
    else if (!strcmp(page, "programs")) page_programs();
    else if (!strcmp(page, "cookies")) page_cookies();
    else if (!strcmp(page, "console")) page_console();
    else if (!strcmp(page, "memory")) page_memory();
    else if (!strcmp(page, "page")) page_report();
    else show_problem("No such page", "The Browser has no page by that name.");
    snprintf(T->status, sizeof T->status, "The Browser's own page.");
}

/* ---------- Tabs ---------- */
static void wake(void) {
    long keep = T->keep;
    char url[1100];
    snprintf(url, sizeof url, "%s", T->url[0] ? T->url : "about:start");
    int was_known = T->hist_n > 0;
    if (!as_tab) { navigate(url, 0, was_known ? 0 : 1, keep); return; }   /* (Ed10 V8) */
    open_page(url, 0, was_known ? 0 : 1);
    if (T->awake && keep) { T->scroll = keep; keep_in_range(); }
    if (was_known && !T->bad) { size_t l = strlen(T->status); snprintf(T->status + l, sizeof T->status - l, "  (this tab had been asleep, so it was loaded again)"); }
    draw_all();
}

static void switch_to(int i) {
    if (i < 0 || i >= ntabs || i == cur) return;
    T->seen = uptime_ms();
    hide(T);                                        /* (Ed10 V8) */
    cur = i;
    T->seen = uptime_ms();
    focus = F_PAGE;
    menu_open = 0;
    hover = chosen = field = 0;
    find_at = -1; nfinds = 0;
    text_box_set(&address, T->url);
    set_title();
    if (!T->chan) { wake(); return; }
    lend_to(T);
    send_msg(T->chan, M_REDRAW, 0, 0, 0, 0, 0);
    draw_all();
}

static void new_tab(const char *url, int show) {
    struct tab *t = make_tab(url);
    if (!t) { say("Not enough memory for another tab.", 1); return; }
    int at = show ? ntabs : cur + 1;
    if (add_tab(t, at) < 0) { free(t); say("Not enough memory for another tab.", 1); return; }
    if (at <= cur) cur++;
    if (!show) { snprintf(T->status, sizeof T->status, "Opened in a new tab; it loads when you switch to it."); T->bad = 0; show_status(); draw_all(); return; }
    T->seen = uptime_ms();
    hide(T);                                        /* (Ed10 V8) */
    cur = at;
    focus = F_PAGE;
    hover = chosen = field = 0;
    open_page(url, 0, 1);
}

static void close_tab(int i) {
    if (i < 0 || i >= ntabs) return;
    if (ntabs == 1) {
        struct tab *t = make_tab("about:start");
        if (!t) return;
        free_tab(tabs[0]);
        tabs[0] = t;
        cur = 0;
        open_page("about:start", 0, 1);
        return;
    }
    free_tab(tabs[i]);
    for (int k = i; k < ntabs - 1; k++) tabs[k] = tabs[k + 1];
    ntabs--;
    if (i < cur) cur--;
    else if (i == cur) {
        if (cur >= ntabs) cur = ntabs - 1;
        hover = chosen = field = 0;
        find_at = -1; nfinds = 0;
        focus = F_PAGE;
        text_box_set(&address, T->url);
        set_title();
        if (!T->chan) { wake(); return; }
        lend_to(T);
        send_msg(T->chan, M_REDRAW, 0, 0, 0, 0, 0);
    }
    draw_all();
}

static void sleep_check(void) {
    if (!set.sleep_min || T->loading) return;
    long now = uptime_ms();
    int changed = 0;
    for (int i = 0; i < ntabs; i++) {
        struct tab *t = tabs[i];
        if (i != cur && t->chan && !t->sleeping && !t->edited && now - t->seen > set.sleep_min * 60000L) {
            t->sleeping = 1;                         /* (Ed10 V8) it says where it was, then ends */
            send_msg(t->chan, M_SLEEP, 0, 0, 0, 0, 0);
            changed = 1;
        }
    }
    if (changed) { draw_tabs(); window_show_part(&pic, 0, TABS_Y, pic.width, TABS_H + 2); }
}

/* ---------- After scripts ran ---------- */
/* A script sent the page elsewhere, or changed it: act on that. 1 = it went elsewhere. */
/* now = 1 after something you did (a click, typing): show the change at once.
   0 (the page's own timers): only when there's time. A big page can take
   seconds to restyle, and a page changing itself every second must never
   stop the Browser listening to you. */
static int form_ready;                                    /* (Ed10 V9) a form waits to be sent: 1 GET, 2 POST */
static int send_form(void);
static int after_scripts_when(int now) {
    if (!T->js) return 0;
    int replace = 0;
    const char *to = js_navigation(T->js, &replace);
    if (to) { form_ready = 0; char u[1100]; snprintf(u, sizeof u, "%s", to); open_page(u, 0, replace ? 2 : 1); return 1; }
    if (send_form()) return 1;                             /* (Ed10 V9) */
    if (js_changed(T->js)) T->restyle_due = 1;
    if (js_styles_changed(T->js)) T->sheets_due = T->restyle_due = 1;   /* (Ed10 V5) */
    if (T->restyle_due && now) { restyle(T); page_title(); set_title(); T->images = set.pictures; }
    return 0;
}
static int after_scripts(void) { return after_scripts_when(1); }

static int catch_up(void);
/* (Ed10 V5) The page's next script (see the main loop); after the last, its load events. */
static void run_one_script(void) {
    if (!T->load_status[0]) snprintf(T->load_status, sizeof T->load_status, "%s", T->status[0] ? T->status : " ");
    say("Running the page's scripts...  (Esc stops them)", 0);
    int was = work(W_SCRIPT), more = js_run_next(T->js);
    work(was);
    if (after_scripts_when(0)) return;                      /* (a script sent the page elsewhere) */
    if (!more) {
        snprintf(T->status, sizeof T->status, "%s", T->load_status);
        char tm[1400];
        long mem_taken = 0, mem_free = 0, mem_held = 0;
        malloc_stats(&mem_taken, &mem_free, &mem_held);
        snprintf(tm, sizeof tm, "%s: scripts %ld ms (%d errors); memory %ld MB in use of %ld (scripts %ld)", T->url, js_script_ms(T->js), js_errors(T->js),
                 (mem_taken - mem_free - mem_held) >> 20, mem_taken >> 20, js_memory() >> 20);
        js_console(0, tm);
        if (!strcmp(rep.url, T->url)) { rep.script_ms = js_script_ms(T->js); rep.js_errors = js_errors(T->js); }
        T->restyle_due = 1;
        send_report(); send_memory();
    }
    if (T->restyle_due && (!more || catch_up())) {                /* (show what they changed, now and then) */
        if (!more) { restyle(T); page_title(); set_title(); T->images = set.pictures; }
        draw_all();
    } else show_status();
}

/* Background changes (scripts' timers, pictures' shapes), done when the Browser is idle,
   no more often than four times what they cost (and at most every 1/3 s). 1 = did it. */
static int catch_up(void) {
    if (!T->awake || (!T->restyle_due && !T->relayout_due)) return 0;
    long gap = T->restyle_cost * 4;
    if (gap < 333) gap = 333;
    if (uptime_ms() - T->restyled_at < gap && !(resized_at && uptime_ms() - resized_at >= 250)) return 0;   /* (a new window's size: as soon as you've stopped) */
    int sized = resized_at != 0;
    resized_at = 0;
    if (T->restyle_due) { restyle(T); page_title(); set_title(); if (sized) size_styled = uptime_ms(); }
    else { long a = uptime_ms(); relayout(T); T->restyled_at = uptime_ms(); if (T->restyled_at - a > T->restyle_cost) T->restyle_cost = T->restyled_at - a; T->relayout_due = 0; measure_due = 1; js_laid(T->js); }
    T->images = set.pictures;
    return 1;
}

/* ---------- Links and forms ---------- */
static const char *page_base(void) { return T->base[0] ? T->base : T->url; }

static void follow_href(const char *href, int in_new_tab) {
    char to[1100];
    if (starts_ci(href, "about:")) snprintf(to, sizeof to, "%s", href);
    else if (!web_resolve(page_base(), href, to, sizeof to)) {
        if (starts_ci(href, "mailto:")) say("That's an email address: Crimson OS can't send email yet.", 1);
        else if (starts_ci(href, "javascript:")) say("That needs JavaScript, which the Browser doesn't run yet.", 1);
        else if (href[0] == '#') {                             /* a place on this page */
            struct dom_node *target = dom_by_id(T->dom, href + 1);
            if (target) for (int i = 0; i < T->lay.n; i++) if (dom_ancestor(T->lay.items[i].node, target->tag) == target || T->lay.items[i].node == target) {
                T->scroll = T->lay.items[i].y - 8; keep_in_range(); draw_all(); return;
            }
            say("That's a place on this same page.", 0);
        } else say("The Browser can't open that kind of link.", 1);
        return;
    }
    if (!T->internal && is_web(T->url) && !is_web(to)) { say("A web page can't open the Browser's own pages, or files on this computer.", 1); return; }
    if (in_new_tab && as_tab) { send_two(0, T_GO, 1, 1, 0, to, ""); return; }   /* (Ed10 V8) the Browser makes the tab */
    if (in_new_tab) { new_tab(to, 0); return; }
    open_page(to, 0, 1);
}

static int input_type(struct dom_node *n, const char *t) {
    const char *ty = dom_attr(n, "type");
    if (!ty) return !strcmp(t, "text");
    return starts_ci(ty, t) && strlen(ty) == strlen(t);
}
static int is_control(struct dom_node *n) {
    return n && n->type == DOM_ELEMENT && (!strcmp(n->tag, "input") || !strcmp(n->tag, "button") || !strcmp(n->tag, "select") || !strcmp(n->tag, "textarea"));
}
static int is_typing_box(struct dom_node *n) {
    if (!n) return 0;
    if (!strcmp(n->tag, "textarea")) return 1;
    if (strcmp(n->tag, "input")) return 0;
    const char *ty = dom_attr(n, "type");
    return !ty || !*ty || starts_ci(ty, "text") || starts_ci(ty, "search") || starts_ci(ty, "email") || starts_ci(ty, "url") ||
           starts_ci(ty, "tel") || starts_ci(ty, "number") || starts_ci(ty, "password");
}
static int is_button(struct dom_node *n) {
    if (!strcmp(n->tag, "button")) { const char *ty = dom_attr(n, "type"); return !ty || starts_ci(ty, "submit"); }
    return !strcmp(n->tag, "input") && (input_type(n, "submit") || input_type(n, "image"));
}

static const char *control_value(struct dom_node *n) {
    if (n->value) return n->value;
    if (!strcmp(n->tag, "textarea")) return n->first && n->first->type == DOM_TEXT ? n->first->text : "";
    const char *v = dom_attr(n, "value");
    return v ? v : "";
}

static struct dom_node *chosen_option(struct dom_node *sel) {
    struct dom_node *first = 0, *pick = 0;
    for (struct dom_node *o = sel; o; o = dom_next(o, sel)) {
        if (o->type != DOM_ELEMENT || strcmp(o->tag, "option")) continue;
        if (!first) first = o;
        if (o->checked > 0 || (o->checked < 0 && dom_attr(o, "selected"))) pick = o;
    }
    return pick ? pick : first;
}

/* (Ed10 V9) A form, ready to go: worked out at once (as it is now), sent once no script is running. by: the button, or 0. */
static char form_to[1100 + 16384], form_post[16384];
static void prepare_form(struct dom_node *form, struct dom_node *by) {
    char *q = form_post;
    enum { QMAX = sizeof form_post };
    int n = 0;
    form_ready = 0;
    q[0] = 0;
    for (struct dom_node *c = form; c; c = dom_next(c, form)) {
        if (c->type != DOM_ELEMENT) continue;
        const char *name = dom_attr(c, "name");
        if (!name || !*name || dom_attr(c, "disabled")) continue;
        const char *value = 0;
        char opt[512];
        if (!strcmp(c->tag, "input")) {
            if (input_type(c, "checkbox") || input_type(c, "radio")) {
                int on = c->checked >= 0 ? c->checked : dom_attr(c, "checked") != 0;
                if (on) value = dom_attr(c, "value") ? dom_attr(c, "value") : "on";
            } else if (input_type(c, "submit") || input_type(c, "image")) { if (c == by) value = dom_attr(c, "value") ? dom_attr(c, "value") : ""; }
            else if (input_type(c, "button") || input_type(c, "reset") || input_type(c, "file")) value = 0;
            else value = control_value(c);
        } else if (!strcmp(c->tag, "button")) { if (c == by) value = dom_attr(c, "value") ? dom_attr(c, "value") : ""; }
        else if (!strcmp(c->tag, "textarea")) value = control_value(c);
        else if (!strcmp(c->tag, "select")) {
            struct dom_node *o = chosen_option(c);
            if (o) {
                const char *ov = dom_attr(o, "value");
                if (ov) value = ov;
                else { char *t = dom_text_content(o); snprintf(opt, sizeof opt, "%s", t ? t : ""); free(t); value = opt; }
            }
        }
        if (!value) continue;
        if (n && n < QMAX - 1) q[n++] = '&';
        put_encoded(q, &n, QMAX, name);
        if (n < QMAX - 1) q[n++] = '=';
        put_encoded(q, &n, QMAX, value);
    }
    char to[1100];
    const char *action = dom_attr(form, "action");
    if (!action || !*action) snprintf(to, sizeof to, "%s", T->url);
    else if (!web_resolve(page_base(), action, to, sizeof to)) { say("This form can't be sent (it needs JavaScript).", 1); return; }
    if (!T->internal && is_web(T->url) && !is_web(to)) { say("A web page can't send a form to this computer.", 1); return; }
    const char *method = dom_attr(form, "method");
    if (method && starts_ci(method, "post")) { snprintf(form_to, sizeof form_to, "%s", to); form_ready = 2; return; }
    char *qm = strchr(to, '?');
    if (qm) *qm = 0;
    snprintf(form_to, sizeof form_to, "%s?%s", to, q);
    form_to[1099] = 0;
    form_ready = 1;
}
/* 1 = sent it. */
static int send_form(void) {
    int r = form_ready;
    form_ready = 0;
    if (!r) return 0;
    if (focus != F_FIND) focus = F_PAGE;
    open_page(form_to, r == 2 ? form_post : 0, 1);
    return 1;
}
/* Send the form, as its button (by) or the page asked: its scripts hear "submit" first. */
static void submit(struct dom_node *form, struct dom_node *by) {
    if (T->js) { js_submit(T->js, form, by); after_scripts(); return; }
    prepare_form(form, by);
    send_form();
}

/* ---------- (Ed10 V9) The page's focus ---------- */
static int is_inside(struct dom_node *n, struct dom_node *of) { for (; n; n = n->parent) if (n == of) return 1; return 0; }
/* n has the focus now (0: nothing has). Called by js.c when a script or page_focus moves it. */
static void focus_here(struct dom_node *n) {
    int box = n && is_typing_box(n);
    field = box ? n : 0;
    if (box && !n->value) n->value = strdup_(control_value(n));
    if (n) tab_from = 0; else if (chosen) tab_from = chosen;
    chosen = box ? 0 : n;                                     /* (so Enter never presses a button that lost the focus) */
    if (focus != F_FIND) focus = box ? F_FIELD : F_PAGE;      /* (a page can't take the keys from Find; the address bar's never come here) */
}
/* You moved the focus: its scripts hear blur and focus. */
static void page_focus(struct dom_node *n) { if (T->js) js_focus(T->js, n); else focus_here(n); }

/* Clicking (or Enter on) a form control. */
static void use_control(struct dom_node *n) {
    if (is_typing_box(n)) return;                             /* (page_focus did it) */
    if (!strcmp(n->tag, "input") && input_type(n, "checkbox")) {
        n->checked = !(n->checked >= 0 ? n->checked : dom_attr(n, "checked") != 0);
        mark_edited();
        css_touch_attr(n, "checked", 0, "");
        T->restyle_due = 1;                                   /* (Ed10 V6: for :checked styles) */
        return;
    }
    if (!strcmp(n->tag, "input") && input_type(n, "radio")) {
        const char *name = dom_attr(n, "name");
        struct dom_node *form = dom_ancestor(n, "form");
        struct dom_node *root = form ? form : T->dom;
        for (struct dom_node *o = root; o; o = dom_next(o, root))
            if (o->type == DOM_ELEMENT && !strcmp(o->tag, "input") && input_type(o, "radio") && name && dom_attr(o, "name") && !strcmp(dom_attr(o, "name"), name)) o->checked = 0;
        n->checked = 1;
        mark_edited();
        css_touch_all();                                      /* (the others of its group aren't any more) */
        T->restyle_due = 1;
        return;
    }
    if (!strcmp(n->tag, "select")) {                          /* the next choice */
        struct dom_node *cur_o = chosen_option(n), *next = 0, *first = 0;
        int after = 0;
        for (struct dom_node *o = n; o; o = dom_next(o, n)) {
            if (o->type != DOM_ELEMENT || strcmp(o->tag, "option")) continue;
            if (!first) first = o;
            if (after && !next) next = o;
            if (o == cur_o) after = 1;
            o->checked = 0;
        }
        if (!next) next = first;
        if (next) next->checked = 1;
        css_touch_attr(n, "value", 0, "");
        mark_edited();
        char *t = next ? dom_text_content(next) : 0;
        char m[200];
        snprintf(m, sizeof m, "Chose: %s   (click again for the next one)", t ? t : "");
        free(t);
        say(m, 0);
        if (T->js) { js_dispatch(T->js, n, "input"); js_dispatch(T->js, n, "change"); after_scripts(); }
        return;
    }
    if (is_button(n)) {                                       /* (with scripts, js_click has sent it) */
        struct dom_node *form = dom_ancestor(n, "form");
        if (form) submit(form, n);
        return;
    }
    if (!T->js) say("That button needs JavaScript, which is off in Settings.", 1);
}
/* (Ed10 V9) A click on it, by the mouse or a key; at: what in it was clicked. */
static void click_control(struct dom_node *n, struct dom_node *at) {
    if (dom_attr(n, "disabled")) return;
    if (T->js) {
        if (js_click(T->js, n, at)) { if (input_type(n, "checkbox") || input_type(n, "radio")) mark_edited(); after_scripts(); return; }
        if (after_scripts()) return;
    }
    use_control(n);
}
/* Enter in a one-line box: as a click on the form's first submit button, or without one just send it. */
static void enter_sends(struct dom_node *f) {
    struct dom_node *form = dom_ancestor(f, "form");
    if (!form) { if (!T->js) say("That box isn't part of a form, and needs JavaScript to do anything.", 1); return; }
    for (struct dom_node *c = form; c; c = dom_next(c, form))
        if (c->type == DOM_ELEMENT && is_button(c)) { click_control(c, c); return; }
    submit(form, 0);
}

/* (Ed10 V9) Is it there to be clicked at (x, py), not cut off by a box around it? */
static int shows_at(const struct layout_item *it, int x, long py) {
    if (it->gone || it->unseen || it->kind == LI_CLIP || (it->node && it->node->style && it->node->style->no_click)) return 0;
    if (!it->clip) return 1;
    const struct layout_cut *k = &T->lay.clips[it->clip - 1];
    return x >= k->x0 && x < k->x1 && py >= k->y0 && py < k->y1;
}
/* The element at a point on screen (the deepest), for scripts' events. */
static struct dom_node *node_at(int x, int y) {
    if (y < page_y || y >= pic.height - STATUS_H || x >= view_w()) return 0;
    long py = y - page_y + T->scroll;
    for (int i = T->lay.n - 1; i >= 0; i--) {
        struct layout_item *it = &T->lay.items[i];
        long iy = (it->flags & LF_FIXED) ? py - T->scroll : py;    /* (Ed9 V3.3) fixed: where it's drawn */
        if (x >= it->x && x < it->x + it->w && iy >= it->y && iy < it->y + it->h && shows_at(it, x, iy)) { struct dom_node *n = it->node; while (n && n->generated) n = n->parent; return n; }   /* (Ed10 V9: a ::before is its element's) */
    }
    return T->dom ? dom_find(T->dom, "body") : 0;
}

/* What's at a point on screen: the link or control (0 = nothing to use). */
/* (Ed10 V6) The control a <label> is for: its for="id", else the first one inside it. */
static struct dom_node *label_control(struct dom_node *lb) {
    const char *id = dom_attr(lb, "for");
    if (id && *id) { struct dom_node *c = dom_by_id(T->dom, id); return c && is_control(c) ? c : 0; }
    for (struct dom_node *c = lb; c; c = dom_next(c, lb))
        if (c != lb && c->type == DOM_ELEMENT && is_control(c)) return c;
    return 0;
}
static struct dom_node *thing_at(int x, int y) {
    if (y < page_y || y >= pic.height - STATUS_H || x >= view_w()) return 0;
    long py = y - page_y + T->scroll;
    for (int i = T->lay.n - 1; i >= 0; i--) {
        struct layout_item *it = &T->lay.items[i];
        if (it->kind == LI_MARKER || (it->kind == LI_RECT && it->color != 0xFF000000u)) continue;   /* (that colour: a link over a card) */
        long iy = (it->flags & LF_FIXED) ? py - T->scroll : py;    /* (Ed9 V3.3) */
        if (x < it->x || x >= it->x + it->w || iy < it->y || iy >= it->y + it->h || !shows_at(it, x, iy)) continue;
        if (it->kind == LI_CONTROL) return it->node;
        struct dom_node *bt = dom_ancestor(it->node, "button");   /* (Ed10 V6) a <button>: anything in it */
        if (bt) return bt;
        struct dom_node *a = dom_ancestor(it->node, "a");
        if (a && dom_attr(a, "href")) return a;
        /* (Ed10 V6) Anything in a <label> (a captcha's picture) stands for its control,
           even a hidden one: clicking it ticks the box. */
        struct dom_node *lb = dom_ancestor(it->node, "label");
        if (lb) return label_control(lb);
        return 0;
    }
    return 0;
}

static void scroll_to_item(int i) {
    struct layout_item *it = &T->lay.items[i];
    if (it->y < T->scroll || it->y + it->h > T->scroll + view_h()) T->scroll = it->y - view_h() / 3;
    keep_in_range();
}

/* Tab: the next link or control after the chosen one (or from the top of the window). */
static void next_link(void) {
    int start = 0;
    struct dom_node *from = chosen ? chosen : tab_from;
    tab_from = 0;
    if (from) {
        for (int i = 0; i < T->lay.n; i++) {
            struct layout_item *it = &T->lay.items[i];
            struct dom_node *t = it->kind == LI_CONTROL ? it->node : dom_ancestor(it->node, "button") ? dom_ancestor(it->node, "button") : dom_ancestor(it->node, "a");
            if (t == from) start = i + 1;
        }
    } else {
        for (int i = 0; i < T->lay.n; i++) if (T->lay.items[i].y >= T->scroll) { start = i; break; }
    }
    for (int i = start; i < T->lay.n; i++) {
        struct layout_item *it = &T->lay.items[i];
        struct dom_node *t = 0;
        if (it->gone || it->unseen) continue;
        if (it->kind == LI_CONTROL) t = it->node;
        else if (it->kind == LI_TEXT || it->kind == LI_IMAGE) {
            t = dom_ancestor(it->node, "button");                  /* (Ed10 V6) */
            if (!t) { t = dom_ancestor(it->node, "a"); if (t && !dom_attr(t, "href")) t = 0; }
        }
        if (!t || t == from || (is_control(t) && dom_attr(t, "disabled"))) continue;
        chosen = t;
        scroll_to_item(i);
        if (t->type == DOM_ELEMENT && !strcmp(t->tag, "a")) {
            char to[1100];
            const char *href = dom_attr(t, "href");
            if (starts_ci(href, "about:") || !web_resolve(page_base(), href, to, sizeof to)) snprintf(to, sizeof to, "%s", href);
            snprintf(T->status, sizeof T->status, "Enter: %s", to);
        } else snprintf(T->status, sizeof T->status, "Enter: use this %s", is_typing_box(t) ? "box" : "control");
        T->bad = 0;
        return;
    }
    chosen = 0;
    T->scroll = 0;
    say("No more links on this page (Tab starts again from the top).", 0);
}

/* ---------- Find ---------- */
static char lower(unsigned char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : (char)c; }

static void find_all(void) {
    nfinds = 0;
    int fl = (int)strlen(find_text);
    if (!fl) return;
    for (int i = 0; i < T->lay.n; i++) {
        struct layout_item *it = &T->lay.items[i];
        if (it->kind != LI_TEXT || it->gone) continue;
        for (int k = 0; k + fl <= it->len; k++) {
            int m = 1;
            for (int j = 0; j < fl && m; j++) if (lower(it->text[k + j]) != lower((unsigned char)find_text[j])) m = 0;
            if (!m) continue;
            if (nfinds == finds_room) {
                int room = finds_room ? finds_room * 2 : 64;
                struct paint_mark *f = realloc(finds, (size_t)room * sizeof *f);
                if (!f) return;
                finds = f; finds_room = room;
            }
            finds[nfinds++] = (struct paint_mark){ i, k, fl, set.dark ? 0x5A4200 : 0xFFE680 };
            k += fl - 1;
        }
    }
}

static void find_next(int onward) {
    find_all();
    if (!nfinds) { find_at = -1; return; }
    if (find_at < 0 || find_at >= nfinds) {                    /* from the top of the window */
        find_at = 0;
        for (int i = 0; i < nfinds; i++) if (T->lay.items[finds[i].item].y >= T->scroll) { find_at = i; break; }
    } else if (onward) find_at = (find_at + 1) % nfinds;
    finds[find_at].colour = set.dark ? 0xC08000 : 0xFF9632;
    scroll_to_item(finds[find_at].item);
}

/* ---------- Saving a page ---------- */
static void save_page(void) {
    if (!is_web(T->url)) { say("Only web pages can be saved.", 1); return; }
    char name[60];
    int n = 0;
    const char *src = T->title[0] ? T->title : T->url;
    for (const char *c = src; *c && n < 40; c++) {
        char ch = *c;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_') name[n++] = ch;
        else if (n && name[n - 1] != '-') name[n++] = '-';
    }
    while (n && name[n - 1] == '-') n--;
    if (!n) { strcpy(name, "page"); n = 4; }
    name[n] = 0;
    make_folder(DOWNLOADS);
    char path[200];
    snprintf(path, sizeof path, DOWNLOADS "/%s.html", name);
    for (int k = 2; file_size(path) >= 0 && k < 100; k++) snprintf(path, sizeof path, DOWNLOADS "/%s-%d.html", name, k);
    T->loading = 1;
    draw_all();
    web_poll = poll_events;
    int r = web_get(T->url, &pg, loading_note);
    pg_seq++;
    web_poll = 0;
    T->loading = 0;
    char m[300];
    if (r) snprintf(m, sizeof m, "Couldn't save it: %s", pg.error);
    else {
        long w = file_write(path, pg.body, pg.body_len);
        if (w < 0) snprintf(m, sizeof m, "Couldn't save it: %s", error_text(w));
        else snprintf(m, sizeof m, "Saved in %s (menu, then Downloads, to see it).", path);
    }
    snprintf(T->status, sizeof T->status, "%s", m);
    T->bad = r != 0;
    draw_all();
}

/* ---------- The menu ---------- */
static void menu_action(int i) {
    menu_open = 0;
    switch (i) {
    case 0: new_tab("about:start", 1); focus = F_ADDRESS; text_box_select_all(&address); break;
    case 1: toggle_saved(); break;
    case 2: open_page("about:saved", 0, 1); break;
    case 3: open_page("about:history", 0, 1); break;
    case 4: open_page("about:tabs", 0, 1); break;
    case 5: open_page("about:downloads", 0, 1); break;
    case 6: save_page(); break;
    case 7: if (T->chan) send_msg(T->chan, M_FIND, 0, 0, 0, 0, 0); break;   /* (Ed10 V8) the tab finds */
    case 8: open_page(set.home, 0, 1); break;
    case 9:
        if (!is_web(T->url)) { say("Only a web page can be the home page.", 1); break; }
        snprintf(set.home, sizeof set.home, "%s", T->url);
        save_settings();
        say("This is now the home page.", 0);
        break;
    case 10: open_page("about:settings", 0, 1); break;
    case 11: open_page("about:programs", 0, 1); break;
    case 12: open_page("about:cookies", 0, 1); break;
    }
}

/* ---------- The mouse ---------- */
static void back(void)    { if (as_tab) { send_msg(0, T_BACK, 0, 0, 0, 0, 0); return; } if (T->hist_at > 0) { T->hist_at--; open_page(T->hist[T->hist_at], 0, 0); } }
static void forward(void) { if (as_tab) { send_msg(0, T_FORWARD, 0, 0, 0, 0, 0); return; } if (T->hist_at < T->hist_n - 1) { T->hist_at++; open_page(T->hist[T->hist_at], 0, 0); } }
static void leave_address(void) { if (focus == F_ADDRESS) { focus = F_PAGE; text_box_set(&address, T->url); } }

static void press(int x, int y, int ctrl) {
    if (as_tab) goto page;                                  /* (Ed10 V8) a tab has only the page */
    if (menu_open) {
        if (ui_inside(x, y, menu_left(), BAR_H, MENU_W, menu_h())) {
            int i = (y - BAR_H - 4) / ITEM_H;
            if (i >= 0 && i < MENU_N) menu_action(i);
            return;
        }
        menu_open = 0;
        if (ui_inside(x, y, menu_x(), 6, 30, 24)) return;
    }
    if (y < BAR_H) {
        if (ui_inside(x, y, btn_x(0), 6, 30, 24)) back();
        else if (ui_inside(x, y, btn_x(1), 6, 30, 24)) forward();
        else if (ui_inside(x, y, btn_x(2), 6, 30, 24)) {
            if (T->loading && T->chan) { struct event esc = { EVENT_KEY, 0, 0, KEY_ESCAPE }; send_msg(T->chan, M_EVENT, T->nkeys, 0, T->key_turn, &esc, (long)sizeof esc); }   /* (Ed10 V8) stop */
            else open_page(T->url[0] ? T->url : "about:start", 0, 0);
        }
        else if (ui_inside(x, y, go_x(), 6, 40, 24)) { char t[1100]; snprintf(t, sizeof t, "%s", address.text); go_typed(t); }
        else if (ui_inside(x, y, menu_x(), 6, 30, 24)) { leave_address(); menu_open = 1; }
        else if (ui_inside(x, y, clear_x(), 7, 22, 22)) { focus = F_ADDRESS; text_box_set(&address, ""); }
        else if (ui_inside(x, y, addr_x(), 7, addr_w(), 22)) {
            if (focus != F_ADDRESS) { focus = F_ADDRESS; text_box_select_all(&address); addr_drag = 2; }
            else { text_box_click(&address, x - addr_x()); addr_drag = 1; }
            addr_press_x = x;
        }
        return;
    }
    if (y < TOP_Y) {
        int x0, tw, fit, arrows;
        strip(&x0, &tw, &fit, &arrows);
        if (ui_inside(x, y, plus_x(), TABS_Y, 26, TABS_H)) { new_tab("about:start", 1); focus = F_ADDRESS; text_box_select_all(&address); return; }
        if (arrows && x < x0) { switch_to(cur - 1); return; }
        if (arrows && x >= plus_x() - 4 - 16) { switch_to(cur + 1); return; }
        int k = (x - x0) / tw, i = first_tab + k;
        if (x < x0 || k >= fit || i >= ntabs) return;
        if (x >= x0 + k * tw + tw - 4 - 18) close_tab(i); else switch_to(i);
        return;
    }
    leave_address();
page:
    if (x >= view_w() && y < pic.height - STATUS_H) {         /* the scroll bar: jump there */
        long total = T->lay.height + 16;
        T->scroll = (long)(y - page_y) * total / view_h() - view_h() / 2;
        keep_in_range();
        return;
    }
    struct dom_node *t = thing_at(x, y);
    struct dom_node *target = node_at(x, y), *to = t;
    pointing = 0;
    if (!to) for (to = target; to && !(to->type == DOM_ELEMENT && dom_attr(to, "tabindex")); to = to->parent) {}
    if (focus == F_FIND && to && is_control(to) && is_typing_box(to) && !dom_attr(to, "disabled")) focus = F_PAGE;   /* (you may take the keys from Find; a page can't) */
    page_focus(to);                                         /* (Ed10 V9) */
    if (T->js && !(t && is_control(t) && is_inside(target, t))) {     /* (a control's own click: click_control) */
        if (target && js_dispatch(T->js, target, "click")) { after_scripts(); return; }   /* a script handled it */
        if (after_scripts()) return;
    }
    /* (Ed10 V3) A <details>' <summary>: opens or closes it. */
    {
        struct dom_node *hit = target && is_inside(target, T->dom) ? target : 0;
        struct dom_node *sum = hit ? dom_ancestor(hit, "summary") : 0;
        if (sum && sum->parent && sum->parent->type == DOM_ELEMENT && !strcmp(sum->parent->tag, "details") && !(t && dom_attr(t, "href"))) {
            css_touch_attr(sum->parent, "open", dom_attr(sum->parent, "open") ? "" : 0, dom_attr(sum->parent, "open") ? 0 : "");
            if (dom_attr(sum->parent, "open")) dom_remove_attr(sum->parent, "open"); else dom_set_attr(sum->parent, "open", "");
            T->restyle_due = 1;
            return;
        }
    }
    if (!t) return;
    if (is_control(t)) { chosen = 0; click_control(t, is_inside(target, t) ? target : t); return; }
    const char *href = dom_attr(t, "href");
    if (href) follow_href(href, ctrl);
}

/* ---------- Keys ---------- */
/* (Ed10 V9) A key as the web names it. Crimson OS sends characters, not keys: the
   code is where a US keyboard has it. 1 = it types something (a keypress too). */
static int keys_mods;                                       /* Shift, Ctrl, Alt with the key being handled (from the Browser) */
static int web_key(int k, char key[16], char code[16], int *kc, int *mods) {
    static const struct { int k; const char *key, *code; int kc; } named[] = {
        { '\n', "Enter", "Enter", 13 }, { '\r', "Enter", "Enter", 13 }, { '\t', "Tab", "Tab", 9 }, { '\b', "Backspace", "Backspace", 8 },
        { KEY_ESCAPE, "Escape", "Escape", 27 }, { ' ', " ", "Space", 32 }, { KEY_UP, "ArrowUp", "ArrowUp", 38 }, { KEY_DOWN, "ArrowDown", "ArrowDown", 40 },
        { KEY_LEFT, "ArrowLeft", "ArrowLeft", 37 }, { KEY_RIGHT, "ArrowRight", "ArrowRight", 39 }, { KEY_HOME, "Home", "Home", 36 }, { KEY_END, "End", "End", 35 },
        { KEY_PAGE_UP, "PageUp", "PageUp", 33 }, { KEY_PAGE_DOWN, "PageDown", "PageDown", 34 }, { KEY_DELETE, "Delete", "Delete", 46 } };
    static const char marks[] = "`~-_=+[{]}\\|;:'\",<.>/?", digits[] = ")!@#$%^&*(";
    static const struct { const char *code; int kc; } mark[] = { { "Backquote", 192 }, { "Minus", 189 }, { "Equal", 187 }, { "BracketLeft", 219 }, { "BracketRight", 221 },
        { "Backslash", 220 }, { "Semicolon", 186 }, { "Quote", 222 }, { "Comma", 188 }, { "Period", 190 }, { "Slash", 191 } };
    for (unsigned i = 0; i < sizeof named / sizeof *named; i++) if (named[i].k == k) {
        snprintf(key, 16, "%s", named[i].key); snprintf(code, 16, "%s", named[i].code); *kc = named[i].kc;
        return k == '\n' || k == '\r' || k == ' ';
    }
    int c = k;
    if (k > 0 && k < 27) { c = 'a' + k - 1; *mods |= MOD_CTRL_KEY; }         /* Ctrl+letter */
    if (c <= ' ' || c > '~') { key[0] = code[0] = 0; *kc = 0; return 0; }
    key[0] = (char)c; key[1] = 0;
    const char *d;
    int shift = 0;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) { shift = c <= 'Z'; *kc = c & ~32; snprintf(code, 16, "Key%c", *kc); }
    else if (c >= '0' && c <= '9') { *kc = c; snprintf(code, 16, "Digit%c", c); }
    else if ((d = strchr(digits, c))) { shift = 1; *kc = '0' + (int)(d - digits); snprintf(code, 16, "Digit%c", *kc); }
    else { int i = (int)(strchr(marks, c) - marks); shift = i & 1; *kc = mark[i / 2].kc; snprintf(code, 16, "%s", mark[i / 2].code); }
    if (k >= ' ') *mods = shift ? *mods | MOD_SHIFT_KEY : *mods & ~MOD_SHIFT_KEY;   /* (the character says it best) */
    return k >= ' ';
}
/* Tells the page's scripts about it. 1 = they prevented it. */
static int tell_key(const char *type, int k) {
    char key[16], code[16];
    int kc = 0, mods = keys_mods, types = web_key(k, key, code, &kc, &mods);
    if (!strcmp(type, "keypress") && !types) return 0;
    return js_key(T->js, type, key, code, kc, k == '\n' || k == '\r' ? 13 : k, mods);
}

/* Changes the box's text as asked: its scripts may stop it (beforeinput), and hear about it (input). add: 0 = Backspace. */
static void edit_field(const char *how, const char *add) {
    if (!field || dom_attr(field, "readonly") || dom_attr(field, "disabled")) return;
    const char *data = add && *add != '\n' ? add : 0;
    if (T->js && js_input(T->js, "beforeinput", how, data)) return;
    struct dom_node *f = field;                               /* (as the scripts left it) */
    if (!f) return;
    if (!f->value) f->value = strdup_(control_value(f));
    if (!f->value) return;
    long n = (long)strlen(f->value);
    if (!add) {
        if (!n) return;
        do n--; while (n && (f->value[n] & 0xC0) == 0x80);     /* (a whole UTF-8 character) */
        f->value[n] = 0;
    } else {
        int area = !strcmp(f->tag, "textarea");
        char *m = n < 4000 ? realloc(f->value, (size_t)n + strlen(add) + 1) : 0;
        if (!m) return;
        f->value = m;
        for (; *add; add++) if ((*add >= ' ' && *add <= '~') || (area && *add == '\n')) m[n++] = *add;
        m[n] = 0;
    }
    css_touch_attr(f, "value", 0, "");                        /* (:placeholder-shown) */
    mark_edited();
    if (T->js) js_input(T->js, "input", how, data);
}
static void type_in_field(int k) {
    struct dom_node *f = field;
    if (k == '\n' || k == '\r') {
        if (!strcmp(f->tag, "textarea")) { edit_field("insertLineBreak", "\n"); return; }
        if (T->js) js_change(T->js);
        enter_sends(f);
        return;
    }
    if (k == KEY_ESCAPE) { page_focus(0); return; }
    if (k == '\t') { chosen = f; next_link(); page_focus(chosen); return; }
    if (k == '\b') { edit_field("deleteContentBackward", 0); return; }
    if (k == KEY_CTRL('v')) {
        char clip[1024];
        long c = as_tab ? rpc(T_CLIP_GET, 0, "", clip, sizeof clip, 0) : clipboard_get(clip, sizeof clip - 1);
        if (c < 0) c = 0;
        if (c > (long)sizeof clip - 1) c = sizeof clip - 1;
        clip[c] = 0;
        if (c) edit_field("insertFromPaste", clip);
        return;
    }
    if (k >= ' ' && k <= '~') { char one[2] = { (char)k, 0 }; edit_field("insertText", one); }
}

static void type_in_find(int k) {
    int n = (int)strlen(find_text);
    if (k == KEY_ESCAPE) { focus = field ? F_FIELD : F_PAGE; return; }
    if (k == '\n' || k == '\r') { find_next(1); return; }
    if (k == '\b') { if (n) find_text[n - 1] = 0; find_at = -1; find_next(0); return; }
    if (k >= ' ' && k <= '~' && n < (int)sizeof find_text - 1) { find_text[n] = (char)k; find_text[n + 1] = 0; find_at = -1; find_next(0); }
}

/* (Ed10 V8) Typing with nothing chosen goes to the address bar, which is the Browser's. (Ed10 V9) Until it has
   the keys, those already on their way here go back to it too: none of them to the page's scripts. */
static int key_turn, key_number, turn_wanted;              /* from the Browser with each key: whose turn, and its number */
static void to_address(void) { turn_wanted = key_turn + 1; send_msg(0, T_ADDRKEY, key_number, 0, key_turn, 0, 0); }
static void key_does(int k);
static void key(int k) {
    if (focus == F_FIELD && field && !is_inside(field, T->dom)) page_focus(0);     /* (a script took it out of the page) */
    int letter = k > ' ' && k <= '~';
    if (as_tab && key_turn < turn_wanted) return;             /* (typed before the Browser took over: it has them) */
    struct js_page *p = T->js;
    if (!p || focus == F_FIND || focus == F_ADDRESS || (focus == F_PAGE && letter)) { key_does(k); return; }   /* (not the page's) */
    if (!tell_key("keydown", k) && !tell_key("keypress", k)) key_does(k);
    if (T->js != p) return;                                   /* (it went elsewhere) */
    tell_key("keyup", k);                                     /* (Crimson OS doesn't say when a key is let go) */
    after_scripts();
}
static void key_does(int k) {
    switch (k) {
    case KEY_CTRL('l'): leave_address(); focus = F_ADDRESS; text_box_select_all(&address); return;
    case KEY_CTRL('r'): leave_address(); open_page(T->url, 0, 0); return;
    case KEY_CTRL('t'): new_tab("about:start", 1); focus = F_ADDRESS; text_box_select_all(&address); return;
    case KEY_CTRL('w'): close_tab(cur); return;
    case KEY_CTRL('d'): leave_address(); toggle_saved(); return;
    case KEY_CTRL('f'): leave_address(); focus = F_FIND; find_text[0] = 0; find_at = -1; nfinds = 0; return;
    case KEY_CTRL('s'): leave_address(); save_page(); return;
    }
    if (focus == F_ADDRESS) {
        int r = text_box_key(&address, k);
        if (r == 1) { char t[1100]; snprintf(t, sizeof t, "%s", address.text); go_typed(t); }
        else if (r == -1) leave_address();
        return;
    }
    if (focus == F_FIELD && field) { type_in_field(k); return; }
    if (focus == F_FIND) { type_in_find(k); return; }
    long step = 40 * zoom(), page = view_h() - 40;
    switch (k) {
    case KEY_UP:        T->scroll -= step; break;
    case KEY_DOWN:      T->scroll += step; break;
    case KEY_PAGE_UP:   T->scroll -= page; break;
    case KEY_PAGE_DOWN: case ' ': T->scroll += page; break;
    case KEY_HOME:      T->scroll = 0; break;
    case KEY_END:       T->scroll = max_scroll(); break;
    case '\t':          next_link(); page_focus(chosen); break;
    case '\n': case '\r':
        if (chosen && !is_inside(chosen, T->dom)) chosen = 0;    /* (a script took it out of the page) */
        if (chosen && is_control(chosen)) click_control(chosen, chosen);
        else if (chosen && dom_attr(chosen, "href")) {
            struct dom_node *a = chosen;                       /* (its script may move the focus, or take the href away) */
            if (T->js && js_dispatch(T->js, a, "click")) return;
            const char *href = dom_attr(a, "href");
            if (href) follow_href(href, 0);
        }
        return;
    case '\b': case KEY_LEFT: back(); return;
    case KEY_RIGHT:     forward(); return;
    case KEY_ESCAPE:    if (menu_open) menu_open = 0; else chosen = tab_from = 0; break;
    default:
        if (k > ' ' && k <= '~' && as_tab) { to_address(); return; }
        if (k > ' ' && k <= '~') { focus = F_ADDRESS; text_box_set(&address, ""); text_box_key(&address, k); }
        break;
    }
    keep_in_range();
}

/* ---------- What scripts can ask of the Browser ---------- */
/* ---------- (Ed10 V9) What a page's scripts ask of other sites ----------
   As every browser does it (the Fetch standard's "CORS"): the other site is told which site asks (Origin).
   A request a plain form couldn't make (a header of the script's own, another method, or for us any POST)
   isn't sent until that site has said yes to it (an OPTIONS request first). And the script is given the
   answer only if that site says this one may read it. No cookies, unless the script asks for them to be
   sent and the site agrees. */
struct own { char *out; int n, max; char need[600]; };   /* the lines to send; the names the other site must allow, in alphabetical order ("," between) */
/* May the value go to a site that hasn't been asked? (what a plain form or link could say) */
static int plain_value(const char *name, const char *v, int l) {
    if (l > 128) return 0;
    int lang = !strcmp(name, "accept-language") || !strcmp(name, "content-language");
    for (int i = 0; i < l; i++) {
        unsigned char q = (unsigned char)v[i];
        if (lang && !((q >= 'a' && q <= 'z') || (q >= 'A' && q <= 'Z') || (q >= '0' && q <= '9') || strchr(" *,-.;=", q))) return 0;
        if (strchr("\"():<>?@[\\]{}\x7f", q)) return 0;
    }
    if (lang || !strcmp(name, "accept")) return 1;
    if (strcmp(name, "content-type")) return 0;
    static const char *const types[] = { "application/x-www-form-urlencoded", "text/plain", "multipart/form-data", 0 };
    for (int i = 0; types[i]; i++) { int t = (int)strlen(types[i]); if (l >= t && starts_ci(v, types[i]) && (l == t || v[t] == ';' || v[t] == ' ')) return 1; }
    return 0;
}
/* `name` into the list, where it belongs (once). 0 = no room. */
static int need_name(char *list, int max, const char *name) {
    int l = (int)strlen(name), n = (int)strlen(list);
    char *a = list;
    while (*a) {
        char *e = strchr(a, ',');
        int al = e ? (int)(e - a) : (int)strlen(a), c = strncmp(a, name, (size_t)(al < l ? al : l));
        if (!c) c = al - l;
        if (!c) return 1;
        if (c > 0) break;
        a += al + (e ? 1 : 0);
        if (!e) break;
    }
    if (n + l + 2 > max) return 0;
    if (!*a) { snprintf(a, (size_t)(max - (a - list)), "%s%s", a > list ? "," : "", name); return 1; }
    memmove(a + l + 1, a, strlen(a) + 1);
    memcpy(a, name, (size_t)l); a[l] = ',';
    return 1;
}
static void own_headers(const char *h, int own, int post, int blind, int noauth, struct own *w) {
    static const char *never[] = { "accept-charset", "accept-encoding", "access-control-request-headers", "access-control-request-method", "connection", "content-length",
        "cookie", "cookie2", "date", "dnt", "expect", "host", "keep-alive", "origin", "referer", "set-cookie", "te", "trailer", "transfer-encoding", "upgrade", "user-agent", "via", 0 };
    w->n = 0;
    w->out[0] = w->need[0] = 0;
    for (const char *e; h && *h; h = *e ? e + 1 : e) {
        e = strchr(h, '\n');
        if (!e) e = h + strlen(h);
        const char *c = memchr(h, ':', (size_t)(e - h));
        char name[80];
        int l = c ? (int)(c - h) : 0, bad = l < 1 || l >= (int)sizeof name;
        for (int i = 0; i < l && !bad; i++) {
            char q = h[i];
            if (q >= 'A' && q <= 'Z') q += 32;
            if (!((q >= 'a' && q <= 'z') || (q >= '0' && q <= '9') || q == '-' || q == '_')) bad = 1;
            name[i] = q;
        }
        if (bad) continue;
        name[l] = 0;
        for (int i = 0; never[i]; i++) if (!strcmp(name, never[i])) bad = 1;
        if (!strncmp(name, "proxy-", 6) || !strncmp(name, "sec-", 4)) bad = 1;
        const char *v = c + 1;
        while (v < e && *v == ' ') v++;
        for (const char *q = v; q < e; q++) if ((unsigned char)*q < ' ' && *q != '\t') bad = 1;
        int type = !strcmp(name, "content-type"), plain = plain_value(name, v, (int)(e - v));
        if (bad || (type && !post) || (blind && !plain) || (noauth && !strcmp(name, "authorization"))) continue;
        if (w->n + l + (e - v) + 8 >= w->max) continue;
        if (!own && !plain && !need_name(w->need, sizeof w->need, name)) continue;
        const char *as = type ? "Content-Type" : !strcmp(name, "accept") ? "Accept" : !strcmp(name, "accept-language") ? "Accept-Language" : name;
        w->n += snprintf(w->out + w->n, (size_t)(w->max - w->n), "%s: %.*s\r\n", as, (int)(e - v), v);
    }
}
/* Is the word in the list ("a, b, c")? all: a "*" means every word. */
static int listed(const char *list, const char *word, int l, int all) {
    while (*list) {
        while (*list == ' ' || *list == ',' || *list == '\t') list++;
        const char *a = list;
        while (*list && *list != ',' && *list != ' ' && *list != '\t') list++;
        if (all && list - a == 1 && *a == '*') return 1;
        if (list - a != l) continue;
        int same = 1;
        for (int i = 0; i < l && same; i++) { char x = a[i], y = word[i]; if (x >= 'A' && x <= 'Z') x += 32; if (y >= 'A' && y <= 'Z') y += 32; same = x == y; }
        if (same && l) return 1;
    }
    return 0;
}
/* Does the answer let `page`'s scripts read it? */
static int may_read(const struct web_page *pg, const char *me, int cookies) {   /* me: "https://www.cnn.com" */
    char v[600];
    if (!web_header(pg, "Access-Control-Allow-Origin", v, sizeof v)) return 0;
    if (!strcmp(v, "*")) return !cookies;
    if (strcmp(v, me)) return 0;
    return !cookies || (web_header(pg, "Access-Control-Allow-Credentials", v, sizeof v) && !strcmp(v, "true"));
}
/* What other sites said yes to, for as long as they said (each address on its own, as the standard has it). */
static struct yes { char url[400], me[300], method[10], need[600]; int cookies; long until; } yeses[64];
static int yes_at;
/* Asks the other site whether this request may be sent. 1 = yes; 0 = no (why: in words). */
static int site_allows(const char *url, const char *method, const char *need, int cookies, const char *me, char *why, int max) {
    static struct web_page pre;
    for (int i = 0; i < 64; i++) {
        struct yes *y = &yeses[i];
        if (y->until > uptime_ms() && y->cookies == cookies && !strcmp(y->url, url) && !strcmp(y->me, me) && !strcmp(y->method, method) && !strcmp(y->need, need)) return 1;
    }
    char ask[800], v[4096];
    snprintf(ask, sizeof ask, "Access-Control-Request-Method: %s\r\n%s%s%s", method, need[0] ? "Access-Control-Request-Headers: " : "", need, need[0] ? "\r\n" : "");
    const char *extra = web_extra, *was = web_method;
    int none = web_no_cookies;
    web_stay = 1;                                               /* (being sent elsewhere is no yes) */
    web_extra = ask; web_method = "OPTIONS"; web_no_cookies = 1;
    web_resource(url, T->url, &pre, "*/*", 64L << 10);
    web_extra = extra; web_method = was; web_no_cookies = none;
    if (!pre.status) { snprintf(why, (size_t)max, "it didn't answer when asked first"); return 0; }
    if (pre.status < 200 || pre.status > 299) { snprintf(why, (size_t)max, "asked first, it said %d", pre.status); return 0; }
    if (!may_read(&pre, me, cookies)) { snprintf(why, (size_t)max, "asked first, it doesn't let this site in"); return 0; }
    int plain = !strcmp(method, "GET") || !strcmp(method, "HEAD") || !strcmp(method, "POST");
    if (!plain && !(web_header(&pre, "Access-Control-Allow-Methods", v, sizeof v) && listed(v, method, (int)strlen(method), !cookies))) { snprintf(why, (size_t)max, "it doesn't allow %s", method); return 0; }
    if (!web_header(&pre, "Access-Control-Allow-Headers", v, sizeof v)) v[0] = 0;
    for (const char *a = need, *e; *a; a = *e ? e + 1 : e) {
        e = strchr(a, ',');
        if (!e) e = a + strlen(a);
        int l = (int)(e - a);
        if (!listed(v, a, l, !cookies && !(l == 13 && !strncmp(a, "authorization", 13)))) { snprintf(why, (size_t)max, "it doesn't allow the header %.*s", l, a); return 0; }
    }
    long keep = 5;                                              /* (seconds, if it doesn't say) */
    if (web_header(&pre, "Access-Control-Max-Age", v, sizeof v)) keep = strtol(v, 0, 10);
    if (keep > 0 && strlen(url) < sizeof yeses[0].url) {
        struct yes *y = &yeses[yes_at++ % 64];
        snprintf(y->url, sizeof y->url, "%s", url); snprintf(y->me, sizeof y->me, "%s", me); snprintf(y->method, sizeof y->method, "%s", method); snprintf(y->need, sizeof y->need, "%s", need);
        y->cookies = cookies; y->until = uptime_ms() + (keep > 7200 ? 7200 : keep) * 1000;
    }
    return 1;
}
static void asked_in_vain(const char *url, int status, const char *why) {
    if (strcmp(rep.url, T->url)) return;
    rep.asked_bad++;
    report_due = 1;
    if (rep.nasked == 8) return;
    size_t l = 0;
    while (url[l] && url[l] != '?' && url[l] != '#') l++;
    snprintf(rep.asked[rep.nasked].url, sizeof rep.asked[0].url, "%.*s%s", l > 150 ? 150 : (int)l, url, url[l] ? "?..." : l > 150 ? "..." : "");   /* (what's after the ? may be private) */
    snprintf(rep.asked[rep.nasked].why, sizeof rep.asked[0].why, "%s", why);
    rep.asked[rep.nasked++].status = status;
}
/* An answer that sends the request elsewhere is taken a step at a time: at each address it's decided anew
   what may be sent and whether that site was asked. Once another site has been involved, its rules hold to
   the end, even back home; and one that sends us on to a third isn't told who we are ("null"). */
static int js_fetch(const char *url, const char *method, const char *body, const char *headers, int how, char **text, long *len, int *status, char *type, int typemax) {
    struct web_url u, page;
    if (!web_parse_url(url, &u) || !web_parse_url(T->url, &page)) return -1;
    static const char *const methods[] = { "GET", "POST", "PUT", "DELETE", "PATCH", "HEAD", 0 };
    int m = 0;
    while (methods[m] && method && strcmp(methods[m], method)) m++;
    if (!methods[m]) return -1;                               /* (OPTIONS, TRACE and the rest: not from here) */
    static struct web_page xp;
    static char extra[5000];
    char why[120] = "", me[300], at[1100];
    web_origin_text(&page, me, sizeof me);
    snprintf(at, sizeof at, "%s", url);
    if (!body) body = "";
    int r = -1, ok = 1, ask = 0, noauth = 0, with = (how & JS_FETCH_COOKIES) != 0, blind = headers && (how & JS_FETCH_BLIND);
    web_referrer = T->refer;
    web_poll = js_stop;
    fetching++;
    int doing = work(W_NET);
    if (!headers) {                                           /* a <script src> or a module: as pictures are fetched */
        web_from = T->url; web_extra = "";
        r = web_resource(url, T->url, &xp, "*/*", 4L << 20);
    } else for (int hop = 0; ; hop++) {
        xp.status = 0;
        if (!web_same_origin(&u, &page)) ask = 1;
        int post = m >= 1 && m <= 4;                          /* (it may have a body) */
        if (ask && ((how & JS_FETCH_HOME) || (blind && m && m != 5))) { ok = 0; snprintf(why, sizeof why, "it's another site"); break; }
        struct own w = { extra, 0, sizeof extra, "" };
        own_headers(headers, !ask, post, blind && ask, noauth, &w);
        web_from = T->url; web_origin = strcmp(me, "null") ? T->url : me; web_no_cookies = ask && !with; web_stay = 1;
        if (ask && !blind && (w.need[0] || post) && !site_allows(at, methods[m], w.need, with, me, why, sizeof why)) { ok = 0; xp.status = 0; break; }
        web_stay = 1; web_extra = extra; web_method = m > 1 ? methods[m] : 0;
        r = post ? web_send(at, body, &xp, 0) : web_resource(at, T->url, &xp, "*/*", 4L << 20);
        if (!xp.status) break;
        if (ask && !blind && !may_read(&xp, me, with)) { snprintf(why, sizeof why, "%d, and it doesn't let this site read the answer", xp.status); ok = 0; break; }
        char loc[1100], next[1100];
        struct web_url to;
        int st = xp.status;
        if (!(st == 301 || st == 302 || st == 303 || st == 307 || st == 308) || !web_header(&xp, "Location", loc, sizeof loc)) break;
        if (hop == 5 || !web_resolve(at, loc, next, sizeof next) || !web_parse_url(next, &to)) { ok = 0; snprintf(why, sizeof why, "it was sent on and on, or nowhere"); break; }
        if ((st == 303 && m && m != 5) || (st < 303 && m == 1)) { m = 0; body = ""; }
        if (!web_same_origin(&u, &to)) {                      /* on to another site: not with our keys, and a second time not with our name */
            noauth = 1;
            if (!web_same_origin(&u, &page)) snprintf(me, sizeof me, "null");
        }
        u = to;
        snprintf(at, sizeof at, "%s", next);
    }
    web_poll = 0;
    fetching--;
    work(doing);
    web_extra = web_from = web_method = web_origin = 0; web_no_cookies = web_stay = 0;
    if (ok && blind && ask && xp.status) { *status = 0; type[0] = 0; *len = 0; *text = 0; return 2; }
    if (!ok || xp.status < 200 || xp.status >= 400) asked_in_vain(url, ok ? xp.status : 0, why);
    if (!ok || !xp.status) return -1;
    (void)r;
    *status = xp.status;
    snprintf(type, (size_t)typemax, "%s", xp.type);
    *len = xp.body ? xp.body_len : 0;
    *text = malloc(*len + 1);
    if (!*text) return -1;
    if (*len) memcpy(*text, xp.body, (size_t)*len);
    (*text)[*len] = 0;
    return 0;
}
static void js_alert(const char *m) { if (as_tab) { rpc(T_ALERT, 0, m, 0, 0, 0); return; } tell("This page says", m); draw_all(); }
static int js_confirm(const char *m) {
    if (as_tab) { int a = 0; return rpc(T_CONFIRM, 0, m, 0, 0, &a) >= 0 && a; }
    int r = ask_choice("This page asks", m, "OK|Cancel") == 0; draw_all(); return r;
}
static int js_prompt(const char *m, char *a, int max) {
    if (as_tab) { int ok = 0; long n = rpc(T_PROMPT, 0, m, a, max, &ok); return n >= 0 && ok; }
    int r = ask_text("This page asks", m, a, max); draw_all(); return r;
}
static void js_console(int level, const char *m) {
    if (as_tab) { send_text(0, T_CONSOLE, level, 0, 0, m); return; }   /* (Ed10 V8) kept by the Browser */
    snprintf(console_lines[console_at], sizeof console_lines[0], "%s%.680s", level == 2 ? "ERROR: " : level == 1 ? "warning: " : "", m);
    console_at = (console_at + 1) % CONSOLE_N;
    if (console_n < CONSOLE_N) console_n++;
}
/* (Ed10 V5) Asked while a script runs: was Esc pressed? (Anything else
   waits, the newest mouse move or the first other thing.) */
static int js_stop(void) {
    if (as_tab) return meanwhile();
    struct event e;
    while (!stashed || stash.type == EVENT_MOUSE_MOVE) {
        if (!wait_event(&e, 0)) return 0;
        if (e.type == EVENT_KEY && e.key == KEY_ESCAPE) return 1;
        if (e.type == EVENT_MOUSE_DOWN && ui_inside(e.x, e.y, btn_x(2), 6, 30, 24)) return 1;    /* (the X button) */
        stash = e; stashed = 1;
    }
    return 0;
}
/* (Ed10 V9) A script measures what it just changed (or, layout 0, asks an element's style): worked out anew
   first. A page has 8 s for this, and gets a tenth of the time that passes back. Past that, answers may be
   old ones, but never for longer than three times what a new one costs: a script that waits for a size to
   change (CNN's menu, hiding entries until the rest fit) must see it change, or it never ends. */
#define FRESH_MS 8000
static long fresh_ms, fresh_at, fresh_gen = -1, laid_ms;
static int js_fresh(int layout) {
    if (!T->dom || !T->css) return 0;
    long a = uptime_ms();
    if (fresh_gen != T->gen) { fresh_gen = T->gen; fresh_ms = 0; fresh_at = a; }
    int whole = css_touched_all(T->dom, T->css, view_w() / zoom(), view_h() / zoom());
    long cost = (whole ? whole_ms : 0) + (layout ? laid_ms : 0), back = (a - fresh_at) / 10;
    if (fresh_ms - back + cost > FRESH_MS && a - fresh_at < cost * 3) return 0;
    fresh_ms = fresh_ms > back ? fresh_ms - back : 0;
    styles_now(T);
    long b = uptime_ms();
    if (whole) whole_ms = b - a;
    if (!layout && wholes > 5) relayout(T);                     /* (what they point to is kept until then) */
    if (layout) {
        T->restyle_due = 0;
        relayout(T);
        if (css_containers_moved(T->dom, T->css)) { css_compute_moved(T->dom, T->css, view_w() / zoom(), view_h() / zoom()); relayout(T); }
        laid_ms = uptime_ms() - b;
    }
    fresh_at = uptime_ms();
    fresh_ms += fresh_at - a;
    T->restyle_due = 1;                                         /* (new stylesheets are still to come) */
    return 1;
}
/* (Ed10 V9) Where everything drawn in each element is, for all of them at once: a script that sorts a page's
   parts by their places asks thousands of times, and each time all that's drawn was looked at. */
static void rects(struct dom_node *doc) {
    static const struct dom_drawn none = { 1 << 30, 1 << 30, -1, -1, 0, 0, 0 };
    struct dom_node *last = doc;
    for (struct dom_node *n = doc; n; n = dom_next(n, doc)) { n->drawn = none; last = n; }
    for (int i = 0; i < T->lay.n; i++) {
        struct layout_item *it = &T->lay.items[i];
        struct dom_node *n = it->node, *own = n;
        if (!n) continue;
        if (n->generated) own = n->parent; else if (n->parent && n->parent->generated) own = n->parent->parent;     /* (its ::before, and the words in that) */
        if (!own) continue;
        struct dom_drawn *d = &own->drawn;
        if (n == own && (it->flags & LF_CORNER)) { d->cx = it->x; d->cy = it->y; d->corner = 1; }
        if (it->x < d->x0) d->x0 = it->x;
        if (it->y < d->y0) d->y0 = it->y;
        if (it->x + it->w > d->x1) d->x1 = it->x + it->w;
        if (it->y + it->h > d->y1) d->y1 = it->y + it->h;
    }
    for (struct dom_node *n = last; n && n != doc; ) {           /* backwards, so what's in an element has been counted before it is */
        struct dom_node *up = n->parent, *k = n->prev;
        if (n->drawn.x1 >= 0 || n->drawn.y1 >= 0) {
            struct dom_drawn *d = &up->drawn, *c = &n->drawn;
            if (c->x0 < d->x0) d->x0 = c->x0;
            if (c->y0 < d->y0) d->y0 = c->y0;
            if (c->x1 > d->x1) d->x1 = c->x1;
            if (c->y1 > d->y1) d->y1 = c->y1;
        }
        if (!k) { n = up; continue; }
        while (k->last) k = k->last;
        n = k;
    }
    rects_ok = 1;
}
static int js_rect(struct dom_node *n, int r[8]) {
    if (!is_inside(n, T->dom)) { for (int i = 0; i < 8; i++) r[i] = 0; return 0; }   /* (taken out of the page: no size) */
    if (!rects_ok) rects(T->dom);
    int x0 = n->drawn.x0, y0 = n->drawn.y0, x1 = n->drawn.x1, y1 = n->drawn.y1, cx = n->drawn.cx, cy = n->drawn.cy, corner = n->drawn.corner;
    if (!corner && x1 == 0 && x0 == 0 && y1 == 0 && y0 == 0) x1 = -1;       /* (a new element, not laid out yet) */
    int in_w = 0, in_h = 0;                                     /* its padding and border */
    if (n->box_w && n->style) { const struct css_style *st = n->style; in_w = (st->padding[1] + st->padding[3] + st->border[1] + st->border[3]) * zoom(); in_h = (st->padding[0] + st->padding[2] + st->border[0] + st->border[2]) * zoom(); }
    r[6] = n->box_w > in_w ? n->box_w - in_w : 0; r[7] = n->box_w && n->box_h > in_h ? n->box_h - in_h : 0;
    if (x1 < 0) { r[0] = r[1] = r[4] = r[5] = 0; r[2] = n->box_w; r[3] = n->box_h; return n->box_w > 0; }   /* (nothing drawn: its size, at least) */
    r[0] = corner ? cx : x0; r[1] = corner ? cy : y0; r[4] = x1 - x0; r[5] = y1 - y0;
    r[2] = n->box_w ? n->box_w : r[4]; r[3] = n->box_w ? n->box_h : r[5];
    if (!n->box_w) { r[6] = r[4]; r[7] = r[5]; }
    return 1;
}
static void js_scroll(int y) { T->scroll = y; keep_in_range(); }
static int js_scroll_y(void) { return (int)T->scroll; }
static void js_reading(int on) { static int was, deep; if (on) { if (!deep++) was = work(W_READ); } else if (!--deep) work(was); }   /* (a module reads those it imports) */
static void js_viewport(int *w, int *h) { *w = view_w() / zoom(); *h = view_h() / zoom(); }
static void js_cookie_get(char *out, int max) {
    struct web_url u;
    char h[4096];
    out[0] = 0;
    if (!web_parse_url(T->url, &u)) return;
    h[0] = 0;
    if (web_cookie_out) web_cookie_out(&u, 1, h, sizeof h);      /* (Ed10 V8: in a tab, asked of the Browser) */
    if (!strncmp(h, "Cookie: ", 8)) { snprintf(out, (size_t)max, "%s", h + 8); char *e = strstr(out, "\r\n"); if (e) *e = 0; }
}
static void js_cookie_set(const char *v) { struct web_url u; if (web_parse_url(T->url, &u) && web_cookie_in) web_cookie_in(&u, v); }
/* (Ed10 V8) A tab's cookies: the Browser keeps them, and gives a tab only its own site's. */
static void tab_cookie_out(const struct web_url *u, int first_party, char *hdr, int max) {
    hdr[0] = 0;
    if (!first_party) return;
    char url[1400];
    web_url_text(u, url, sizeof url);
    if (rpc(T_COOKIE_GET, 0, url, hdr, max, 0) < 0) hdr[0] = 0;
}
static void tab_cookie_in(const struct web_url *u, const char *value) {
    char url[1400];
    web_url_text(u, url, sizeof url);
    send_two(0, T_COOKIE_SET, 0, 0, 0, url, value);
}

/* ---------- (Ed10 V8) The Browser: its tabs, each in a process of its own ----------
   A tab's process is a copy of the Browser (`browser --tab`) in a strict
   sandbox, kept to one site: same-site pages it loads itself; anything
   else (another site, a file, the Browser's own pages) starts a new one.
   It draws the page and the bottom line in the part of the window lent to
   it; the Browser draws the bar, the tabs and the menu, keeps your files
   (settings, history, saved sites, cookies, downloads), and gives a tab
   only its own site's cookies. */
#define LIVE_MAX 8                          /* processes at once (Crimson OS's limit on a program's children) */
static char tab_args[40] = "--tab";
static long paste_at = -100000;             /* when Ctrl+V was last passed to a tab (it may read the clipboard just after) */

static void lend_to(struct tab *t) {
    if (!t->chan) return;
    tab_lend(t->chan, 0, 0, TOP_Y, pic.width, pic.height - TOP_Y);
    send_msg(t->chan, M_SIZE, pic.width, pic.height - TOP_Y, (int)uptime_ms(), 0, 0);
    send_msg(t->chan, M_SHOW, 1, 0, 0, 0, 0);
}
static void hide(struct tab *t) {
    if (!t->chan) return;
    tab_lend(t->chan, 0, 0, 0, 0, 0);
    send_msg(t->chan, M_SHOW, 0, 0, 0, 0, 0);
}
static void send_settings(struct tab *t) {
    if (!t->chan) return;
    char b[sizeof set + sizeof(int)];
    memcpy(b, &set, sizeof set);
    memset(b + ((char *)set.home - (char *)&set), 0, sizeof set.home);   /* (a tab doesn't need your home page) */
    memcpy(b + sizeof set, &layoutlog, sizeof(int));
    send_msg(t->chan, M_SET, 0, 0, 0, b, (long)sizeof b);
}
static void stop_process(struct tab *t) {
    if (t->chan) tab_stop(t->chan);        /* (its ending is then nobody's: no tab has that number) */
    t->chan = 0; t->loading = 0; t->sleeping = 0; t->nkeys = t->key_turn = 0;
}
/* A new process for t, kept to `site`. 1 = started. */
static int start_process(struct tab *t, const char *site) {
    stop_process(t);
    for (int tries = 0; ; tries++) {
        int live = 0;
        struct tab *oldest = 0;
        for (int i = 0; i < ntabs; i++) {
            struct tab *o = tabs[i];
            if (!o->chan) continue;
            live++;
            if (o != t && o != T && (!oldest || o->seen < oldest->seen)) oldest = o;
        }
        if (live >= LIVE_MAX && oldest) { stop_process(oldest); oldest->awake = 0; oldest->keep = 0; }   /* (it sleeps) */
        int h = tab_start(tab_args);
        if (h > 0) { t->chan = h; break; }
        if (tries == 40) {                                       /* (2 s: the ones just stopped weren't gone yet) */
            snprintf(t->status, sizeof t->status, "Couldn't start a process for this tab (%d).", h);
            t->bad = 1;
            return 0;
        }
        sleep_ms(50);
    }
    snprintf(t->site, sizeof t->site, "%s", site);
    t->crashed = 0; t->sleeping = 0; t->awake = 1; t->edited = 0; t->loading = 0; t->mem_kb = t->js_kb = t->taken_kb = 0;
    t->ping_at = 0; t->stopped_by_you = 0;
    send_settings(t);
    if (t == T) lend_to(t);
    else { send_msg(t->chan, M_SIZE, pic.width, pic.height - TOP_Y, (int)uptime_ms(), 0, 0); send_msg(t->chan, M_SHOW, 0, 0, 0, 0, 0); }
    return 1;
}

/* The Browser's own page (made by about() and the rest), to the tab: in a
   process for the Browser's pages, which may ask for the Browser's actions. */
static void flush_internal(void) {
    if (!internal_due) return;
    internal_due = 0;
    const char *site = internal_site;
    internal_site = "about";
    if (!T->chan || strcmp(T->site, site)) start_process(T, site);
    if (!T->chan) { draw_all(); return; }
    long l1 = (long)strlen(T->url) + 1, l2 = (long)strlen(T->status) + 1, l3 = (ab ? ab_len : 0) + 1;
    char *d = malloc((size_t)(l1 + l2 + l3));
    if (!d) return;
    memcpy(d, T->url, (size_t)l1); memcpy(d + l1, T->status, (size_t)l2);
    if (ab) memcpy(d + l1 + l2, ab, (size_t)l3); else d[l1 + l2] = 0;
    send_msg(T->chan, M_HTML, 0, 0, 0, d, l1 + l2 + l3);
    free(d);
    T->loading = 0;
}

/* Opens `where` in the tab on screen. */
static void navigate(const char *where, const char *post, int remember, long scroll_to) {
    char want[1100];
    snprintf(want, sizeof want, "%s", where);
    unwrap(want);
    if (menu_open) { menu_open = 0; lend_to(T); }
    if (focus != F_FIND) focus = F_PAGE;
    T->status[0] = 0;
    T->bad = 0;
    T->seen = uptime_ms();
    if (!want[0] || starts_ci(want, "about:")) {
        about(want[0] ? want : "about:start");
        if (remember) hist_push(T, T->url, remember == 2);
        flush_internal();
    } else if (starts_ci(want, "file:")) {                    /* read here (a tab has no files), shown by a tab */
        const char *path = want + 5;
        long size = file_size(path);
        snprintf(T->url, sizeof T->url, "%s", want);
        if (size < 0) {
            char m[300];
            snprintf(m, sizeof m, "%s: %s", path, error_text(size));
            show_problem("Can't open that file", m);
            snprintf(T->status, sizeof T->status, "That file couldn't be read.");
            T->bad = 1;
            flush_internal();
        } else {
            if (size > WEB_PAGE_MAX - 1) size = WEB_PAGE_MAX - 1;
            char *d = malloc((size_t)size + 1);
            long got = d ? file_read(path, 0, d, size) : -1;
            int kind = ends_with(path, ".html") || ends_with(path, ".htm") ? 0 :
                       ends_with(path, ".png") || ends_with(path, ".jpg") || ends_with(path, ".jpeg") || ends_with(path, ".gif") || ends_with(path, ".webp") ? 2 : 1;
            if (got < 0) { show_problem("Can't open that file", "It couldn't be read."); flush_internal(); }
            else if (start_process(T, "file")) {
                long ul = (long)strlen(want) + 1;
                char *b = malloc((size_t)(ul + got));
                if (b) { memcpy(b, want, (size_t)ul); memcpy(b + ul, d, (size_t)got); send_msg(T->chan, M_FILE, kind, 0, 0, b, ul + got); free(b); }
            }
            free(d);
        }
        if (remember) hist_push(T, T->url, remember == 2);
    } else {
        struct web_url u;
        if (!web_parse_url(want, &u)) {
            show_problem("Can't open this page", "That doesn't look like a web address.");
            flush_internal();
        } else {
            char site[160];
            web_site_of(u.host, site, sizeof site);
            if (T->chan && !strcmp(T->site, site)) lend_to(T);
            else start_process(T, site);
            if (T->chan) {
                snprintf(T->url, sizeof T->url, "%s", want);
                T->loading = 1;
                send_two(T->chan, M_OPEN, remember, (int)scroll_to, post != 0, want, post ? post : "");
            }
        }
    }
    if (focus != F_ADDRESS) text_box_set(&address, T->url);
    draw_all();
}

/* The page's part of the window while no process shows it (crashed, asleep, starting). */
static void placeholder(void) {
    int y = TOP_Y, h = pic.height - TOP_Y - STATUS_H;
    block(0, y, pic.width, h, set.dark ? 0 : 0xFFFFFF);
    if (T->crashed && T->stopped_by_you) {
        text_at(16, y + 16, "This tab was stopped.", 0xC0392B, 80);
        text_at(16, y + 40, "Its page had stopped answering, and you chose to stop it. Your other tabs, and the Browser, are fine.", 0x555555, 120);
        text_at(16, y + 60, "Click R above (or press Ctrl+R) to load it again.", 0x555555, 80);
    } else if (T->crashed == 2) {                  /* (Ed11 V3) */
        text_at(16, y + 16, "This tab was stopped.", 0xC0392B, 80);
        text_at(16, y + 40, "Your other tabs, and the Browser, are fine.", 0x555555, 120);
        text_at(16, y + 60, "Click R above (or press Ctrl+R) to load it again.", 0x555555, 80);
    } else if (T->crashed) {
        text_at(16, y + 16, "This tab stopped working.", 0xC0392B, 80);
        text_at(16, y + 40, "Its page made the Browser's page engine fail. Your other tabs, and the Browser, are fine.", 0x555555, 120);
        text_at(16, y + 60, "Click R above (or press Ctrl+R) to load it again.", 0x555555, 80);
    } else text_at(16, y + 16, "Loading...", 0x888888, 20);
    int sy = pic.height - STATUS_H;
    block(0, sy, pic.width, STATUS_H, 0x111111);
    block(0, sy, pic.width, 1, 0x333333);
    text_at(8, sy + 4, T->status, T->bad ? UI_RED : UI_FG, (pic.width - 16) / 8);
}
static void parent_status(void) {
    if (T->chan) { send_text(T->chan, M_STATUS, T->bad, 0, 0, T->status); return; }
    placeholder();
    window_show_part(&pic, 0, TOP_Y, pic.width, pic.height - TOP_Y);
}
static void parent_draw_all(void) {
    draw_bar();
    draw_tabs();
    window_show_part(&pic, 0, 0, pic.width, TOP_Y);
    if (!T->chan) { placeholder(); window_show_part(&pic, 0, TOP_Y, pic.width, pic.height - TOP_Y); }
    if (menu_open) { draw_menu(); window_show_part(&pic, menu_left(), BAR_H, MENU_W, menu_h()); }
}

static struct tab *tab_of(int chan) { for (int i = 0; i < ntabs; i++) if (tabs[i]->chan == chan) return tabs[i]; return 0; }
static int web_site(const char *site) { return site[0] && strcmp(site, "about") && strcmp(site, "file") && strcmp(site, "report"); }
/* May tab t have url's cookies? Only its own site's. */
static int cookie_ok(struct tab *t, const char *url, struct web_url *u) {
    return web_site(t->site) && web_parse_url(url, u) && web_in_site(u->host, t->site);
}
static void reply(struct tab *t, int id, int a, const char *text) { send_text(t->chan, M_REPLY, a, 0, id, text ? text : ""); }

/* While a dialog is open: tabs' messages and endings, kept for afterwards. */
struct later { int chan, ended, how; struct msg *m; struct later *next; };
static struct later *later_first, *later_last;
static void keep_later(int chan, int ended, int how, struct msg *m) {
    struct later *l = malloc(sizeof *l);
    if (!l) { free(m); return; }
    l->chan = chan; l->ended = ended; l->how = how; l->m = m; l->next = 0;
    if (later_last) later_last->next = l; else later_first = l;
    later_last = l;
}
static void during_dialog(struct event *e) {
    if (EVENT_KIND(e) == EVENT_TAB_ENDED) { keep_later(e->x, 1, e->key, 0); return; }
    if (EVENT_KIND(e) != EVENT_MESSAGE) return;
    int gone;
    struct msg *m;
    while ((m = get_msg(e->x, &gone))) keep_later(e->x, 0, 0, m);
}
static void tab_said(struct tab *t, struct msg *m);
static void after_dialog(void) {
    while (later_first) {
        struct later *l = later_first;
        later_first = l->next;
        if (!later_first) later_last = 0;
        if (l->ended) tab_ended(l->chan, l->how);
        else { struct tab *t = tab_of(l->chan); if (t) tab_said(t, l->m); free(l->m); }
        free(l);
    }
}

/* A page's dialog (alert, confirm, prompt), over the Browser's window. */
static int page_dialog(int type, const char *m, char *answer, int max) {
    tab_lend(T->chan, 0, 0, 0, 0, 0);                           /* (the tab mustn't draw over it) */
    int r = 0;
    if (type == T_ALERT) tell("This page says", m);
    else if (type == T_CONFIRM) r = ask_choice("This page asks", m, "OK|Cancel") == 0;
    else r = ask_text("This page asks", m, answer, max);
    window_show(&pic);
    lend_to(T);
    send_msg(T->chan, M_REDRAW, 0, 0, 0, 0, 0);
    draw_all();
    return r;
}

/* The Browser's pages that only show something (no action): the page report may link to them. */
static int view_only(const char *url) {
    static const char *const pages[] = { "about:console", "about:page", "about:memory", "about:start", "about:history", "about:saved", "about:tabs", "about:downloads", "about:settings", "about:cookies", "about:programs" };
    for (unsigned i = 0; i < sizeof pages / sizeof *pages; i++) if (!strcmp(url, pages[i])) return 1;
    return 0;
}
static void address_key(int k) {
    int r = text_box_key(&address, k);
    if (r == 1) { char t[1100]; snprintf(t, sizeof t, "%s", address.text); go_typed(t); }
    else if (r == -1) leave_address();
}
static void tab_said(struct tab *t, struct msg *m) {
    const char *d = MSG_DATA(m);
    int on = t == T;
    switch (m->type) {
    case T_NAV:
        snprintf(t->url, sizeof t->url, "%s", d);
        snprintf(t->title, sizeof t->title, "%s", second(m));
        t->loading = 0;
        if (m->a) hist_push(t, t->url, m->a == 2);
        if (m->b && on) remember_visit();
        cookies_save();
        if (on) { if (focus != F_ADDRESS) text_box_set(&address, t->url); set_title(); }
        draw_all();
        break;
    case T_GO: {
        if (!on) break;
        const char *post = m->c ? second(m) : 0;
        if (!is_web(d) && strcmp(t->site, "about") && !(!strcmp(t->site, "report") && view_only(d))) {   /* (only the Browser's own pages may open its pages, or files) */
            say("A web page can't open the Browser's own pages, or files on this computer.", 1);
            break;
        }
        if (m->b) { new_tab(d, 0); break; }
        navigate(d, post, m->a, 0);
        break;
    }
    case T_BACK:    if (on) back(); break;
    case T_FORWARD: if (on) forward(); break;
    case T_ADDRKEY:
        if (m->c != t->key_turn) break;
        t->key_turn++;
        if (!on || focus == F_ADDRESS || m->a < 1 || m->a > t->nkeys || t->nkeys - m->a >= KEYS_KEPT) break;
        /* This key and those after it, as the Browser itself passed them on: a tab can't choose what's written here. */
        focus = F_ADDRESS; text_box_set(&address, "");
        for (int i = m->a; i <= t->nkeys && focus == F_ADDRESS && T == t; i++) address_key(t->keys[(i - 1) % KEYS_KEPT]);
        draw_all();
        break;
    case T_OFFER: {
        struct web_url u;
        if (!on || !cookie_ok(t, d, &u)) break;                   /* (only a file from its own site) */
        snprintf(T->url, sizeof T->url, "%s", d);
        snprintf(pg.type, sizeof pg.type, "%s", second(m));
        pg.body_len = (long)m->b * 1024;
        offer_download(m->a);
        pg_seq++;                                                 /* (not fetched here: downloading fetches it again) */
        snprintf(T->status, sizeof T->status, "Not a page: it can be downloaded.");
        if (focus != F_ADDRESS) text_box_set(&address, T->url);
        flush_internal();
        draw_all();
        break;
    }
    case T_COOKIE_GET: {
        char hdr[4096] = "";
        struct web_url u;
        if (cookie_ok(t, d, &u)) cookies_out(&u, 1, hdr, sizeof hdr);
        reply(t, m->c, 0, hdr);
        break;
    }
    case T_COOKIE_SET: {
        struct web_url u;
        if (cookie_ok(t, d, &u)) cookies_in(&u, second(m));
        break;
    }
    case T_CLIP_GET: {
        char clip[1024] = "";
        if (on && uptime_ms() - paste_at < 3000) { long c = clipboard_get(clip, sizeof clip - 1); if (c < 0) c = 0; if (c > (long)sizeof clip - 1) c = sizeof clip - 1; clip[c] = 0; }
        reply(t, m->c, 0, clip);
        break;
    }
    case T_ALERT: case T_CONFIRM: case T_PROMPT: {
        char answer[512] = "";
        int r = on ? page_dialog(m->type, d, answer, sizeof answer) : 0;
        reply(t, m->c, r, answer);
        after_dialog();                                           /* (what came meanwhile) */
        break;
    }
    case T_LOADING: t->loading = m->a; if (on) { draw_bar(); draw_tabs(); window_show_part(&pic, 0, 0, pic.width, TOP_Y); } break;
    case T_TITLE:
        snprintf(t->title, sizeof t->title, "%s", d);
        if (on) set_title();
        draw_tabs(); window_show_part(&pic, 0, TABS_Y, pic.width, TABS_H + 2);
        break;
    case T_MEMORY:  t->mem_kb = m->a; t->js_kb = m->b; t->taken_kb = m->c; break;
    case T_CONSOLE: js_console(m->a, d); break;
    case T_REPORT:  free(rep_html); rep_html = strdup_(d); break;
    case T_SCROLLSTAT: scroll_draws = m->a; scroll_page_ms = m->b; scroll_worst = m->c; break;
    case T_EDITED:  t->edited = 1; break;
    case T_SCROLL:  t->keep = m->a; break;
    case T_PONG:    t->ping_at = 0; break;
    }
}

/* All that tab `chan` has said. */
static void hear(int chan) {
    for (int n = 0; n < 200; n++) {                              /* (then the rest of the Browser gets a turn) */
        int gone;
        struct msg *m = get_msg(chan, &gone);
        if (!m) return;
        struct tab *t = tab_of(chan);
        if (t) tab_said(t, m);
        free(m);
    }
}

static void tab_ended(int chan, int how) {
    struct tab *t = tab_of(chan);
    if (!t) return;                                               /* (one we replaced or closed) */
    t->chan = 0;
    t->loading = 0;
    if (t->sleeping) { t->sleeping = 0; t->awake = 0; draw_all(); return; }
    t->awake = 0;
    t->crashed = how == TAB_CRASHED ? 1 : 2;                      /* (2: stopped, by you in the watchdog's question or the Monitor) */
    t->ping_at = 0;
    snprintf(t->status, sizeof t->status, how == TAB_CRASHED ? "This tab's page made the Browser's page engine fail (see `crashes`)." :
             t->stopped_by_you ? "Stopped: it wasn't answering." : "This tab's process was stopped.");
    t->bad = 1;
    draw_all();
}

/* (Ed10 V8) The tab on screen hasn't answered for a while: offer to stop it. */
#define ANSWER_MS 8000
static void hang_check(void) {
    if (!T->chan || !T->ping_at || uptime_ms() - T->ping_at < ANSWER_MS) return;
    tab_lend(T->chan, 0, 0, 0, 0, 0);
    char m[400];
    snprintf(m, sizeof m, "\"%.120s\" hasn't answered for %ld seconds. It may be busy, or stuck. "
             "Stopping it ends only this tab.", T->title[0] ? T->title : T->url, (uptime_ms() - T->ping_at) / 1000);
    int c = ask_choice("This page isn't answering", m, "Wait|Stop it");
    window_show(&pic);
    if (c == 1 && T->chan) { T->stopped_by_you = 1; tab_stop(T->chan); }   /* (EVENT_TAB_ENDED says the rest) */
    else if (T->chan) { T->ping_at = uptime_ms(); lend_to(T); send_msg(T->chan, M_REDRAW, 0, 0, 0, 0, 0); }
    draw_all();
    after_dialog();
}

/* What you did, in the Browser's window. */
static void forward_event(struct event *e) {
    if (!T->chan) return;
    if (e->type != EVENT_MOUSE_MOVE && e->type != EVENT_MOUSE_UP && !T->ping_at) {   /* (is it still answering?) */
        T->ping_at = uptime_ms();
        send_msg(T->chan, M_PING, 0, 0, 0, 0, 0);
    }
    struct event f = *e;
    f.y -= TOP_Y;
    if (EVENT_KIND(e) == EVENT_KEY) { f.x = key_mods(); f.y = 0; T->keys[T->nkeys++ % KEYS_KEPT] = e->key; }        /* (Ed10 V9) */
    send_msg(T->chan, M_EVENT, T->nkeys, (int)uptime_ms(), T->key_turn, &f, (long)sizeof f);   /* (b: when, so it's known how long it waited) */
}
static void parent_key(struct event *e) {
    int k = e->key;
    switch (k) {
    case KEY_CTRL('l'): leave_address(); focus = F_ADDRESS; text_box_select_all(&address); draw_all(); return;
    case KEY_CTRL('r'): leave_address(); open_page(T->url[0] ? T->url : "about:start", 0, 0); return;
    case KEY_CTRL('t'): new_tab("about:start", 1); focus = F_ADDRESS; text_box_select_all(&address); draw_all(); return;
    case KEY_CTRL('w'): close_tab(cur); return;
    case KEY_CTRL('d'): leave_address(); toggle_saved(); return;
    case KEY_CTRL('f'): leave_address(); if (T->chan) send_msg(T->chan, M_FIND, 0, 0, 0, 0, 0); return;
    case KEY_CTRL('s'): leave_address(); save_page(); return;
    }
    if (focus == F_ADDRESS) { address_key(k); draw_all(); return; }
    if (menu_open && k == KEY_ESCAPE) { menu_open = 0; lend_to(T); send_msg(T->chan, M_REDRAW, 0, 0, 0, 0, 0); draw_all(); return; }
    if (k == KEY_CTRL('v')) paste_at = uptime_ms();
    forward_event(e);
}
static void parent_press(struct event *e) {
    int was_open = menu_open;
    if (menu_open || e->y < TOP_Y) {
        press(e->x, e->y, (e->key & EVENT_CTRL) != 0);
        if (was_open && !menu_open && T->chan) { lend_to(T); send_msg(T->chan, M_REDRAW, 0, 0, 0, 0, 0); }
        if (!was_open && menu_open) hide(T);                     /* (the menu is drawn over the page) */
        draw_all();
        return;
    }
    leave_address();
    draw_all();
    forward_event(e);
}

static int parent_main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--check-memory")) { malloc_debug(1); argc--; argv++; snprintf(tab_args, sizeof tab_args, "--tab --check-memory"); }
    if (window_open_resizable(980, 680, "Browser", &pic) != 0) {
        print("The Browser needs the desktop. (In a terminal, `fetch <address>` shows pages as text.)\n");
        return 1;
    }
    font = font_8x16();
    ui_picture = &pic;
    ui_redraw = draw_all;
    ui_other_event = during_dialog;                 /* (Ed10 V8) */
    load_settings();
    cookies_load();
    cookies_enabled = set.cookies;
    web_cookie_out = cookies_out;
    web_cookie_in = cookies_in;
    web_hide_ads = set.ads;
    struct tab *first = make_tab("about:start");
    if (!first || add_tab(first, 0) < 0) return 1;
    cur = 0;
    block(0, 0, pic.width, pic.height, UI_BG);
    if (argc > 1) go_typed(argv[1]);
    else open_page(set.home, 0, 1);
    for (;;) {
        struct event e;
        flush_internal();
        hang_check();                                /* (Ed10 V8) */
        if (!wait_event(&e, 1000)) { sleep_check(); continue; }
        switch (EVENT_KIND(&e)) {
        case EVENT_MESSAGE:   hear(e.x); continue;
        case EVENT_TAB_ENDED: tab_ended(e.x, e.key); continue;
        case EVENT_MOUSE_DOWN: parent_press(&e); break;
        case EVENT_MOUSE_MOVE:
            if (addr_drag && (e.key & 1)) {
                if (addr_drag == 2) { text_box_click(&address, addr_press_x - addr_x()); addr_drag = 1; }
                text_box_drag(&address, e.x - addr_x());
                draw_bar();
                window_show_part(&pic, 0, 0, pic.width, BAR_H);
                continue;
            }
            if (!menu_open) forward_event(&e);
            continue;
        case EVENT_MOUSE_UP:   addr_drag = 0; if (!menu_open) forward_event(&e); continue;
        case EVENT_WHEEL:      if (!menu_open) forward_event(&e); continue;
        case EVENT_KEY:        parent_key(&e); break;
        case EVENT_RESIZE:     window_resize(&pic, e.x, e.y); block(0, 0, pic.width, pic.height, UI_BG); lend_to(T); draw_all(); break;
        case EVENT_CLOSE:      cookies_save(); return 0;
        default: continue;
        }
        sleep_check();
    }
}

/* ---------- (Ed10 V8) A tab: one page, in a sandbox, kept to one site ---------- */
static void tab_file(int kind, const char *url, const char *data, long len) {
    snprintf(T->url, sizeof T->url, "%s", url);
    if (kind == 0) build_page(data, len, 0);
    else if (kind == 2) { pg.body = (char *)data; pg.body_len = len; show_picture(); pg.body = 0; pg.body_len = 0; }
    else show_text(data, len);
    snprintf(T->url, sizeof T->url, "%s", url);
    snprintf(T->status, sizeof T->status, "A file on this computer.");
    T->bad = 0;
}
static void tab_resize(int w, int h) {
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) return;
    if (w != pic.width || h != pic.height) {
        unsigned *px = malloc((long)w * h * 4);
        if (!px) return;
        int wider = w != pic.width, was_w = view_w() / zoom(), was_h = view_h() / zoom();
        free(pic.pixels);
        pic.pixels = px; pic.width = w; pic.height = h;
        if (!T->awake) return;
        drawn_lay = lays - 1;                                /* (nothing is drawn in the new picture yet: all of it, then) */
        draw_all();                                          /* (Ed10 V9: as it is, at once; the rest takes a moment) */
        if (T->js) { resize_due = 1; size_ready = 0; }
        if (wider && !T->internal) {                         /* (Ed10 V9) @media rules for the new width: read once you've stopped (catch_up); until then, the old ones in the new width */
            styled_w = was_w; styled_h = was_h;              /* (what scripts changed, no more: all of it comes in a moment) */
            relayout(T);
            styled_w = styled_h = 0;
            T->sheets_due = T->restyle_due = 1;
            resized_at = uptime_ms();
        } else restyle(T);
    }
}
/* What the Browser says (not what you did: that's an M_EVENT). */
static void tab_control(struct msg *m) {
    const char *d = MSG_DATA(m);
    switch (m->type) {
    case M_SET:
        if (m->len >= (long)(sizeof set + sizeof(int))) {
            int was_big = set.big, was_dark = set.dark;
            char home[sizeof set.home];
            memcpy(home, set.home, sizeof home);
            memcpy(&set, d, sizeof set);
            memcpy(set.home, home, sizeof home);
            memcpy(&layoutlog, d + sizeof set, sizeof(int));
            web_hide_ads = set.ads;
            if (was_big != set.big && T->awake && !T->internal) { T->sheets_due = 1; if (T->js) resize_due = 1; }   /* (Ed10 V9: the page's window is half as wide, or twice) */
            if ((was_big != set.big || was_dark != set.dark) && T->awake) { restyle(T); draw_all(); }
        }
        break;
    case M_SIZE: {
        int new_size = m->a != pic.width || m->b != pic.height;
        long now = uptime_ms();
        if (new_size) { size_heard = now; size_at = now - (long)(unsigned)((unsigned)now - (unsigned)m->c); size_shown = size_styled = size_told = size_done = 0; memcpy(size_work, work_all, sizeof size_work); }
        tab_resize(m->a, m->b);
        draw_all();
        if (new_size) size_shown = uptime_ms();
        break;
    }
    case M_SHOW: shown = m->a; if (shown) draw_all(); break;
    case M_OPEN: {
        if (!my_site[0]) { struct web_url u; if (web_parse_url(d, &u)) web_site_of(u.host, my_site, sizeof my_site); }
        char url[1100];
        snprintf(url, sizeof url, "%s", d);
        char *post = m->c ? strdup_(second(m)) : 0;
        open_page(url, post, m->a);
        free(post);
        if (m->b > 0 && T->awake) { T->scroll = m->b; keep_in_range(); draw_all(); }
        break;
    }
    case M_HTML: {
        const char *status = second(m);
        const char *html = status + strlen(status) + 1;
        if (html > d + m->len) html = "";
        snprintf(T->url, sizeof T->url, "%s", d);
        build_page(html, (long)strlen(html), 1);
        snprintf(T->url, sizeof T->url, "%s", d);
        snprintf(T->status, sizeof T->status, "%s", status);
        T->bad = 0;
        draw_all();
        send_memory();
        break;
    }
    case M_FILE: {
        long ul = (long)strlen(d) + 1;
        tab_file(m->a, d, d + ul, m->len - ul);
        draw_all();
        send_memory();
        break;
    }
    case M_STATUS: snprintf(T->status, sizeof T->status, "%s", d); T->bad = m->a; show_status(); break;
    case M_FIND: focus = F_FIND; find_text[0] = 0; find_at = -1; nfinds = 0; draw_all(); break;
    case M_LOCAL: if (!strcmp(d, "about:source")) { about("about:source"); draw_all(); } break;
    case M_SLEEP: send_msg(0, T_SCROLL, (int)T->scroll, 0, 0, 0, 0); exit(0);
    case M_REDRAW: draw_all(); break;
    case M_CRASH: { volatile int *nowhere = 0; *nowhere = 1; break; }   /* (to test that only this tab goes) */
    case M_HANG: for (;;) __asm__ volatile ("");                        /* (to test the Browser offering to stop it) */
    }
}
/* The next thing you did (1), after doing what the Browser said meanwhile; 0 = nothing within `wait` ms. */
static int tab_event(struct event *e, long wait) {
    long until = uptime_ms() + wait;
    for (;;) {
        tab_pump();
        struct msg *m = q_take();
        if (m) {
            m = newest_move(m);
            if (m->type == M_EVENT && m->len >= (long)sizeof *e) { memcpy(e, MSG_DATA(m), sizeof *e); if (e->type == EVENT_WHEEL) wheel_took(m); key_number = m->a; key_turn = m->c; free(m); return 1; }
            if (m->type != M_REPLY) tab_control(m);               /* (a late reply: dropped) */
            free(m);
            return 0;
        }
        long left = until - uptime_ms();
        if (left <= 0) return 0;
        struct event k;
        wait_event(&k, left);                                       /* (a message wakes it) */
    }
}
/* (Ed10 V9) Its scripts hear that the window's size changed (once you've stopped, and the @media rules for the new
   width are in: catch_up), and that it was laid out. 1 = one of them sent the page elsewhere. */
static int tell_measured(void) {
    if (!T->awake || !T->js) return 0;
    int sized = resize_due && size_ready;
    if (!sized && (!measure_due || resize_due || T->sheets_due)) return 0;
    int was = work(W_SCRIPT);
    if (sized) { size_told = uptime_ms(); resize_due = 0; js_resized(T->js); }
    measure_due = 0;
    js_measured(T->js);
    work(was);
    if (sized) { size_done = uptime_ms(); report_due = 1; }
    return after_scripts_when(0);
}
static int tab_main(int argc, char **argv) {
    as_tab = 1;
    page_y = 0;
    shown = 0;
    if (argc > 2 && !strcmp(argv[2], "--check-memory")) malloc_debug(1);
    font = font_8x16();
    web_cookie_out = tab_cookie_out;
    web_cookie_in = tab_cookie_in;
    web_may_follow = tab_follow_ok;
    js_hooks.fetch = js_fetch; js_hooks.alert = js_alert; js_hooks.confirm = js_confirm; js_hooks.prompt = js_prompt;
    js_hooks.console = js_console; js_hooks.stop = js_stop; js_hooks.rect = js_rect; js_hooks.fresh = js_fresh; js_hooks.scroll = js_scroll; js_hooks.scroll_y = js_scroll_y;
    js_hooks.focus = focus_here; js_hooks.submit = prepare_form; js_hooks.reading = js_reading;
    css_breathe = js_read_breathe = web_breathe = breathe;   /* (Ed10 V9) */
    js_hooks.viewport = js_viewport; js_hooks.cookie_get = js_cookie_get; js_hooks.cookie_set = js_cookie_set;
    struct tab *one = make_tab("");
    if (!one || add_tab(one, 0) < 0) return 1;
    cur = 0;
    for (;;) {
        struct event e;
        if (paint_missed && shown && T->awake && pic.pixels) { paint_missed = 0; draw_page(); show_part(0, page_y, pic.width, view_h()); }   /* (Ed10 V9: icons scrolled to while it was busy) */
        if (shown && T->awake && js_scripts_pending(T->js) && !input_waiting()) {
            if (resize_due && size_ready && tell_measured()) continue;     /* (a new size needn't wait for all of them) */
            run_one_script();
            continue;
        }
        /* (Ed10 V9) What waits for a quiet moment comes without one after a while: on a busy page there may be none. */
        if (shown && T->awake && T->dom && pic.pixels && !js_scripts_pending(T->js)) {
            tab_pump();
            long now = uptime_ms(), late = T->restyle_cost * 8 > 1500 ? T->restyle_cost * 8 : 1500;
            if (!press_next() && (resized_at ? now - resized_at >= 250 : (T->restyle_due || T->relayout_due) && now - T->restyled_at >= late) && catch_up()) draw_all();
            if (!press_next() && resize_due && size_ready && tell_measured()) continue;
        }
        long wait = !shown || !pic.pixels ? 1000 : decoding() ? 10 : T->images && set.pictures ? 0 : 1000;
        long due = shown && T->awake ? js_next_timer(T->js) : -1;
        if (due >= 0 && due < wait) wait = due;
        if ((T->restyle_due || T->relayout_due || resize_due) && wait > 100) wait = 100;
        if (!input_waiting()) web_close_idle(5000);
        if (report_due && shown && T->awake && !input_waiting() && !js_scripts_pending(T->js) && uptime_ms() - report_at > 5000 && !strcmp(rep.url, T->url)) send_report();
        int got = tab_event(&e, wait);
        if (!shown || !pic.pixels) continue;
        pointing = got && e.type == EVENT_MOUSE_DOWN;
        if (T->awake && T->js && js_next_timer(T->js) == 0 && !(got && (e.type == EVENT_MOUSE_DOWN || e.type == EVENT_KEY))) {     /* the page's timers (after a click or a key, if there's one) */
            int was = work(W_SCRIPT);
            js_run_timers(T->js);
            work(was);
            if (after_scripts_when(0)) continue;
        }
        if (!got && !js_scripts_pending(T->js) && tell_measured()) continue;
        if (!got && catch_up()) { draw_all(); continue; }
        if (!got) {
            if ((T->images && set.pictures) || decoding()) { if (load_one_picture()) { if (pic_events) { pic_events = 0; if (after_scripts_when(0)) continue; } draw_page(); show_part(0, page_y, pic.width, view_h()); } }
            continue;
        }
        switch (e.type) {
        case EVENT_MOUSE_DOWN: press(e.x, e.y, (e.key & EVENT_CTRL) != 0); pointing = 0; break;
        case EVENT_MOUSE_MOVE: {
            struct dom_node *h = thing_at(e.x, e.y);
            if (h == hover) continue;
            hover = h;
            draw_page();
            draw_status();
            show_part(0, 0, 0, 0);
            continue;
        }
        case EVENT_MOUSE_UP: continue;
        case EVENT_WHEEL: {    /* (Ed10 V7) steps waiting become one; the drawn page is moved */
            tab_pump();
            scroll_steps((long)e.key + wheel_waiting());
            continue;
        }
        case EVENT_KEY: keys_mods = e.x; key(e.key); T->images = set.pictures && T->awake; break;
        default: continue;
        }
        draw_all();
    }
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--tab")) return tab_main(argc, argv);
    return parent_main(argc, argv);
}
