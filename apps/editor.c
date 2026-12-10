/* editor.c — Editor: a text editor in a window of its own.

   Run it from the sidebar, from Files (double-click a text file), or in a
   terminal: `editor` or `editor notes.txt`. (The terminal's own
   full-screen editor is still there as `edit`.)

   Mouse: click to put the cursor somewhere, drag to select, double-click
   a word to select it, click a line number to select the line, the wheel
   scrolls. Keys:
     Ctrl+C / Ctrl+X / Ctrl+V   copy, cut, paste (the clipboard is shared
                                with other programs)
     Ctrl+A                     select everything
     Ctrl+Z / Ctrl+Y            undo, redo
     Ctrl+S / Ctrl+O / Ctrl+N   save, open, new
     Ctrl+F / Ctrl+R            find, replace
     Ctrl+G                     go to a line
     Shift+Up / Shift+Down      select line by line
   Enter keeps the line's indent; Tab puts in four spaces. In scripts
   (in /scripts), lines starting with # are shown dim. */
#include "myos.h"

#define BG    UI_BG
#define FG    UI_FG
#define DIM   UI_DIM
#define RED   UI_RED
#define WHITE UI_WHITE
#define LINE_BG 0x141414         /* the cursor's line */

#define TOP_H   32               /* buttons */
#define FIND_H  32               /* the find bar, when it's open */
#define BOT_H   22               /* status line */
#define SBW     12
#define CW      8                /* a character */
#define CH      16
#define TABW    4
#define MAX_TEXT (4L << 20)      /* 4 MB */
#define MAX_UNDO 400
#define KEY_SHIFT_UP   0x82
#define KEY_SHIFT_DOWN 0x83

static struct picture pic;
static int W, H;
static int tx, ty, tw, th, rows, cols, gut;    /* the text area, in pixels and characters */

/* ---------- The text ---------- */
static char *buf;
static long len, cap;
static long *ls;                 /* where each line starts */
static long nlines, ls_cap, widest;
static long cur, anc;            /* the cursor, and the other end of the selection */
static long top, left;           /* first line and column shown */
static long want_col = -1;       /* the column Up/Down try to keep */
static char path[256];
static int dirty, comments;      /* comments: # lines are dim */
static char status[120];

static char *put(char *o, const char *s) { while (*s) *o++ = *s++; *o = 0; return o; }
static char *put_num(char *o, long n) {
    char t[24]; int k = 0;
    if (n < 0) { *o++ = '-'; n = -n; }
    do { t[k++] = (char)('0' + n % 10); n /= 10; } while (n);
    while (k) *o++ = t[--k];
    *o = 0;
    return o;
}
static const char *base_name(const char *p) { const char *b = p; for (; *p; p++) if (*p == '/') b = p + 1; return b; }
static void copy_bytes(char *d, const char *s, long n) {
    if (d < s) for (long i = 0; i < n; i++) d[i] = s[i];
    else for (long i = n - 1; i >= 0; i--) d[i] = s[i];
}
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static long min_l(long a, long b) { return a < b ? a : b; }
static long max_l(long a, long b) { return a > b ? a : b; }

static int room_for(long n) {                       /* buf can hold n bytes */
    if (n <= cap) return 1;
    long c = cap ? cap : 4096;
    while (c < n) c *= 2;
    char *b = malloc(c);
    if (!b) return 0;
    copy_bytes(b, buf, len);
    free(buf);
    buf = b; cap = c;
    return 1;
}

/* Where lines start, and how wide the widest is (for the scroll bar). */
static void index_lines(void) {
    long n = 1;
    for (long i = 0; i < len; i++) if (buf[i] == '\n') n++;
    if (n > ls_cap) {
        long c = ls_cap ? ls_cap : 1024;
        while (c < n) c *= 2;
        long *l = malloc(c * 8);
        if (!l) return;
        free(ls); ls = l; ls_cap = c;
    }
    nlines = 0;
    ls[nlines++] = 0;
    widest = 0;
    long col = 0;
    for (long i = 0; i < len; i++) {
        if (buf[i] == '\n') { ls[nlines++] = i + 1; if (col > widest) widest = col; col = 0; }
        else if (buf[i] == '\t') col += TABW - col % TABW;
        else col++;
    }
    if (col > widest) widest = col;
}

static long line_of(long pos) {                     /* binary search */
    long lo = 0, hi = nlines - 1;
    while (lo < hi) { long mid = (lo + hi + 1) / 2; if (ls[mid] <= pos) lo = mid; else hi = mid - 1; }
    return lo;
}
static long line_end(long l) { return l + 1 < nlines ? ls[l + 1] - 1 : len; }

static long col_of(long pos) {                      /* on screen: tabs count as up to 4 */
    long c = 0;
    for (long i = ls[line_of(pos)]; i < pos; i++) c += buf[i] == '\t' ? TABW - c % TABW : 1;
    return c;
}
static long pos_at(long line, long col) {           /* the place nearest that column */
    long i = ls[line], e = line_end(line), c = 0;
    while (i < e) {
        long w = buf[i] == '\t' ? TABW - c % TABW : 1;
        if (c + w > col) { if (col - c > w / 2) i++; break; }
        c += w; i++;
    }
    return i;
}

static int has_sel(void) { return cur != anc; }
static long sel_a(void) { return min_l(cur, anc); }
static long sel_b(void) { return max_l(cur, anc); }

/* ---------- Changes, and undoing them ----------
   Every change is an insert or a delete of some text at a place. Undo
   does the opposite. Typing (or Backspacing) a run of characters is
   gathered into one change, so Undo takes back a word or so at a time. */
struct change { int insert, typing, group; long pos, n; char *text; long cur_before, anc_before; };
static struct change undos[MAX_UNDO], redos[MAX_UNDO];
static int nundo, nredo, group_now;

static void forget(struct change *list, int *n) { for (int i = 0; i < *n; i++) free(list[i].text); *n = 0; }

static void raw_insert(long pos, const char *s, long n) {
    copy_bytes(buf + pos + n, buf + pos, len - pos);
    copy_bytes(buf + pos, s, n);
    len += n;
}
static void raw_delete(long a, long b) {
    copy_bytes(buf + a, buf + b, len - b);
    len -= b - a;
}

static void push_change(struct change c) {
    if (nundo == MAX_UNDO) { free(undos[0].text); for (int i = 1; i < nundo; i++) undos[i - 1] = undos[i]; nundo--; }
    undos[nundo++] = c;
}

/* typing: 1 = a typed character (gathered with the ones before it) */
static int insert_text(long pos, const char *s, long n, int typing) {
    if (n <= 0) return 1;
    if (len + n > MAX_TEXT) { put(status, "That would make the text bigger than 4 MB."); return 0; }
    if (!room_for(len + n)) { put(status, "Out of memory."); return 0; }
    forget(redos, &nredo);
    struct change *last = nundo ? &undos[nundo - 1] : 0;
    if (typing && last && last->insert && last->typing && last->group == group_now &&
        last->pos + last->n == pos && last->n < 200 && s[0] != '\n' && s[0] != ' ') {
        char *t = malloc(last->n + n);                       /* add it to the last change */
        if (t) {
            copy_bytes(t, last->text, last->n);
            copy_bytes(t + last->n, s, n);
            free(last->text);
            last->text = t; last->n += n;
            raw_insert(pos, s, n);
            index_lines();
            dirty = 1;
            return 1;
        }
    }
    struct change c = { 1, typing, group_now, pos, n, malloc(n), cur, anc };
    if (!c.text) { put(status, "Out of memory."); return 0; }
    copy_bytes(c.text, s, n);
    push_change(c);
    raw_insert(pos, s, n);
    index_lines();
    dirty = 1;
    return 1;
}

static void delete_text(long a, long b, int typing) {
    if (a >= b) return;
    forget(redos, &nredo);
    struct change *last = nundo ? &undos[nundo - 1] : 0;
    if (typing && last && !last->insert && last->typing && last->group == group_now && last->pos == b && last->n < 200) {
        char *t = malloc(last->n + (b - a));                 /* Backspace again: grows to the left */
        if (t) {
            copy_bytes(t, buf + a, b - a);
            copy_bytes(t + (b - a), last->text, last->n);
            free(last->text);
            last->text = t; last->n += b - a; last->pos = a;
            raw_delete(a, b);
            index_lines();
            dirty = 1;
            return;
        }
    }
    struct change c = { 0, typing, group_now, a, b - a, malloc(b - a), cur, anc };
    if (!c.text) { put(status, "Out of memory."); return; }
    copy_bytes(c.text, buf + a, b - a);
    push_change(c);
    raw_delete(a, b);
    index_lines();
    dirty = 1;
}

/* A new group: what follows is undone separately from what came before. */
static void new_group(void) { group_now++; }

static void undo_redo(int redo) {
    struct change *from = redo ? redos : undos, *to = redo ? undos : redos;
    int *nf = redo ? &nredo : &nundo, *nt = redo ? &nundo : &nredo;
    if (!*nf) { put(status, redo ? "Nothing to redo." : "Nothing to undo."); return; }
    int g = from[*nf - 1].group;
    while (*nf && from[*nf - 1].group == g) {               /* a whole group at once (Replace all) */
        struct change c = from[--*nf];
        int ins = redo ? c.insert : !c.insert;              /* undoing an insert = deleting it */
        if (ins) { if (!room_for(len + c.n)) return; raw_insert(c.pos, c.text, c.n); cur = c.pos + c.n; }
        else { raw_delete(c.pos, c.pos + c.n); cur = c.pos; }
        if (!redo) { cur = c.cur_before; anc = c.anc_before; } else anc = cur;
        if (*nt == MAX_UNDO) { free(to[0].text); for (int i = 1; i < *nt; i++) to[i - 1] = to[i]; (*nt)--; }
        to[(*nt)++] = c;
        index_lines();
    }
    if (cur > len) cur = len;
    if (anc > len) anc = len;
    dirty = 1;
    new_group();
}

/* Typing replaces the selection. */
static void type_text(const char *s, long n, int typing) {
    if (has_sel()) { new_group(); delete_text(sel_a(), sel_b(), 0); cur = anc = sel_a(); }
    if (insert_text(cur, s, n, typing)) cur += n;
    anc = cur;
    want_col = -1;
}

/* ---------- Drawing ---------- */
static const unsigned char *font;
static void glyph(int x, int y, unsigned char c, unsigned fg, unsigned bg) {
    if (x < 0 || y < 0 || x + CW > W || y + CH > H) return;
    const unsigned char *g = font + c * 16;
    for (int r = 0; r < CH; r++) {
        unsigned *p = pic.pixels + (long)(y + r) * W + x;
        unsigned bits = g[r];
        for (int i = 0; i < CW; i++) p[i] = (bits & (0x80 >> i)) ? fg : bg;
    }
}
static int text_at(int x, int y, const char *s, unsigned fg, unsigned bg) {
    int x0 = x;
    for (; *s; s++, x += CW) glyph(x, y, (unsigned char)*s, fg, bg);
    return x - x0;
}

static int find_open, focus;                     /* focus: 0 text, 1 find box, 2 replace box */
static struct text_box find_box, repl_box;

static int digits(long n) { int d = 1; while (n >= 10) { n /= 10; d++; } return d; }

static void layout(void) {
    W = pic.width; H = pic.height;
    int d = digits(nlines);
    if (d < 3) d = 3;
    gut = d * CW + 16;
    tx = gut; ty = TOP_H + (find_open ? FIND_H : 0);
    tw = W - gut - SBW; th = H - ty - BOT_H - SBW;
    if (tw < CW) tw = CW;
    if (th < CH) th = CH;
    rows = th / CH; cols = tw / CW;
    if (rows < 1) rows = 1;
    if (cols < 1) cols = 1;
}

static void keep_in_range(void) {
    if (top > nlines - 1) top = nlines - 1;
    if (top < 0) top = 0;
    if (left > widest) left = widest;
    if (left < 0) left = 0;
}

static void show_cursor(void) {                  /* scrolls so the cursor shows */
    long l = line_of(cur), c = col_of(cur);
    if (l < top) top = l;
    if (l >= top + rows) top = l - rows + 1;
    if (c < left) left = c;
    if (c >= left + cols) left = c - cols + 1;
    keep_in_range();
}

static void draw_text_area(void) {
    long a = sel_a(), b = sel_b(), cl = line_of(cur);
    fill_rect(&pic, 0, ty, W - SBW, th, BG);
    for (int r = 0; r < rows; r++) {
        long l = top + r;
        int y = ty + r * CH;
        if (l >= nlines) break;
        unsigned line_bg = l == cl && !has_sel() ? LINE_BG : BG;
        if (line_bg != BG) fill_rect(&pic, tx, y, tw, CH, line_bg);
        char num[24];
        put_num(num, l + 1);
        text_at(gut - 10 - digits(l + 1) * CW, y, num, l == cl ? FG : DIM, BG);
        long i = ls[l], e = line_end(l), c = 0;
        int dim = comments && i < e && buf[i] == '#';
        for (; i <= e && c < left + cols; i++) {
            int in_sel = i >= a && i < b;
            unsigned bg = in_sel ? RED : line_bg, fg = in_sel ? BG : dim ? DIM : FG;
            if (i == e) {                            /* the end of the line: selected newline shows as a block */
                if (in_sel && i < len && c >= left) glyph(tx + (int)(c - left) * CW, y, ' ', fg, bg);
                break;
            }
            unsigned char ch = (unsigned char)buf[i];
            long w = ch == '\t' ? TABW - c % TABW : 1;
            for (long k = 0; k < w; k++, c++)
                if (c >= left && c < left + cols) glyph(tx + (int)(c - left) * CW, y, ch == '\t' ? ' ' : ch, fg, bg);
        }
    }
    /* The cursor: a red bar. */
    long cc = col_of(cur);
    if (cl >= top && cl < top + rows && cc >= left && cc <= left + cols)
        fill_rect(&pic, tx + (int)(cc - left) * CW, ty + (int)(cl - top) * CH, 2, CH, RED);
    fill_rect(&pic, gut - 4, ty, 1, th, DIM);
}

static void thumb(long track, long total, long at, int *pos, int *size) {
    if (total <= track) { *pos = 0; *size = (int)track; return; }
    *size = (int)(track * track / total);
    if (*size < 20) *size = 20;
    *pos = (int)((track - *size) * at / (total - track));
}

static void draw_scroll_bars(void) {
    fill_rect(&pic, W - SBW, ty, SBW, th + SBW, BG);
    fill_rect(&pic, 0, ty + th, W, SBW, BG);
    fill_rect(&pic, W - SBW / 2, ty, 1, th, DIM);
    fill_rect(&pic, tx, ty + th + SBW / 2, tw, 1, DIM);
    int p, s;
    if (nlines > rows) { thumb(rows, nlines + rows - 1, top, &p, &s); fill_rect(&pic, W - SBW + 3, ty + p * th / rows, SBW - 5, s * th / rows, FG); }
    if (widest + 1 > cols) { thumb(cols, widest + 1, left, &p, &s); fill_rect(&pic, tx + p * tw / cols, ty + th + 3, s * tw / cols, SBW - 5, FG); }
}

enum { B_NEW, B_OPEN, B_SAVE, B_SAVE_AS, B_UNDO, B_REDO, B_FIND, B_GOTO, B_COUNT };
static const char *const top_labels[B_COUNT] = { "New", "Open", "Save", "Save as", "Undo", "Redo", "Find", "Go to line" };
static int top_x(int b) {
    int x = 8;
    for (int i = 0; i < b; i++) x += text_width(top_labels[i], 1) + 22 + (i == B_SAVE_AS || i == B_REDO ? 10 : 0);
    return x;
}
static int top_w(int b) { return text_width(top_labels[b], 1) + 16; }

static void draw_top(void) {
    fill_rect(&pic, 0, 0, W, TOP_H, BG);
    for (int b = 0; b < B_COUNT; b++) {
        int off = (b == B_UNDO && !nundo) || (b == B_REDO && !nredo);
        if (top_x(b) + top_w(b) < W) ui_button(&pic, top_x(b), 4, top_w(b), 24, top_labels[b], off ? UI_OFF : (b == B_FIND && find_open) ? UI_ACTIVE : UI_NORMAL);
    }
    fill_rect(&pic, 0, TOP_H - 1, W, 1, DIM);
}

/* The find bar: [find] Next Previous   [replace] Replace All   [x] */
/* The two text boxes share whatever width the buttons leave. */
static int fb_box_w(void) { int w = (W - 432) / 2; return w < 60 ? 60 : w > 240 ? 240 : w; }
#define FB_W fb_box_w()
static int fb_x(int k) {                         /* 0 find box, 1 Next, 2 Prev, 3 replace box, 4 Replace, 5 All, 6 close */
    int x = 44;
    if (k == 0) return x;
    x += FB_W + 6;          if (k == 1) return x;
    x += 46 + 6;            if (k == 2) return x;
    x += 78 + 14 + 56 + 6;  if (k == 3) return x;   /* (the "Replace" label sits before the box) */
    x += FB_W + 6;          if (k == 4) return x;
    x += 70 + 6;            if (k == 5) return x;
    return W - 34;
}
static const int fb_w[7] = { 0, 46, 78, 0, 70, 46, 26 };

static void draw_find(void) {
    if (!find_open) return;
    int y = TOP_H;
    fill_rect(&pic, 0, y, W, FIND_H, BG);
    text_at(8, y + 8, "Find", DIM, BG);
    text_box_draw(&pic, &find_box, fb_x(0), y + 5, FB_W, focus == 1);
    ui_button(&pic, fb_x(1), y + 5, fb_w[1], 22, "Next", UI_NORMAL);
    ui_button(&pic, fb_x(2), y + 5, fb_w[2], 22, "Previous", UI_NORMAL);
    text_at(fb_x(3) - 64, y + 8, "Replace", DIM, BG);
    text_box_draw(&pic, &repl_box, fb_x(3), y + 5, FB_W, focus == 2);
    ui_button(&pic, fb_x(4), y + 5, fb_w[4], 22, "Replace", UI_NORMAL);
    ui_button(&pic, fb_x(5), y + 5, fb_w[5], 22, "All", UI_NORMAL);
    ui_button(&pic, fb_x(6), y + 5, fb_w[6], 22, "x", UI_NORMAL);
    fill_rect(&pic, 0, y + FIND_H - 1, W, 1, DIM);
}

static void draw_status(void) {
    int y = H - BOT_H;
    fill_rect(&pic, 0, y, W, BOT_H, BG);
    fill_rect(&pic, 0, y, W, 1, DIM);
    char t[200], *o = put(t, "Line ");
    o = put_num(o, line_of(cur) + 1);
    o = put(o, ", column ");
    o = put_num(o, col_of(cur) + 1);
    if (has_sel()) { o = put(o, "  ("); o = put_num(o, sel_b() - sel_a()); o = put(o, " selected)"); }
    o = put(o, "   ");
    o = put_num(o, nlines);
    o = put(o, nlines == 1 ? " line" : " lines");
    o = put(o, dirty ? "   not saved" : "   saved");
    text_at(8, y + 4, t, DIM, BG);
    if (status[0]) {
        int sx = 8 + (int)(o - t + 3) * CW;
        if (sx < W - 40) {
            char shown[120];
            int fit = (W - sx - 8) / CW, n = 0;
            for (; status[n] && n < fit && n < (int)sizeof shown - 1; n++) shown[n] = status[n];
            shown[n] = 0;
            text_at(sx, y + 4, shown, FG, BG);
        }
    }
}

static void draw_all(void) {
    layout();
    keep_in_range();
    fill_rect(&pic, 0, 0, W, H, BG);
    draw_text_area();
    draw_scroll_bars();
    draw_top();
    draw_find();
    draw_status();
    window_show(&pic);
}

static void set_title(void) {
    char t[300], *o = put(t, "Editor - ");
    o = put(o, path[0] ? base_name(path) : "untitled");
    if (dirty) put(o, " *");
    window_title(t, "Editor");
}

/* ---------- Files ---------- */
static int starts_with(const char *s, const char *p) { while (*p) if (*s++ != *p++) return 0; return 1; }

static void set_doc(const char *p) {
    put(path, p);
    comments = starts_with(p, "/scripts/");
}

static int load_file(const char *p) {
    char msg[320], *o;
    long size = file_size(p);
    if (size < 0 || is_folder(p)) {                  /* (is_folder only asked when the size was found) */
        o = put(msg, "Can't open "); o = put(o, p); o = put(o, ":\n"); put(o, size < 0 ? error_text(size) : "it's a folder");
        tell("Open", msg);
        return 0;
    }
    if (size > MAX_TEXT) { tell("Open", "That file is bigger than 4 MB, too big for Editor."); return 0; }
    char *b = malloc(size + 1);
    if (!b) { tell("Open", "There isn't enough memory for that file."); return 0; }
    long got = size ? file_read(p, 0, b, size) : 0;
    if (got < 0) { free(b); o = put(msg, "Can't read it: "); put(o, error_text(got)); tell("Open", msg); return 0; }
    long nul = 0, n = 0;
    for (long i = 0; i < got; i++) {                 /* Windows line ends (\r\n) become plain \n */
        if (b[i] == 0) nul++;
        if (b[i] == '\r' && i + 1 < got && b[i + 1] == '\n') continue;
        b[n++] = b[i];
    }
    if (nul && ask_choice("Open", "This file doesn't look like text\n(a picture or a program?). Open it anyway?", "Open|Cancel") != 0) { free(b); return 0; }
    free(buf);
    buf = b; len = n; cap = size + 1;
    forget(undos, &nundo);
    forget(redos, &nredo);
    index_lines();
    cur = anc = 0; top = left = 0; want_col = -1;
    dirty = 0;
    set_doc(p);
    set_title();
    status[0] = 0;
    return 1;
}

static int save_to(const char *p) {
    long r = file_write(p, buf, len);
    char msg[320], *o;
    if (r < 0) {
        o = put(msg, "Can't save "); o = put(o, p); o = put(o, ":\n"); put(o, error_text(r));
        tell("Save", msg);
        return 0;
    }
    set_doc(p);
    dirty = 0;
    set_title();
    o = put(status, "Saved ");
    put(o, base_name(p));
    return 1;
}

static int save_as(void) {
    char p[256];
    put(p, path[0] ? path : "/untitled.txt");
    if (!ask_text("Save as", "Save the text as:", p, sizeof p) || !p[0]) return 0;
    if (is_folder(p)) { tell("Save as", "That's a folder: add a file name."); return 0; }
    if (file_size(p) >= 0 && !str_eq(p, path)) {
        char msg[320], *o = put(msg, base_name(p));
        put(o, " already exists.\nReplace it?");
        if (ask_choice("Save as", msg, "Replace|Cancel") != 0) return 0;
    }
    return save_to(p);
}
static int save(void) { return path[0] ? save_to(path) : save_as(); }

static int may_discard(void) {
    if (!dirty) return 1;
    char msg[320], *o = put(msg, "Save the changes to ");
    o = put(o, path[0] ? base_name(path) : "this text");
    put(o, "?");
    int c = ask_choice("Editor", msg, "Save|Don't save|Cancel");
    if (c == 0) return save();
    return c == 1;
}

static void new_text(void) {
    if (!may_discard()) return;
    len = 0;
    forget(undos, &nundo);
    forget(redos, &nredo);
    index_lines();
    cur = anc = 0; top = left = 0;
    dirty = 0;
    set_doc("");
    set_title();
    status[0] = 0;
}

static void open_text(void) {
    if (!may_discard()) return;
    char p[256];
    put(p, "/");
    if (path[0]) { put(p, path); char *s = p; for (char *q = p; *q; q++) if (*q == '/') s = q; s[1] = 0; }
    if (ask_text("Open", "Which file?", p, sizeof p) && p[0]) load_file(p);
}

/* ---------- Clipboard ---------- */
static void copy_sel(void) {
    if (!has_sel()) return;
    long n = sel_b() - sel_a();
    if (n > 256 * 1024) { put(status, "Too much to copy (the clipboard holds 256 KB)."); return; }
    if (clipboard_set(buf + sel_a(), n) < 0) { put(status, "Couldn't copy."); return; }
    put(put_num(put(status, "Copied "), n), n == 1 ? " character" : " characters");
}
static void cut_sel(void) {
    if (!has_sel()) return;
    copy_sel();
    new_group();
    delete_text(sel_a(), sel_b(), 0);
    cur = anc = sel_a();
    new_group();
}
static void paste(void) {
    long n = clipboard_get(0, 0);
    if (n <= 0) { put(status, "The clipboard is empty."); return; }
    char *t = malloc(n);
    if (!t) { put(status, "Out of memory."); return; }
    n = clipboard_get(t, n);
    new_group();
    type_text(t, n, 0);
    new_group();
    free(t);
}

/* ---------- Find and replace ---------- */
static int match_at(long i, const char *q, long qn) {
    if (i + qn > len) return 0;
    for (long k = 0; k < qn; k++) if (lower(buf[i + k]) != lower(q[k])) return 0;
    return 1;
}

/* Selects the next (or previous) place the find text is, going round. */
static int find_next(int back) {
    const char *q = find_box.text;
    long qn = find_box.len;
    if (!qn) { put(status, "Type what to find."); return 0; }
    long start = back ? sel_a() - 1 : sel_b();
    for (long k = 0; k <= len; k++) {
        long i = back ? start - k : start + k;
        i = ((i % (len + 1)) + (len + 1)) % (len + 1);
        if (match_at(i, q, qn)) {
            anc = i; cur = i + qn;
            show_cursor();
            long l = line_of(i);
            if (l - top < rows / 3 || l - top > rows * 2 / 3) { top = l - rows / 2; keep_in_range(); }
            status[0] = 0;
            return 1;
        }
    }
    put(status, "Not found.");
    return 0;
}

static void replace_one(void) {
    long qn = find_box.len;
    if (has_sel() && sel_b() - sel_a() == qn && match_at(sel_a(), find_box.text, qn)) {
        new_group();
        type_text(repl_box.text, repl_box.len, 0);
        new_group();
    }
    find_next(0);
}

static void replace_all(void) {
    long qn = find_box.len, count = 0;
    if (!qn) { put(status, "Type what to find."); return; }
    new_group();
    for (long i = 0; i + qn <= len; ) {
        if (match_at(i, find_box.text, qn)) {
            delete_text(i, i + qn, 0);
            insert_text(i, repl_box.text, repl_box.len, 0);
            i += repl_box.len;
            count++;
        } else i++;
    }
    new_group();
    cur = anc = min_l(cur, len);
    char *o = put(status, "Replaced ");
    o = put_num(o, count);
    put(o, count == 1 ? " time" : " times");
}

static void open_find(void) {
    find_open = 1;
    focus = 1;
    if (has_sel() && sel_b() - sel_a() < 100) {      /* start from what's selected */
        char t[128]; long n = sel_b() - sel_a(), k;
        for (k = 0; k < n && buf[sel_a() + k] != '\n'; k++) t[k] = buf[sel_a() + k];
        t[k] = 0;
        if (k) text_box_set(&find_box, t);
    }
}

static void go_to_line(void) {
    char s[24] = "";
    if (!ask_text("Go to line", "Line number:", s, sizeof s)) return;
    long n = str_to_num(s);
    if (n < 1) n = 1;
    if (n > nlines) n = nlines;
    cur = anc = ls[n - 1];
    top = n - 1 - rows / 2;
    keep_in_range();
}

/* ---------- Keys ---------- */
static void move_to(long pos, int select) {
    cur = pos < 0 ? 0 : pos > len ? len : pos;
    if (!select) anc = cur;
}

static void vertical(long lines, int select) {
    long l = line_of(cur);
    if (want_col < 0) want_col = col_of(cur);
    l += lines;
    if (l < 0) l = 0;
    if (l > nlines - 1) l = nlines - 1;
    move_to(pos_at(l, want_col), select);
}

static void button(int b);

static void key(int k) {
    status[0] = 0;
    if (focus && find_open) {                        /* typing in the find bar */
        struct text_box *t = focus == 1 ? &find_box : &repl_box;
        if (k == '\t') { focus = focus == 1 ? 2 : 1; return; }
        if (k == KEY_ESCAPE) { find_open = 0; focus = 0; return; }
        if (k == KEY_CTRL('f')) { focus = 1; return; }
        int r = text_box_key(t, k);
        t->text[t->len] = 0;
        if (r == 1) { if (focus == 1) find_next(0); else replace_one(); }
        return;
    }
    long keep = want_col;
    want_col = -1;
    switch (k) {
    case KEY_LEFT:  if (has_sel()) move_to(sel_a(), 0); else move_to(cur - 1, 0); break;
    case KEY_RIGHT: if (has_sel()) move_to(sel_b(), 0); else move_to(cur + 1, 0); break;
    case KEY_UP:    want_col = keep; vertical(-1, 0); break;
    case KEY_DOWN:  want_col = keep; vertical(1, 0); break;
    case KEY_SHIFT_UP:   want_col = keep; vertical(-1, 1); break;
    case KEY_SHIFT_DOWN: want_col = keep; vertical(1, 1); break;
    case KEY_PAGE_UP:   want_col = keep; top -= rows - 1; vertical(-(rows - 1), 0); break;
    case KEY_PAGE_DOWN: want_col = keep; top += rows - 1; vertical(rows - 1, 0); break;
    case KEY_HOME: {                                  /* the line's start (after its indent first) */
        long s = ls[line_of(cur)], i = s;
        while (i < len && (buf[i] == ' ' || buf[i] == '\t')) i++;
        move_to(cur == i ? s : i, 0);
        break;
    }
    case KEY_END: move_to(line_end(line_of(cur)), 0); break;
    case '\b':
        if (has_sel()) { new_group(); delete_text(sel_a(), sel_b(), 0); cur = anc = sel_a(); new_group(); }
        else if (cur > 0) { delete_text(cur - 1, cur, 1); cur = anc = cur - 1; }
        break;
    case KEY_DELETE:
        if (has_sel()) { new_group(); delete_text(sel_a(), sel_b(), 0); cur = anc = sel_a(); new_group(); }
        else if (cur < len) { new_group(); delete_text(cur, cur + 1, 0); new_group(); }
        break;
    case '\n': case '\r': {                           /* a new line, indented like this one */
        char t[128];
        long s = ls[line_of(cur)], n = 0;
        t[n++] = '\n';
        for (long i = s; i < cur && n < (long)sizeof t && (buf[i] == ' ' || buf[i] == '\t'); i++) t[n++] = buf[i];
        new_group();
        type_text(t, n, 0);
        new_group();
        break;
    }
    case '\t': type_text("    ", TABW - col_of(cur) % TABW, 1); break;
    case KEY_CTRL('a'): anc = 0; cur = len; break;
    case KEY_CTRL('c'): copy_sel(); break;
    case KEY_CTRL('x'): cut_sel(); break;
    case KEY_CTRL('v'): paste(); break;
    case KEY_CTRL('z'): undo_redo(0); break;
    case KEY_CTRL('y'): undo_redo(1); break;
    case KEY_CTRL('s'): button(B_SAVE); break;
    case KEY_CTRL('o'): button(B_OPEN); break;
    case KEY_CTRL('n'): button(B_NEW); break;
    case KEY_CTRL('f'): open_find(); break;
    case KEY_CTRL('r'): open_find(); focus = 2; break;
    case KEY_CTRL('g'): button(B_GOTO); break;
    case KEY_ESCAPE: if (find_open) { find_open = 0; focus = 0; } else anc = cur; break;
    default:
        if (k >= ' ' && k <= '~') { char c = (char)k; type_text(&c, 1, 1); }
        else return;
    }
    show_cursor();
    if (dirty) set_title();
}

static void button(int b) {
    status[0] = 0;
    switch (b) {
    case B_NEW:     new_text(); break;
    case B_OPEN:    open_text(); break;
    case B_SAVE:    save(); break;
    case B_SAVE_AS: save_as(); break;
    case B_UNDO:    undo_redo(0); break;
    case B_REDO:    undo_redo(1); break;
    case B_FIND:    if (find_open) { find_open = 0; focus = 0; } else open_find(); break;
    case B_GOTO:    go_to_line(); break;
    }
    set_title();
}

/* ---------- Mouse ---------- */
static int selecting, scrolling, sc_from;
static long sc_start, last_click_ms, last_click_pos = -1;

static long pos_at_point(int x, int y) {
    long l = top + (y - ty) / CH;
    if (y < ty) l = top - 1;
    if (l < 0) l = 0;
    if (l > nlines - 1) l = nlines - 1;
    long c = left + (x - tx + CW / 2) / CW;
    if (c < 0) c = 0;
    return pos_at(l, c);
}

static int word_char(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

static void press(int x, int y) {
    status[0] = 0;
    for (int b = 0; b < B_COUNT; b++)
        if (ui_inside(x, y, top_x(b), 4, top_w(b), 24) && top_x(b) + top_w(b) < W) { button(b); return; }
    if (find_open && y >= TOP_H && y < TOP_H + FIND_H) {
        int fy = TOP_H + 5;
        if (ui_inside(x, y, fb_x(0), fy, FB_W, 22)) { focus = 1; text_box_click(&find_box, x - fb_x(0)); return; }
        if (ui_inside(x, y, fb_x(3), fy, FB_W, 22)) { focus = 2; text_box_click(&repl_box, x - fb_x(3)); return; }
        if (ui_inside(x, y, fb_x(1), fy, fb_w[1], 22)) { find_next(0); return; }
        if (ui_inside(x, y, fb_x(2), fy, fb_w[2], 22)) { find_next(1); return; }
        if (ui_inside(x, y, fb_x(4), fy, fb_w[4], 22)) { replace_one(); return; }
        if (ui_inside(x, y, fb_x(5), fy, fb_w[5], 22)) { replace_all(); return; }
        if (ui_inside(x, y, fb_x(6), fy, fb_w[6], 22)) { find_open = 0; focus = 0; return; }
        return;
    }
    focus = 0;
    if (ui_inside(x, y, W - SBW, ty, SBW, th)) { scrolling = 2; sc_from = y; sc_start = top; return; }
    if (ui_inside(x, y, tx, ty + th, tw, SBW)) { scrolling = 1; sc_from = x; sc_start = left; return; }
    if (y < ty || y >= ty + th) return;
    if (x < gut) {                                   /* a line number: the whole line */
        long l = top + (y - ty) / CH;
        if (l >= nlines) return;
        anc = ls[l];
        cur = l + 1 < nlines ? ls[l + 1] : len;
        selecting = 3;
        return;
    }
    long p = pos_at_point(x, y), now = uptime_ms();
    want_col = -1;
    if (p == last_click_pos && now - last_click_ms < 450) {   /* double-click: the word */
        long a = p, b = p;
        while (a > 0 && word_char(buf[a - 1])) a--;
        while (b < len && word_char(buf[b])) b++;
        anc = a; cur = b;
        last_click_pos = -1;
        return;
    }
    last_click_pos = p; last_click_ms = now;
    cur = anc = p;
    selecting = 1;
}

static void drag(int x, int y) {
    if (scrolling == 2) {
        if (nlines > rows) { top = sc_start + (long)(y - sc_from) * (nlines + rows - 1) / th; keep_in_range(); }
        return;
    }
    if (scrolling == 1) {
        if (widest + 1 > cols) { left = sc_start + (long)(x - sc_from) * (widest + 1) / tw; keep_in_range(); }
        return;
    }
    if (!selecting) return;
    if (selecting == 3) {                            /* by whole lines */
        long l = top + (y - ty) / CH;
        if (l < 0) l = 0;
        if (l > nlines - 1) l = nlines - 1;
        long al = line_of(anc);
        if (l >= al) cur = l + 1 < nlines ? ls[l + 1] : len;
        else { anc = al + 1 < nlines ? ls[al + 1] : len; cur = ls[l]; }
        show_cursor();
        return;
    }
    cur = pos_at_point(x, y);
    show_cursor();                                   /* dragging past the edge scrolls */
}

/* ---------- Start ---------- */
int main(int argc, char **argv) {
    char arg[256];
    int n = 0;
    for (int i = 1; i < argc; i++) {                 /* the file's name, spaces put back */
        for (const char *s = argv[i]; *s && n < (int)sizeof arg - 2; s++) arg[n++] = *s;
        if (i + 1 < argc) arg[n++] = ' ';
    }
    arg[n] = 0;

    if (!room_for(4096)) return 1;
    index_lines();
    if (window_open_resizable(760, 520, "Editor", &pic) != 0) {
        print("Editor needs the desktop. (In a terminal, `edit` works without it.)\n");
        return 1;
    }
    font = font_8x16();
    ui_picture = &pic;
    ui_redraw = draw_all;
    layout();
    if (arg[0]) {
        if (file_size(arg) >= 0) load_file(arg);
        else { set_doc(arg); put(status, "A new file: Save creates it."); }
    }
    set_title();
    draw_all();

    struct event e;
    int shown_dirty = dirty;
    for (;;) {
        if (!wait_event(&e, 1000)) continue;
        switch (e.type) {
        case EVENT_MOUSE_DOWN: press(e.x, e.y); break;
        case EVENT_MOUSE_MOVE: if (!e.key) continue; drag(e.x, e.y); break;   /* (no button: just passing) */
        case EVENT_MOUSE_UP:   selecting = 0; scrolling = 0; break;
        case EVENT_WHEEL:      top += e.key * 3; keep_in_range(); break;
        case EVENT_KEY:        key(e.key); break;
        case EVENT_RESIZE:     window_resize(&pic, e.x, e.y); layout(); show_cursor(); break;
        case EVENT_CLOSE:
            if (may_discard()) return 0;
            break;
        default: continue;
        }
        if (dirty != shown_dirty) { shown_dirty = dirty; set_title(); }   /* the * in the title */
        draw_all();
    }
}
