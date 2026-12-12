/* controls.c — (Ed9 V10) Windows' standard controls, as Crimson's own
   window classes: BUTTON (push buttons, check boxes, radio buttons,
   group boxes), STATIC (labels), EDIT (one line or many: the text box
   Notepad is made of) and LISTBOX. Written for Crimson from what they
   are documented to do. They're ordinary windows here: programs may
   subclass them (SetWindowLongPtr GWLP_WNDPROC) and send them messages.
   They tell their parent what happened with WM_COMMAND, as on Windows. */
#include "wnd.h"

WORD wnd_register(unsigned style, wndproc proc, int extra, HANDLE brush, const void *name, int wide, int builtin);
i64 WINAPI dialog_proc(HANDLE h, unsigned m, u64 wp, i64 lp);

static long slen(const char *s) { long n = 0; while (s[n]) n++; return n; }
static void *zalloc(long n) { BYTE *p = malloc(n); if (p) for (long i = 0; i < n; i++) p[i] = 0; return p; }

#define FONT_W 8
#define FONT_H 16

static void notify(struct wnd *w, unsigned code) {
    if (w->parent) wnd_send(w->parent, WM_COMMAND, (u64)((code & 0xFFFF) << 16 | (w->id & 0xFFFF)), (i64)w->h);
}
/* The background a parent wants behind a control (WM_CTLCOLOR...), else `def`. */
static unsigned parent_colour(struct wnd *w, unsigned msg, HANDLE dc, unsigned def) {
    unsigned c;
    if (!w->parent) return def;
    HANDLE brush = (HANDLE)wnd_send(w->parent, msg, (u64)dc, (i64)w->h);
    return brush && gdi_brush_color(brush, &c) ? c : def;
}
static void fill(HANDLE dc, int l, int t, int r, int b, unsigned c) { LONG rc[4] = { l, t, r, b }; gdi_fill(dc, rc, c); }
/* A control's WM_PAINT: its DC (the control draws all of itself). */
static HANDLE paint_begin(struct wnd *w) { w->invalid = 0; w->erase = 0; return wnd_dc(w); }

/* ---------- BUTTON ---------- */
#define BS_TYPE(s) ((s) & 0xF)
enum { BS_PUSH, BS_DEFPUSH, BS_CHECK, BS_AUTOCHECK, BS_RADIO, BS_3STATE, BS_AUTO3STATE, BS_GROUP, BS_USER, BS_AUTORADIO };
#define BM_GETCHECK 0xF0
#define BM_SETCHECK 0xF1
#define BM_GETSTATE 0xF2
#define BM_SETSTATE 0xF3
#define BM_SETSTYLE 0xF4
#define BM_CLICK 0xF5
struct button { int check, pressed, inside; };

static int is_radio(struct wnd *w) { int t = BS_TYPE(w->style); return t == BS_RADIO || t == BS_AUTORADIO; }
static int is_check(struct wnd *w) { int t = BS_TYPE(w->style); return t == BS_CHECK || t == BS_AUTOCHECK || t == BS_3STATE || t == BS_AUTO3STATE; }

static void draw_label(HANDLE dc, struct wnd *w, int x, int y, unsigned colour) {
    const char *t = w->text;
    char plain[WND_TEXT];
    int k = 0;
    for (int i = 0; t[i] && k < WND_TEXT - 1; i++) {        /* "&OK": the & only marks the shortcut */
        if (t[i] == '&') { if (t[i + 1] == '&') plain[k++] = t[++i]; continue; }
        plain[k++] = t[i];
    }
    plain[k] = 0;
    gdi_text(dc, x, y, plain, k, colour);
}
static int label_len(struct wnd *w) {
    int n = 0;
    for (int i = 0; w->text[i]; i++) { if (w->text[i] == '&' && w->text[i + 1] != '&') continue; n++; }
    return n;
}

static void button_paint(struct wnd *w) {
    struct button *b = w->ctl;
    HANDLE dc = paint_begin(w);
    int t = BS_TYPE(w->style), focused = wnd_top(w)->focus == w;
    unsigned text = w->enabled ? C_TEXT : C_GREY;
    unsigned bg = parent_colour(w, WM_CTLCOLORSTATIC, dc, C_FACE);
    if (t == BS_GROUP) {
        fill(dc, 0, 0, w->cw, w->ch, bg);
        gdi_frame(dc, 0, FONT_H / 2, w->cw, w->ch, C_EDGE);
        if (w->text[0]) { fill(dc, 6, 0, 10 + label_len(w) * FONT_W, FONT_H, bg); draw_label(dc, w, 8, 0, text); }
    } else if (is_check(w) || is_radio(w)) {
        fill(dc, 0, 0, w->cw, w->ch, bg);
        int y = (w->ch - 13) / 2;
        fill(dc, 0, y, 13, y + 13, C_WINDOW);
        gdi_frame(dc, 0, y, 13, y + 13, b->pressed && b->inside ? C_SELECT : 0x333333);
        if (b->check == 1) fill(dc, 3, y + 3, 10, y + 10, is_radio(w) ? 0x333333 : C_SELECT);
        if (b->check == 2) fill(dc, 3, y + 5, 10, y + 8, C_GREY);
        draw_label(dc, w, 19, (w->ch - FONT_H) / 2, text);
        if (focused) gdi_frame(dc, 17, (w->ch - FONT_H) / 2 - 1, 21 + label_len(w) * FONT_W, (w->ch + FONT_H) / 2 + 1, C_GREY);
    } else {                                               /* a push button */
        int down = b->pressed && b->inside;
        fill(dc, 0, 0, w->cw, w->ch, down ? 0xCCE4F7 : 0xE1E1E1);
        int def = t == BS_DEFPUSH || (wnd_top(w)->def_id && (u64)wnd_top(w)->def_id == w->id);
        gdi_frame(dc, 0, 0, w->cw, w->ch, down || focused || def ? C_SELECT : 0xADADAD);
        if (focused || def) gdi_frame(dc, 1, 1, w->cw - 1, w->ch - 1, C_SELECT);
        int len = label_len(w);
        draw_label(dc, w, (w->cw - len * FONT_W) / 2 + down, (w->ch - FONT_H) / 2 + down, text);
    }
    wnd_dc_done(dc);
}

/* Unchecks the other automatic radio buttons in w's group. */
static void radio_group_clear(struct wnd *w) {
    struct wnd *p = w->parent;
    if (!p) return;
    struct wnd *start = 0;
    for (struct wnd *c = wnd_next_child(p, 0); c; c = wnd_next_child(p, c)) {
        if (c->style & WS_GROUP || !start) start = c;
        if (c == w) break;
    }
    for (struct wnd *c = start; c; c = wnd_next_child(p, c)) {
        if (c != start && (c->style & WS_GROUP)) break;
        if (c != w && c->cls == w->cls && BS_TYPE(c->style) == BS_AUTORADIO) {
            struct button *o = c->ctl;
            if (o->check) { o->check = 0; wnd_invalidate(c, 1); }
        }
    }
}
static void button_click(struct wnd *w) {
    struct button *b = w->ctl;
    int t = BS_TYPE(w->style);
    if (t == BS_AUTOCHECK) b->check = !b->check;
    else if (t == BS_AUTO3STATE) b->check = (b->check + 1) % 3;
    else if (t == BS_AUTORADIO) { radio_group_clear(w); b->check = 1; }
    wnd_invalidate(w, 1);
    notify(w, 0);                                           /* BN_CLICKED */
}
static WINAPI i64 button_proc(HANDLE h, unsigned m, u64 wp, i64 lp) {
    struct wnd *w = wnd_of(h);
    if (!w) return 0;
    struct button *b = w->ctl;
    switch (m) {
        case WM_NCCREATE: w->ctl = zalloc(sizeof(struct button)); return w->ctl != 0;
        case WM_NCDESTROY: free(w->ctl); w->ctl = 0; return 0;
        case WM_PAINT: button_paint(w); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_SETTEXT: wnd_text_set(w, (const void *)lp, w->unicode); wnd_invalidate(w, 1); return 1;
        case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ENABLE: wnd_invalidate(w, 1); return 0;
        case WM_GETDLGCODE: {
            int t = BS_TYPE(w->style);
            if (t == BS_GROUP) return DLGC_STATIC;
            if (is_radio(w)) return DLGC_BUTTON | 0x40;   /* DLGC_RADIOBUTTON */
            if (is_check(w)) return DLGC_BUTTON;
            return DLGC_BUTTON | (t == BS_DEFPUSH ? DLGC_DEFPUSHBUTTON : DLGC_UNDEFPUSHBUTTON);
        }
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
            if (BS_TYPE(w->style) == BS_GROUP) return 0;
            b->pressed = 1; b->inside = 1;
            { extern struct wnd *wnd_capture_set(struct wnd *); wnd_capture_set(w); }
            wnd_invalidate(w, 1);
            return 0;
        case WM_MOUSEMOVE: {
            if (!b->pressed) return 0;
            int x = (short)(lp & 0xFFFF), y = (short)(lp >> 16 & 0xFFFF);
            int in = x >= 0 && y >= 0 && x < w->cw && y < w->ch;
            if (in != b->inside) { b->inside = in; wnd_invalidate(w, 1); }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (!b->pressed) return 0;
            extern struct wnd *wnd_capture_set(struct wnd *);
            wnd_capture_set(0);
            int x = (short)(lp & 0xFFFF), y = (short)(lp >> 16 & 0xFFFF);
            int in = x >= 0 && y >= 0 && x < w->cw && y < w->ch;
            b->pressed = 0;
            wnd_invalidate(w, 1);
            if (in) button_click(w);
            return 0;
        }
        case WM_KEYDOWN: if (wp == 0x20) button_click(w); return 0;     /* space */
        case WM_CHAR: return 0;
        case BM_GETCHECK: return b->check;
        case BM_SETCHECK:
            if (is_radio(w) && wp && BS_TYPE(w->style) == BS_AUTORADIO) radio_group_clear(w);
            b->check = (int)wp; wnd_invalidate(w, 1); return 0;
        case BM_GETSTATE: return b->check | (b->pressed ? 4 : 0) | (wnd_top(w)->focus == w ? 8 : 0);
        case BM_SETSTATE: b->pressed = wp != 0; b->inside = 1; wnd_invalidate(w, 1); return 0;
        case BM_SETSTYLE: w->style = (w->style & ~0xFFFFu) | (DWORD)(wp & 0xFFFF); if (lp) wnd_invalidate(w, 1); return 0;
        case BM_CLICK: button_click(w); return 0;
    }
    extern i64 wnd_def(HANDLE, unsigned, u64, i64);
    return wnd_def(h, m, wp, lp);
}

/* ---------- STATIC ---------- */
static void static_paint(struct wnd *w) {
    HANDLE dc = paint_begin(w);
    unsigned bg = parent_colour(w, WM_CTLCOLORSTATIC, dc, C_FACE);
    int kind = w->style & 0x1F;
    if (kind == 4 || kind == 5 || kind == 6) {             /* SS_BLACKRECT, GRAYRECT, WHITERECT */
        fill(dc, 0, 0, w->cw, w->ch, kind == 4 ? 0 : kind == 5 ? 0x808080 : 0xFFFFFF);
        wnd_dc_done(dc);
        return;
    }
    fill(dc, 0, 0, w->cw, w->ch, bg);
    if (kind == 0x10) { fill(dc, 0, w->ch / 2, w->cw, w->ch / 2 + 1, C_EDGE); wnd_dc_done(dc); return; }   /* SS_ETCHEDHORZ */
    if (w->style & 0x1000) gdi_frame(dc, 0, 0, w->cw, w->ch, C_EDGE);    /* SS_SUNKEN */
    /* The text, broken into lines at its line breaks and (SS_LEFT) at the width. */
    unsigned colour = w->enabled ? C_TEXT : C_GREY;
    int per = w->cw / FONT_W, y = 0, wrap = kind == 0;
    if (per < 1) per = 1;
    const char *t = w->text;
    while (*t && y + FONT_H <= w->ch + FONT_H / 2) {
        int n = 0;
        while (t[n] && t[n] != '\n' && t[n] != '\r') n++;
        int take = n;
        if (wrap && n > per) {                             /* at the last space that fits */
            take = per;
            for (int k = per; k > 0; k--) if (t[k] == ' ') { take = k; break; }
        }
        int x = kind == 1 ? (w->cw - take * FONT_W) / 2 : kind == 2 ? w->cw - take * FONT_W : 0;
        char line[WND_TEXT];
        int k = 0;
        for (int i = 0; i < take && k < WND_TEXT - 1; i++) {
            if (t[i] == '&' && !(w->style & 0x80)) { if (t[i + 1] == '&') line[k++] = t[++i]; continue; }   /* (not SS_NOPREFIX) */
            line[k++] = t[i];
        }
        gdi_text(dc, x, y, line, k, colour);
        y += FONT_H;
        t += take;
        if (*t == ' ' && take < n) t++;
        if (*t == '\r') t++;
        if (*t == '\n') t++;
    }
    wnd_dc_done(dc);
}
static WINAPI i64 static_proc(HANDLE h, unsigned m, u64 wp, i64 lp) {
    struct wnd *w = wnd_of(h);
    if (!w) return 0;
    switch (m) {
        case WM_PAINT: static_paint(w); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_SETTEXT: wnd_text_set(w, (const void *)lp, w->unicode); wnd_invalidate(w, 1); return 1;
        case WM_ENABLE: wnd_invalidate(w, 1); return 0;
        case WM_GETDLGCODE: return DLGC_STATIC;
        case WM_LBUTTONDOWN: if (w->style & 0x100) notify(w, 0); return 0;   /* SS_NOTIFY: STN_CLICKED */
    }
    extern i64 wnd_def(HANDLE, unsigned, u64, i64);
    return wnd_def(h, m, wp, lp);
}

/* ---------- EDIT ----------
   The text is kept as the program sees it (lines end in \r\n in a
   multi-line box), so every position a program gives or gets means the
   same as on Windows. */
#define ES_CENTER 0x1
#define ES_RIGHT 0x2
#define ES_MULTILINE 0x4
#define ES_PASSWORD 0x20
#define ES_AUTOHSCROLL 0x80
#define ES_READONLY 0x800
#define ES_WANTRETURN 0x1000
#define ES_NUMBER 0x2000
#define EM_GETSEL 0xB0
#define EM_SETSEL 0xB1
#define EM_SCROLL 0xB5
#define EM_SCROLLCARET 0xB7
#define EM_GETMODIFY 0xB8
#define EM_SETMODIFY 0xB9
#define EM_GETLINECOUNT 0xBA
#define EM_LINEINDEX 0xBB
#define EM_LINELENGTH 0xC1
#define EM_REPLACESEL 0xC2
#define EM_GETLINE 0xC4
#define EM_LIMITTEXT 0xC5
#define EM_CANUNDO 0xC6
#define EM_LINEFROMCHAR 0xC9
#define EM_GETFIRSTVISIBLELINE 0xCE
#define EM_SETREADONLY 0xCF
#define EN_SETFOCUS 0x0100
#define EN_KILLFOCUS 0x0200
#define EN_CHANGE 0x0300
#define EN_MAXTEXT 0x0501
struct edit {
    char *text; long len, cap, limit;
    long anchor, caret;                  /* the selection is between them */
    long top, left;                      /* first line shown; first column (one line) */
    int modified, dragging;
};
static int multi(struct wnd *w) { return (w->style & ES_MULTILINE) != 0; }
#define PAD 3

static int ensure(struct edit *e, long need) {
    if (need + 1 <= e->cap) return 1;
    long cap = e->cap ? e->cap : 64;
    while (cap < need + 1) cap *= 2;
    char *t = malloc(cap);
    if (!t) return 0;
    for (long i = 0; i < e->len; i++) t[i] = e->text[i];
    free(e->text);
    e->text = t; e->cap = cap;
    e->text[e->len] = 0;
    return 1;
}
/* Line starts: the position where line `line` begins, and how many lines. */
static long line_start(struct edit *e, long line) {
    long l = 0, i = 0;
    while (l < line && i < e->len) { if (e->text[i] == '\n') l++; i++; }
    return i;
}
static long line_of(struct edit *e, long pos) {
    long l = 0;
    for (long i = 0; i < pos && i < e->len; i++) if (e->text[i] == '\n') l++;
    return l;
}
static long line_end(struct edit *e, long start) {        /* before its \r\n */
    long i = start;
    while (i < e->len && e->text[i] != '\n') i++;
    if (i > start && e->text[i - 1] == '\r') i--;
    return i;
}
static long line_count(struct edit *e) { return line_of(e, e->len) + 1; }
static long sel_lo(struct edit *e) { return e->anchor < e->caret ? e->anchor : e->caret; }
static long sel_hi(struct edit *e) { return e->anchor < e->caret ? e->caret : e->anchor; }

static void scroll_to_caret(struct wnd *w) {
    struct edit *e = w->ctl;
    long rows = (w->ch - 2 * PAD) / FONT_H, cols = (w->cw - 2 * PAD) / FONT_W;
    if (rows < 1) rows = 1;
    if (cols < 1) cols = 1;
    long line = line_of(e, e->caret), col = e->caret - line_start(e, line);
    if (multi(w)) {
        if (line < e->top) e->top = line;
        if (line >= e->top + rows) e->top = line - rows + 1;
    }
    if (col < e->left) e->left = col;
    if (col >= e->left + cols) e->left = col - cols + 1;
}
static void changed(struct wnd *w) {
    struct edit *e = w->ctl;
    e->modified = 1;
    scroll_to_caret(w);
    wnd_invalidate(w, 1);
    notify(w, EN_CHANGE);
}
/* Replaces the selection with s (n bytes). */
static int replace_sel(struct wnd *w, const char *s, long n) {
    struct edit *e = w->ctl;
    long lo = sel_lo(e), hi = sel_hi(e);
    if (e->len - (hi - lo) + n > e->limit) { notify(w, EN_MAXTEXT); n = e->limit - (e->len - (hi - lo)); if (n < 0) n = 0; }
    if (!ensure(e, e->len - (hi - lo) + n)) return 0;
    long tail = e->len - hi;
    if (n != hi - lo) for (long i = 0; i < tail; i++) {
        long from = n > hi - lo ? hi + tail - 1 - i : hi + i, to = from - (hi - lo) + n;
        e->text[to] = e->text[from];
    }
    for (long i = 0; i < n; i++) e->text[lo + i] = s[i];
    e->len += n - (hi - lo);
    e->text[e->len] = 0;
    e->anchor = e->caret = lo + n;
    return 1;
}
static void set_text(struct wnd *w, const char *s) {
    struct edit *e = w->ctl;
    e->anchor = 0; e->caret = e->len;
    long n = s ? slen(s) : 0;
    if (!multi(w)) { long k = 0; while (k < n && s[k] != '\r' && s[k] != '\n') k++; n = k; }   /* (one line) */
    replace_sel(w, s ? s : "", n);
    e->anchor = e->caret = 0;
    e->top = e->left = 0;
    e->modified = 0;
    wnd_invalidate(w, 1);
}
/* Text from the clipboard (Crimson's has \n): \r\n in a multi-line box. */
static void paste(struct wnd *w) {
    struct edit *e = w->ctl;
    if (w->style & ES_READONLY) return;
    long n = clipboard_get(0, 0);
    if (n <= 0) return;
    char *t = malloc(n + 1), *u = malloc(2 * n + 1);
    if (!t || !u) { free(t); free(u); return; }
    clipboard_get(t, n + 1);
    long k = 0;
    for (long i = 0; i < n; i++) {
        if (t[i] == '\r') continue;
        if (t[i] == '\n') { if (!multi(w)) break; u[k++] = '\r'; }
        u[k++] = t[i];
    }
    if (k || sel_hi(e) > sel_lo(e)) { replace_sel(w, u, k); changed(w); }
    free(t); free(u);
}
static void copy(struct wnd *w) {
    struct edit *e = w->ctl;
    long lo = sel_lo(e), hi = sel_hi(e);
    if (hi <= lo || (w->style & ES_PASSWORD)) return;
    char *t = malloc(hi - lo + 1);
    if (!t) return;
    long k = 0;
    for (long i = lo; i < hi; i++) if (e->text[i] != '\r') t[k++] = e->text[i];
    clipboard_set(t, k);
    free(t);
}
/* Where the text starts across: a one-line box may be right-aligned or centred. */
static int text_x(struct wnd *w) {
    struct edit *e = w->ctl;
    if ((w->style & ES_MULTILINE) || !(w->style & (ES_RIGHT | ES_CENTER))) return PAD;
    long room = (w->cw - 2 * PAD) / FONT_W;
    if (e->len >= room) return PAD;
    int spare = (int)(room - e->len) * FONT_W;
    return PAD + ((w->style & ES_RIGHT) ? spare : spare / 2);
}
/* Where a click at (x, y) puts the caret. */
static long pos_at(struct wnd *w, int x, int y) {
    struct edit *e = w->ctl;
    x -= text_x(w) - PAD;
    long line = multi(w) ? e->top + (y - PAD) / FONT_H : 0;
    if (y < PAD && multi(w)) line = e->top - 1;
    if (line < 0) line = 0;
    long lc = line_count(e);
    if (line >= lc) line = lc - 1;
    long s = line_start(e, line), end = line_end(e, s);
    long col = e->left + (x - PAD + FONT_W / 2) / FONT_W;
    if (col < 0) col = 0;
    return s + col > end ? end : s + col;
}
static void move_caret(struct wnd *w, long to, int extend) {
    struct edit *e = w->ctl;
    if (to < 0) to = 0;
    if (to > e->len) to = e->len;
    if (to > 0 && to < e->len && e->text[to - 1] == '\r' && e->text[to] == '\n') to += to > e->caret ? 1 : -1;   /* (never inside \r\n) */
    e->caret = to;
    if (!extend) e->anchor = to;
    scroll_to_caret(w);
    wnd_invalidate(w, 1);
}
static void edit_key(struct wnd *w, unsigned vk) {
    struct edit *e = w->ctl;
    int shift = (key_mods() & MOD_SHIFT_KEY) != 0, ctrl = (key_mods() & MOD_CTRL_KEY) != 0;
    long line = line_of(e, e->caret), s = line_start(e, line), col = e->caret - s;
    long rows = (w->ch - 2 * PAD) / FONT_H;
    if (rows < 1) rows = 1;
    switch (vk) {
        case 0x25: move_caret(w, !shift && sel_hi(e) > sel_lo(e) ? sel_lo(e) : e->caret - 1, shift); break;   /* left */
        case 0x27: move_caret(w, !shift && sel_hi(e) > sel_lo(e) ? sel_hi(e) : e->caret + 1, shift); break;   /* right */
        case 0x24: move_caret(w, ctrl ? 0 : s, shift); break;                                                 /* home */
        case 0x23: move_caret(w, ctrl ? e->len : line_end(e, s), shift); break;                               /* end */
        case 0x26: case 0x28: case 0x21: case 0x22: {                                                         /* up, down, page */
            if (!multi(w)) break;
            long d = vk == 0x26 ? -1 : vk == 0x28 ? 1 : vk == 0x21 ? -rows : rows;
            long nl = line + d, lc = line_count(e);
            if (nl < 0) nl = 0;
            if (nl >= lc) nl = lc - 1;
            long ns = line_start(e, nl), ne = line_end(e, ns);
            move_caret(w, ns + col > ne ? ne : ns + col, shift);
            break;
        }
        case 0x2E:                                                                                             /* delete */
            if (w->style & ES_READONLY) break;
            if (sel_hi(e) == sel_lo(e)) {
                if (e->caret >= e->len) break;
                e->caret += (e->text[e->caret] == '\r' && e->caret + 1 < e->len && e->text[e->caret + 1] == '\n') ? 2 : 1;
            }
            replace_sel(w, "", 0);
            changed(w);
            break;
    }
}
static void edit_char(struct wnd *w, unsigned ch) {
    struct edit *e = w->ctl;
    int ro = (w->style & ES_READONLY) != 0;
    switch (ch) {
        case 1: e->anchor = 0; e->caret = e->len; wnd_invalidate(w, 1); return;   /* Ctrl+A */
        case 3: copy(w); return;                                                    /* Ctrl+C */
        case 22: if (!ro) paste(w); return;                                         /* Ctrl+V */
        case 24: if (!ro) { copy(w); if (sel_hi(e) > sel_lo(e)) { replace_sel(w, "", 0); changed(w); } } return;   /* Ctrl+X */
        case 8:                                                                     /* backspace */
            if (ro) return;
            if (sel_hi(e) == sel_lo(e)) {
                if (!e->caret) return;
                e->anchor = e->caret - ((e->caret >= 2 && e->text[e->caret - 1] == '\n' && e->text[e->caret - 2] == '\r') ? 2 : 1);
            }
            replace_sel(w, "", 0);
            changed(w);
            return;
        case '\r':
            if (ro || !multi(w)) return;
            replace_sel(w, "\r\n", 2);
            changed(w);
            return;
    }
    if (ch < 32 || ro) return;
    if ((w->style & ES_NUMBER) && (ch < '0' || ch > '9')) return;
    char c = (char)ch;
    replace_sel(w, &c, 1);
    changed(w);
}
static void edit_paint(struct wnd *w) {
    struct edit *e = w->ctl;
    HANDLE dc = paint_begin(w);
    int ro = (w->style & ES_READONLY) || !w->enabled;
    unsigned bg = ro ? parent_colour(w, WM_CTLCOLORSTATIC, dc, C_FACE) : parent_colour(w, WM_CTLCOLOREDIT, dc, C_WINDOW);
    fill(dc, 0, 0, w->cw, w->ch, bg);
    if (w->style & WS_BORDER || w->exstyle & WS_EX_CLIENTEDGE) gdi_frame(dc, 0, 0, w->cw, w->ch, wnd_top(w)->focus == w ? C_SELECT : C_EDGE);
    long rows = multi(w) ? (w->ch - 2 * PAD + FONT_H - 1) / FONT_H : 1, cols = (w->cw - 2 * PAD) / FONT_W + 1;
    int y0 = multi(w) ? PAD : (w->ch - FONT_H) / 2;
    long lo = sel_lo(e), hi = sel_hi(e);
    int focused = wnd_top(w)->focus == w;
    long s = line_start(e, e->top);
    int x0 = text_x(w);
    for (long r = 0; r < rows && s <= e->len; r++) {
        long end = line_end(e, s);
        int y = y0 + (int)r * FONT_H;
        char buf[512];
        for (long c = e->left; c < e->left + cols && s + c < end; c++) {
            long p = s + c;
            int x = x0 + (int)(c - e->left) * FONT_W;
            char ch = (w->style & ES_PASSWORD) ? '*' : e->text[p];
            buf[0] = ch;
            int sel = p >= lo && p < hi && focused;
            if (sel) fill(dc, x, y, x + FONT_W, y + FONT_H, C_SELECT);
            gdi_text(dc, x, y, buf, 1, sel ? 0xFFFFFF : ro && !w->enabled ? C_GREY : C_TEXT);
        }
        if (focused && e->caret >= s && e->caret <= end && e->caret - s >= e->left) {
            int x = x0 + (int)(e->caret - s - e->left) * FONT_W;
            fill(dc, x, y, x + 2, y + FONT_H, C_TEXT);
        }
        long next = end;
        while (next < e->len && e->text[next] != '\n') next++;
        if (next >= e->len) break;
        s = next + 1;
    }
    wnd_dc_done(dc);
}
static WINAPI i64 edit_proc(HANDLE h, unsigned m, u64 wp, i64 lp) {
    struct wnd *w = wnd_of(h);
    if (!w) return 0;
    struct edit *e = w->ctl;
    switch (m) {
        case WM_NCCREATE: {
            e = w->ctl = zalloc(sizeof(struct edit));
            if (!e || !ensure(e, 64)) return 0;
            e->limit = multi(w) ? 1000000 : 32767;
            if (w->text[0]) { set_text(w, w->text); w->text[0] = 0; }   /* (the window text is its first text) */
            return 1;
        }
        case WM_NCDESTROY: if (e) { free(e->text); free(e); } w->ctl = 0; return 0;
        case WM_PAINT: edit_paint(w); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_SETTEXT: {
            char *t = 0;
            if (lp && w->unicode) t = win_narrow((const WORD *)lp);
            set_text(w, w->unicode ? t : (const char *)lp);
            free(t);
            notify(w, EN_CHANGE);
            return 1;
        }
        case WM_GETTEXT: return wnd_text_get(e->text, (void *)lp, (long)wp, w->unicode);
        case WM_GETTEXTLENGTH: return wnd_text_len(e->text, w->unicode);
        case WM_SETFOCUS:
            if (!multi(w)) { e->anchor = 0; e->caret = e->len; }    /* (a one-line box selects all, as Windows does) */
            wnd_invalidate(w, 1); notify(w, EN_SETFOCUS); return 0;
        case WM_KILLFOCUS: wnd_invalidate(w, 1); notify(w, EN_KILLFOCUS); return 0;
        case WM_ENABLE: wnd_invalidate(w, 1); return 0;
        case WM_GETDLGCODE: return DLGC_WANTCHARS | DLGC_WANTARROWS | (multi(w) && (w->style & ES_WANTRETURN) ? DLGC_WANTALLKEYS : 0);
        case WM_KEYDOWN: edit_key(w, (unsigned)wp); return 0;
        case WM_CHAR: edit_char(w, (unsigned)wp); return 0;
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
            extern struct wnd *wnd_capture_set(struct wnd *);
            int x = (short)(lp & 0xFFFF), y = (short)(lp >> 16 & 0xFFFF);
            move_caret(w, pos_at(w, x, y), (wp & 4) != 0);       /* (MK_SHIFT extends) */
            e->dragging = 1;
            wnd_capture_set(w);
            return 0;
        }
        case WM_MOUSEMOVE:
            if (e->dragging && (wp & 1)) move_caret(w, pos_at(w, (short)(lp & 0xFFFF), (short)(lp >> 16 & 0xFFFF)), 1);
            return 0;
        case WM_LBUTTONUP: { extern struct wnd *wnd_capture_set(struct wnd *); e->dragging = 0; wnd_capture_set(0); return 0; }
        case WM_MOUSEWHEEL:
            if (!multi(w)) return 0;
            e->top -= (short)(wp >> 16) / 40;
            if (e->top > line_count(e) - 1) e->top = line_count(e) - 1;
            if (e->top < 0) e->top = 0;
            wnd_invalidate(w, 1);
            return 0;
        case EM_GETSEL:
            if (wp) *(DWORD *)wp = (DWORD)sel_lo(e);
            if (lp) *(DWORD *)lp = (DWORD)sel_hi(e);
            return (i64)((sel_hi(e) & 0xFFFF) << 16 | (sel_lo(e) & 0xFFFF));
        case EM_SETSEL: {
            long a = (long)(i64)wp, b = (long)lp;
            if (a < 0) { e->anchor = e->caret; wnd_invalidate(w, 1); return 0; }   /* (-1: deselect) */
            if (b < 0 || b > e->len) b = e->len;
            if (a > e->len) a = e->len;
            e->anchor = a; e->caret = b;
            scroll_to_caret(w);
            wnd_invalidate(w, 1);
            return 0;
        }
        case EM_SCROLLCARET: scroll_to_caret(w); wnd_invalidate(w, 1); return 1;
        case EM_GETMODIFY: return e->modified;
        case EM_SETMODIFY: e->modified = wp != 0; return 0;
        case EM_GETLINECOUNT: return line_count(e);
        case EM_LINEINDEX: { long l = (i64)wp < 0 ? line_of(e, e->caret) : (long)wp; return l < line_count(e) ? line_start(e, l) : -1; }
        case EM_LINELENGTH: { long s = line_start(e, line_of(e, (i64)wp < 0 ? e->caret : (long)wp)); return line_end(e, s) - s; }
        case EM_LINEFROMCHAR: return line_of(e, (i64)wp < 0 ? e->caret : (long)wp);
        case EM_GETFIRSTVISIBLELINE: return e->top;
        case EM_GETLINE: {
            long s = line_start(e, (long)wp), n = line_end(e, s) - s, room = lp ? *(WORD *)lp : 0;
            if (n > room) n = room;
            for (long i = 0; i < n; i++) ((char *)lp)[i] = e->text[s + i];
            return n;
        }
        case EM_REPLACESEL: {
            char *t = 0;
            if (lp && w->unicode) t = win_narrow((const WORD *)lp);
            const char *s = w->unicode ? t : (const char *)lp;
            if (s) { replace_sel(w, s, slen(s)); changed(w); }
            free(t);
            return 0;
        }
        case EM_LIMITTEXT: e->limit = wp ? (long)wp : 0x7FFFFFFE; return 0;
        case EM_CANUNDO: return 0;
        case EM_SCROLL: return 0;
        case EM_SETREADONLY: if (wp) w->style |= ES_READONLY; else w->style &= ~ES_READONLY; wnd_invalidate(w, 1); return 1;
        case WM_COPY: copy(w); return 0;
        case WM_CUT: copy(w); if (!(w->style & ES_READONLY) && sel_hi(e) > sel_lo(e)) { replace_sel(w, "", 0); changed(w); } return 0;
        case WM_PASTE: paste(w); return 0;
        case WM_CLEAR: if (!(w->style & ES_READONLY) && sel_hi(e) > sel_lo(e)) { replace_sel(w, "", 0); changed(w); } return 0;
        case WM_SIZE: scroll_to_caret(w); return 0;
    }
    extern i64 wnd_def(HANDLE, unsigned, u64, i64);
    return wnd_def(h, m, wp, lp);
}

/* ---------- LISTBOX ---------- */
#define LBS_NOTIFY 0x1
#define LBS_SORT 0x2
#define LB_ADDSTRING 0x180
#define LB_INSERTSTRING 0x181
#define LB_DELETESTRING 0x182
#define LB_RESETCONTENT 0x184
#define LB_SETCURSEL 0x186
#define LB_GETCURSEL 0x188
#define LB_GETTEXT 0x189
#define LB_GETTEXTLEN 0x18A
#define LB_GETCOUNT 0x18B
#define LB_SELECTSTRING 0x18C
#define LB_GETTOPINDEX 0x18E
#define LB_FINDSTRING 0x18F
#define LB_SETTOPINDEX 0x197
#define LB_GETITEMDATA 0x199
#define LB_SETITEMDATA 0x19A
#define LB_GETITEMHEIGHT 0x1A1
#define LB_FINDSTRINGEXACT 0x1A2
#define LBN_SELCHANGE 1
#define LBN_DBLCLK 2
#define ROW (FONT_H + 2)
struct item { char *text; u64 data; };
struct listbox { struct item *items; int n, cap, sel, top; };

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int cmp_nocase(const char *a, const char *b) {
    while (*a && lower(*a) == lower(*b)) { a++; b++; }
    return lower((BYTE)*a) - lower((BYTE)*b);
}
static int starts_nocase(const char *s, const char *p) { while (*p && lower(*s) == lower(*p)) { s++; p++; } return !*p; }
static int list_insert(struct wnd *w, int at, const void *s) {
    struct listbox *l = w->ctl;
    char t[WND_TEXT];
    TEXT_FROM(s, w->unicode, t);
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 16;
        struct item *it = malloc((long)cap * sizeof *it);
        if (!it) return -2;                                 /* LB_ERRSPACE */
        for (int i = 0; i < l->n; i++) it[i] = l->items[i];
        free(l->items);
        l->items = it; l->cap = cap;
    }
    if (at < 0 || at > l->n) at = l->n;
    char *copy_ = malloc(slen(t) + 1);
    if (!copy_) return -2;
    for (long i = 0; i <= slen(t); i++) copy_[i] = t[i];
    for (int i = l->n; i > at; i--) l->items[i] = l->items[i - 1];
    l->items[at].text = copy_; l->items[at].data = 0;
    l->n++;
    if (l->sel >= at) l->sel++;
    wnd_invalidate(w, 1);
    return at;
}
static void list_select(struct wnd *w, int i, int tell) {
    struct listbox *l = w->ctl;
    if (i < -1) i = -1;
    if (i >= l->n) i = l->n - 1;
    if (i == l->sel) return;
    l->sel = i;
    int rows = w->ch / ROW;
    if (rows < 1) rows = 1;
    if (i >= 0 && i < l->top) l->top = i;
    if (i >= l->top + rows) l->top = i - rows + 1;
    wnd_invalidate(w, 1);
    if (tell && (w->style & LBS_NOTIFY)) notify(w, LBN_SELCHANGE);
}
static void list_paint(struct wnd *w) {
    struct listbox *l = w->ctl;
    HANDLE dc = paint_begin(w);
    fill(dc, 0, 0, w->cw, w->ch, C_WINDOW);
    for (int i = l->top, y = 1; i < l->n && y < w->ch; i++, y += ROW) {
        int sel = i == l->sel;
        if (sel) fill(dc, 1, y, w->cw - 1, y + ROW, wnd_top(w)->focus == w ? C_SELECT : 0xCCE8FF);
        gdi_text(dc, 4, y + 1, l->items[i].text, -1, sel && wnd_top(w)->focus == w ? 0xFFFFFF : C_TEXT);
    }
    gdi_frame(dc, 0, 0, w->cw, w->ch, wnd_top(w)->focus == w ? C_SELECT : C_EDGE);
    wnd_dc_done(dc);
}
static WINAPI i64 list_proc(HANDLE h, unsigned m, u64 wp, i64 lp) {
    struct wnd *w = wnd_of(h);
    if (!w) return 0;
    struct listbox *l = w->ctl;
    switch (m) {
        case WM_NCCREATE: l = w->ctl = zalloc(sizeof(struct listbox)); if (l) l->sel = -1; return l != 0;
        case WM_NCDESTROY: if (l) { for (int i = 0; i < l->n; i++) free(l->items[i].text); free(l->items); free(l); } w->ctl = 0; return 0;
        case WM_PAINT: list_paint(w); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ENABLE: wnd_invalidate(w, 1); return 0;
        case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS;
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
            int y = (short)(lp >> 16 & 0xFFFF), i = l->top + (y - 1) / ROW;
            if (i < l->n) list_select(w, i, 1);
            if (m == WM_LBUTTONDBLCLK && i < l->n && (w->style & LBS_NOTIFY)) notify(w, LBN_DBLCLK);
            return 0;
        }
        case WM_KEYDOWN: {
            int rows = w->ch / ROW;
            if (rows < 1) rows = 1;
            int to = l->sel;
            switch (wp) {
                case 0x26: to = l->sel - 1; break;   case 0x28: to = l->sel + 1; break;
                case 0x21: to = l->sel - rows; break; case 0x22: to = l->sel + rows; break;
                case 0x24: to = 0; break;            case 0x23: to = l->n - 1; break;
                default: return 0;
            }
            if (to < 0) to = 0;
            if (l->n) list_select(w, to, 1);
            return 0;
        }
        case WM_CHAR: {                                       /* jump to the next item starting with it */
            char p[2] = { (char)wp, 0 };
            if (wp < 32) return 0;
            for (int k = 1; k <= l->n; k++) {
                int i = (l->sel + k) % l->n;
                if (starts_nocase(l->items[i].text, p)) { list_select(w, i, 1); break; }
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            int d = -(short)(wp >> 16) / 40;
            l->top += d;
            if (l->top > l->n - 1) l->top = l->n - 1;
            if (l->top < 0) l->top = 0;
            wnd_invalidate(w, 1);
            return 0;
        }
        case LB_ADDSTRING: {
            int at = l->n;
            if (w->style & LBS_SORT) {
                char t[WND_TEXT];
                TEXT_FROM((const void *)lp, w->unicode, t);
                at = 0;
                while (at < l->n && cmp_nocase(l->items[at].text, t) <= 0) at++;
            }
            return list_insert(w, at, (const void *)lp);
        }
        case LB_INSERTSTRING: return list_insert(w, (int)(i64)wp, (const void *)lp);
        case LB_DELETESTRING: {
            int i = (int)wp;
            if (i < 0 || i >= l->n) return -1;
            free(l->items[i].text);
            for (int k = i; k < l->n - 1; k++) l->items[k] = l->items[k + 1];
            l->n--;
            if (l->sel == i) l->sel = -1; else if (l->sel > i) l->sel--;
            if (l->top >= l->n && l->top) l->top = l->n - 1;
            wnd_invalidate(w, 1);
            return l->n;
        }
        case LB_RESETCONTENT:
            for (int i = 0; i < l->n; i++) free(l->items[i].text);
            l->n = 0; l->sel = -1; l->top = 0;
            wnd_invalidate(w, 1);
            return 0;
        case LB_SETCURSEL: list_select(w, (int)(i64)wp, 0); return (i64)wp < 0 || (i64)wp >= l->n ? -1 : (i64)wp;
        case LB_GETCURSEL: return l->sel;
        case LB_GETCOUNT: return l->n;
        case LB_GETTEXT: {
            int i = (int)wp;
            if (i < 0 || i >= l->n) return -1;
            return wnd_text_get(l->items[i].text, (void *)lp, 0x7FFFFFFF, w->unicode);
        }
        case LB_GETTEXTLEN: return (int)wp >= 0 && (int)wp < l->n ? wnd_text_len(l->items[wp].text, w->unicode) : -1;
        case LB_GETTOPINDEX: return l->top;
        case LB_SETTOPINDEX: if ((int)wp >= 0 && (int)wp < l->n) { l->top = (int)wp; wnd_invalidate(w, 1); return 0; } return -1;
        case LB_GETITEMDATA: return (int)wp >= 0 && (int)wp < l->n ? (i64)l->items[wp].data : -1;
        case LB_SETITEMDATA: if ((int)wp >= 0 && (int)wp < l->n) { l->items[wp].data = (u64)lp; return 0; } return -1;
        case LB_GETITEMHEIGHT: return ROW;
        case LB_FINDSTRING: case LB_FINDSTRINGEXACT: case LB_SELECTSTRING: {
            char t[WND_TEXT];
            TEXT_FROM((const void *)lp, w->unicode, t);
            for (int k = 1; k <= l->n; k++) {
                int i = ((int)(i64)wp + k) % l->n;
                if ((int)(i64)wp < 0) i = k - 1;
                int ok = m == LB_FINDSTRINGEXACT ? !cmp_nocase(l->items[i].text, t) : starts_nocase(l->items[i].text, t);
                if (ok) { if (m == LB_SELECTSTRING) list_select(w, i, 0); return i; }
            }
            return -1;
        }
    }
    extern i64 wnd_def(HANDLE, unsigned, u64, i64);
    return wnd_def(h, m, wp, lp);
}

i64 WINAPI control_dlgcode(struct wnd *w) { return wnd_send(w, WM_GETDLGCODE, 0, 0); }

void controls_register(void) {
    wnd_register(0, button_proc, 0, 0, "BUTTON", 0, 1);
    wnd_register(0, static_proc, 0, 0, "STATIC", 0, 1);
    wnd_register(CS_DBLCLKS, edit_proc, 0, 0, "EDIT", 0, 1);
    wnd_register(CS_DBLCLKS, list_proc, 0, 0, "LISTBOX", 0, 1);
    wnd_register(0, dialog_proc, 32, (HANDLE)(u64)16, "#32770", 0, 1);   /* dialogs: COLOR_BTNFACE (15) + 1 */
}
