/* dialog.c — (Ed9 V10) dialogs and what goes with them: the program's
   resources (dialog templates and strings, from its .rsrc section),
   DialogBox and CreateDialog, the dialog keys (Tab, Enter, Esc),
   MessageBox, the clipboard, and comdlg32's Open and Save As boxes.
   Written for Crimson from what they're documented to do.

   A dialog is a top-level window of the class "#32770" whose controls
   come from a template: positions in dialog units, which with Crimson's
   8x16 font are 2 pixels each way. A modal one (DialogBox) has its own
   message loop, and its owner ignores the mouse and keys until it ends. */
#include "wnd.h"

i64 wnd_def(HANDLE h, unsigned m, u64 wp, i64 lp);
i64 wnd_send_as(struct wnd *w, unsigned m, u64 wp, i64 lp, int wide);
extern int wnd_force_extra;

static long slen(const char *s) { long n = 0; while (s[n]) n++; return n; }
static void scopy(char *d, const char *s, long room) { long i = 0; for (; s && s[i] && i < room - 1; i++) d[i] = s[i]; if (room > 0) d[i] = '\0'; }
static int rd16(const BYTE *p) { return p[0] | p[1] << 8; }
static DWORD rd32(const BYTE *p) { return p[0] | (DWORD)p[1] << 8 | (DWORD)p[2] << 16 | (DWORD)p[3] << 24; }

/* ---------- Resources (.rsrc, data directory 2) ----------
   Three levels of directories: type, name, language (the first one is
   taken). Everything in them is checked to lie inside the image. */
static int in_image(u64 rva, u64 len) { return rva <= win_image_size && len <= win_image_size - rva; }
static u64 rsrc_rva, rsrc_size;
void win_rsrc_setup(u64 rva, u64 size) { if (in_image(rva, size)) { rsrc_rva = rva; rsrc_size = size; } }

/* Does directory entry `e`'s name match `want` (a number, or a name)? */
static int name_matches(DWORD name, const void *want, int wide) {
    u64 v = (u64)want;
    if (v < 0x10000) return !(name & 0x80000000u) && (name & 0xFFFF) == v;
    if (!(name & 0x80000000u)) return 0;
    char w[128];
    TEXT_FROM(want, wide, w);
    if (w[0] == '#') {                                    /* "#12": the number 12 */
        DWORD n = 0;
        for (int i = 1; w[i] >= '0' && w[i] <= '9'; i++) n = n * 10 + (DWORD)(w[i] - '0');
        return !(name & 0x80000000u) && (name & 0xFFFF) == n;
    }
    u64 off = name & 0x7FFFFFFF;
    if (off + 2 > rsrc_size) return 0;
    const BYTE *s = win_image + rsrc_rva + off;
    int len = rd16(s);
    if (off + 2 + 2 * (u64)len > rsrc_size) return 0;
    for (int i = 0; i < len; i++) {
        int a = rd16(s + 2 + 2 * i), b = (BYTE)w[i];
        if (!b) return 0;
        if (a >= 'a' && a <= 'z') a -= 32;
        if (b >= 'a' && b <= 'z') b -= 32;
        if (a != b) return 0;
    }
    return w[len] == 0;
}
/* The entry for `want` in the directory at offset `dir`: its OffsetToData, or ~0. */
static DWORD dir_find(u64 dir, const void *want, int wide) {
    if (dir + 16 > rsrc_size) return ~0u;
    const BYTE *d = win_image + rsrc_rva + dir;
    int n = rd16(d + 12) + rd16(d + 14);
    if (dir + 16 + 8 * (u64)n > rsrc_size) return ~0u;
    for (int i = 0; i < n; i++) {
        const BYTE *e = d + 16 + 8 * i;
        if (!want || name_matches(rd32(e), want, wide)) return rd32(e + 4);
    }
    return ~0u;
}
/* The data entry (16 bytes: RVA, size, ...) for type and name, or NULL. */
static const BYTE *find_res(const void *name, const void *type, int wide) {
    if (!rsrc_size) return 0;
    DWORD t = dir_find(0, type, wide);
    if (t == ~0u || !(t & 0x80000000u)) return 0;
    DWORD n = dir_find(t & 0x7FFFFFFF, name, wide);
    if (n == ~0u || !(n & 0x80000000u)) return 0;
    DWORD l = dir_find(n & 0x7FFFFFFF, 0, wide);           /* any language */
    if (l == ~0u || (l & 0x80000000u) || (u64)l + 16 > rsrc_size) return 0;
    const BYTE *data = win_image + rsrc_rva + l;
    if (!in_image(rd32(data), rd32(data + 4))) return 0;
    return data;
}
static WINAPI HANDLE FindResourceA(HANDLE mod, const char *name, const char *type) {
    (void)mod;
    const BYTE *r = find_res(name, type, 0);
    if (!r) k32_set_last_error(ERROR_RESOURCE_NAME_NOT_FOUND);
    return (HANDLE)r;
}
static WINAPI HANDLE FindResourceW(HANDLE mod, const WORD *name, const WORD *type) {
    (void)mod;
    const BYTE *r = find_res(name, type, 1);
    if (!r) k32_set_last_error(ERROR_RESOURCE_NAME_NOT_FOUND);
    return (HANDLE)r;
}
static WINAPI HANDLE FindResourceExW(HANDLE mod, const WORD *type, const WORD *name, WORD lang) { (void)lang; return FindResourceW(mod, name, type); }
static WINAPI HANDLE LoadResource(HANDLE mod, HANDLE res) { (void)mod; return res ? (HANDLE)(win_image + rd32((const BYTE *)res)) : 0; }
static WINAPI void *LockResource(HANDLE h) { return h; }
static WINAPI DWORD SizeofResource(HANDLE mod, HANDLE res) { (void)mod; return res ? rd32((const BYTE *)res + 4) : 0; }
static WINAPI BOOL FreeResource(HANDLE h) { (void)h; return 0; }

/* Strings: in blocks of 16 (RT_STRING = 6, block id/16 + 1), each a
   length then that many UTF-16 characters. */
static const WORD *find_string(unsigned id, int *len) {
    const BYTE *r = find_res((const void *)(u64)(id / 16 + 1), (const void *)6, 1);
    if (!r) return 0;
    const BYTE *p = win_image + rd32(r), *end = p + rd32(r + 4);
    for (unsigned i = 0; i < 16 && p + 2 <= end; i++) {
        int n = rd16(p);
        if (p + 2 + 2 * n > end) return 0;
        if (i == id % 16) { *len = n; return n ? (const WORD *)(p + 2) : 0; }
        p += 2 + 2 * n;
    }
    return 0;
}
static WINAPI int LoadStringW(HANDLE inst, unsigned id, WORD *buf, int room) {
    (void)inst;
    int n = 0;
    const WORD *s = find_string(id, &n);
    if (!buf) return 0;
    if (room == 0) { *(const WORD **)buf = s; return s ? n : 0; }   /* (a pointer to it, read-only) */
    if (!s) { buf[0] = 0; return 0; }
    if (n > room - 1) n = room - 1;
    for (int i = 0; i < n; i++) buf[i] = s[i];
    buf[n] = 0;
    return n;
}
static WINAPI int LoadStringA(HANDLE inst, unsigned id, char *buf, int room) {
    (void)inst;
    int n = 0;
    const WORD *s = find_string(id, &n);
    if (!buf || room <= 0) return 0;
    if (!s) { buf[0] = 0; return 0; }
    long k = win_utf16_to_utf8(s, n, buf, room - 1);
    if (k < 0) k = 0;
    buf[k] = 0;
    return (int)k;
}

/* ---------- Dialog templates ---------- */
struct dlg_item { DWORD style, ex; int x, y, cx, cy; DWORD id; const void *cls; const void *title; const void *extra; };
#define DS_SETFONT 0x40
/* A "sz_Or_Ord" field: nothing (0), a number (0xFFFF, n) or a string.
   *out gets the number as a pointer, the string, or NULL. */
static const BYTE *sz_or_ord(const BYTE *p, const BYTE *end, const void **out) {
    if (p + 2 > end) return 0;
    int w = rd16(p);
    if (w == 0) { *out = 0; return p + 2; }
    if (w == 0xFFFF) { if (p + 4 > end) return 0; *out = (const void *)(u64)rd16(p + 2); return p + 4; }
    *out = p;
    while (p + 2 <= end && rd16(p)) p += 2;
    return p + 2 <= end ? p + 2 : 0;
}
static const BYTE *align4(const BYTE *p, const BYTE *base) { return base + (((p - base) + 3) & ~3); }

/* A wide string from a template (or a number) for the program's side:
   UTF-8 for the A functions. */
static const void *for_side(const void *s, int wide, char *buf, long room) {
    if (!s || (u64)s < 0x10000 || wide) return s;
    if (win_utf16_to_utf8((const WORD *)s, -1, buf, room) < 0) buf[0] = 0;
    return buf;
}

i64 WINAPI dialog_proc(HANDLE h, unsigned m, u64 wp, i64 lp);
static struct wnd *first_tab(struct wnd *dlg);

/* Builds the dialog from its template: its window, then each control. */
static struct wnd *create_from_template(const BYTE *t, u64 size, HANDLE owner, void *proc, i64 init, int wide) {
    const BYTE *end = t + size, *p = t;
    if (size < 18) return 0;
    int ex = rd16(t) == 1 && rd16(t + 2) == 0xFFFF;
    DWORD style, exstyle;
    int count, x, y, cx, cy;
    if (ex) { exstyle = rd32(t + 8); style = rd32(t + 12); count = rd16(t + 16); p = t + 18; }
    else { style = rd32(t); exstyle = rd32(t + 4); count = rd16(t + 8); p = t + 10; }
    if (p + 8 > end) return 0;
    x = (short)rd16(p); y = (short)rd16(p + 2); cx = (short)rd16(p + 4); cy = (short)rd16(p + 6);
    p += 8;
    const void *menu, *cls, *title;
    if (!(p = sz_or_ord(p, end, &menu)) || !(p = sz_or_ord(p, end, &cls)) || !(p = sz_or_ord(p, end, &title))) return 0;
    if (style & DS_SETFONT) {                             /* (the font: Crimson has one) */
        p += ex ? 6 : 2;
        const void *face;
        if (p > end || !(p = sz_or_ord(p, end, &face))) return 0;
    }
    char tbuf[WND_TEXT], cbuf[64];
    const void *cname = cls ? for_side(cls, wide, cbuf, sizeof cbuf) : (wide ? (const void *)L"#32770" : "#32770");
    int cw = cx * 2, ch = cy * 2;
    DWORD top_style = (style & ~WS_CHILD & ~WS_VISIBLE) | WS_CAPTION;
    HANDLE dh = wnd_create(exstyle, cname, for_side(title, wide, tbuf, sizeof tbuf), top_style, x * 2, y * 2,
                           cw + 16, ch + 39, owner, 0, 0, wide);
    struct wnd *dlg = wnd_of(dh);
    if (!dlg) return 0;
    dlg->is_dialog = 1; dlg->dlgproc = proc;
    dlg->cw = cw; dlg->ch = ch;
    for (int i = 0; i < count; i++) {
        p = align4(p, t);
        struct dlg_item it;
        if (ex) {
            if (p + 24 > end) break;
            it.ex = rd32(p + 4); it.style = rd32(p + 8);
            it.x = (short)rd16(p + 12); it.y = (short)rd16(p + 14); it.cx = (short)rd16(p + 16); it.cy = (short)rd16(p + 18);
            it.id = rd32(p + 20); p += 24;
        } else {
            if (p + 18 > end) break;
            it.style = rd32(p); it.ex = rd32(p + 4);
            it.x = (short)rd16(p + 8); it.y = (short)rd16(p + 10); it.cx = (short)rd16(p + 12); it.cy = (short)rd16(p + 14);
            it.id = (DWORD)rd16(p + 16); p += 18;
        }
        if (!(p = sz_or_ord(p, end, &it.cls)) || !(p = sz_or_ord(p, end, &it.title)) || p + 2 > end) break;
        int extra = rd16(p);
        it.extra = extra ? p + 2 : 0;
        p += 2 + extra;
        char ib[WND_TEXT], icb[64];
        const void *icls = for_side(it.cls, wide, icb, sizeof icb);
        const void *ititle = (u64)it.title < 0x10000 ? 0 : for_side(it.title, wide, ib, sizeof ib);
        wnd_create(it.ex, icls, ititle, it.style | WS_CHILD, it.x * 2, it.y * 2, it.cx * 2, it.cy * 2,
                   dh, it.id, (void *)it.extra, wide);
    }
    if (!wnd_of(dh)) return 0;
    struct wnd *f = first_tab(dlg);
    i64 r = wnd_send(dlg, WM_INITDIALOG, f ? (u64)f->h : 0, init);
    if (!wnd_of(dh)) return 0;
    if (r && f && !dlg->focus) dlg->focus = f;           /* (TRUE: the first control gets the keyboard) */
    if (style & WS_VISIBLE) wnd_show(dlg, 1);
    return dlg;
}

/* The dialog's window procedure: the program's dialog procedure first;
   what it doesn't handle (returns FALSE) gets the default treatment. */
i64 WINAPI dialog_proc(HANDLE h, unsigned m, u64 wp, i64 lp) {
    struct wnd *w = wnd_of(h);
    if (!w) return 0;
    if (w->dlgproc) {
        w->msgresult = 0;
        i64 r = ((i64 (WINAPI *)(HANDLE, unsigned, u64, i64))w->dlgproc)(h, m, wp, lp);
        if (!wnd_of(h)) return r;
        if (r) {
            if (m == WM_INITDIALOG || (m >= 0x132 && m <= 0x138) || m == 0x2B || m == 0x37 || m == 0x39) return r;
            return w->msgresult;
        }
    }
    return dialog_default(w, m, wp, lp);
}
i64 dialog_default(struct wnd *w, unsigned m, u64 wp, i64 lp) {
    switch (m) {
        case WM_CLOSE: {                                   /* as if Cancel were pressed */
            struct wnd *c = wnd_child_by_id(w, IDCANCEL);
            if (!c || c->enabled) wnd_send(w, WM_COMMAND, IDCANCEL, (i64)(c ? c->h : 0));
            return 0;
        }
        case WM_ERASEBKGND: {
            LONG rc[4] = { 0, 0, w->cw, w->ch };
            gdi_fill((HANDLE)wp, rc, C_FACE);
            return 1;
        }
        case WM_SETFOCUS: {
            struct wnd *f = first_tab(w);
            if (f) wnd_set_focus(f);
            return 0;
        }
        case WM_INITDIALOG: return 1;
        case 0x0401:                                       /* DM_GETDEFID */
            return w->def_id ? (i64)(0x534B0000u | (u64)w->def_id) : (wnd_child_by_id(w, IDOK) ? (0x534B0000 | IDOK) : 0);
        case 0x0402: w->def_id = (HANDLE)wp; return 1;     /* DM_SETDEFID */
    }
    return wnd_def(w->h, m, wp, lp);
}

/* ---------- The dialog keys ---------- */
static int can_tab(struct wnd *c) { return c->visible && c->enabled && (c->style & WS_TABSTOP); }
static struct wnd *first_tab(struct wnd *dlg) {
    for (struct wnd *c = wnd_next_child(dlg, 0); c; c = wnd_next_child(dlg, c)) if (can_tab(c)) return c;
    return 0;
}
static struct wnd *next_tab(struct wnd *dlg, struct wnd *from, int back) {
    struct wnd *all[128];
    int n = 0, at = -1;
    for (struct wnd *c = wnd_next_child(dlg, 0); c && n < 128; c = wnd_next_child(dlg, c)) {
        if (c == from) at = n;
        all[n++] = c;
    }
    for (int k = 1; k <= n; k++) {
        int i = ((at < 0 ? (back ? 0 : n - 1) : at) + (back ? -k : k) + n * 2) % n;
        if (can_tab(all[i])) return all[i];
    }
    return 0;
}
static void press(struct wnd *dlg, u64 id) {
    struct wnd *b = wnd_child_by_id(dlg, id);
    if (b && !b->enabled) return;
    wnd_send(dlg, WM_COMMAND, id & 0xFFFF, (i64)(b ? b->h : 0));
}
/* IsDialogMessage: Tab moves between controls, Enter presses the default
   button, Esc is Cancel; everything else is handed on as usual. */
int dialog_is_message(struct wnd *dlg, const struct msg_ *m) {
    struct wnd *t = wnd_of(m->hwnd);
    if (!dlg || !t || wnd_top(t) != dlg) return 0;
    if (m->message == WM_KEYDOWN) {
        i64 code = t != dlg ? control_dlgcode(t) : 0;
        int vk = (int)m->w;
        if (vk == 0x09 && !(code & (DLGC_WANTTAB | DLGC_WANTALLKEYS))) {
            struct wnd *n = next_tab(dlg, t == dlg ? 0 : t, (key_mods() & MOD_SHIFT_KEY) != 0);
            if (n) wnd_set_focus(n);
            return 1;
        }
        if (vk == 0x0D && !(code & DLGC_WANTALLKEYS)) {
            if (code & (DLGC_DEFPUSHBUTTON | DLGC_UNDEFPUSHBUTTON)) press(dlg, t->id);
            else {
                i64 def = wnd_send(dlg, 0x0401, 0, 0);
                press(dlg, def ? (u64)(def & 0xFFFF) : IDOK);
            }
            return 1;
        }
        if (vk == 0x1B) { press(dlg, IDCANCEL); return 1; }
        if (vk >= 0x25 && vk <= 0x28 && t != dlg && !(code & (DLGC_WANTARROWS | DLGC_WANTALLKEYS)) && (code & DLGC_BUTTON)) {
            struct wnd *n = next_tab(dlg, t, vk == 0x25 || vk == 0x26);   /* arrows: between the buttons, as on Windows */
            if (n) wnd_set_focus(n);
            return 1;
        }
    }
    if (m->message == WM_CHAR && (m->w == '\t' || m->w == 0x1B)) return 1;
    wnd_translate(m);
    wnd_dispatch(m);
    return 1;
}

/* ---------- DialogBox, CreateDialog, EndDialog ---------- */
static i64 run_modal(struct wnd *dlg, HANDLE owner_h) {
    HANDLE me = dlg->h;
    struct wnd *owner = wnd_of(owner_h);
    if (owner) owner = wnd_top(owner);
    if (owner) { owner->enabled = 0; }
    dlg->modal = 1;
    if (!dlg->ended) wnd_show(dlg, 1);
    while (wnd_of(me) && !dlg->ended) {
        struct msg_ m;
        wnd_get_message(&m, 1, 1);
        if (m.message == WM_QUIT) { wnd_quit_pending = 1; wnd_quit_code = (int)m.w; break; }   /* (passed on to the outer loop) */
        if (!dialog_is_message(dlg, &m)) { wnd_translate(&m); wnd_dispatch(&m); }
    }
    i64 r = wnd_of(me) ? dlg->result : -1;
    if (owner && wnd_of(owner->h)) owner->enabled = 1;
    if (wnd_of(me)) wnd_destroy(dlg);
    if (owner && wnd_of(owner->h)) { extern struct wnd *wnd_activate(struct wnd *); wnd_activate(owner); }
    return r;
}
static i64 dialog_box(const BYTE *t, u64 size, HANDLE owner, void *proc, i64 init, int wide) {
    struct wnd *dlg = t ? create_from_template(t, size, owner, proc, init, wide) : 0;
    if (!dlg) { k32_set_last_error(ERROR_RESOURCE_NAME_NOT_FOUND); return -1; }
    return run_modal(dlg, owner);
}
static WINAPI i64 DialogBoxParamA(HANDLE inst, const char *name, HANDLE owner, void *proc, i64 init) {
    (void)inst;
    const BYTE *r = find_res(name, (const void *)5, 0);   /* RT_DIALOG */
    return dialog_box(r ? win_image + rd32(r) : 0, r ? rd32(r + 4) : 0, owner, proc, init, 0);
}
static WINAPI i64 DialogBoxParamW(HANDLE inst, const WORD *name, HANDLE owner, void *proc, i64 init) {
    (void)inst;
    const BYTE *r = find_res(name, (const void *)5, 1);
    return dialog_box(r ? win_image + rd32(r) : 0, r ? rd32(r + 4) : 0, owner, proc, init, 1);
}
static WINAPI i64 DialogBoxIndirectParamA(HANDLE inst, const BYTE *t, HANDLE owner, void *proc, i64 init) { (void)inst; return dialog_box(t, 1u << 20, owner, proc, init, 0); }
static WINAPI i64 DialogBoxIndirectParamW(HANDLE inst, const BYTE *t, HANDLE owner, void *proc, i64 init) { (void)inst; return dialog_box(t, 1u << 20, owner, proc, init, 1); }
static HANDLE create_dialog(const BYTE *t, u64 size, HANDLE owner, void *proc, i64 init, int wide) {
    struct wnd *dlg = t ? create_from_template(t, size, owner, proc, init, wide) : 0;
    if (!dlg) { k32_set_last_error(ERROR_RESOURCE_NAME_NOT_FOUND); return 0; }
    return dlg->h;
}
static WINAPI HANDLE CreateDialogParamA(HANDLE inst, const char *name, HANDLE owner, void *proc, i64 init) {
    (void)inst;
    const BYTE *r = find_res(name, (const void *)5, 0);
    return create_dialog(r ? win_image + rd32(r) : 0, r ? rd32(r + 4) : 0, owner, proc, init, 0);
}
static WINAPI HANDLE CreateDialogParamW(HANDLE inst, const WORD *name, HANDLE owner, void *proc, i64 init) {
    (void)inst;
    const BYTE *r = find_res(name, (const void *)5, 1);
    return create_dialog(r ? win_image + rd32(r) : 0, r ? rd32(r + 4) : 0, owner, proc, init, 1);
}
static WINAPI HANDLE CreateDialogIndirectParamA(HANDLE inst, const BYTE *t, HANDLE owner, void *proc, i64 init) { (void)inst; return create_dialog(t, 1u << 20, owner, proc, init, 0); }
static WINAPI HANDLE CreateDialogIndirectParamW(HANDLE inst, const BYTE *t, HANDLE owner, void *proc, i64 init) { (void)inst; return create_dialog(t, 1u << 20, owner, proc, init, 1); }
static WINAPI BOOL EndDialog(HANDLE h, i64 result) {
    struct wnd *w = wnd_of(h);
    if (!w || !w->is_dialog) { k32_set_last_error(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    w->result = result; w->ended = 1;
    if (!w->modal) wnd_show(w, 0);                    /* (a modeless one is hidden, as on Windows) */
    return 1;
}
static WINAPI i64 DefDlgProcA(HANDLE h, unsigned m, u64 wp, i64 lp) { struct wnd *w = wnd_of(h); return w ? dialog_default(w, m, wp, lp) : 0; }
static WINAPI BOOL IsDialogMessageA(HANDLE h, struct msg_ *m) { return m ? dialog_is_message(wnd_of(h), m) : 0; }

/* ---------- The dialog's controls ---------- */
static WINAPI HANDLE GetDlgItem(HANDLE dlg, int id) {
    struct wnd *c = wnd_child_by_id(wnd_of(dlg), (u64)(unsigned)id);
    if (!c) k32_set_last_error(1421);                     /* ERROR_CONTROL_ID_NOT_FOUND */
    return c ? c->h : 0;
}
static WINAPI i64 SendDlgItemMessageA(HANDLE dlg, int id, unsigned m, u64 wp, i64 lp) {
    struct wnd *c = wnd_child_by_id(wnd_of(dlg), (u64)(unsigned)id);
    return c ? wnd_send_as(c, m, wp, lp, 0) : 0;
}
static WINAPI i64 SendDlgItemMessageW(HANDLE dlg, int id, unsigned m, u64 wp, i64 lp) {
    struct wnd *c = wnd_child_by_id(wnd_of(dlg), (u64)(unsigned)id);
    return c ? wnd_send_as(c, m, wp, lp, 1) : 0;
}
static WINAPI BOOL SetDlgItemTextA(HANDLE dlg, int id, const char *s) { return (BOOL)SendDlgItemMessageA(dlg, id, WM_SETTEXT, 0, (i64)s); }
static WINAPI BOOL SetDlgItemTextW(HANDLE dlg, int id, const WORD *s) { return (BOOL)SendDlgItemMessageW(dlg, id, WM_SETTEXT, 0, (i64)s); }
static WINAPI unsigned GetDlgItemTextA(HANDLE dlg, int id, char *buf, int n) { return (unsigned)SendDlgItemMessageA(dlg, id, WM_GETTEXT, (u64)n, (i64)buf); }
static WINAPI unsigned GetDlgItemTextW(HANDLE dlg, int id, WORD *buf, int n) { return (unsigned)SendDlgItemMessageW(dlg, id, WM_GETTEXT, (u64)n, (i64)buf); }
static WINAPI BOOL SetDlgItemInt(HANDLE dlg, int id, unsigned v, BOOL is_signed) {
    char s[16]; int k = 0, neg = is_signed && (int)v < 0;
    unsigned u = neg ? (unsigned)-(int)v : v;
    char d[12]; int m = 0;
    do { d[m++] = (char)('0' + u % 10); u /= 10; } while (u);
    if (neg) s[k++] = '-';
    while (m) s[k++] = d[--m];
    s[k] = 0;
    return SetDlgItemTextA(dlg, id, s);
}
static WINAPI unsigned GetDlgItemInt(HANDLE dlg, int id, BOOL *ok, BOOL is_signed) {
    char s[32];
    if (ok) *ok = 0;
    if (!GetDlgItemTextA(dlg, id, s, sizeof s)) return 0;
    int i = 0, neg = 0;
    while (s[i] == ' ') i++;
    if (s[i] == '-' && is_signed) { neg = 1; i++; }
    if (s[i] < '0' || s[i] > '9') return 0;
    unsigned v = 0;
    while (s[i] >= '0' && s[i] <= '9') v = v * 10 + (unsigned)(s[i++] - '0');
    while (s[i] == ' ') i++;
    if (s[i]) return 0;
    if (ok) *ok = 1;
    return neg ? (unsigned)-(int)v : v;
}
static WINAPI BOOL CheckDlgButton(HANDLE dlg, int id, unsigned check) { SendDlgItemMessageA(dlg, id, 0xF1, check, 0); return 1; }
static WINAPI unsigned IsDlgButtonChecked(HANDLE dlg, int id) { return (unsigned)SendDlgItemMessageA(dlg, id, 0xF0, 0, 0); }
static WINAPI BOOL CheckRadioButton(HANDLE dlg, int first, int last, int check) {
    for (int id = first; id <= last; id++) SendDlgItemMessageA(dlg, id, 0xF1, id == check, 0);
    return 1;
}
static WINAPI HANDLE GetNextDlgTabItem(HANDLE dlg, HANDLE ctl, BOOL back) {
    struct wnd *d = wnd_of(dlg), *n = d ? next_tab(d, wnd_of(ctl), back) : 0;
    return n ? n->h : 0;
}
static WINAPI BOOL MapDialogRect(HANDLE dlg, LONG *rc) { (void)dlg; if (!rc) return 0; for (int i = 0; i < 4; i++) rc[i] *= 2; return 1; }
static WINAPI LONG GetDialogBaseUnits(void) { return 8 | 16 << 16; }

/* ---------- MessageBox ----------
   A small dialog built on the spot: the text, then a row of buttons. */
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

static int box_escape;                              /* what Esc or the close box answers */
static WINAPI i64 box_proc(HANDLE h, unsigned m, u64 wp, i64 lp) {
    (void)lp;
    if (m == WM_INITDIALOG) return 1;
    if (m == WM_COMMAND) {
        unsigned id = (unsigned)(wp & 0xFFFF);
        if (id == IDCANCEL && !wnd_child_by_id(wnd_of(h), IDCANCEL)) id = (unsigned)box_escape;
        if (id) EndDialog(h, id);
        return 1;
    }
    return 0;
}
static int message_box(HANDLE owner, const char *text, const char *caption, unsigned type) {
    static const char *const sets[][3] = { {"OK"}, {"OK", "Cancel"}, {"&Abort", "&Retry", "&Ignore"}, {"&Yes", "&No", "Cancel"},
                                           {"&Yes", "&No"}, {"&Retry", "Cancel"}, {"Cancel", "&Try Again", "&Continue"} };
    static const int ids[][3] = { {1}, {1, 2}, {3, 4, 5}, {6, 7, 2}, {6, 7}, {4, 2}, {2, 10, 11} };
    static const int esc[] = { 1, 2, 3, 2, 0, 2, 2 };   /* (Yes/No: Esc does nothing) */
    unsigned kind = type & 0xF;
    if (kind > 6) kind = 0;
    int nb = kind == 0 ? 1 : (kind == 1 || kind == 4 || kind == 5) ? 2 : 3;
    /* Lines: at its line breaks, and at 64 characters. */
    int lines = 1, col = 0, widest = 0;
    for (const char *p = text; *p; p++) {
        if (*p == '\n' || col == 64) { lines++; if (col > widest) widest = col; col = 0; if (*p == '\n') continue; }
        if (*p != '\r') col++;
    }
    if (col > widest) widest = col;
    int cw = widest * 8 + 48, bw = 88, gap = 10;
    if (cw < nb * (bw + gap) + 30) cw = nb * (bw + gap) + 30;
    if (cw < 260) cw = 260;
    int ch = lines * 16 + 76;
    HANDLE dh = wnd_create(0, "#32770", caption, WS_POPUP | WS_CAPTION, CW_USEDEFAULT, CW_USEDEFAULT, cw + 16, ch + 39, owner, 0, 0, 0);
    struct wnd *dlg = wnd_of(dh);
    if (!dlg) return 0;
    dlg->is_dialog = 1; dlg->dlgproc = (void *)box_proc;
    dlg->cw = cw; dlg->ch = ch;
    wnd_create(0, "STATIC", text, WS_CHILD | WS_VISIBLE, 20, 18, cw - 40, lines * 16 + 4, dh, 0xFFFF, 0, 0);
    int x = cw - nb * (bw + gap) - 10 + gap;
    for (int i = 0; i < nb; i++, x += bw + gap)
        wnd_create(0, "BUTTON", sets[kind][i], WS_CHILD | WS_VISIBLE | WS_TABSTOP | (i == 0 ? 1 : 0), x, ch - 42, bw, 28,
                   dh, (u64)ids[kind][i], 0, 0);
    int def = (type >> 8) & 0xF;                     /* MB_DEFBUTTON2, 3 */
    struct wnd *f = wnd_child_by_id(dlg, (u64)ids[kind][def < nb ? def : 0]);
    dlg->focus = f;
    dlg->def_id = (HANDLE)(u64)ids[kind][def < nb ? def : 0];
    box_escape = esc[kind];
    message_beep(type);
    wnd_force_extra = 1;
    wnd_show(dlg, 1);
    wnd_force_extra = 0;
    if (dlg->crimson < 0) {                           /* (no desktop to show it on: in the terminal) */
        wnd_destroy(dlg);
        print("["); print(caption); print("] "); print(text); print("\n");
        return ids[kind][0];
    }
    i64 r = run_modal(dlg, owner);
    return r > 0 ? (int)r : (esc[kind] ? esc[kind] : ids[kind][0]);
}
static WINAPI int MessageBoxA(HANDLE h, const char *text, const char *caption, unsigned type) {
    return message_box(h, text ? text : "", caption ? caption : "Error", type);
}
static WINAPI int MessageBoxW(HANDLE h, const WORD *text, const WORD *caption, unsigned type) {
    char *t = text ? win_narrow(text) : 0, *c = caption ? win_narrow(caption) : 0;
    int r = MessageBoxA(h, t, c, type);
    free(t); free(c);
    return r;
}
static WINAPI int MessageBoxExA(HANDLE h, const char *t, const char *c, unsigned type, WORD lang) { (void)lang; return MessageBoxA(h, t, c, type); }
static WINAPI int MessageBoxExW(HANDLE h, const WORD *t, const WORD *c, unsigned type, WORD lang) { (void)lang; return MessageBoxW(h, t, c, type); }
int win_message_box(const char *text, const char *caption, unsigned type) { return MessageBoxA(0, text, caption, type); }   /* (Ed9 V9) crash reports */

/* ---------- The clipboard: Crimson's (text) ---------- */
static void *clip_handed;                          /* the last block GetClipboardData gave (it's freed next time) */
static WINAPI BOOL OpenClipboard(HANDLE h) { (void)h; return 1; }
static WINAPI BOOL CloseClipboard(void) { return 1; }
static WINAPI BOOL EmptyClipboard(void) { clipboard_set("", 0); return 1; }
static WINAPI HANDLE GetClipboardOwner(void) { return 0; }
static WINAPI BOOL IsClipboardFormatAvailable(unsigned fmt) { return (fmt == 1 || fmt == 7 || fmt == 13) && clipboard_get(0, 0) > 0; }
static WINAPI int CountClipboardFormats(void) { return clipboard_get(0, 0) > 0 ? 2 : 0; }
static WINAPI unsigned EnumClipboardFormats(unsigned after) { if (clipboard_get(0, 0) <= 0) return 0; return after == 0 ? 13 : after == 13 ? 1 : 0; }
/* CF_TEXT (1, and CF_OEMTEXT 7) or CF_UNICODETEXT (13); \r\n becomes \n. */
static WINAPI HANDLE SetClipboardData(unsigned fmt, HANDLE data) {
    if (!data) return 0;
    char *t = fmt == 13 ? win_narrow((const WORD *)data) : 0;
    const char *s = fmt == 13 ? t : (fmt == 1 || fmt == 7) ? (const char *)data : 0;
    if (!s) { free(t); k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    long n = slen(s), k = 0;
    char *u = malloc(n + 1);
    if (u) {
        for (long i = 0; i < n; i++) if (s[i] != '\r') u[k++] = s[i];
        clipboard_set(u, k);
        free(u);
    }
    free(t);
    return data;
}
static WINAPI HANDLE GetClipboardData(unsigned fmt) {
    if (fmt != 1 && fmt != 7 && fmt != 13) return 0;
    long n = clipboard_get(0, 0);
    if (n <= 0) return 0;
    char *t = malloc(n + 1);
    if (!t) return 0;
    clipboard_get(t, n + 1);
    long lines = 0;
    for (long i = 0; i < n; i++) if (t[i] == '\n') lines++;
    char *u = win_malloc(n + lines + 1);
    if (!u) { free(t); return 0; }
    long k = 0;
    for (long i = 0; i < n; i++) { if (t[i] == '\n') u[k++] = '\r'; u[k++] = t[i]; }
    u[k] = 0;
    free(t);
    if (clip_handed) win_free(clip_handed);
    if (fmt == 13) {
        long wn = win_utf8_to_utf16(u, -1, 0, 0);
        WORD *w = wn > 0 ? win_malloc(2 * wn) : 0;
        if (w) win_utf8_to_utf16(u, -1, w, wn);
        win_free(u);
        clip_handed = w;
        return w;
    }
    clip_handed = u;
    return u;
}

/* ---------- comdlg32: the Open and Save As boxes ----------
   A dialog of Crimson's: the folder, its contents (folders first, then
   the files that match the program's filter), a name, and Open/Save and
   Cancel. It shows what the program may see: in a sandbox, its own
   folders (and opening a file elsewhere asks you first, as always). */
struct ofn {                                       /* OPENFILENAME (64-bit), the fields used */
    DWORD size; HANDLE owner, inst; const void *filter; void *custom; DWORD custom_max, filter_index;
    void *file; DWORD file_max; void *file_title; DWORD file_title_max; const void *initial_dir, *title;
    DWORD flags; WORD file_offset, file_ext; const void *def_ext;
};
#define OFN_OVERWRITEPROMPT 0x2
#define OFN_FILEMUSTEXIST 0x1000
#define ID_FOLDER 100
#define ID_LIST 101
#define ID_NAME 102
#define ID_SHOWN 103
#define FD_MAX_ENTRIES 512

struct fdlg {
    int save, wide;
    char dir[WPATH];                               /* the folder, Windows style */
    char pattern[64];                              /* "*.txt" (from the filter), or "*" */
    char def_ext[16];
    char chosen[WPATH];
    unsigned flags;
    char names[FD_MAX_ENTRIES][FS_NAME + 2];       /* what the list shows */
    BYTE is_dir[FD_MAX_ENTRIES];
    int n;
};
static struct fdlg *fd;

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
/* "*.txt" against a name (* and ? only, case ignored). */
static int wild(const char *p, const char *s) {
    if (!*p) return !*s;
    if (*p == '*') { for (;; s++) { if (wild(p + 1, s)) return 1; if (!*s) return 0; } }
    if (!*s) return 0;
    if (*p != '?' && lower(*p) != lower(*s)) return 0;
    return wild(p + 1, s + 1);
}
static int matches(const char *name) {
    const char *p = fd->pattern;                   /* "*.txt;*.log": any of them */
    char one[64];
    while (*p) {
        int k = 0;
        while (*p && *p != ';' && k < 63) one[k++] = *p++;
        one[k] = 0;
        if (*p == ';') p++;
        if (wild(one, name)) return 1;
    }
    return 0;
}
static void join(char *out, const char *dir, const char *name) {
    long n = slen(dir);
    scopy(out, dir, WPATH);
    if (n && out[n - 1] != '\\' && n < WPATH - 1) out[n++] = '\\';
    scopy(out + n, name, WPATH - n);
}
static void fill_list(HANDLE dlg) {
    char cpath[WPATH];
    SendDlgItemMessageA(dlg, ID_LIST, 0x184, 0, 0);          /* LB_RESETCONTENT */
    fd->n = 0;
    SetDlgItemTextA(dlg, ID_FOLDER, fd->dir);
    if (win_to_crimson(fd->dir, cpath)) return;
    int at_root = slen(fd->dir) <= 3;
    if (!at_root) { scopy(fd->names[fd->n], "..", FS_NAME); fd->is_dir[fd->n++] = 1; }
    for (int pass = 0; pass < 2; pass++) {                  /* folders, then files */
        long cursor = 0;
        struct entry e;
        while (fd->n < FD_MAX_ENTRIES && list_folder(cpath[0] ? cpath : "/", &cursor, &e) > 0) {
            if ((pass == 0) != (e.is_dir != 0)) continue;
            char shown[FS_NAME];
            win_unmangle(e.name, shown, sizeof shown);
            if (!e.is_dir && !matches(shown)) continue;
            scopy(fd->names[fd->n], shown, FS_NAME);
            fd->is_dir[fd->n++] = e.is_dir != 0;
        }
    }
    for (int i = 0; i < fd->n; i++) {
        char row[FS_NAME + 4];
        if (fd->is_dir[i]) { row[0] = '['; scopy(row + 1, fd->names[i], FS_NAME); long k = slen(row); row[k] = ']'; row[k + 1] = 0; }
        else scopy(row, fd->names[i], sizeof row);
        SendDlgItemMessageA(dlg, ID_LIST, 0x180, 0, (i64)row);   /* LB_ADDSTRING */
    }
}
static void go_into(HANDLE dlg, const char *name) {
    if (name[0] == '.' && name[1] == '.' && !name[2]) {
        long n = slen(fd->dir);
        if (n && fd->dir[n - 1] == '\\') n--;
        while (n > 0 && fd->dir[n - 1] != '\\') n--;
        if (n <= 3) n = 3;                                   /* "C:\" */
        fd->dir[n] = 0;
    } else {
        char next[WPATH];
        join(next, fd->dir, name);
        scopy(fd->dir, next, WPATH);
    }
    fill_list(dlg);
}
/* OK: a folder name opens it; a file name (with the default extension
   added if it has none) is the answer, if Save's or Open's rules allow. */
static int accept_name(HANDLE dlg) {
    char name[WPATH], full[WPATH], cpath[WPATH];
    GetDlgItemTextA(dlg, ID_NAME, name, sizeof name);
    if (!name[0]) return 0;
    if (name[1] == ':' || name[0] == '\\') scopy(full, name, WPATH); else join(full, fd->dir, name);
    if (win_to_crimson(full, cpath)) { MessageBoxA(dlg, "That name can't be used.", fd->save ? "Save As" : "Open", 0x30); return 0; }
    long size;
    int kind = file_info(cpath[0] ? cpath : "/", &size);
    if (kind == 1) { scopy(fd->dir, full, WPATH); SetDlgItemTextA(dlg, ID_NAME, ""); fill_list(dlg); return 0; }
    const char *base = full + slen(full);
    while (base > full && base[-1] != '\\') base--;
    int has_dot = 0;
    for (const char *p = base; *p; p++) if (*p == '.') has_dot = 1;
    if (!has_dot && fd->def_ext[0]) {
        long n = slen(full);
        if (n + 1 + slen(fd->def_ext) < WPATH) { full[n] = '.'; scopy(full + n + 1, fd->def_ext, WPATH - n - 1); }
        if (!win_to_crimson(full, cpath)) kind = file_info(cpath, &size);
    }
    if (!fd->save && kind < 0 && (fd->flags & OFN_FILEMUSTEXIST)) {
        MessageBoxA(dlg, "That file isn't there. Check the name and try again.", "Open", 0x30);
        return 0;
    }
    if (fd->save && kind == 0 && (fd->flags & OFN_OVERWRITEPROMPT)) {
        char q[WPATH + 64];
        scopy(q, base, WPATH);
        scopy(q + slen(q), " already exists.\nDo you want to replace it?", 64);
        if (MessageBoxA(dlg, q, "Confirm Save As", 0x34) != 6) return 0;
    }
    scopy(fd->chosen, full, WPATH);
    return 1;
}
static WINAPI i64 file_dlg_proc(HANDLE h, unsigned m, u64 wp, i64 lp) {
    (void)lp;
    if (m == WM_INITDIALOG) { fill_list(h); return 1; }
    if (m != WM_COMMAND) return 0;
    int id = (int)(wp & 0xFFFF), code = (int)(wp >> 16 & 0xFFFF);
    if (id == ID_LIST) {
        int i = (int)SendDlgItemMessageA(h, ID_LIST, 0x188, 0, 0);   /* LB_GETCURSEL */
        if (i < 0 || i >= fd->n) return 1;
        if (code == 1 && !fd->is_dir[i]) SetDlgItemTextA(h, ID_NAME, fd->names[i]);   /* LBN_SELCHANGE */
        if (code == 2) {                                             /* LBN_DBLCLK */
            if (fd->is_dir[i]) go_into(h, fd->names[i]);
            else { SetDlgItemTextA(h, ID_NAME, fd->names[i]); if (accept_name(h)) EndDialog(h, 1); }
        }
        return 1;
    }
    if (id == IDOK) {
        HANDLE list = GetDlgItem(h, ID_LIST);
        int i = (int)SendDlgItemMessageA(h, ID_LIST, 0x188, 0, 0);
        char name[8];
        GetDlgItemTextA(h, ID_NAME, name, sizeof name);
        struct wnd *lw = wnd_of(list);
        if (!name[0] && i >= 0 && i < fd->n && fd->is_dir[i] && lw && wnd_top(lw)->focus == lw) { go_into(h, fd->names[i]); return 1; }
        if (accept_name(h)) EndDialog(h, 1);
        return 1;
    }
    if (id == IDCANCEL) { EndDialog(h, 0); return 1; }
    return 0;
}
/* The filter: pairs of strings ("Text files", "*.txt", ...), ending in an
   empty one. nFilterIndex (from 1) picks the pair. */
static void read_filter(const struct ofn *o, int wide) {
    scopy(fd->pattern, "*", sizeof fd->pattern);
    if (!o->filter) return;
    int want = o->filter_index ? (int)o->filter_index : 1;
    if (wide) {
        const WORD *p = o->filter;
        for (int pair = 1; *p; pair++) {
            while (*p) p++;
            p++;
            if (pair == want) { long k = win_utf16_to_utf8(p, -1, fd->pattern, sizeof fd->pattern); if (k < 0) fd->pattern[0] = 0; return; }
            while (*p) p++;
            p++;
        }
    } else {
        const char *p = o->filter;
        for (int pair = 1; *p; pair++) {
            p += slen(p) + 1;
            if (pair == want) { scopy(fd->pattern, p, sizeof fd->pattern); return; }
            p += slen(p) + 1;
        }
    }
}
static DWORD comdlg_error;
static BOOL file_dialog(struct ofn *o, int save, int wide) {
    comdlg_error = 0;
    if (!o || !o->file || !o->file_max) { comdlg_error = 0x3001; return 0; }   /* FNERR_... */
    struct fdlg *mine = malloc(sizeof *mine);
    if (!mine) return 0;
    for (unsigned i = 0; i < sizeof *mine; i++) ((BYTE *)mine)[i] = 0;
    struct fdlg *outer = fd;
    fd = mine;
    fd->save = save; fd->wide = wide; fd->flags = o->flags;
    read_filter(o, wide);
    if (o->def_ext) TEXT_FROM(o->def_ext, wide, fd->def_ext);
    char init[WPATH] = "";
    if (o->initial_dir) TEXT_FROM(o->initial_dir, wide, init);
    if (init[0]) scopy(fd->dir, init, WPATH); else win_get_cwd(fd->dir, WPATH);
    char start_name[WPATH] = "";
    TEXT_FROM(o->file, wide, start_name);
    char title[128];
    if (o->title) TEXT_FROM(o->title, wide, title); else scopy(title, save ? "Save As" : "Open", sizeof title);

    int cw = 460, ch = 330;
    HANDLE dh = wnd_create(0, "#32770", title, WS_POPUP | WS_CAPTION, CW_USEDEFAULT, CW_USEDEFAULT, cw + 16, ch + 39, o->owner, 0, 0, 0);
    struct wnd *dlg = wnd_of(dh);
    if (!dlg) { fd = outer; free(mine); return 0; }
    dlg->is_dialog = 1; dlg->dlgproc = (void *)file_dlg_proc;
    dlg->cw = cw; dlg->ch = ch;
    wnd_create(0, "STATIC", "Folder:", WS_CHILD | WS_VISIBLE, 12, 12, 64, 18, dh, 0xFFFF, 0, 0);
    wnd_create(0, "STATIC", "", WS_CHILD | WS_VISIBLE | 0x80, 76, 12, cw - 88, 18, dh, ID_FOLDER, 0, 0);   /* (SS_NOPREFIX) */
    wnd_create(0, "LISTBOX", "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER | 1, 12, 38, cw - 24, ch - 128, dh, ID_LIST, 0, 0);
    char shown[96] = "Showing: ";
    scopy(shown + 9, fd->pattern, sizeof shown - 9);
    wnd_create(0, "STATIC", shown, WS_CHILD | WS_VISIBLE | 0x80, 12, ch - 84, cw - 24, 18, dh, ID_SHOWN, 0, 0);
    wnd_create(0, "STATIC", "File name:", WS_CHILD | WS_VISIBLE, 12, ch - 58, 88, 18, dh, 0xFFFF, 0, 0);
    wnd_create(WS_EX_CLIENTEDGE, "EDIT", start_name, WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER | 0x80, 100, ch - 62, cw - 112, 24, dh, ID_NAME, 0, 0);
    wnd_create(0, "BUTTON", save ? "&Save" : "&Open", WS_CHILD | WS_VISIBLE | WS_TABSTOP | 1, cw - 204, ch - 32, 92, 26, dh, IDOK, 0, 0);
    wnd_create(0, "BUTTON", "Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP, cw - 104, ch - 32, 92, 26, dh, IDCANCEL, 0, 0);
    dlg->focus = wnd_child_by_id(dlg, ID_NAME);
    wnd_send(dlg, WM_INITDIALOG, 0, 0);
    wnd_force_extra = 1;
    i64 r = run_modal(dlg, o->owner);
    wnd_force_extra = 0;
    BOOL ok = r == 1;
    if (ok) {
        long n = slen(fd->chosen);
        if (wide) {
            long k = win_utf8_to_utf16(fd->chosen, -1, (WORD *)o->file, o->file_max);
            if (k < 0) { comdlg_error = 0x3003; ok = 0; }      /* FNERR_BUFFERTOOSMALL */
        } else if (n + 1 > (long)o->file_max) { comdlg_error = 0x3003; ok = 0; }
        else scopy(o->file, fd->chosen, o->file_max);
        if (ok) {
            const char *base = fd->chosen + n;
            while (base > fd->chosen && base[-1] != '\\') base--;
            o->file_offset = (WORD)(base - fd->chosen);
            const char *dot = 0;
            for (const char *p = base; *p; p++) if (*p == '.') dot = p;
            o->file_ext = dot ? (WORD)(dot + 1 - fd->chosen) : 0;
            if (o->file_title && o->file_title_max) {
                if (wide) win_utf8_to_utf16(base, -1, (WORD *)o->file_title, o->file_title_max);
                else scopy(o->file_title, base, o->file_title_max);
            }
        }
    }
    fd = outer;
    free(mine);
    return ok;
}
static WINAPI BOOL GetOpenFileNameA(struct ofn *o) { return file_dialog(o, 0, 0); }
static WINAPI BOOL GetOpenFileNameW(struct ofn *o) { return file_dialog(o, 0, 1); }
static WINAPI BOOL GetSaveFileNameA(struct ofn *o) { return file_dialog(o, 1, 0); }
static WINAPI BOOL GetSaveFileNameW(struct ofn *o) { return file_dialog(o, 1, 1); }
static WINAPI DWORD CommDlgExtendedError(void) { return comdlg_error; }

static const struct win_export dlg_list[] = {
    { "user32",   "CheckDlgButton",           (void *)CheckDlgButton },
    { "user32",   "CheckRadioButton",         (void *)CheckRadioButton },
    { "user32",   "CloseClipboard",           (void *)CloseClipboard },
    { "user32",   "CountClipboardFormats",    (void *)CountClipboardFormats },
    { "user32",   "CreateDialogIndirectParamA", (void *)CreateDialogIndirectParamA },
    { "user32",   "CreateDialogIndirectParamW", (void *)CreateDialogIndirectParamW },
    { "user32",   "CreateDialogParamA",       (void *)CreateDialogParamA },
    { "user32",   "CreateDialogParamW",       (void *)CreateDialogParamW },
    { "user32",   "DefDlgProcA",              (void *)DefDlgProcA },
    { "user32",   "DefDlgProcW",              (void *)DefDlgProcA },
    { "user32",   "DialogBoxIndirectParamA",  (void *)DialogBoxIndirectParamA },
    { "user32",   "DialogBoxIndirectParamW",  (void *)DialogBoxIndirectParamW },
    { "user32",   "DialogBoxParamA",          (void *)DialogBoxParamA },
    { "user32",   "DialogBoxParamW",          (void *)DialogBoxParamW },
    { "user32",   "EmptyClipboard",           (void *)EmptyClipboard },
    { "user32",   "EndDialog",                (void *)EndDialog },
    { "user32",   "EnumClipboardFormats",     (void *)EnumClipboardFormats },
    { "user32",   "GetClipboardData",         (void *)GetClipboardData },
    { "user32",   "GetClipboardOwner",        (void *)GetClipboardOwner },
    { "user32",   "GetDialogBaseUnits",       (void *)GetDialogBaseUnits },
    { "user32",   "GetDlgItem",               (void *)GetDlgItem },
    { "user32",   "GetDlgItemInt",            (void *)GetDlgItemInt },
    { "user32",   "GetDlgItemTextA",          (void *)GetDlgItemTextA },
    { "user32",   "GetDlgItemTextW",          (void *)GetDlgItemTextW },
    { "user32",   "GetNextDlgGroupItem",      (void *)GetNextDlgTabItem },
    { "user32",   "GetNextDlgTabItem",        (void *)GetNextDlgTabItem },
    { "user32",   "IsClipboardFormatAvailable", (void *)IsClipboardFormatAvailable },
    { "user32",   "IsDialogMessageA",         (void *)IsDialogMessageA },
    { "user32",   "IsDialogMessageW",         (void *)IsDialogMessageA },
    { "user32",   "IsDlgButtonChecked",       (void *)IsDlgButtonChecked },
    { "user32",   "LoadStringA",              (void *)LoadStringA },
    { "user32",   "LoadStringW",              (void *)LoadStringW },
    { "user32",   "MapDialogRect",            (void *)MapDialogRect },
    { "user32",   "MessageBeep",              (void *)MessageBeep },
    { "user32",   "MessageBoxA",              (void *)MessageBoxA },
    { "user32",   "MessageBoxExA",            (void *)MessageBoxExA },
    { "user32",   "MessageBoxExW",            (void *)MessageBoxExW },
    { "user32",   "MessageBoxW",              (void *)MessageBoxW },
    { "user32",   "OpenClipboard",            (void *)OpenClipboard },
    { "user32",   "SendDlgItemMessageA",      (void *)SendDlgItemMessageA },
    { "user32",   "SendDlgItemMessageW",      (void *)SendDlgItemMessageW },
    { "user32",   "SetClipboardData",         (void *)SetClipboardData },
    { "user32",   "SetDlgItemInt",            (void *)SetDlgItemInt },
    { "user32",   "SetDlgItemTextA",          (void *)SetDlgItemTextA },
    { "user32",   "SetDlgItemTextW",          (void *)SetDlgItemTextW },
    { "kernel32", "FindResourceA",            (void *)FindResourceA },
    { "kernel32", "FindResourceExW",          (void *)FindResourceExW },
    { "kernel32", "FindResourceW",            (void *)FindResourceW },
    { "kernel32", "FreeResource",             (void *)FreeResource },
    { "kernel32", "LoadResource",             (void *)LoadResource },
    { "kernel32", "LockResource",             (void *)LockResource },
    { "kernel32", "SizeofResource",           (void *)SizeofResource },
    { "comdlg32", "CommDlgExtendedError",     (void *)CommDlgExtendedError },
    { "comdlg32", "GetOpenFileNameA",         (void *)GetOpenFileNameA },
    { "comdlg32", "GetOpenFileNameW",         (void *)GetOpenFileNameW },
    { "comdlg32", "GetSaveFileNameA",         (void *)GetSaveFileNameA },
    { "comdlg32", "GetSaveFileNameW",         (void *)GetSaveFileNameW },
};
const struct win_module dialog_module = { dlg_list, sizeof dlg_list / sizeof *dlg_list };
