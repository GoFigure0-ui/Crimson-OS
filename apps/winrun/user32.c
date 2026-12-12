/* user32.c — Crimson's own versions of Windows' window functions
   (user32.dll). Written for Crimson from what the functions are
   documented to do. (Ed9 V6: one window; Ed9 V10: any number, with
   child windows: controls.c, dialog.c.)

   Each top-level window is a Crimson window of its own, opened when it's
   first shown. The program's first one is Crimson's window 0 (its
   threads' keys go there, as before); dialogs, message boxes and later
   windows are extra ones, which can be closed. Child windows (controls)
   are drawn into their top-level window's picture, each kept inside its
   own rectangle.

   Crimson's events become Windows messages: clicks and the pointer go
   to the child under them (or the one that captured the mouse), keys
   to the window with the keyboard focus (WM_KEYDOWN, then WM_CHAR from
   TranslateMessage, then WM_KEYUP), resizing to WM_SIZE and a repaint,
   the close box to WM_CLOSE. Timers come as WM_TIMER when due. Whatever
   was drawn is shown on screen each time the program goes back for its
   next message. */
#include "wnd.h"

static long slen(const char *s) { long n = 0; while (s[n]) n++; return n; }
static void scopy(char *d, const char *s, long room) { long i = 0; for (; s && s[i] && i < room - 1; i++) d[i] = s[i]; if (room > 0) d[i] = '\0'; }

/* ---------- Window classes ---------- */
#define MAX_CLASSES 32
static struct wclass classes[MAX_CLASSES];
#define ATOM_BASE 0xC000

struct wclass *wnd_class_of(const void *name, int wide);
struct wclass *wnd_class_of(const void *name, int wide) {
    u64 v = (u64)name;
    if (v && v < 0x10000) {
        if (v >= 0x80 && v <= 0x85) {                 /* the system classes' atoms (dialog templates use them) */
            static const char *const sys[] = { "BUTTON", "EDIT", "STATIC", "LISTBOX", "SCROLLBAR", "COMBOBOX" };
            return wnd_class_of(sys[v - 0x80], 0);
        }
        int i = (int)v - ATOM_BASE;
        return i >= 0 && i < MAX_CLASSES && classes[i].used ? &classes[i] : 0;
    }
    char n[64];
    if (!name) return 0;
    TEXT_FROM(name, wide, n);
    for (int i = 0; i < MAX_CLASSES; i++) if (classes[i].used && win_same_nocase(classes[i].name, n)) return &classes[i];
    return 0;
}
WORD wnd_register(unsigned style, wndproc proc, int extra, HANDLE brush, const void *name, int wide, int builtin);
WORD wnd_register(unsigned style, wndproc proc, int extra, HANDLE brush, const void *name, int wide, int builtin) {
    if (!proc || !name) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    if (wnd_class_of(name, wide)) { k32_set_last_error(ERROR_CLASS_ALREADY_EXISTS); return 0; }
    for (int i = 0; i < MAX_CLASSES; i++)
        if (!classes[i].used) {
            struct wclass *c = &classes[i];
            TEXT_FROM(name, wide, c->name);
            c->style = style; c->proc = proc; c->brush = brush; c->extra = extra < 0 ? 0 : extra; c->unicode = wide;
            c->builtin = builtin;
            c->used = 1;
            return (WORD)(ATOM_BASE + i);
        }
    k32_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return 0;
}
static void builtin_classes(void) {
    static int done;
    if (!done) { done = 1; controls_register(); }
}
struct wndclassex { unsigned size, style; wndproc proc; int cls_extra, wnd_extra; HANDLE inst, icon, cursor, brush; const void *menu, *name; HANDLE small; };
struct wndclass { unsigned style; wndproc proc; int cls_extra, wnd_extra; HANDLE inst, icon, cursor, brush; const void *menu, *name; };
static WINAPI WORD RegisterClassExA(const struct wndclassex *w) { builtin_classes(); return w ? wnd_register(w->style, w->proc, w->wnd_extra, w->brush, w->name, 0, 0) : 0; }
static WINAPI WORD RegisterClassExW(const struct wndclassex *w) { builtin_classes(); return w ? wnd_register(w->style, w->proc, w->wnd_extra, w->brush, w->name, 1, 0) : 0; }
static WINAPI WORD RegisterClassA(const struct wndclass *w) { builtin_classes(); return w ? wnd_register(w->style, w->proc, w->wnd_extra, w->brush, w->name, 0, 0) : 0; }
static WINAPI WORD RegisterClassW(const struct wndclass *w) { builtin_classes(); return w ? wnd_register(w->style, w->proc, w->wnd_extra, w->brush, w->name, 1, 0) : 0; }
static WINAPI BOOL UnregisterClassA(const void *name, HANDLE inst) { (void)inst; struct wclass *c = wnd_class_of(name, 0); if (c && !c->builtin) c->used = 0; return c != 0; }
static WINAPI BOOL UnregisterClassW(const void *name, HANDLE inst) { (void)inst; struct wclass *c = wnd_class_of(name, 1); if (c && !c->builtin) c->used = 0; return c != 0; }
static WINAPI BOOL GetClassInfoExA(HANDLE inst, const char *name, struct wndclassex *out) {
    (void)inst; builtin_classes();
    struct wclass *c = wnd_class_of(name, 0);
    if (!c || !out) { k32_set_last_error(ERROR_CANNOT_FIND_WND_CLASS); return 0; }
    out->style = c->style; out->proc = c->proc; out->wnd_extra = c->extra; out->brush = c->brush; out->name = name;
    return 1;
}

/* ---------- The windows ---------- */
#define MAX_WND 256
#define HWND_BASE 0x10010
static struct wnd wnds[MAX_WND];
static int next_order, zero_used;
static struct wnd *active;                 /* the top-level window last used */
static struct wnd *capture;                /* SetCapture */
static int mouse_x, mouse_y, lbutton;      /* in the active window's client area */
int wnd_force_extra;                       /* (dialog.c: a message box is always an extra window) */

struct wnd *wnd_of(HANDLE h) {
    u64 v = (u64)h;
    if (v < HWND_BASE || (v - HWND_BASE) % 4 || (v - HWND_BASE) / 4 >= MAX_WND) return 0;
    struct wnd *w = &wnds[(v - HWND_BASE) / 4];
    return w->used && !w->destroyed ? w : 0;
}
struct wnd *wnd_top(struct wnd *w) { while (w && w->parent) w = w->parent; return w; }
static int is_descendant(struct wnd *w, struct wnd *of) { for (; w; w = w->parent) if (w == of) return 1; return 0; }
/* Children of `parent` in creation order: the next one after `after`. */
struct wnd *wnd_next_child(struct wnd *parent, struct wnd *after) {
    struct wnd *best = 0;
    for (int i = 0; i < MAX_WND; i++) {
        struct wnd *c = &wnds[i];
        if (!c->used || c->destroyed || c->parent != parent) continue;
        if (after && c->order <= after->order) continue;
        if (!best || c->order < best->order) best = c;
    }
    return best;
}
struct wnd *wnd_child_by_id(struct wnd *parent, u64 id) {
    for (struct wnd *c = wnd_next_child(parent, 0); c; c = wnd_next_child(parent, c))
        if (c->id == id) return c;
    return 0;
}

i64 wnd_send(struct wnd *w, unsigned m, u64 wp, i64 lp) {
    return w && w->proc ? w->proc(w->h, m, wp, lp) : 0;
}
/* Where a window's client area is in its top-level window's. */
static void abs_pos(struct wnd *w, int *x, int *y) {
    *x = 0; *y = 0;
    for (; w && w->parent; w = w->parent) { *x += w->x; *y += w->y; }
}
static int frame_side(DWORD style) { return style & (WS_CAPTION | WS_THICKFRAME) ? 8 : 0; }
static int frame_top(DWORD style) { return style & WS_CAPTION ? 31 : frame_side(style); }

/* ---------- Pictures and painting ---------- */
/* Sets up w->gp: the top-level window's picture, or a child's view into it
   (clipped to every parent's client area). */
static void wnd_view(struct wnd *w) {
    struct wnd *top = wnd_top(w);
    if (w == top) {
        w->gp.w = w->pic.width; w->gp.h = w->pic.height; w->gp.px = w->pic.pixels;
        w->gp.bottom_up = 0; w->gp.stride = 0; w->gp.root = 0; w->gp.track = 1;
        return;
    }
    wnd_view(top);                                   /* (the root: current) */
    int ax, ay;
    abs_pos(w, &ax, &ay);
    int l = ax, t = ay, r = ax + w->cw, b = ay + w->ch;
    for (struct wnd *p = w->parent; p && p->parent; p = p->parent) {     /* inside each parent */
        int px, py;
        abs_pos(p, &px, &py);
        if (l < px) l = px;
        if (t < py) t = py;
        if (r > px + p->cw) r = px + p->cw;
        if (b > py + p->ch) b = py + p->ch;
    }
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > top->pic.width) r = top->pic.width;
    if (b > top->pic.height) b = top->pic.height;
    w->gp.root = &top->gp; w->gp.rx = l; w->gp.ry = t; w->gp.stride = top->pic.width;
    w->gp.bottom_up = 0; w->gp.track = 0;
    if (!top->pic.pixels || r <= l || b <= t) { w->gp.px = 0; w->gp.w = w->gp.h = 0; return; }
    w->gp.px = top->pic.pixels + (long)t * top->pic.width + l;
    w->gp.w = r - l; w->gp.h = b - t;
}
HANDLE wnd_dc(struct wnd *w) { wnd_view(w); return gdi_dc_for(&w->gp); }
void wnd_dc_done(HANDLE dc) { gdi_dc_free(dc); }

static void flush_all(void) {
    for (int i = 0; i < MAX_WND; i++) {
        struct wnd *w = &wnds[i];
        int x, y, ww, hh;
        if (!w->used || w->destroyed || w->parent || w->crimson < 0) continue;
        if (gdi_take_dirty(&w->gp, &x, &y, &ww, &hh)) window_put(w->crimson, &w->pic, x, y, ww, hh);
    }
}

void wnd_invalidate(struct wnd *w, int erase) {
    if (!w) return;
    w->invalid = 1; w->erase |= erase;
    w->inv[0] = 0; w->inv[1] = 0; w->inv[2] = w->cw; w->inv[3] = w->ch;
}
static void invalidate_children(struct wnd *w) {
    for (struct wnd *c = wnd_next_child(w, 0); c; c = wnd_next_child(w, c))
        if (c->visible) wnd_invalidate(c, 1);
}
static int shown(struct wnd *w) {                    /* it and every parent visible, on screen */
    for (struct wnd *p = w; p; p = p->parent) if (!p->visible) return 0;
    return wnd_top(w)->crimson >= 0;
}

/* ---------- Creating, showing, destroying ---------- */
struct createstruct { void *params; HANDLE inst, menu, parent; int cy, cx, y, x; LONG style; const void *name, *cls; DWORD exstyle; };

static void kill_timers_of(HANDLE h);

/* The client area has a new size (a top-level window): WM_SIZE, repaint. */
static void client_resized(struct wnd *w, int cw, int ch) {
    if (cw < 1) cw = 1;
    if (ch < 1) ch = 1;
    int fw = frame_side(w->style);
    w->cw = cw; w->ch = ch; w->ww = cw + 2 * fw; w->wh = ch + frame_top(w->style) + fw;
    wnd_view(w);
    wnd_send(w, WM_SIZE, 0, (i64)((u64)(WORD)ch << 16 | (WORD)cw));
    wnd_invalidate(w, 1);
}

int wnd_open_crimson(struct wnd *w, int extra) {
    if (w->crimson >= 0) return 1;
    const char *title = w->text[0] ? w->text : win_program;
    int flags = (w->style & WS_THICKFRAME ? WINDOW_RESIZABLE : 0) | (extra ? WINDOW_EXTRA : 0);
    int n = window_new(w->cw, w->ch, title, flags, &w->pic);
    if (n < 0) return 0;
    w->crimson = n;
    if (n == 0) zero_used = 1;
    for (long i = 0; i < (long)w->pic.width * w->pic.height; i++) w->pic.pixels[i] = C_FACE;
    wnd_view(w);
    if (w->pic.width != w->cw || w->pic.height != w->ch) client_resized(w, w->pic.width, w->pic.height);
    return 1;
}

BOOL wnd_show(struct wnd *w, int cmd) {
    int was = w->visible;
    if (w->parent) {                                  /* a child: shown or hidden in its parent */
        w->visible = cmd != 0;
        if (was != w->visible) { wnd_invalidate(w->parent, 1); invalidate_children(w->parent); }
        if (w->visible) wnd_invalidate(w, 1);
        return was;
    }
    if (cmd == 0) { w->visible = 0; return was; }     /* SW_HIDE (Crimson's window stays) */
    if (w->crimson < 0) {
        int extra = wnd_force_extra || zero_used || w->owner;
        if (!wnd_open_crimson(w, extra)) return was;
    }
    w->visible = 1;
    active = w;
    if (!was) {
        wnd_send(w, WM_SHOWWINDOW, 1, 0);
        wnd_invalidate(w, 1);
        invalidate_children(w);
        wnd_send(w, WM_ACTIVATE, 1, 0);
        if (!w->focus) wnd_set_focus(w);
    }
    return was;
}

HANDLE wnd_create(DWORD ex, const void *clsname, const void *title, DWORD style, int x, int y, int w, int h,
                  HANDLE parent_h, u64 menu_or_id, void *param, int wide) {
    builtin_classes();
    struct wclass *c = wnd_class_of(clsname, wide);
    if (!c) {
        char n[64] = "?";
        if ((u64)clsname >= 0x10000) TEXT_FROM(clsname, wide, n);
        print("["); print(win_program); print(": Crimson can't make Windows' \""); print(n); print("\" windows yet.]\n");
        k32_set_last_error(ERROR_CANNOT_FIND_WND_CLASS);
        return 0;
    }
    struct wnd *parent = wnd_of(parent_h);
    if ((style & WS_CHILD) && !parent) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    int slot = -1;
    for (int i = 0; i < MAX_WND; i++) if (!wnds[i].used) { slot = i; break; }
    if (slot < 0) { k32_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return 0; }
    struct wnd *nw = &wnds[slot];
    BYTE *b = (BYTE *)nw;
    for (unsigned i = 0; i < sizeof *nw; i++) b[i] = 0;
    nw->used = 1; nw->h = (HANDLE)(u64)(HWND_BASE + 4 * slot); nw->order = ++next_order;
    nw->cls = c; nw->proc = c->proc; nw->style = style & ~WS_VISIBLE; nw->exstyle = ex; nw->unicode = wide || c->unicode;
    nw->enabled = !(style & WS_DISABLED); nw->crimson = -1;
    if (title && (u64)title >= 0x10000) TEXT_FROM(title, wide, nw->text);
    if (style & WS_CHILD) {
        nw->parent = parent;
        nw->id = menu_or_id;
        if (x == CW_USEDEFAULT) x = 0;
        if (y == CW_USEDEFAULT) y = 0;
        if (w == CW_USEDEFAULT || w < 0) w = 0;
        if (h == CW_USEDEFAULT || h < 0) h = 0;
        nw->x = x; nw->y = y; nw->ww = w; nw->wh = h; nw->cw = w; nw->ch = h;
    } else {
        nw->owner = parent ? wnd_top(parent) : 0;
        int fw = frame_side(style), ft = frame_top(style);
        if (w == CW_USEDEFAULT || w <= 0) { w = 640 + 2 * fw; h = 480 + ft + fw; }
        else if (h == CW_USEDEFAULT || h <= 0) h = 480 + ft + fw;
        nw->x = x == CW_USEDEFAULT ? 100 : x; nw->y = y == CW_USEDEFAULT ? 80 : y;
        nw->ww = w; nw->wh = h;
        nw->cw = w - 2 * fw; nw->ch = h - ft - fw;
        if (nw->cw < 1) nw->cw = 1;
        if (nw->ch < 1) nw->ch = 1;
    }
    HANDLE me = nw->h;
    struct createstruct cs = { param, win_image, (HANDLE)menu_or_id, parent_h, h, w, y, x, (LONG)style, title, clsname, ex };
    if (!wnd_send(nw, WM_NCCREATE, 0, (i64)&cs)) { nw->used = 0; return 0; }
    if (wnd_send(nw, WM_CREATE, 0, (i64)&cs) == -1) { wnd_destroy(nw); return 0; }
    if (!wnd_of(me)) return 0;
    wnd_send(nw, WM_SIZE, 0, (i64)((u64)(WORD)nw->ch << 16 | (WORD)nw->cw));
    wnd_send(nw, WM_MOVE, 0, (i64)((u64)(WORD)nw->y << 16 | (WORD)nw->x));
    if (style & WS_VISIBLE) wnd_show(nw, 1);
    return me;
}
static WINAPI HANDLE CreateWindowExA(DWORD ex, const char *cls, const char *title, DWORD style, int x, int y, int w, int h,
                                     HANDLE parent, HANDLE menu, HANDLE inst, void *param) {
    (void)inst;
    return wnd_create(ex, cls, title, style, x, y, w, h, parent, (u64)menu, param, 0);
}
static WINAPI HANDLE CreateWindowExW(DWORD ex, const WORD *cls, const WORD *title, DWORD style, int x, int y, int w, int h,
                                     HANDLE parent, HANDLE menu, HANDLE inst, void *param) {
    (void)inst;
    return wnd_create(ex, cls, title, style, x, y, w, h, parent, (u64)menu, param, 1);
}
static WINAPI BOOL ShowWindow(HANDLE h, int cmd) {
    struct wnd *w = wnd_of(h);
    if (!w) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    return wnd_show(w, cmd);
}

BOOL wnd_destroy(struct wnd *w) {
    if (!w || w->destroyed) return 0;
    HANDLE h = w->h;
    for (int i = 0; i < MAX_WND; i++)                 /* windows it owns go first */
        if (wnds[i].used && !wnds[i].destroyed && wnds[i].owner == w) wnd_destroy(&wnds[i]);
    wnd_send(w, WM_DESTROY, 0, 0);
    for (struct wnd *c = wnd_next_child(w, 0); c; c = wnd_next_child(w, 0)) wnd_destroy(c);
    wnd_send(w, WM_NCDESTROY, 0, 0);
    w->destroyed = 1;
    kill_timers_of(h);
    if (capture == w) capture = 0;
    struct wnd *top = wnd_top(w);
    if (top && top != w && top->focus == w) top->focus = 0;
    if (w->parent) { wnd_invalidate(w->parent, 1); invalidate_children(w->parent); }
    else {
        if (active == w) active = 0;
        if (w->crimson > 0) { window_close(w->crimson); free(w->pic.pixels); }
        else if (w->crimson == 0 && w->pic.pixels) {   /* (window 0 stays until the program ends: emptied) */
            for (long i = 0; i < (long)w->pic.width * w->pic.height; i++) w->pic.pixels[i] = 0;
            window_put(0, &w->pic, 0, 0, 0, 0);
            free(w->pic.pixels);
        }
        w->pic.pixels = 0;
    }
    w->used = 0;
    return 1;
}
static WINAPI BOOL DestroyWindow(HANDLE h) {
    struct wnd *w = wnd_of(h);
    if (!w) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    return wnd_destroy(w);
}

/* ---------- Painting ---------- */
static WINAPI BOOL InvalidateRect(HANDLE h, const LONG *rc, BOOL erase) {
    struct wnd *w = wnd_of(h);
    if (!h) { for (int i = 0; i < MAX_WND; i++) if (wnds[i].used && !wnds[i].destroyed) wnd_invalidate(&wnds[i], erase); return 1; }
    if (!w) return 0;
    if (!rc) { wnd_invalidate(w, erase); return 1; }
    LONG l = rc[0] < 0 ? 0 : rc[0], t = rc[1] < 0 ? 0 : rc[1], r = rc[2] > w->cw ? w->cw : rc[2], b = rc[3] > w->ch ? w->ch : rc[3];
    if (l >= r || t >= b) return 1;
    if (!w->invalid) { w->inv[0] = l; w->inv[1] = t; w->inv[2] = r; w->inv[3] = b; }
    else {
        if (l < w->inv[0]) w->inv[0] = l;
        if (t < w->inv[1]) w->inv[1] = t;
        if (r > w->inv[2]) w->inv[2] = r;
        if (b > w->inv[3]) w->inv[3] = b;
    }
    w->invalid = 1; w->erase |= erase;
    return 1;
}
static WINAPI BOOL ValidateRect(HANDLE h, const LONG *rc) { (void)rc; struct wnd *w = wnd_of(h); if (!w) return 0; w->invalid = 0; w->erase = 0; return 1; }
static WINAPI BOOL GetUpdateRect(HANDLE h, LONG *rc, BOOL erase) {
    (void)erase;
    struct wnd *w = wnd_of(h);
    if (!w) return 0;
    if (rc) for (int i = 0; i < 4; i++) rc[i] = w->invalid ? w->inv[i] : 0;
    return w->invalid;
}
struct paintstruct { HANDLE hdc; BOOL erase; LONG rc[4]; BOOL restore, incupdate; BYTE reserved[32]; };
static WINAPI HANDLE BeginPaint(HANDLE h, struct paintstruct *ps) {
    struct wnd *w = wnd_of(h);
    if (!w || !ps) return 0;
    HANDLE dc = wnd_dc(w);
    BYTE *b = (BYTE *)ps;
    for (unsigned i = 0; i < sizeof *ps; i++) b[i] = 0;
    ps->hdc = dc;
    for (int i = 0; i < 4; i++) ps->rc[i] = w->invalid ? w->inv[i] : 0;
    int erase = w->erase;
    w->invalid = 0; w->erase = 0;
    invalidate_children(w);                          /* (they're drawn again on top of it) */
    if (erase) ps->erase = wnd_send(w, WM_ERASEBKGND, (u64)dc, 0) == 0;
    return dc;
}
static WINAPI BOOL EndPaint(HANDLE h, const struct paintstruct *ps) { (void)h; if (ps) wnd_dc_done(ps->hdc); return 1; }
static WINAPI BOOL UpdateWindow(HANDLE h) {
    struct wnd *w = wnd_of(h);
    if (!w) return 0;
    if (w->invalid && shown(w)) wnd_send(w, WM_PAINT, 0, 0);
    flush_all();
    return 1;
}
static WINAPI BOOL RedrawWindow(HANDLE h, const LONG *rc, HANDLE rgn, unsigned flags) {
    (void)rgn;
    if (flags & 0x1) InvalidateRect(h, rc, (flags & 0x4) != 0);   /* RDW_INVALIDATE, RDW_ERASE */
    if (flags & 0x100) UpdateWindow(h);                             /* RDW_UPDATENOW */
    return 1;
}
static WINAPI HANDLE GetDC(HANDLE h) {
    struct wnd *w = h ? wnd_of(h) : active;
    return w ? wnd_dc(w) : 0;
}
static WINAPI HANDLE GetWindowDC(HANDLE h) { return GetDC(h); }
static WINAPI int ReleaseDC(HANDLE h, HANDLE dc) { (void)h; wnd_dc_done(dc); flush_all(); return 1; }

/* ---------- Messages ---------- */
#define QUEUE 512
#define TYPED 0x43520000u                 /* priv: a key's character comes with it */
static struct msg_ queue[QUEUE];
static int qhead, qtail;
static struct lock qlock = LOCK_INIT;     /* (other threads may post) */
volatile int wnd_quit_pending;
int wnd_quit_code;

static void post_msg(HANDLE h, unsigned m, u64 w, i64 l, DWORD priv) {
    lock_take(&qlock);
    if ((qtail + 1) % QUEUE != qhead) {               /* (full: dropped) */
        struct msg_ *q = &queue[qtail];
        q->hwnd = h; q->message = m; q->pad = 0; q->w = w; q->l = l; q->time = (DWORD)uptime_ms();
        q->ptx = mouse_x; q->pty = mouse_y; q->priv = priv;
        qtail = (qtail + 1) % QUEUE;
    }
    lock_give(&qlock);
}
void wnd_post(HANDLE h, unsigned m, u64 wp, i64 lp) { post_msg(h, m, wp, lp, 0); }
static void post_front(struct msg_ *m) {
    lock_take(&qlock);
    int h = (qhead + QUEUE - 1) % QUEUE;
    if (h != qtail) { qhead = h; queue[h] = *m; }
    lock_give(&qlock);
}
/* (Ed9 V10) GetKeyState answers as of the last key message taken: the
   modifiers ride along in its `pad`, with bit 8 saying they're there. */
static int msg_mods = -1;
static void queue_last_mods(int mods) {
    lock_take(&qlock);
    queue[(qtail + QUEUE - 1) % QUEUE].pad = 0x100u | (unsigned)mods;
    lock_give(&qlock);
}
static int strchr_(const char *s, int c) { for (; *s; s++) if (*s == c) return 1; return 0; }
static int take_queued(struct msg_ *m, int remove) {
    lock_take(&qlock);
    int got = qhead != qtail;
    if (got) { *m = queue[qhead]; if (remove) qhead = (qhead + 1) % QUEUE; }
    lock_give(&qlock);
    if (got && remove && (m->message == WM_KEYDOWN || m->message == WM_KEYUP)) msg_mods = m->pad & 0x100 ? (int)(m->pad & 7) : -1;
    if (got) m->pad = 0;
    return got;
}

/* Timers */
struct timer { int used; HANDLE hwnd; u64 id; unsigned ms; long due; void *proc; };
#define MAX_TIMERS 64
static struct timer timers[MAX_TIMERS];
static unsigned next_timer_id = 0x7000;
static void kill_timers_of(HANDLE h) { for (int i = 0; i < MAX_TIMERS; i++) if (timers[i].used && timers[i].hwnd == h) timers[i].used = 0; }
static WINAPI u64 SetTimer(HANDLE h, u64 id, unsigned ms, void *proc) {
    if (ms < 10) ms = 10;
    if (!h) id = next_timer_id++;
    int at = -1;
    for (int i = 0; i < MAX_TIMERS; i++) if (timers[i].used && timers[i].hwnd == h && timers[i].id == id) at = i;
    for (int i = 0; i < MAX_TIMERS && at < 0; i++) if (!timers[i].used) at = i;
    if (at < 0) { k32_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return 0; }
    struct timer *t = &timers[at];
    t->used = 1; t->hwnd = h; t->id = id; t->ms = ms; t->due = uptime_ms() + ms; t->proc = proc;
    return id ? id : 1;
}
static WINAPI BOOL KillTimer(HANDLE h, u64 id) {
    for (int i = 0; i < MAX_TIMERS; i++) if (timers[i].used && timers[i].hwnd == h && timers[i].id == id) { timers[i].used = 0; return 1; }
    return 0;
}

/* Crimson's keys as Windows' virtual-key codes, and the character (or 0).
   Shifted keys give their key's code ('*' is Shift+8 on a US keyboard). */
static void key_codes(int k, unsigned *vk, unsigned *ch) {
    *ch = 0;
    switch (k) {
        case '\n': case '\r': *vk = 0x0D; *ch = '\r'; return;
        case '\b': case 127: *vk = 0x08; *ch = 8; return;
        case '\t': *vk = 0x09; *ch = 9; return;
        case 0x1B: *vk = 0x1B; *ch = 0x1B; return;
        case 0x84: *vk = 0x26; return;  case 0x85: *vk = 0x28; return;   /* up, down */
        case 0x86: *vk = 0x25; return;  case 0x87: *vk = 0x27; return;   /* left, right */
        case 0x88: *vk = 0x24; return;  case 0x89: *vk = 0x23; return;   /* home, end */
        case 0x8A: *vk = 0x2E; return;                                   /* delete */
        case 0x80: *vk = 0x21; return;  case 0x81: *vk = 0x22; return;   /* page up, down */
    }
    if (k >= 1 && k <= 26) { *vk = 'A' + k - 1; *ch = (unsigned)k; return; }   /* Ctrl+letter */
    if (k >= 'a' && k <= 'z') { *vk = (unsigned)k - 32; *ch = (unsigned)k; return; }
    if (k >= 'A' && k <= 'Z') { *vk = (unsigned)k; *ch = (unsigned)k; return; }
    if (k >= '0' && k <= '9') { *vk = (unsigned)k; *ch = (unsigned)k; return; }
    if (k == ' ') { *vk = 0x20; *ch = ' '; return; }
    static const char shifted_digits[] = ")!@#$%^&*(";
    for (int i = 0; i < 10; i++) if (shifted_digits[i] == k) { *vk = '0' + (unsigned)i; *ch = (unsigned)k; return; }
    static const char oem[] = ";=,-./`[\\]':+<_>?~{|}\"";
    static const unsigned oem_vk[] = { 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF, 0xC0, 0xDB, 0xDC, 0xDD, 0xDE,
                                       0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF, 0xC0, 0xDB, 0xDC, 0xDD, 0xDE };
    for (int i = 0; oem[i]; i++) if (oem[i] == k) { *vk = oem_vk[i]; *ch = (unsigned)k; return; }
    *vk = 0; *ch = k >= 32 && k < 127 ? (unsigned)k : 0;
}

/* The top-level window showing as Crimson window n. */
static struct wnd *top_of_crimson(int n) {
    for (int i = 0; i < MAX_WND; i++)
        if (wnds[i].used && !wnds[i].destroyed && !wnds[i].parent && wnds[i].crimson == n) return &wnds[i];
    return 0;
}
/* The deepest visible child under (x, y) of w's client area; *lx, *ly become its own. */
static struct wnd *hit(struct wnd *w, int x, int y, int *lx, int *ly) {
    for (;;) {
        struct wnd *found = 0;
        for (struct wnd *c = wnd_next_child(w, 0); c; c = wnd_next_child(w, c))
            if (c->visible && x >= c->x && y >= c->y && x < c->x + c->ww && y < c->y + c->wh) found = c;   /* (the last: on top) */
        if (!found) { *lx = x; *ly = y; return w; }
        x -= found->x; y -= found->y;
        w = found;
    }
}
static int enabled_all(struct wnd *w) { for (; w; w = w->parent) if (!w->enabled) return 0; return 1; }
static int wants_focus(struct wnd *w) {
    if (!w->parent) return 1;
    if (w->cls->builtin) return !(control_dlgcode(w) & DLGC_STATIC);
    return (w->style & WS_TABSTOP) != 0;
}

static long last_click;
static int last_click_x, last_click_y;
static void take_event(const struct event *e) {
    struct wnd *top = top_of_crimson(EVENT_WINDOW(e));
    int kind = EVENT_KIND(e);
    if (!top) {
        if (kind == EVENT_CLOSE && !wnd_quit_pending) { wnd_quit_pending = 1; wnd_quit_code = 0; }
        return;
    }
    if (kind == EVENT_RESIZE) {
        if (top->crimson >= 0 && window_new_size(top->crimson, &top->pic) == 0) {
            for (long i = 0; i < (long)top->pic.width * top->pic.height; i++) top->pic.pixels[i] = C_FACE;
            client_resized(top, top->pic.width, top->pic.height);
            invalidate_children(top);
        }
        return;
    }
    if (!top->enabled) return;                       /* (a modal dialog is open over it) */
    active = top;
    switch (kind) {
        case EVENT_KEY: {
            unsigned vk, ch;
            key_codes(e->key, &vk, &ch);
            struct wnd *t = top->focus && is_descendant(top->focus, top) ? top->focus : top;
            /* The modifiers as they were for this key: from the key itself
               (Ctrl+letter, a capital, a shifted symbol), and what's held. */
            int k = e->key, mods = key_mods();
            if (k >= 1 && k <= 26 && k != '\b' && k != '\t' && k != '\n' && k != '\r') mods |= MOD_CTRL_KEY;
            if ((k >= 'A' && k <= 'Z') || (k > 32 && k < 127 && !(k >= 'a' && k <= 'z') && !(k >= '0' && k <= '9') && !strchr_(";=,-./`[\\]'", k)))
                mods |= MOD_SHIFT_KEY;
            post_msg(t->h, WM_KEYDOWN, vk, 1, ch ? TYPED | ch : 0);
            queue_last_mods(mods);
            post_msg(t->h, WM_KEYUP, vk, (i64)0xC0000001, 0);
            queue_last_mods(mods);
            break;
        }
        case EVENT_MOUSE_DOWN: case EVENT_MOUSE_UP: case EVENT_MOUSE_MOVE: case EVENT_WHEEL: {
            int lx, ly;
            struct wnd *t;
            mouse_x = e->x; mouse_y = e->y;
            if (capture && wnd_top(capture) == top) {
                int ax, ay;
                abs_pos(capture, &ax, &ay);
                t = capture; lx = e->x - ax; ly = e->y - ay;
            } else t = hit(top, e->x, e->y, &lx, &ly);
            if (!enabled_all(t)) break;
            i64 pos = (i64)((u64)(WORD)ly << 16 | (WORD)lx);
            if (kind == EVENT_MOUSE_DOWN) {
                lbutton = 1;
                struct wnd *f = t;
                while (f->parent && !wants_focus(f)) f = f->parent;
                if (f != top->focus) wnd_set_focus(f);
                u64 mk = 1 | (e->key & EVENT_CTRL ? 8 : 0);
                long now = uptime_ms();
                int dbl = (t->cls->style & CS_DBLCLKS) && now - last_click < 500 &&
                          e->x - last_click_x < 5 && last_click_x - e->x < 5 && e->y - last_click_y < 5 && last_click_y - e->y < 5;
                post_msg(t->h, dbl ? WM_LBUTTONDBLCLK : WM_LBUTTONDOWN, mk, pos, 0);
                last_click = dbl ? 0 : now; last_click_x = e->x; last_click_y = e->y;
            } else if (kind == EVENT_MOUSE_UP) {
                lbutton = 0;
                post_msg(t->h, WM_LBUTTONUP, 0, pos, 0);
            } else if (kind == EVENT_MOUSE_MOVE) {
                post_msg(t->h, WM_MOUSEMOVE, (e->key & 1) ? 1 : 0, pos, 0);
            } else {
                post_msg(t->h, WM_MOUSEWHEEL, (u64)(WORD)(short)(-e->key * 120) << 16, pos, 0);
            }
            break;
        }
        case EVENT_CLOSE:
            post_msg(top->h, WM_CLOSE, 0, 0, 0);
            break;
    }
}

/* The next invalid window to paint (parents before children), as a WM_PAINT. */
static int next_paint(struct msg_ *m) {
    struct wnd *best = 0;
    for (int i = 0; i < MAX_WND; i++) {
        struct wnd *w = &wnds[i];
        if (!w->used || w->destroyed || !w->invalid || !shown(w)) continue;
        if (!best || w->order < best->order) best = w;
    }
    if (!best) return 0;
    BYTE *b = (BYTE *)m;
    for (unsigned i = 0; i < sizeof *m; i++) b[i] = 0;
    m->hwnd = best->h; m->message = WM_PAINT; m->time = (DWORD)uptime_ms();
    return 1;
}

/* The next message: 1 = got one (0 = none, when not waiting). */
int wnd_get_message(void *mv, int remove, int wait) {
    struct msg_ *m = mv;
    for (;;) {
        if (take_queued(m, remove)) return 1;
        long now = uptime_ms(), soonest = now + 1000;
        for (int i = 0; i < MAX_TIMERS; i++) {
            struct timer *t = &timers[i];
            if (!t->used) continue;
            if (t->due <= now) {
                post_msg(t->hwnd, WM_TIMER, t->id, (i64)t->proc, 0);
                t->due = now + t->ms;
                take_queued(m, remove);
                return 1;
            }
            if (t->due < soonest) soonest = t->due;
        }
        if (wnd_quit_pending) {
            BYTE *b = (BYTE *)m;
            for (unsigned i = 0; i < sizeof *m; i++) b[i] = 0;
            m->message = WM_QUIT; m->w = (u64)wnd_quit_code; m->time = (DWORD)now;
            if (remove) wnd_quit_pending = 0;
            return 1;
        }
        flush_all();
        if (next_paint(m)) return 1;
        struct event e;
        long wait_ms = wait ? soonest - now : 0;
        if (wait_ms < 0) wait_ms = 0;
        if (wait_ms > 50) wait_ms = 50;                /* (posts from other threads: looked at often) */
        if (wait_event(&e, wait_ms)) { take_event(&e); continue; }
        if (!wait) return 0;
    }
}
int wnd_translate(const void *mv) {
    const struct msg_ *m = mv;
    if (!m || m->message != WM_KEYDOWN || (m->priv & 0xFFFF0000u) != TYPED) return 0;
    struct msg_ c = *m;
    c.message = WM_CHAR; c.w = m->priv & 0xFF; c.priv = 0;
    post_front(&c);
    return 1;
}
i64 wnd_dispatch(const void *mv) {
    const struct msg_ *m = mv;
    if (!m) return 0;
    if (m->message == WM_TIMER && m->l) {
        typedef void (WINAPI *timerproc)(HANDLE, unsigned, u64, DWORD);
        ((timerproc)m->l)(m->hwnd, WM_TIMER, m->w, (DWORD)uptime_ms());
        return 0;
    }
    struct wnd *w = wnd_of(m->hwnd);
    if (!w) return 0;
    i64 r = wnd_send(w, m->message, m->w, m->l);
    if (m->message == WM_PAINT && wnd_of(m->hwnd) && w->invalid) { w->invalid = 0; w->erase = 0; }   /* (it didn't BeginPaint) */
    flush_all();
    return r;
}

static WINAPI BOOL GetMessageA(struct msg_ *m, HANDLE h, unsigned lo, unsigned hi) {
    (void)h; (void)lo; (void)hi;
    if (!m) return -1;
    wnd_get_message(m, 1, 1);
    return m->message != WM_QUIT;
}
#define PM_REMOVE 1
static WINAPI BOOL PeekMessageA(struct msg_ *m, HANDLE h, unsigned lo, unsigned hi, unsigned flags) {
    (void)h; (void)lo; (void)hi;
    struct msg_ tmp;
    return wnd_get_message(m ? m : &tmp, (flags & PM_REMOVE) != 0, 0);
}
static WINAPI BOOL WaitMessage(void) { struct msg_ m; wnd_get_message(&m, 0, 1); return 1; }
static WINAPI BOOL TranslateMessage(const struct msg_ *m) { return wnd_translate(m); }
static WINAPI i64 DispatchMessageA(const struct msg_ *m) { return wnd_dispatch(m); }
static WINAPI void PostQuitMessage(int code) { wnd_quit_pending = 1; wnd_quit_code = code; }
static WINAPI BOOL PostMessageA(HANDLE h, unsigned m, u64 w, i64 l) {
    if (h && !wnd_of(h)) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    post_msg(h, m, w, l, 0);
    return 1;
}
static WINAPI BOOL PostThreadMessageA(DWORD tid, unsigned m, u64 w, i64 l) { (void)tid; post_msg(0, m, w, l, 0); return 1; }
static WINAPI i64 SendMessageA(HANDLE h, unsigned m, u64 w, i64 l) { return wnd_send_as(wnd_of(h), m, w, l, 0); }
static WINAPI i64 SendMessageW(HANDLE h, unsigned m, u64 w, i64 l) { return wnd_send_as(wnd_of(h), m, w, l, 1); }
static WINAPI i64 CallWindowProcA(wndproc p, HANDLE h, unsigned m, u64 w, i64 l) { return p ? p(h, m, w, l) : 0; }
static WINAPI long GetMessageTime(void) { return (long)uptime_ms(); }
static WINAPI DWORD GetMessagePos(void) { return (DWORD)(WORD)mouse_x | (DWORD)(WORD)mouse_y << 16; }

/* ---------- Text, both ways ---------- */
void wnd_text_set(struct wnd *w, const void *s, int wide) {
    TEXT_FROM(s, wide, w->text);
    if (!w->parent && w->crimson >= 0) window_retitle(w->crimson, w->text[0] ? w->text : win_program);
}
long wnd_text_get(const char *utf8, void *buf, long room, int wide) {
    if (!buf || room <= 0) return 0;
    if (wide) {
        long n = win_utf8_to_utf16(utf8, -1, (WORD *)buf, room);
        if (n < 0) { ((WORD *)buf)[room - 1] = 0; return room - 1; }
        return n - 1;
    }
    scopy((char *)buf, utf8, room);
    return slen((char *)buf);
}
long wnd_text_len(const char *utf8, int wide) { return wide ? win_utf8_to_utf16(utf8, -1, 0, 0) - 1 : slen(utf8); }

/* ---------- What happens when the program doesn't handle a message ---------- */
static i64 def_proc(HANDLE h, unsigned m, u64 wp, i64 lp) {
    struct wnd *w = wnd_of(h);
    if (!w) return 0;
    switch (m) {
        case WM_NCCREATE: return 1;
        case WM_CLOSE: wnd_destroy(w); return 0;
        case WM_ERASEBKGND: {
            unsigned c;
            if (!w->cls || !gdi_brush_color(w->cls->brush, &c)) return 0;
            LONG rc[4] = { 0, 0, w->cw, w->ch };
            gdi_fill((HANDLE)wp, rc, c);
            return 1;
        }
        case WM_PAINT: { struct paintstruct ps; BeginPaint(h, &ps); EndPaint(h, &ps); return 0; }
        case WM_SETTEXT: wnd_text_set(w, (const void *)lp, w->unicode); if (w->parent) wnd_invalidate(w, 1); return 1;
        case WM_GETTEXT: return wnd_text_get(w->text, (void *)lp, (long)wp, w->unicode);
        case WM_GETTEXTLENGTH: return wnd_text_len(w->text, w->unicode);
        case WM_SETFONT: w->font = (HANDLE)wp; if (lp) wnd_invalidate(w, 1); return 0;
        case WM_GETFONT: return (i64)w->font;
        case WM_NCHITTEST: return 1;                     /* HTCLIENT */
        case WM_SYSCOMMAND: if ((wp & 0xFFF0) == 0xF060) wnd_send(w, WM_CLOSE, 0, 0); return 0;
        case WM_MOUSEWHEEL: if (w->parent) return wnd_send(w->parent, m, wp, lp); return 0;   /* (passed up, as Windows does) */
    }
    return 0;
}
static WINAPI i64 DefWindowProcA(HANDLE h, unsigned m, u64 w, i64 l) { return def_proc(h, m, w, l); }
i64 wnd_def(HANDLE h, unsigned m, u64 wp, i64 lp) { return def_proc(h, m, wp, lp); }   /* (controls.c, dialog.c) */
struct wnd *wnd_capture_set(struct wnd *w) { struct wnd *old = capture; capture = w; return old; }
struct wnd *wnd_activate(struct wnd *w) { struct wnd *old = active; active = w; return old; }

/* A program talking to a window made the other way (A or W): the text in
   the common text messages is turned into the window's kind, and back. */
static int text_in(unsigned m) {
    return m == WM_SETTEXT || m == 0x180 || m == 0x181 || m == 0x18C || m == 0x18F || m == 0x1A2 || m == 0xC2;   /* LB_ADD/INSERT/SELECT/FIND(EXACT), EM_REPLACESEL */
}
i64 wnd_send_as(struct wnd *w, unsigned m, u64 wp, i64 lp, int wide) {
    if (!w) return 0;
    if (wide == w->unicode || !lp) return wnd_send(w, m, wp, lp);
    if (text_in(m)) {
        char *n = 0;
        WORD *ws = 0;
        i64 arg;
        if (wide) arg = (i64)(n = win_narrow((const WORD *)lp));
        else {
            long len = win_utf8_to_utf16((const char *)lp, -1, 0, 0);
            ws = len > 0 ? malloc(2 * len) : 0;
            if (ws) win_utf8_to_utf16((const char *)lp, -1, ws, len);
            arg = (i64)ws;
        }
        i64 r = wnd_send(w, m, wp, arg);
        free(n); free(ws);
        return r;
    }
    if (m == WM_GETTEXT || m == 0x189) {                 /* WM_GETTEXT, LB_GETTEXT */
        long room = m == WM_GETTEXT ? (long)wp : 4096;
        if (room <= 0) return 0;
        BYTE *tmp = malloc(room * 4 + 4);
        if (!tmp) return 0;
        i64 r = wnd_send(w, m, m == WM_GETTEXT ? (u64)room * 2 : wp, (i64)tmp);
        if (r < 0) { free(tmp); return r; }
        if (wide) {                                      /* the window's UTF-8 -> the caller's UTF-16 */
            ((char *)tmp)[r] = 0;
            long k = win_utf8_to_utf16((const char *)tmp, -1, (WORD *)lp, room);
            r = k < 0 ? room - 1 : k - 1;
            if (k < 0) ((WORD *)lp)[room - 1] = 0;
        } else {
            ((WORD *)tmp)[r] = 0;
            long k = win_utf16_to_utf8((const WORD *)tmp, -1, (char *)lp, room);
            r = k < 0 ? 0 : k;
            if (k < 0) ((char *)lp)[0] = 0;
        }
        free(tmp);
        return r;
    }
    return wnd_send(w, m, wp, lp);
}

/* ---------- Focus, activation, capture ---------- */
void wnd_set_focus(struct wnd *w) {
    if (!w) return;
    struct wnd *top = wnd_top(w);
    struct wnd *old = top->focus;
    if (old == w) return;
    top->focus = w;
    active = top;
    if (old && wnd_of(old->h)) wnd_send(old, WM_KILLFOCUS, (u64)w->h, 0);
    wnd_send(w, WM_SETFOCUS, old ? (u64)old->h : 0, 0);
}
static WINAPI HANDLE GetFocus(void) { return active && active->focus ? active->focus->h : active ? active->h : 0; }
static WINAPI HANDLE SetFocus(HANDLE h) {
    HANDLE old = GetFocus();
    struct wnd *w = wnd_of(h);
    if (w) wnd_set_focus(w);
    return old;
}
static WINAPI HANDLE GetActiveWindow(void) { return active ? active->h : 0; }
static WINAPI HANDLE SetActiveWindow(HANDLE h) { HANDLE old = GetActiveWindow(); struct wnd *w = wnd_of(h); if (w) active = wnd_top(w); return old; }
static WINAPI HANDLE GetForegroundWindow(void) { return GetActiveWindow(); }
static WINAPI BOOL SetForegroundWindow(HANDLE h) { struct wnd *w = wnd_of(h); if (w) active = wnd_top(w); return w != 0; }
static WINAPI BOOL BringWindowToTop(HANDLE h) { return wnd_of(h) != 0; }
static WINAPI HANDLE SetCapture(HANDLE h) { HANDLE old = capture ? capture->h : 0; capture = wnd_of(h); return old; }
static WINAPI BOOL ReleaseCapture(void) { capture = 0; return 1; }
static WINAPI HANDLE GetCapture(void) { return capture ? capture->h : 0; }
static WINAPI BOOL EnableWindow(HANDLE h, BOOL on) {
    struct wnd *w = wnd_of(h);
    if (!w) return 0;
    int was_disabled = !w->enabled;
    w->enabled = on != 0;
    if (was_disabled == !w->enabled) return was_disabled;
    if (on) w->style &= ~WS_DISABLED; else w->style |= WS_DISABLED;
    wnd_send(w, WM_ENABLE, on != 0, 0);
    if (w->parent) wnd_invalidate(w, 1);
    return was_disabled;
}
static WINAPI BOOL IsWindowEnabled(HANDLE h) { struct wnd *w = wnd_of(h); return w && w->enabled; }

/* GetKeyState: the mouse button and the modifier keys (Crimson knows those). */
static short key_state(int vk) {
    int mods = msg_mods >= 0 ? msg_mods | key_mods() : key_mods();
    switch (vk) {
        case 0x01: return lbutton ? (short)0x8000 : 0;
        case 0x10: case 0xA0: case 0xA1: return mods & MOD_SHIFT_KEY ? (short)0x8000 : 0;
        case 0x11: case 0xA2: case 0xA3: return mods & MOD_CTRL_KEY ? (short)0x8000 : 0;
        case 0x12: case 0xA4: case 0xA5: return mods & MOD_ALT_KEY ? (short)0x8000 : 0;
    }
    return 0;
}
static WINAPI short GetKeyState(int vk) { return key_state(vk); }
static WINAPI short GetAsyncKeyState(int vk) { return key_state(vk); }

/* ---------- Sizes, places and the rest ---------- */
static WINAPI int GetSystemMetrics(int i) {
    switch (i) {
        case 0: case 16: return 1280;  case 1: return 720;  case 17: return 720 - 31;   /* screen, full screen */
        case 2: case 3: return 17;     case 4: return 23;   case 5: case 6: return 1;
        case 7: case 8: case 32: case 33: return 8;                         /* frames */
        case 11: case 12: case 13: case 14: return 32;                      /* icon, cursor */
        case 15: return 20;            case 36: case 37: return 4;          /* menu, double-click */
        case 43: return 3;             case 49: case 50: return 16;         /* buttons, small icon */
        case 92: return 0;
    }
    return 0;
}
static WINAPI BOOL AdjustWindowRectEx(LONG *rc, DWORD style, BOOL menu, DWORD ex) {
    (void)menu; (void)ex;
    if (!rc) return 0;
    int fw = frame_side(style), ft = frame_top(style);
    rc[0] -= fw; rc[1] -= ft; rc[2] += fw; rc[3] += fw;
    return 1;
}
static WINAPI BOOL AdjustWindowRect(LONG *rc, DWORD style, BOOL menu) { return AdjustWindowRectEx(rc, style, menu, 0); }
static WINAPI BOOL GetClientRect(HANDLE h, LONG *rc) {
    struct wnd *w = wnd_of(h);
    if (!w || !rc) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    rc[0] = 0; rc[1] = 0; rc[2] = w->cw; rc[3] = w->ch;
    return 1;
}
/* Screen positions: Crimson places windows itself, so a top-level window's
   is where the program said (or Crimson's default); a child's follows. */
static void screen_origin(struct wnd *w, int *x, int *y) {
    struct wnd *top = wnd_top(w);
    int ax, ay;
    abs_pos(w, &ax, &ay);
    *x = top->x + frame_side(top->style) + ax;
    *y = top->y + frame_top(top->style) + ay;
}
static WINAPI BOOL GetWindowRect(HANDLE h, LONG *rc) {
    struct wnd *w = wnd_of(h);
    if (!w || !rc) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    if (!w->parent) { rc[0] = w->x; rc[1] = w->y; rc[2] = w->x + w->ww; rc[3] = w->y + w->wh; return 1; }
    int x, y;
    screen_origin(w, &x, &y);
    rc[0] = x; rc[1] = y; rc[2] = x + w->ww; rc[3] = y + w->wh;
    return 1;
}
static WINAPI BOOL ClientToScreen(HANDLE h, LONG *pt) {
    struct wnd *w = wnd_of(h);
    if (!w || !pt) return 0;
    int x, y; screen_origin(w, &x, &y);
    pt[0] += x; pt[1] += y;
    return 1;
}
static WINAPI BOOL ScreenToClient(HANDLE h, LONG *pt) {
    struct wnd *w = wnd_of(h);
    if (!w || !pt) return 0;
    int x, y; screen_origin(w, &x, &y);
    pt[0] -= x; pt[1] -= y;
    return 1;
}
static WINAPI int MapWindowPoints(HANDLE from, HANDLE to, LONG *pts, unsigned n) {
    int fx = 0, fy = 0, tx = 0, ty = 0;
    struct wnd *a = wnd_of(from), *b = wnd_of(to);
    if (a) screen_origin(a, &fx, &fy);
    if (b) screen_origin(b, &tx, &ty);
    for (unsigned i = 0; pts && i < n; i++) { pts[2 * i] += fx - tx; pts[2 * i + 1] += fy - ty; }
    return (int)(WORD)(fx - tx) | (int)(WORD)(fy - ty) << 16;
}
static WINAPI BOOL GetCursorPos(LONG *pt) {
    if (!pt) return 0;
    pt[0] = mouse_x; pt[1] = mouse_y;
    if (active) ClientToScreen(active->h, pt);
    return 1;
}
static WINAPI BOOL SetCursorPos(int x, int y) { (void)x; (void)y; return 1; }
/* A child moves and resizes in its parent. A top-level window keeps
   Crimson's size and place (you control those), but remembers where the
   program wanted it. */
static WINAPI BOOL SetWindowPos(HANDLE h, HANDLE after, int x, int y, int cx, int cy, unsigned flags) {
    (void)after;
    struct wnd *w = wnd_of(h);
    if (!w) return 0;
    if (w->parent) {
        wnd_invalidate(w->parent, 1);
        invalidate_children(w->parent);
        if (!(flags & 2)) { w->x = x; w->y = y; }
        if (!(flags & 1)) {
            w->ww = cx < 0 ? 0 : cx; w->wh = cy < 0 ? 0 : cy; w->cw = w->ww; w->ch = w->wh;
            wnd_send(w, WM_SIZE, 0, (i64)((u64)(WORD)w->ch << 16 | (WORD)w->cw));
        }
        wnd_invalidate(w, 1);
    } else if (!(flags & 2)) { w->x = x; w->y = y; }
    if (flags & 0x40) wnd_show(w, 1);                                   /* SWP_SHOWWINDOW */
    if (flags & 0x80) wnd_show(w, 0);                                   /* SWP_HIDEWINDOW */
    return 1;
}
static WINAPI BOOL MoveWindow(HANDLE h, int x, int y, int w, int hh, BOOL repaint) { (void)repaint; return SetWindowPos(h, 0, x, y, w, hh, 0); }
static WINAPI BOOL SetWindowTextA(HANDLE h, const char *t) { return (BOOL)wnd_send_as(wnd_of(h), WM_SETTEXT, 0, (i64)t, 0); }
static WINAPI BOOL SetWindowTextW(HANDLE h, const WORD *t) { return (BOOL)wnd_send_as(wnd_of(h), WM_SETTEXT, 0, (i64)t, 1); }
static WINAPI int GetWindowTextA(HANDLE h, char *buf, int n) { return (int)wnd_send_as(wnd_of(h), WM_GETTEXT, (u64)n, (i64)buf, 0); }
static WINAPI int GetWindowTextW(HANDLE h, WORD *buf, int n) { return (int)wnd_send_as(wnd_of(h), WM_GETTEXT, (u64)n, (i64)buf, 1); }
static WINAPI int GetWindowTextLengthA(HANDLE h) { struct wnd *w = wnd_of(h); return w ? (int)wnd_send(w, WM_GETTEXTLENGTH, 0, 0) : 0; }

#define GWLP_WNDPROC (-4)
#define GWLP_HINSTANCE (-6)
#define GWLP_HWNDPARENT (-8)
#define GWLP_ID (-12)
#define GWL_STYLE (-16)
#define GWL_EXSTYLE (-20)
#define GWLP_USERDATA (-21)
#define DWLP_MSGRESULT 0
#define DWLP_DLGPROC 8
#define DWLP_USER 16
static WINAPI i64 GetWindowLongPtrA(HANDLE h, int i) {
    struct wnd *w = wnd_of(h);
    if (!w) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    switch (i) {
        case GWLP_WNDPROC: return (i64)w->proc;
        case GWLP_HINSTANCE: return (i64)win_image;
        case GWLP_HWNDPARENT: return (i64)(w->parent ? w->parent->h : w->owner ? w->owner->h : 0);
        case GWLP_ID: return (i64)w->id;
        case GWL_STYLE: return w->style | (w->visible ? WS_VISIBLE : 0);
        case GWL_EXSTYLE: return w->exstyle;
        case GWLP_USERDATA: return (i64)w->userdata;
    }
    if (w->is_dialog) {
        if (i == DWLP_MSGRESULT) return w->msgresult;
        if (i == DWLP_DLGPROC) return (i64)w->dlgproc;
        if (i == DWLP_USER) return w->dlguser;
    }
    if (i >= 0 && i + 8 <= w->cls->extra && i + 8 <= 256) return *(i64 *)(w->extra + i);
    if (i >= 0 && i + 4 <= w->cls->extra && i + 4 <= 256) return *(LONG *)(w->extra + i);
    k32_set_last_error(1413);                                         /* ERROR_INVALID_INDEX */
    return 0;
}
static WINAPI i64 SetWindowLongPtrA(HANDLE h, int i, i64 v) {
    struct wnd *w = wnd_of(h);
    if (!w) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    i64 old = GetWindowLongPtrA(h, i);
    switch (i) {
        case GWLP_WNDPROC: if (v) w->proc = (wndproc)v; return old;
        case GWLP_ID: w->id = (u64)v; return old;
        case GWL_STYLE: w->style = (DWORD)v & ~WS_VISIBLE; return old;
        case GWL_EXSTYLE: w->exstyle = (DWORD)v; return old;
        case GWLP_USERDATA: w->userdata = (u64)v; return old;
    }
    if (w->is_dialog) {
        if (i == DWLP_MSGRESULT) { w->msgresult = v; return old; }
        if (i == DWLP_DLGPROC) { w->dlgproc = (void *)v; return old; }
        if (i == DWLP_USER) { w->dlguser = v; return old; }
    }
    if (i >= 0 && i + 8 <= w->cls->extra && i + 8 <= 256) { *(i64 *)(w->extra + i) = v; return old; }
    if (i >= 0 && i + 4 <= w->cls->extra && i + 4 <= 256) { *(LONG *)(w->extra + i) = (LONG)v; return old; }
    k32_set_last_error(1413);
    return 0;
}
static WINAPI LONG GetWindowLongA(HANDLE h, int i) { return (LONG)GetWindowLongPtrA(h, i); }
static WINAPI LONG SetWindowLongA(HANDLE h, int i, LONG v) { return (LONG)SetWindowLongPtrA(h, i, v); }

static WINAPI BOOL IsWindow(HANDLE h) { return wnd_of(h) != 0; }
static WINAPI BOOL IsWindowVisible(HANDLE h) { struct wnd *w = wnd_of(h); return w && shown(w); }
static WINAPI BOOL IsChild(HANDLE parent, HANDLE h) { struct wnd *p = wnd_of(parent), *w = wnd_of(h); return p && w && w != p && is_descendant(w, p); }
static WINAPI BOOL IsIconic(HANDLE h) { (void)h; return 0; }
static WINAPI BOOL IsZoomed(HANDLE h) { (void)h; return 0; }
static WINAPI HANDLE GetDesktopWindow(void) { return (HANDLE)0x10001; }
static WINAPI HANDLE GetParent(HANDLE h) { struct wnd *w = wnd_of(h); return w ? (w->parent ? w->parent->h : w->owner ? w->owner->h : 0) : 0; }
static WINAPI HANDLE GetAncestor(HANDLE h, unsigned how) {
    struct wnd *w = wnd_of(h);
    if (!w) return 0;
    if (how == 1) return w->parent ? w->parent->h : (HANDLE)0x10001;   /* GA_PARENT */
    return wnd_top(w)->h;                                              /* GA_ROOT, GA_ROOTOWNER */
}
static WINAPI int GetDlgCtrlID(HANDLE h) { struct wnd *w = wnd_of(h); return w ? (int)w->id : 0; }
/* GetWindow: GW_HWNDNEXT 2, GW_HWNDPREV 3, GW_OWNER 4, GW_CHILD 5. */
static WINAPI HANDLE GetWindow(HANDLE h, unsigned cmd) {
    struct wnd *w = wnd_of(h), *r = 0;
    if (!w) return 0;
    if (cmd == 5) r = wnd_next_child(w, 0);
    else if (cmd == 4) r = w->owner;
    else if (cmd == 2 && w->parent) r = wnd_next_child(w->parent, w);
    else if (cmd == 3 && w->parent) {
        for (struct wnd *c = wnd_next_child(w->parent, 0); c && c != w; c = wnd_next_child(w->parent, c)) r = c;
    }
    return r ? r->h : 0;
}
static WINAPI BOOL EnumChildWindows(HANDLE parent, BOOL (WINAPI *fn)(HANDLE, i64), i64 arg) {
    struct wnd *p = wnd_of(parent);
    if (!p || !fn) return 0;
    for (struct wnd *c = wnd_next_child(p, 0); c; c = wnd_next_child(p, c)) if (!fn(c->h, arg)) break;
    return 1;
}
static WINAPI int GetClassNameA(HANDLE h, char *buf, int n) {
    struct wnd *w = wnd_of(h);
    if (!w || !buf || n <= 0) return 0;
    scopy(buf, w->cls->name, n);
    return (int)slen(buf);
}
static WINAPI HANDLE FindWindowA(const char *cls, const char *title) {
    for (int i = 0; i < MAX_WND; i++) {
        struct wnd *w = &wnds[i];
        if (!w->used || w->destroyed || w->parent) continue;
        if (cls && (u64)cls >= 0x10000 && !win_same_nocase(w->cls->name, cls)) continue;
        if (title && !win_same_nocase(w->text, title)) continue;
        return w->h;
    }
    return 0;
}
static WINAPI HANDLE LoadCursorA(HANDLE i, const void *n) { (void)i; (void)n; return (HANDLE)0x50001; }
static WINAPI HANDLE LoadIconA(HANDLE i, const void *n) { (void)i; (void)n; return (HANDLE)0x50002; }
static WINAPI HANDLE LoadImageA(HANDLE i, const void *n, unsigned t, int w, int h, unsigned f) { (void)i; (void)n; (void)t; (void)w; (void)h; (void)f; return (HANDLE)0x50003; }
static WINAPI HANDLE SetCursor(HANDLE c) { (void)c; return (HANDLE)0x50001; }
static int cursor_count;
static WINAPI int ShowCursor(BOOL show) { return show ? ++cursor_count : --cursor_count; }
static WINAPI BOOL DestroyIcon(HANDLE h) { (void)h; return 1; }
static WINAPI BOOL DestroyCursor(HANDLE h) { (void)h; return 1; }
static WINAPI BOOL SetProcessDPIAware(void) { return 1; }
static WINAPI BOOL SetProcessDpiAwarenessContext(HANDLE c) { (void)c; return 1; }
static WINAPI unsigned GetDpiForWindow(HANDLE h) { (void)h; return 96; }
static WINAPI HANDLE LoadAcceleratorsA(HANDLE i, const void *n) { (void)i; (void)n; return (HANDLE)0x50004; }
static WINAPI int TranslateAcceleratorA(HANDLE h, HANDLE a, struct msg_ *m) { (void)h; (void)a; (void)m; return 0; }

/* Rectangles: LONG left, top, right, bottom. */
static WINAPI BOOL SetRect(LONG *r, int l, int t, int rr, int b) { if (!r) return 0; r[0] = l; r[1] = t; r[2] = rr; r[3] = b; return 1; }
static WINAPI BOOL SetRectEmpty(LONG *r) { return SetRect(r, 0, 0, 0, 0); }
static WINAPI BOOL CopyRect(LONG *d, const LONG *s) { if (!d || !s) return 0; for (int i = 0; i < 4; i++) d[i] = s[i]; return 1; }
static WINAPI BOOL InflateRect(LONG *r, int dx, int dy) { if (!r) return 0; r[0] -= dx; r[1] -= dy; r[2] += dx; r[3] += dy; return 1; }
static WINAPI BOOL OffsetRect(LONG *r, int dx, int dy) { if (!r) return 0; r[0] += dx; r[1] += dy; r[2] += dx; r[3] += dy; return 1; }
static WINAPI BOOL IsRectEmpty(const LONG *r) { return !r || r[0] >= r[2] || r[1] >= r[3]; }
static WINAPI BOOL PtInRect(const LONG *r, u64 pt) {
    LONG x = (LONG)(pt & 0xFFFFFFFF), y = (LONG)(pt >> 32);
    return r && x >= r[0] && x < r[2] && y >= r[1] && y < r[3];
}
static WINAPI BOOL IntersectRect(LONG *d, const LONG *a, const LONG *b) {
    if (!d || !a || !b) return 0;
    LONG l = a[0] > b[0] ? a[0] : b[0], t = a[1] > b[1] ? a[1] : b[1], r = a[2] < b[2] ? a[2] : b[2], bb = a[3] < b[3] ? a[3] : b[3];
    if (l >= r || t >= bb) { SetRectEmpty(d); return 0; }
    return SetRect(d, l, t, r, bb);
}

/* wsprintf: Windows' own small printf (at most 1024 characters). */
struct wbuf { char *buf; int used; };
static void put_w(void *ctx, const char *s, int n) {
    struct wbuf *b = ctx;
    for (int i = 0; i < n; i++) if (b->used < 1023) b->buf[b->used++] = s[i];
}
static WINAPI int wvsprintfA(char *out, const char *fmt, char *ap) {
    if (!out || !fmt) return 0;
    struct wbuf b = { out, 0 };
    win_format(put_w, &b, fmt, ap);
    out[b.used] = 0;
    return b.used;
}
static WINAPI int wsprintfA(char *out, const char *fmt, ...) {
    __builtin_ms_va_list ap;
    __builtin_ms_va_start(ap, fmt);
    int n = wvsprintfA(out, fmt, (char *)ap);
    __builtin_ms_va_end(ap);
    return n;
}

static const struct win_export list[] = {
    { "user32", "AdjustWindowRect",       (void *)AdjustWindowRect },
    { "user32", "AdjustWindowRectEx",     (void *)AdjustWindowRectEx },
    { "user32", "BeginPaint",             (void *)BeginPaint },
    { "user32", "BringWindowToTop",       (void *)BringWindowToTop },
    { "user32", "CallWindowProcA",        (void *)CallWindowProcA },
    { "user32", "CallWindowProcW",        (void *)CallWindowProcA },
    { "user32", "ClientToScreen",         (void *)ClientToScreen },
    { "user32", "CopyRect",               (void *)CopyRect },
    { "user32", "CreateWindowExA",        (void *)CreateWindowExA },
    { "user32", "CreateWindowExW",        (void *)CreateWindowExW },
    { "user32", "DefWindowProcA",         (void *)DefWindowProcA },
    { "user32", "DefWindowProcW",         (void *)DefWindowProcA },
    { "user32", "DestroyCursor",          (void *)DestroyCursor },
    { "user32", "DestroyIcon",            (void *)DestroyIcon },
    { "user32", "DestroyWindow",          (void *)DestroyWindow },
    { "user32", "DispatchMessageA",       (void *)DispatchMessageA },
    { "user32", "DispatchMessageW",       (void *)DispatchMessageA },
    { "user32", "EnableWindow",           (void *)EnableWindow },
    { "user32", "EndPaint",               (void *)EndPaint },
    { "user32", "EnumChildWindows",       (void *)EnumChildWindows },
    { "user32", "FindWindowA",            (void *)FindWindowA },
    { "user32", "GetActiveWindow",        (void *)GetActiveWindow },
    { "user32", "GetAncestor",            (void *)GetAncestor },
    { "user32", "GetAsyncKeyState",       (void *)GetAsyncKeyState },
    { "user32", "GetCapture",             (void *)GetCapture },
    { "user32", "GetClassInfoExA",        (void *)GetClassInfoExA },
    { "user32", "GetClassNameA",          (void *)GetClassNameA },
    { "user32", "GetClientRect",          (void *)GetClientRect },
    { "user32", "GetCursorPos",           (void *)GetCursorPos },
    { "user32", "GetDC",                  (void *)GetDC },
    { "user32", "GetDesktopWindow",       (void *)GetDesktopWindow },
    { "user32", "GetDlgCtrlID",           (void *)GetDlgCtrlID },
    { "user32", "GetDpiForWindow",        (void *)GetDpiForWindow },
    { "user32", "GetFocus",               (void *)GetFocus },
    { "user32", "GetForegroundWindow",    (void *)GetForegroundWindow },
    { "user32", "GetKeyState",            (void *)GetKeyState },
    { "user32", "GetMessageA",            (void *)GetMessageA },
    { "user32", "GetMessagePos",          (void *)GetMessagePos },
    { "user32", "GetMessageTime",         (void *)GetMessageTime },
    { "user32", "GetMessageW",            (void *)GetMessageA },
    { "user32", "GetParent",              (void *)GetParent },
    { "user32", "GetSystemMetrics",       (void *)GetSystemMetrics },
    { "user32", "GetUpdateRect",          (void *)GetUpdateRect },
    { "user32", "GetWindow",              (void *)GetWindow },
    { "user32", "GetWindowDC",            (void *)GetWindowDC },
    { "user32", "GetWindowLongA",         (void *)GetWindowLongA },
    { "user32", "GetWindowLongPtrA",      (void *)GetWindowLongPtrA },
    { "user32", "GetWindowLongPtrW",      (void *)GetWindowLongPtrA },
    { "user32", "GetWindowLongW",         (void *)GetWindowLongA },
    { "user32", "GetWindowRect",          (void *)GetWindowRect },
    { "user32", "GetWindowTextA",         (void *)GetWindowTextA },
    { "user32", "GetWindowTextLengthA",   (void *)GetWindowTextLengthA },
    { "user32", "GetWindowTextLengthW",   (void *)GetWindowTextLengthA },
    { "user32", "GetWindowTextW",         (void *)GetWindowTextW },
    { "user32", "InflateRect",            (void *)InflateRect },
    { "user32", "IntersectRect",          (void *)IntersectRect },
    { "user32", "InvalidateRect",         (void *)InvalidateRect },
    { "user32", "IsChild",                (void *)IsChild },
    { "user32", "IsIconic",               (void *)IsIconic },
    { "user32", "IsRectEmpty",            (void *)IsRectEmpty },
    { "user32", "IsWindow",               (void *)IsWindow },
    { "user32", "IsWindowEnabled",        (void *)IsWindowEnabled },
    { "user32", "IsWindowVisible",        (void *)IsWindowVisible },
    { "user32", "IsZoomed",               (void *)IsZoomed },
    { "user32", "KillTimer",              (void *)KillTimer },
    { "user32", "LoadAcceleratorsA",      (void *)LoadAcceleratorsA },
    { "user32", "LoadCursorA",            (void *)LoadCursorA },
    { "user32", "LoadCursorW",            (void *)LoadCursorA },
    { "user32", "LoadIconA",              (void *)LoadIconA },
    { "user32", "LoadIconW",              (void *)LoadIconA },
    { "user32", "LoadImageA",             (void *)LoadImageA },
    { "user32", "LoadImageW",             (void *)LoadImageA },
    { "user32", "MapWindowPoints",        (void *)MapWindowPoints },
    { "user32", "MoveWindow",             (void *)MoveWindow },
    { "user32", "OffsetRect",             (void *)OffsetRect },
    { "user32", "PeekMessageA",           (void *)PeekMessageA },
    { "user32", "PeekMessageW",           (void *)PeekMessageA },
    { "user32", "PostMessageA",           (void *)PostMessageA },
    { "user32", "PostMessageW",           (void *)PostMessageA },
    { "user32", "PostQuitMessage",        (void *)PostQuitMessage },
    { "user32", "PostThreadMessageA",     (void *)PostThreadMessageA },
    { "user32", "PostThreadMessageW",     (void *)PostThreadMessageA },
    { "user32", "PtInRect",               (void *)PtInRect },
    { "user32", "RedrawWindow",           (void *)RedrawWindow },
    { "user32", "RegisterClassA",         (void *)RegisterClassA },
    { "user32", "RegisterClassExA",       (void *)RegisterClassExA },
    { "user32", "RegisterClassExW",       (void *)RegisterClassExW },
    { "user32", "RegisterClassW",         (void *)RegisterClassW },
    { "user32", "ReleaseCapture",         (void *)ReleaseCapture },
    { "user32", "ReleaseDC",              (void *)ReleaseDC },
    { "user32", "ScreenToClient",         (void *)ScreenToClient },
    { "user32", "SendMessageA",           (void *)SendMessageA },
    { "user32", "SendMessageW",           (void *)SendMessageW },
    { "user32", "SetActiveWindow",        (void *)SetActiveWindow },
    { "user32", "SetCapture",             (void *)SetCapture },
    { "user32", "SetCursor",              (void *)SetCursor },
    { "user32", "SetCursorPos",           (void *)SetCursorPos },
    { "user32", "SetFocus",               (void *)SetFocus },
    { "user32", "SetForegroundWindow",    (void *)SetForegroundWindow },
    { "user32", "SetProcessDPIAware",     (void *)SetProcessDPIAware },
    { "user32", "SetProcessDpiAwarenessContext", (void *)SetProcessDpiAwarenessContext },
    { "user32", "SetRect",                (void *)SetRect },
    { "user32", "SetRectEmpty",           (void *)SetRectEmpty },
    { "user32", "SetTimer",               (void *)SetTimer },
    { "user32", "SetWindowLongA",         (void *)SetWindowLongA },
    { "user32", "SetWindowLongPtrA",      (void *)SetWindowLongPtrA },
    { "user32", "SetWindowLongPtrW",      (void *)SetWindowLongPtrA },
    { "user32", "SetWindowLongW",         (void *)SetWindowLongA },
    { "user32", "SetWindowPos",           (void *)SetWindowPos },
    { "user32", "SetWindowTextA",         (void *)SetWindowTextA },
    { "user32", "SetWindowTextW",         (void *)SetWindowTextW },
    { "user32", "ShowCursor",             (void *)ShowCursor },
    { "user32", "ShowWindow",             (void *)ShowWindow },
    { "user32", "TranslateAcceleratorA",  (void *)TranslateAcceleratorA },
    { "user32", "TranslateMessage",       (void *)TranslateMessage },
    { "user32", "UnregisterClassA",       (void *)UnregisterClassA },
    { "user32", "UnregisterClassW",       (void *)UnregisterClassW },
    { "user32", "UpdateWindow",           (void *)UpdateWindow },
    { "user32", "ValidateRect",           (void *)ValidateRect },
    { "user32", "WaitMessage",            (void *)WaitMessage },
    { "user32", "wsprintfA",              (void *)wsprintfA },
    { "user32", "wvsprintfA",             (void *)wvsprintfA },
};
const struct win_module user32_module = { list, sizeof list / sizeof *list };
