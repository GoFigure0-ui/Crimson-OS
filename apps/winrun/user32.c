/* user32.c — (Ed9 V6) Crimson's own versions of Windows' window functions
   (user32.dll). Written for Crimson from what the functions are
   documented to do.

   A Windows program gets one window: Crimson's one window per program.
   It opens when the program first shows its window (or asks a question
   with MessageBox before that). Crimson's events become Windows
   messages: clicks, the pointer, the wheel, keys (WM_KEYDOWN, then
   WM_CHAR from TranslateMessage, then WM_KEYUP), resizing (WM_SIZE and
   a repaint) and the close box (WM_CLOSE). Timers are kept here and come
   as WM_TIMER when due. Whatever the program draws is shown on screen
   each time it goes back for its next message. */
#include "win.h"

#define WM_CREATE 0x0001
#define WM_DESTROY 0x0002
#define WM_MOVE 0x0003
#define WM_SIZE 0x0005
#define WM_ACTIVATE 0x0006
#define WM_SETFOCUS 0x0007
#define WM_SETTEXT 0x000C
#define WM_GETTEXT 0x000D
#define WM_GETTEXTLENGTH 0x000E
#define WM_PAINT 0x000F
#define WM_CLOSE 0x0010
#define WM_QUIT 0x0012
#define WM_ERASEBKGND 0x0014
#define WM_SHOWWINDOW 0x0018
#define WM_NCCREATE 0x0081
#define WM_NCDESTROY 0x0082
#define WM_NCHITTEST 0x0084
#define WM_KEYDOWN 0x0100
#define WM_KEYUP 0x0101
#define WM_CHAR 0x0102
#define WM_SYSCOMMAND 0x0112
#define WM_TIMER 0x0113
#define WM_MOUSEMOVE 0x0200
#define WM_LBUTTONDOWN 0x0201
#define WM_LBUTTONUP 0x0202
#define WM_LBUTTONDBLCLK 0x0203
#define WM_MOUSEWHEEL 0x020A
#define WS_CHILD 0x40000000u
#define WS_VISIBLE 0x10000000u
#define WS_CAPTION 0x00C00000u
#define WS_THICKFRAME 0x00040000u
#define CS_DBLCLKS 0x0008
#define CW_USEDEFAULT ((int)0x80000000)
#define ERROR_CLASS_ALREADY_EXISTS 1410
#define ERROR_CANNOT_FIND_WND_CLASS 1407
#define ERROR_INVALID_WINDOW_HANDLE 1400

typedef i64 (WINAPI *wndproc)(HANDLE, unsigned, u64, i64);
WINAPI BOOL user32_show(HANDLE h, int cmd);
static long slen(const char *s) { long n = 0; while (s[n]) n++; return n; }
static void scopy(char *d, const char *s, long room) { long i = 0; for (; s && s[i] && i < room - 1; i++) d[i] = s[i]; if (room > 0) d[i] = '\0'; }

/* ---------- Window classes ---------- */
struct wclass { int used; char name[64]; unsigned style; wndproc proc; HANDLE brush; int extra, unicode; };
#define MAX_CLASSES 16
static struct wclass classes[MAX_CLASSES];
#define ATOM_BASE 0xC000

static struct wclass *class_of(const void *name, int wide) {
    u64 v = (u64)name;
    if (v && v < 0x10000) {
        int i = (int)v - ATOM_BASE;
        return i >= 0 && i < MAX_CLASSES && classes[i].used ? &classes[i] : 0;
    }
    char n[64];
    if (!name) return 0;
    if (wide) { if (win_utf16_to_utf8(name, -1, n, sizeof n) < 0) return 0; }
    else scopy(n, name, sizeof n);
    for (int i = 0; i < MAX_CLASSES; i++) if (classes[i].used && win_same_nocase(classes[i].name, n)) return &classes[i];
    return 0;
}
/* WNDCLASSEXA/W: size, style, proc, cls extra, wnd extra, instance, icon,
   cursor, background brush, menu name, class name, small icon. WNDCLASS
   is the same from style on, without the size and small icon. */
struct wndclassex { unsigned size, style; wndproc proc; int cls_extra, wnd_extra; HANDLE inst, icon, cursor, brush; const void *menu, *name; HANDLE small; };
struct wndclass { unsigned style; wndproc proc; int cls_extra, wnd_extra; HANDLE inst, icon, cursor, brush; const void *menu, *name; };
static WORD register_class(unsigned style, wndproc proc, int extra, HANDLE brush, const void *name, int wide) {
    if (!proc || !name) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    if (class_of(name, wide)) { k32_set_last_error(ERROR_CLASS_ALREADY_EXISTS); return 0; }
    for (int i = 0; i < MAX_CLASSES; i++)
        if (!classes[i].used) {
            struct wclass *c = &classes[i];
            if (wide) { if (win_utf16_to_utf8(name, -1, c->name, sizeof c->name) < 0) return 0; }
            else scopy(c->name, name, sizeof c->name);
            c->style = style; c->proc = proc; c->brush = brush; c->extra = extra < 0 ? 0 : extra; c->unicode = wide;
            c->used = 1;
            return (WORD)(ATOM_BASE + i);
        }
    k32_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return 0;
}
static WINAPI WORD RegisterClassExA(const struct wndclassex *w) { return w ? register_class(w->style, w->proc, w->wnd_extra, w->brush, w->name, 0) : 0; }
static WINAPI WORD RegisterClassExW(const struct wndclassex *w) { return w ? register_class(w->style, w->proc, w->wnd_extra, w->brush, w->name, 1) : 0; }
static WINAPI WORD RegisterClassA(const struct wndclass *w) { return w ? register_class(w->style, w->proc, w->wnd_extra, w->brush, w->name, 0) : 0; }
static WINAPI WORD RegisterClassW(const struct wndclass *w) { return w ? register_class(w->style, w->proc, w->wnd_extra, w->brush, w->name, 1) : 0; }
static WINAPI BOOL UnregisterClassA(const void *name, HANDLE inst) { (void)inst; struct wclass *c = class_of(name, 0); if (c) c->used = 0; return c != 0; }
static WINAPI BOOL UnregisterClassW(const void *name, HANDLE inst) { (void)inst; struct wclass *c = class_of(name, 1); if (c) c->used = 0; return c != 0; }

/* ---------- The window ---------- */
#define HWND_MAIN ((HANDLE)0x10010)
static struct {
    int alive, visible, unicode;
    struct wclass *cls;
    wndproc proc;
    char title[256];
    DWORD style, exstyle;
    int x, y, w, h, cw, ch;               /* window (with its frame) and client sizes */
    u64 userdata, id;
    BYTE extra[256];
    int invalid, erase;
    LONG inv[4];
} win;
static struct picture pic;                /* Crimson's window: its picture is the client area */
static int open_on_screen, mouse_x, mouse_y, lbutton;

static int is_main(HANDLE h) { return h == HWND_MAIN && win.alive; }
static int frame_side(DWORD style) { return style & (WS_CAPTION | WS_THICKFRAME) ? 8 : 0; }
static int frame_top(DWORD style) { return style & WS_CAPTION ? 31 : frame_side(style); }

static i64 send(unsigned msg, u64 w, i64 l) { return win.alive && win.proc ? win.proc(HWND_MAIN, msg, w, l) : 0; }

static void invalidate_all(int erase) {
    win.invalid = 1; win.erase |= erase;
    win.inv[0] = 0; win.inv[1] = 0; win.inv[2] = win.cw; win.inv[3] = win.ch;
}
static void flush(void) {
    int x, y, w, h;
    if (open_on_screen && gdi_take_dirty(&x, &y, &w, &h)) window_show_part(&pic, x, y, w, h);
}
static void fill_background(void) {
    unsigned c;
    if (!pic.pixels) return;
    if (!win.cls || !gdi_brush_color(win.cls->brush, &c)) c = 0xFFFFFF;
    for (long i = 0; i < (long)pic.width * pic.height; i++) pic.pixels[i] = c;
}
/* The client area has a new size: a new picture, WM_SIZE, and a repaint. */
static void client_resized(int cw, int ch) {
    if (cw < 1) cw = 1;
    if (ch < 1) ch = 1;
    if (open_on_screen && (pic.width != cw || pic.height != ch)) window_resize(&pic, cw, ch);
    if (open_on_screen) { gdi_set_window(pic.pixels, pic.width, pic.height); cw = pic.width; ch = pic.height; fill_background(); }
    int fw = frame_side(win.style);
    win.cw = cw; win.ch = ch; win.w = cw + 2 * fw; win.h = ch + frame_top(win.style) + fw;
    send(WM_SIZE, 0, (i64)((u64)(WORD)ch << 16 | (WORD)cw));
    invalidate_all(1);
    if (open_on_screen) window_show(&pic);
}

static int crimson_window(int cw, int ch, const char *title, int resizable) {
    if (open_on_screen) return 1;
    int r = resizable ? window_open_resizable(cw, ch, title, &pic) : window_open(cw, ch, title, &pic);
    if (r != 0) return 0;
    open_on_screen = 1;
    gdi_set_window(pic.pixels, pic.width, pic.height);
    return 1;
}

/* CREATESTRUCT, as WM_CREATE hands it over. */
struct createstruct { void *params; HANDLE inst, menu, parent; int cy, cx, y, x; LONG style; const void *name, *cls; DWORD exstyle; };

static HANDLE create_window(DWORD ex, const void *clsname, const void *title, DWORD style, int x, int y, int w, int h,
                            HANDLE parent, HANDLE menu, HANDLE inst, void *param, int wide) {
    struct wclass *c = class_of(clsname, wide);
    if (!c) {
        char n[64] = "?";
        if ((u64)clsname >= 0x10000) { if (wide) win_utf16_to_utf8(clsname, -1, n, sizeof n); else scopy(n, clsname, sizeof n); }
        print("["); print(win_program); print(": Crimson can't make Windows' \""); print(n);
        print("\" windows (buttons, text boxes...) yet.]\n");
        k32_set_last_error(ERROR_CANNOT_FIND_WND_CLASS);
        return 0;
    }
    if (win.alive || (style & WS_CHILD)) {
        print("["); print(win_program); print(": Crimson gives each Windows program one window, for now.]\n");
        k32_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    BYTE *b = (BYTE *)&win;
    for (unsigned i = 0; i < sizeof win; i++) b[i] = 0;
    win.alive = 1; win.cls = c; win.proc = c->proc; win.style = style; win.exstyle = ex; win.unicode = wide;
    if (title) { if (wide) win_utf16_to_utf8(title, -1, win.title, sizeof win.title); else scopy(win.title, title, sizeof win.title); }
    int fw = frame_side(style), ft = frame_top(style);
    if (w == CW_USEDEFAULT || w <= 0) { w = 640 + 2 * fw; h = 480 + ft + fw; }
    else if (h == CW_USEDEFAULT || h <= 0) h = 480 + ft + fw;
    win.x = x == CW_USEDEFAULT ? 100 : x; win.y = y == CW_USEDEFAULT ? 80 : y;
    win.w = w; win.h = h;
    win.cw = w - 2 * fw; win.ch = h - ft - fw;
    if (win.cw < 1) win.cw = 1;
    if (win.ch < 1) win.ch = 1;
    struct createstruct cs = { param, inst, menu, parent, h, w, win.y, win.x, (LONG)style, title, clsname, ex };
    if (!send(WM_NCCREATE, 0, (i64)&cs)) { win.alive = 0; return 0; }
    if (send(WM_CREATE, 0, (i64)&cs) == -1) { send(WM_DESTROY, 0, 0); send(WM_NCDESTROY, 0, 0); win.alive = 0; return 0; }
    if (!win.alive) return 0;
    send(WM_SIZE, 0, (i64)((u64)(WORD)win.ch << 16 | (WORD)win.cw));
    send(WM_MOVE, 0, (i64)((u64)(WORD)win.y << 16 | (WORD)win.x));
    if (style & WS_VISIBLE) user32_show(HWND_MAIN, 1);
    return HWND_MAIN;
}
static WINAPI HANDLE CreateWindowExA(DWORD ex, const char *cls, const char *title, DWORD style, int x, int y, int w, int h,
                                     HANDLE parent, HANDLE menu, HANDLE inst, void *param) {
    return create_window(ex, cls, title, style, x, y, w, h, parent, menu, inst, param, 0);
}
static WINAPI HANDLE CreateWindowExW(DWORD ex, const WORD *cls, const WORD *title, DWORD style, int x, int y, int w, int h,
                                     HANDLE parent, HANDLE menu, HANDLE inst, void *param) {
    return create_window(ex, cls, title, style, x, y, w, h, parent, menu, inst, param, 1);
}

static int message_box_window;            /* MessageBox opened Crimson's window (before any of the program's) */
WINAPI BOOL user32_show(HANDLE h, int cmd) {
    if (!is_main(h)) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    int was = win.visible;
    if (cmd == 0) { win.visible = 0; return was; }            /* SW_HIDE (Crimson's window stays) */
    int cw = win.cw, ch = win.ch;
    if (!open_on_screen) {
        if (!crimson_window(win.cw, win.ch, win.title[0] ? win.title : win_program, (win.style & WS_THICKFRAME) != 0)) return was;
        cw = pic.width; ch = pic.height;                 /* (what Crimson gave: made to fit the screen) */
    } else if (message_box_window) {                     /* (MessageBox's window becomes the program's) */
        message_box_window = 0;
        window_title(win.title[0] ? win.title : win_program, 0);
    }
    win.visible = 1;
    send(WM_SHOWWINDOW, 1, 0);
    if (!was) client_resized(cw, ch);
    send(WM_ACTIVATE, 1, 0);
    send(WM_SETFOCUS, 0, 0);
    return was;
}
static WINAPI BOOL ShowWindow(HANDLE h, int cmd) { return user32_show(h, cmd); }

static void kill_timers(void);
static WINAPI BOOL DestroyWindow(HANDLE h) {
    if (!is_main(h)) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    send(WM_DESTROY, 0, 0);
    send(WM_NCDESTROY, 0, 0);
    win.alive = 0; win.visible = 0;
    kill_timers();
    return 1;
}

/* ---------- Painting ---------- */
static WINAPI BOOL InvalidateRect(HANDLE h, const LONG *rc, BOOL erase) {
    if (h && !is_main(h)) return 0;
    if (!rc) { invalidate_all(erase); return 1; }
    LONG l = rc[0] < 0 ? 0 : rc[0], t = rc[1] < 0 ? 0 : rc[1], r = rc[2] > win.cw ? win.cw : rc[2], b = rc[3] > win.ch ? win.ch : rc[3];
    if (l >= r || t >= b) return 1;
    if (!win.invalid) { win.inv[0] = l; win.inv[1] = t; win.inv[2] = r; win.inv[3] = b; }
    else {
        if (l < win.inv[0]) win.inv[0] = l;
        if (t < win.inv[1]) win.inv[1] = t;
        if (r > win.inv[2]) win.inv[2] = r;
        if (b > win.inv[3]) win.inv[3] = b;
    }
    win.invalid = 1; win.erase |= erase;
    return 1;
}
static WINAPI BOOL ValidateRect(HANDLE h, const LONG *rc) { (void)rc; if (h && !is_main(h)) return 0; win.invalid = 0; win.erase = 0; return 1; }
static WINAPI BOOL GetUpdateRect(HANDLE h, LONG *rc, BOOL erase) {
    (void)erase;
    if (!is_main(h)) return 0;
    if (rc) { for (int i = 0; i < 4; i++) rc[i] = win.invalid ? win.inv[i] : 0; }
    return win.invalid;
}
/* PAINTSTRUCT: hdc, fErase, rcPaint, fRestore, fIncUpdate, reserved (72 bytes). */
struct paintstruct { HANDLE hdc; BOOL erase; LONG rc[4]; BOOL restore, incupdate; BYTE reserved[32]; };
static WINAPI HANDLE BeginPaint(HANDLE h, struct paintstruct *ps) {
    if (!is_main(h) || !ps) return 0;
    HANDLE dc = gdi_window_dc();
    BYTE *b = (BYTE *)ps;
    for (unsigned i = 0; i < sizeof *ps; i++) b[i] = 0;
    ps->hdc = dc;
    for (int i = 0; i < 4; i++) ps->rc[i] = win.invalid ? win.inv[i] : 0;
    int erase = win.erase;
    win.invalid = 0; win.erase = 0;
    if (erase) ps->erase = send(WM_ERASEBKGND, (u64)dc, 0) == 0;
    return dc;
}
static WINAPI BOOL EndPaint(HANDLE h, const struct paintstruct *ps) { (void)h; (void)ps; flush(); return 1; }
static WINAPI BOOL UpdateWindow(HANDLE h) {
    if (!is_main(h)) return 0;
    if (win.invalid && win.visible) send(WM_PAINT, 0, 0);
    flush();
    return 1;
}
static WINAPI BOOL RedrawWindow(HANDLE h, const LONG *rc, HANDLE rgn, unsigned flags) {
    (void)rgn;
    if (h && !is_main(h)) return 0;
    if (flags & 0x1) InvalidateRect(HWND_MAIN, rc, (flags & 0x4) != 0);   /* RDW_INVALIDATE, RDW_ERASE */
    if (flags & 0x100) UpdateWindow(HWND_MAIN);                             /* RDW_UPDATENOW */
    return 1;
}
static WINAPI HANDLE GetDC(HANDLE h) { (void)h; return gdi_window_dc(); }
static WINAPI HANDLE GetWindowDC(HANDLE h) { (void)h; return gdi_window_dc(); }
static WINAPI int ReleaseDC(HANDLE h, HANDLE dc) { (void)h; (void)dc; flush(); return 1; }

/* ---------- Messages ---------- */
/* MSG: hwnd, message, wParam, lParam, time, pt, (private) — 48 bytes. */
struct msg { HANDLE hwnd; unsigned message, pad; u64 w; i64 l; DWORD time; LONG ptx, pty; DWORD priv; };
#define QUEUE 256
#define TYPED 0x43520000u                 /* priv: a key's character comes with it */
static struct msg queue[QUEUE];
static int qhead, qtail, quit_pending, quit_code;

static void post(HANDLE h, unsigned m, u64 w, i64 l, DWORD priv) {
    if ((qtail + 1) % QUEUE == qhead) return;          /* (full: dropped, as Windows does past 10,000) */
    struct msg *q = &queue[qtail];
    q->hwnd = h; q->message = m; q->pad = 0; q->w = w; q->l = l; q->time = (DWORD)uptime_ms();
    q->ptx = mouse_x + win.x + frame_side(win.style); q->pty = mouse_y + win.y + frame_top(win.style); q->priv = priv;
    qtail = (qtail + 1) % QUEUE;
}
static void post_front(struct msg *m) {
    int h = (qhead + QUEUE - 1) % QUEUE;
    if (h == qtail) return;
    qhead = h;
    queue[h] = *m;
}

/* Timers */
struct timer { int used; HANDLE hwnd; u64 id; unsigned ms; long due; void *proc; };
#define MAX_TIMERS 32
static struct timer timers[MAX_TIMERS];
static unsigned next_timer_id = 0x7000;
static void kill_timers(void) { for (int i = 0; i < MAX_TIMERS; i++) if (timers[i].hwnd == HWND_MAIN) timers[i].used = 0; }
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

/* Crimson's keys as Windows' virtual-key codes, and the character (or 0). */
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
    static const char oem[] = ";=,-./`[\\]'";
    static const unsigned oem_vk[] = { 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF, 0xC0, 0xDB, 0xDC, 0xDD, 0xDE };
    for (int i = 0; oem[i]; i++) if (oem[i] == k) { *vk = oem_vk[i]; *ch = (unsigned)k; return; }
    *vk = 0; *ch = k >= 32 && k < 127 ? (unsigned)k : 0;
}

static long last_click;
static int last_click_x, last_click_y;
static void take_event(const struct event *e) {
    if (!win.alive) {
        if (e->type == EVENT_CLOSE && !quit_pending) { quit_pending = 1; quit_code = 0; }
        return;
    }
    i64 pos = (i64)((u64)(WORD)e->y << 16 | (WORD)e->x);
    switch (e->type) {
        case EVENT_KEY: {
            unsigned vk, ch;
            key_codes(e->key, &vk, &ch);
            post(HWND_MAIN, WM_KEYDOWN, vk, 1, ch ? TYPED | ch : 0);
            post(HWND_MAIN, WM_KEYUP, vk, (i64)0xC0000001, 0);
            break;
        }
        case EVENT_MOUSE_DOWN: {
            mouse_x = e->x; mouse_y = e->y; lbutton = 1;
            u64 mk = 1 | (e->key & EVENT_CTRL ? 8 : 0);
            long now = uptime_ms();
            int dbl = (win.cls->style & CS_DBLCLKS) && now - last_click < 500 &&
                      e->x - last_click_x < 5 && last_click_x - e->x < 5 && e->y - last_click_y < 5 && last_click_y - e->y < 5;
            post(HWND_MAIN, dbl ? WM_LBUTTONDBLCLK : WM_LBUTTONDOWN, mk, pos, 0);
            last_click = dbl ? 0 : now; last_click_x = e->x; last_click_y = e->y;
            break;
        }
        case EVENT_MOUSE_UP:
            mouse_x = e->x; mouse_y = e->y; lbutton = 0;
            post(HWND_MAIN, WM_LBUTTONUP, 0, pos, 0);
            break;
        case EVENT_MOUSE_MOVE:
            mouse_x = e->x; mouse_y = e->y;
            post(HWND_MAIN, WM_MOUSEMOVE, (e->key & 1) ? 1 : 0, pos, 0);
            break;
        case EVENT_WHEEL:
            post(HWND_MAIN, WM_MOUSEWHEEL, (u64)(WORD)(short)(-e->key * 120) << 16, pos, 0);
            break;
        case EVENT_CLOSE:
            post(HWND_MAIN, WM_CLOSE, 0, 0, 0);
            break;
        case EVENT_RESIZE:
            client_resized(e->x, e->y);
            break;
    }
}

/* The next message: 1 = got one (0 = none, when not waiting). */
static int next_message(struct msg *m, int remove, int wait) {
    for (;;) {
        if (qhead != qtail) {
            *m = queue[qhead];
            if (remove) qhead = (qhead + 1) % QUEUE;
            return 1;
        }
        long now = uptime_ms(), soonest = now + 1000;
        for (int i = 0; i < MAX_TIMERS; i++) {
            struct timer *t = &timers[i];
            if (!t->used) continue;
            if (t->due <= now) {
                post(t->hwnd, WM_TIMER, t->id, (i64)t->proc, 0);
                t->due = now + t->ms;
                *m = queue[qhead];
                if (remove) qhead = (qhead + 1) % QUEUE;
                return 1;
            }
            if (t->due < soonest) soonest = t->due;
        }
        if (quit_pending) {
            BYTE *b = (BYTE *)m;
            for (unsigned i = 0; i < sizeof *m; i++) b[i] = 0;
            m->message = WM_QUIT; m->w = (u64)quit_code; m->time = (DWORD)now;
            if (remove) quit_pending = 0;
            return 1;
        }
        flush();
        if (win.alive && win.visible && win.invalid) {
            BYTE *b = (BYTE *)m;
            for (unsigned i = 0; i < sizeof *m; i++) b[i] = 0;
            m->hwnd = HWND_MAIN; m->message = WM_PAINT; m->time = (DWORD)now;
            return 1;
        }
        struct event e;
        long wait_ms = wait ? soonest - now : 0;
        if (wait_ms < 0) wait_ms = 0;
        if (open_on_screen) {
            if (wait_event(&e, wait_ms)) { take_event(&e); continue; }
        } else if (wait_ms) sleep_ms(wait_ms > 50 ? 50 : wait_ms);
        if (!wait) return 0;
    }
}

static WINAPI BOOL GetMessageA(struct msg *m, HANDLE h, unsigned lo, unsigned hi) {
    (void)h; (void)lo; (void)hi;
    if (!m) return -1;
    next_message(m, 1, 1);
    return m->message != WM_QUIT;
}
#define PM_REMOVE 1
static WINAPI BOOL PeekMessageA(struct msg *m, HANDLE h, unsigned lo, unsigned hi, unsigned flags) {
    (void)h; (void)lo; (void)hi;
    struct msg tmp;
    return next_message(m ? m : &tmp, (flags & PM_REMOVE) != 0, 0);
}
static WINAPI BOOL WaitMessage(void) {
    struct msg m;
    next_message(&m, 0, 1);
    return 1;
}
static WINAPI BOOL TranslateMessage(const struct msg *m) {
    if (!m || m->message != WM_KEYDOWN || (m->priv & 0xFFFF0000u) != TYPED) return 0;
    struct msg c = *m;
    c.message = WM_CHAR; c.w = m->priv & 0xFF; c.priv = 0;
    post_front(&c);
    return 1;
}
static WINAPI i64 DispatchMessageA(const struct msg *m) {
    if (!m) return 0;
    if (m->message == WM_TIMER && m->l) {
        typedef void (WINAPI *timerproc)(HANDLE, unsigned, u64, DWORD);
        ((timerproc)m->l)(m->hwnd, WM_TIMER, m->w, (DWORD)uptime_ms());
        return 0;
    }
    if (!is_main(m->hwnd)) return 0;
    i64 r = win.proc(m->hwnd, m->message, m->w, m->l);
    flush();
    return r;
}
static WINAPI void PostQuitMessage(int code) { quit_pending = 1; quit_code = code; }
static WINAPI BOOL PostMessageA(HANDLE h, unsigned m, u64 w, i64 l) {
    if (h && !is_main(h)) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    post(h, m, w, l, 0);
    return 1;
}
static WINAPI i64 SendMessageA(HANDLE h, unsigned m, u64 w, i64 l) { return is_main(h) ? win.proc(h, m, w, l) : 0; }
static WINAPI i64 CallWindowProcA(wndproc p, HANDLE h, unsigned m, u64 w, i64 l) { return p ? p(h, m, w, l) : 0; }
static WINAPI long GetMessageTime(void) { return (long)uptime_ms(); }
static WINAPI DWORD GetMessagePos(void) { return (DWORD)(WORD)(mouse_x + win.x + 8) | (DWORD)(WORD)(mouse_y + win.y + 31) << 16; }

/* ---------- What happens when the program doesn't handle a message ---------- */
static i64 def_proc(HANDLE h, unsigned m, u64 w, i64 l, int wide) {
    switch (m) {
        case WM_NCCREATE: return 1;
        case WM_CLOSE: DestroyWindow(h); return 0;
        case WM_ERASEBKGND: {
            unsigned c;
            if (!win.cls || !gdi_brush_color(win.cls->brush, &c)) return 0;
            LONG rc[4] = { 0, 0, win.cw, win.ch };
            gdi_fill((HANDLE)w, rc, c);
            return 1;
        }
        case WM_PAINT: { struct paintstruct ps; BeginPaint(h, &ps); EndPaint(h, &ps); return 0; }
        case WM_SETTEXT:
            if (!l) win.title[0] = 0;
            else if (wide) win_utf16_to_utf8((const WORD *)l, -1, win.title, sizeof win.title);
            else scopy(win.title, (const char *)l, sizeof win.title);
            if (open_on_screen && !message_box_window) window_title(win.title, 0);
            return 1;
        case WM_GETTEXT: {
            if (!l || !w) return 0;
            if (wide) { long n = win_utf8_to_utf16(win.title, -1, (WORD *)l, (long)w); if (n < 0) { ((WORD *)l)[w - 1] = 0; return (i64)w - 1; } return n - 1; }
            scopy((char *)l, win.title, (long)w);
            return slen((char *)l);
        }
        case WM_GETTEXTLENGTH: return wide ? win_utf8_to_utf16(win.title, -1, 0, 0) - 1 : slen(win.title);
        case WM_NCHITTEST: return 1;                     /* HTCLIENT */
        case WM_SYSCOMMAND: if ((w & 0xFFF0) == 0xF060) send(WM_CLOSE, 0, 0); return 0;
    }
    return 0;
}
static WINAPI i64 DefWindowProcA(HANDLE h, unsigned m, u64 w, i64 l) { return def_proc(h, m, w, l, 0); }
static WINAPI i64 DefWindowProcW(HANDLE h, unsigned m, u64 w, i64 l) { return def_proc(h, m, w, l, 1); }

/* ---------- MessageBox ---------- */
static void to_screen(const char *s, char *out, long room) {
    DWORD st = 0;
    long k = 0;
    for (long i = 0; s && s[i] && k < room - 1; i++) {
        DWORD u = win_utf8_feed(&st, (BYTE)s[i]);
        if (u == 0xFFFFFFFF || u == '\r') continue;
        out[k++] = (char)win_screen_char(u);
    }
    out[k] = 0;
}
static unsigned *saved;
static int saved_w, saved_h;
static void restore_window(void) {
    if (saved && pic.width == saved_w && pic.height == saved_h)
        for (long i = 0; i < (long)saved_w * saved_h; i++) pic.pixels[i] = saved[i];
    else if (pic.pixels) {
        if (message_box_window) for (long i = 0; i < (long)pic.width * pic.height; i++) pic.pixels[i] = 0;
        else fill_background();
    }
    window_show(&pic);
}
static void message_beep(unsigned type) {
    switch (type & 0xF0) {
        case 0x10: beep(330, 180); break;            /* stop/error */
        case 0x30: beep(660, 120); break;            /* warning */
        case 0x40: beep(880, 100); break;            /* information */
        case 0x20: break;                            /* question: quiet, as Windows is */
        default: if (type == 0xFFFFFFFF || type == 0) beep(660, 100); break;
    }
}
static WINAPI BOOL MessageBeep(unsigned type) { message_beep(type); return 1; }

static WINAPI int MessageBoxA(HANDLE h, const char *text, const char *caption, unsigned type) {
    (void)h;
    static const char *const sets[] = { "OK", "OK|Cancel", "Abort|Retry|Ignore", "Yes|No|Cancel", "Yes|No", "Retry|Cancel", "Cancel|Try Again|Continue" };
    static const int ids[][3] = { {1}, {1, 2}, {3, 4, 5}, {6, 7, 2}, {6, 7}, {4, 2}, {2, 10, 11} };
    static const int esc[] = { 1, 2, 3, 2, 7, 2, 2 };       /* Esc or the close box */
    unsigned kind = type & 0xF;
    if (kind > 6) kind = 0;
    char t[1024], c[128];
    to_screen(text ? text : "", t, sizeof t);
    to_screen(caption ? caption : "Error", c, sizeof c);
    if (!open_on_screen) {
        if (!crimson_window(520, 220, c, 0)) {             /* (no window possible: say it in the terminal) */
            print("["); print(c); print("] "); print(t); print("\n");
            return ids[kind][0];
        }
        message_box_window = 1;
        for (long i = 0; i < (long)pic.width * pic.height; i++) pic.pixels[i] = 0;
        window_show(&pic);
    }
    flush();
    saved_w = pic.width; saved_h = pic.height;
    saved = malloc((long)saved_w * saved_h * 4);
    if (saved) for (long i = 0; i < (long)saved_w * saved_h; i++) saved[i] = pic.pixels[i];
    ui_picture = &pic;
    ui_redraw = restore_window;
    message_beep(type);
    int r = ask_choice(c, t, sets[kind]);
    if (saved) { free(saved); saved = 0; }
    ui_redraw = 0;
    gdi_set_window(pic.pixels, pic.width, pic.height);   /* (a resize during the question gave a new picture) */
    if (win.alive && (pic.width != win.cw || pic.height != win.ch)) client_resized(pic.width, pic.height);
    if (r < 0) return esc[kind];
    return r < 3 && ids[kind][r] ? ids[kind][r] : esc[kind];
}
static WINAPI int MessageBoxW(HANDLE h, const WORD *text, const WORD *caption, unsigned type) {
    char *t = text ? win_narrow(text) : 0, *c = caption ? win_narrow(caption) : 0;
    int r = MessageBoxA(h, t, c, type);
    if (t) free(t);
    if (c) free(c);
    return r;
}
static WINAPI int MessageBoxExA(HANDLE h, const char *t, const char *c, unsigned type, WORD lang) { (void)lang; return MessageBoxA(h, t, c, type); }
int win_message_box(const char *text, const char *caption, unsigned type) { return MessageBoxA(0, text, caption, type); }   /* (Ed9 V9) crash reports */
static WINAPI int MessageBoxExW(HANDLE h, const WORD *t, const WORD *c, unsigned type, WORD lang) { (void)lang; return MessageBoxW(h, t, c, type); }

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
    if (!is_main(h) || !rc) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    rc[0] = 0; rc[1] = 0; rc[2] = win.cw; rc[3] = win.ch;
    return 1;
}
static WINAPI BOOL GetWindowRect(HANDLE h, LONG *rc) {
    if (!is_main(h) || !rc) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    rc[0] = win.x; rc[1] = win.y; rc[2] = win.x + win.w; rc[3] = win.y + win.h;
    return 1;
}
static WINAPI BOOL ClientToScreen(HANDLE h, LONG *pt) { (void)h; if (!pt) return 0; pt[0] += win.x + frame_side(win.style); pt[1] += win.y + frame_top(win.style); return 1; }
static WINAPI BOOL ScreenToClient(HANDLE h, LONG *pt) { (void)h; if (!pt) return 0; pt[0] -= win.x + frame_side(win.style); pt[1] -= win.y + frame_top(win.style); return 1; }
static WINAPI BOOL GetCursorPos(LONG *pt) { if (!pt) return 0; pt[0] = mouse_x; pt[1] = mouse_y; ClientToScreen(HWND_MAIN, pt); return 1; }
static WINAPI BOOL SetCursorPos(int x, int y) { (void)x; (void)y; return 1; }
/* Moving or resizing: Crimson's window keeps its place and size (you
   control those), but the program's picture takes the new size. */
static WINAPI BOOL SetWindowPos(HANDLE h, HANDLE after, int x, int y, int cx, int cy, unsigned flags) {
    (void)after;
    if (!is_main(h)) return 0;
    if (!(flags & 2)) { win.x = x; win.y = y; }                     /* (not SWP_NOMOVE) */
    if (!(flags & 1)) {                                              /* (not SWP_NOSIZE) */
        int fw = frame_side(win.style);
        client_resized(cx - 2 * fw, cy - frame_top(win.style) - fw);
    }
    if (flags & 0x40) user32_show(h, 1);                             /* SWP_SHOWWINDOW */
    return 1;
}
static WINAPI BOOL MoveWindow(HANDLE h, int x, int y, int w, int hh, BOOL repaint) { (void)repaint; return SetWindowPos(h, 0, x, y, w, hh, 0); }
static WINAPI BOOL SetWindowTextA(HANDLE h, const char *t) { return is_main(h) ? (BOOL)def_proc(h, WM_SETTEXT, 0, (i64)t, 0) : 0; }
static WINAPI BOOL SetWindowTextW(HANDLE h, const WORD *t) { return is_main(h) ? (BOOL)def_proc(h, WM_SETTEXT, 0, (i64)t, 1) : 0; }
static WINAPI int GetWindowTextA(HANDLE h, char *buf, int n) { return is_main(h) ? (int)def_proc(h, WM_GETTEXT, (u64)n, (i64)buf, 0) : 0; }
static WINAPI int GetWindowTextW(HANDLE h, WORD *buf, int n) { return is_main(h) ? (int)def_proc(h, WM_GETTEXT, (u64)n, (i64)buf, 1) : 0; }
static WINAPI int GetWindowTextLengthA(HANDLE h) { return is_main(h) ? (int)def_proc(h, WM_GETTEXTLENGTH, 0, 0, 0) : 0; }
static WINAPI int GetWindowTextLengthW(HANDLE h) { return is_main(h) ? (int)def_proc(h, WM_GETTEXTLENGTH, 0, 0, 1) : 0; }

#define GWLP_WNDPROC (-4)
#define GWLP_HINSTANCE (-6)
#define GWLP_ID (-12)
#define GWL_STYLE (-16)
#define GWL_EXSTYLE (-20)
#define GWLP_USERDATA (-21)
static WINAPI i64 GetWindowLongPtrA(HANDLE h, int i) {
    if (!is_main(h)) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    switch (i) {
        case GWLP_WNDPROC: return (i64)win.proc;
        case GWLP_HINSTANCE: return (i64)win_image;
        case GWLP_ID: return (i64)win.id;
        case GWL_STYLE: return win.style;
        case GWL_EXSTYLE: return win.exstyle;
        case GWLP_USERDATA: return (i64)win.userdata;
    }
    if (i >= 0 && i + 8 <= win.cls->extra && i + 8 <= 256) return *(i64 *)(win.extra + i);
    if (i >= 0 && i + 4 <= win.cls->extra && i + 4 <= 256) return *(LONG *)(win.extra + i);
    k32_set_last_error(1413);                                         /* ERROR_INVALID_INDEX */
    return 0;
}
static WINAPI i64 SetWindowLongPtrA(HANDLE h, int i, i64 v) {
    if (!is_main(h)) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    i64 old = GetWindowLongPtrA(h, i);
    switch (i) {
        case GWLP_WNDPROC: if (v) win.proc = (wndproc)v; return old;
        case GWLP_ID: win.id = (u64)v; return old;
        case GWL_STYLE: win.style = (DWORD)v; return old;
        case GWL_EXSTYLE: win.exstyle = (DWORD)v; return old;
        case GWLP_USERDATA: win.userdata = (u64)v; return old;
    }
    if (i >= 0 && i + 8 <= win.cls->extra && i + 8 <= 256) { *(i64 *)(win.extra + i) = v; return old; }
    if (i >= 0 && i + 4 <= win.cls->extra && i + 4 <= 256) { *(LONG *)(win.extra + i) = (LONG)v; return old; }
    k32_set_last_error(1413);
    return 0;
}
static WINAPI LONG GetWindowLongA(HANDLE h, int i) { return (LONG)GetWindowLongPtrA(h, i); }
static WINAPI LONG SetWindowLongA(HANDLE h, int i, LONG v) { return (LONG)SetWindowLongPtrA(h, i, v); }

static WINAPI BOOL IsWindow(HANDLE h) { return is_main(h); }
static WINAPI BOOL IsWindowVisible(HANDLE h) { return is_main(h) && win.visible; }
static WINAPI BOOL IsIconic(HANDLE h) { (void)h; return 0; }
static WINAPI BOOL IsZoomed(HANDLE h) { (void)h; return 0; }
static WINAPI BOOL IsWindowEnabled(HANDLE h) { return is_main(h); }
static WINAPI BOOL EnableWindow(HANDLE h, BOOL on) { (void)h; (void)on; return 0; }
static WINAPI HANDLE GetForegroundWindow(void) { return win.alive ? HWND_MAIN : 0; }
static WINAPI BOOL SetForegroundWindow(HANDLE h) { return is_main(h); }
static WINAPI HANDLE GetActiveWindow(void) { return win.alive ? HWND_MAIN : 0; }
static WINAPI HANDLE SetActiveWindow(HANDLE h) { (void)h; return win.alive ? HWND_MAIN : 0; }
static WINAPI HANDLE GetFocus(void) { return win.alive ? HWND_MAIN : 0; }
static WINAPI HANDLE SetFocus(HANDLE h) { (void)h; return win.alive ? HWND_MAIN : 0; }
static WINAPI BOOL BringWindowToTop(HANDLE h) { return is_main(h); }
static WINAPI HANDLE GetDesktopWindow(void) { return (HANDLE)0x10001; }
static WINAPI HANDLE GetParent(HANDLE h) { (void)h; return 0; }
static WINAPI HANDLE SetCapture(HANDLE h) { (void)h; return 0; }
static WINAPI BOOL ReleaseCapture(void) { return 1; }
static WINAPI short GetKeyState(int vk) { return vk == 1 && lbutton ? (short)0x8000 : 0; }
static WINAPI short GetAsyncKeyState(int vk) { return vk == 1 && lbutton ? (short)0x8000 : 0; }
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
static WINAPI int TranslateAcceleratorA(HANDLE h, HANDLE a, struct msg *m) { (void)h; (void)a; (void)m; return 0; }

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
    { "user32", "DefWindowProcW",         (void *)DefWindowProcW },
    { "user32", "DestroyCursor",          (void *)DestroyCursor },
    { "user32", "DestroyIcon",            (void *)DestroyIcon },
    { "user32", "DestroyWindow",          (void *)DestroyWindow },
    { "user32", "DispatchMessageA",       (void *)DispatchMessageA },
    { "user32", "DispatchMessageW",       (void *)DispatchMessageA },
    { "user32", "EnableWindow",           (void *)EnableWindow },
    { "user32", "EndPaint",               (void *)EndPaint },
    { "user32", "GetActiveWindow",        (void *)GetActiveWindow },
    { "user32", "GetAsyncKeyState",       (void *)GetAsyncKeyState },
    { "user32", "GetClientRect",          (void *)GetClientRect },
    { "user32", "GetCursorPos",           (void *)GetCursorPos },
    { "user32", "GetDC",                  (void *)GetDC },
    { "user32", "GetDesktopWindow",       (void *)GetDesktopWindow },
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
    { "user32", "GetWindowDC",            (void *)GetWindowDC },
    { "user32", "GetWindowLongA",         (void *)GetWindowLongA },
    { "user32", "GetWindowLongPtrA",      (void *)GetWindowLongPtrA },
    { "user32", "GetWindowLongPtrW",      (void *)GetWindowLongPtrA },
    { "user32", "GetWindowLongW",         (void *)GetWindowLongA },
    { "user32", "GetWindowRect",          (void *)GetWindowRect },
    { "user32", "GetWindowTextA",         (void *)GetWindowTextA },
    { "user32", "GetWindowTextLengthA",   (void *)GetWindowTextLengthA },
    { "user32", "GetWindowTextLengthW",   (void *)GetWindowTextLengthW },
    { "user32", "GetWindowTextW",         (void *)GetWindowTextW },
    { "user32", "InflateRect",            (void *)InflateRect },
    { "user32", "IntersectRect",          (void *)IntersectRect },
    { "user32", "InvalidateRect",         (void *)InvalidateRect },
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
    { "user32", "MessageBeep",            (void *)MessageBeep },
    { "user32", "MessageBoxA",            (void *)MessageBoxA },
    { "user32", "MessageBoxExA",          (void *)MessageBoxExA },
    { "user32", "MessageBoxExW",          (void *)MessageBoxExW },
    { "user32", "MessageBoxW",            (void *)MessageBoxW },
    { "user32", "MoveWindow",             (void *)MoveWindow },
    { "user32", "OffsetRect",             (void *)OffsetRect },
    { "user32", "PeekMessageA",           (void *)PeekMessageA },
    { "user32", "PeekMessageW",           (void *)PeekMessageA },
    { "user32", "PostMessageA",           (void *)PostMessageA },
    { "user32", "PostMessageW",           (void *)PostMessageA },
    { "user32", "PostQuitMessage",        (void *)PostQuitMessage },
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
    { "user32", "SendMessageW",           (void *)SendMessageA },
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
