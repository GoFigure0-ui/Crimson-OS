/* libui.c — window pieces for programs: buttons, a text box, and dialogs
   (questions, a line of text, a message), all in the MyOS look. A dialog
   is a box drawn over the program's picture that waits for its answer;
   when it goes, ui_redraw() puts the program's own drawing back. */
#include "myos.h"

void (*ui_redraw)(void);
void (*ui_other_event)(struct event *e);         /* (Ed10 V8) */
struct picture *ui_picture;

int ui_inside(int px, int py, int x, int y, int w, int h) { return px >= x && py >= y && px < x + w && py < y + h; }

void ui_button(struct picture *p, int x, int y, int w, int h, const char *label, int state) {
    unsigned fg = state == UI_OFF ? UI_DIM : UI_FG;
    if (state == UI_ACTIVE) fill_rect(p, x, y, w, h, UI_RED);
    else { fill_rect(p, x, y, w, h, UI_BG); draw_rect(p, x, y, w, h, fg); }
    int tw = text_width(label, 1);
    draw_text(p, x + (w - tw) / 2, y + (h - 16) / 2, label, state == UI_ACTIVE ? UI_BG : fg, 1);
}

/* ---------- The text box ----------
   (Ed8 V6) It can have a selection: the letters between `anchor` and the
   cursor. Typing replaces it; Ctrl+A selects everything; Ctrl+C, Ctrl+X
   and Ctrl+V copy, cut and paste with the clipboard. */
void text_box_set(struct text_box *t, const char *s) {
    int n = 0;
    while (s[n] && n < (int)sizeof t->text - 1) { t->text[n] = s[n]; n++; }
    t->text[n] = 0;
    t->len = t->cursor = t->anchor = n;
    t->scroll = 0;
}

void text_box_select_all(struct text_box *t) { t->anchor = 0; t->cursor = t->len; }

static int sel_from(struct text_box *t) { return t->anchor < t->cursor ? t->anchor : t->cursor; }
static int sel_to(struct text_box *t)   { return t->anchor < t->cursor ? t->cursor : t->anchor; }

/* Takes the selection out; 1 if there was one. */
static int delete_selection(struct text_box *t) {
    int a = sel_from(t), b = sel_to(t);
    if (a == b) return 0;
    for (int i = b; i <= t->len; i++) t->text[a + i - b] = t->text[i];
    t->len -= b - a;
    t->cursor = t->anchor = a;
    return 1;
}

static void insert(struct text_box *t, char c) {
    if (t->len >= (int)sizeof t->text - 1) return;
    for (int i = t->len; i >= t->cursor; i--) t->text[i + 1] = t->text[i];
    t->text[t->cursor++] = c;
    t->len++;
    t->anchor = t->cursor;
}

int text_box_key(struct text_box *t, int k) {
    if (k == '\n' || k == '\r') return 1;
    if (k == KEY_ESCAPE) return -1;
    if (t->anchor < 0 || t->anchor > t->len) t->anchor = t->cursor;
    if (k == KEY_CTRL('a')) { text_box_select_all(t); return 0; }
    if (k == KEY_CTRL('c') || k == KEY_CTRL('x')) {
        int a = sel_from(t), b = sel_to(t);
        if (a < b) {
            clipboard_set(t->text + a, b - a);
            if (k == KEY_CTRL('x')) delete_selection(t);
        }
        return 0;
    }
    if (k == KEY_CTRL('v')) {
        static char clip[1024];
        long n = clipboard_get(clip, sizeof clip - 1);
        if (n > (long)sizeof clip - 1) n = sizeof clip - 1;
        delete_selection(t);
        for (long i = 0; i < n; i++) {
            char c = clip[i];
            if (c == '\n' || c == '\r' || c == '\t') c = ' ';
            if (c >= ' ' && c <= '~') insert(t, c);
        }
        return 0;
    }
    if (k == '\b') {
        if (delete_selection(t) || t->cursor == 0) return 0;
        for (int i = t->cursor - 1; i < t->len; i++) t->text[i] = t->text[i + 1];
        t->len--; t->cursor--;
    } else if (k == KEY_DELETE) {
        if (delete_selection(t) || t->cursor == t->len) return 0;
        for (int i = t->cursor; i < t->len; i++) t->text[i] = t->text[i + 1];
        t->len--;
    } else if (k == KEY_LEFT)  { if (t->anchor != t->cursor) t->cursor = sel_from(t); else if (t->cursor > 0) t->cursor--; }
    else if (k == KEY_RIGHT)   { if (t->anchor != t->cursor) t->cursor = sel_to(t); else if (t->cursor < t->len) t->cursor++; }
    else if (k == KEY_HOME)    t->cursor = 0;
    else if (k == KEY_END)     t->cursor = t->len;
    else if (k >= ' ' && k <= '~') { delete_selection(t); insert(t, (char)k); }
    t->anchor = t->cursor;
    return 0;
}

static int box_place(struct text_box *t, int x) {
    int c = t->scroll + (x - 4 + 4) / 8;
    if (c < 0) c = 0;
    if (c > t->len) c = t->len;
    return c;
}

void text_box_click(struct text_box *t, int x) { t->cursor = t->anchor = box_place(t, x); }
void text_box_drag(struct text_box *t, int x)  { t->cursor = box_place(t, x); }

void text_box_draw(struct picture *p, struct text_box *t, int x, int y, int w, int focused) {
    int fit = (w - 8) / 8;
    if (fit < 1) fit = 1;
    if (fit > 255) fit = 255;
    if (t->anchor < 0 || t->anchor > t->len) t->anchor = t->cursor;
    if (t->cursor < t->scroll) t->scroll = t->cursor;
    if (t->cursor > t->scroll + fit - 1) t->scroll = t->cursor - fit + 1;
    fill_rect(p, x, y, w, 22, UI_BG);
    draw_rect(p, x, y, w, 22, focused ? UI_FG : UI_DIM);
    int a = sel_from(t), b = sel_to(t);
    if (focused && a < b) {                                 /* the selection, behind its letters */
        int sa = a < t->scroll ? t->scroll : a, sb = b > t->scroll + fit ? t->scroll + fit : b;
        if (sa < sb) fill_rect(p, x + 4 + (sa - t->scroll) * 8, y + 3, (sb - sa) * 8, 16, 0x7A1030);
    }
    char shown[256];
    int n = 0;
    for (int i = t->scroll; i < t->len && n < fit; i++) shown[n++] = t->text[i];
    shown[n] = 0;
    draw_text(p, x + 4, y + 3, shown, UI_WHITE, 1);
    if (focused) fill_rect(p, x + 4 + (t->cursor - t->scroll) * 8, y + 3, 2, 16, UI_RED);
}

/* ---------- Dialogs ---------- */
#define D_PAD 14

/* Lines in the message (split at '\n'); its widest line in characters. */
static int message_lines(const char *m, int *widest) {
    int lines = 1, cur = 0;
    *widest = 0;
    for (; *m; m++) {
        if (*m == '\n') { lines++; cur = 0; continue; }
        if (++cur > *widest) *widest = cur;
    }
    return lines;
}

static void draw_message(struct picture *p, int x, int y, const char *m) {
    char line[128];
    int n = 0;
    for (;; m++) {
        if (*m == '\n' || !*m) {
            line[n] = 0;
            draw_text(p, x, y, line, UI_FG, 1);
            y += 18; n = 0;
            if (!*m) return;
        } else if (n < (int)sizeof line - 1) line[n++] = *m;
    }
}

/* The box: a frame with the title set into its top border, like a window. */
static void draw_box(struct picture *p, int x, int y, int w, int h, const char *title) {
    fill_rect(p, x - 2, y - 10, w + 4, h + 12, UI_BG);
    fill_rect(p, x, y, w, h, UI_BG);
    draw_rect(p, x, y, w, h, UI_FG);
    draw_rect(p, x + 1, y + 1, w - 2, h - 2, UI_FG);
    int tw = text_width(title, 1);
    fill_rect(p, x + 10, y - 7, tw + 16, 16, UI_RED);
    draw_text(p, x + 18, y - 7, title, UI_BG, 1);
}

static void redraw_program(void) {
    if (ui_redraw) ui_redraw();
    else if (ui_picture) window_show(ui_picture);
}

/* A resize while a dialog waits: the program's picture is remade first. */
static void dialog_resize(struct event *e) {
    if (!ui_picture) return;
    window_resize(ui_picture, e->x, e->y);
    if (ui_redraw) ui_redraw();
}

/* The shared part of ask_choice() and ask_text(). */
static int dialog(const char *title, const char *message, const char *buttons, struct text_box *box) {
    struct picture *p = ui_picture;
    if (!p) return -1;
    const char *label[4];
    char names[96];
    int nb = 0, n = 0;
    for (const char *b = buttons; nb < 4; ) {           /* split "A|B|C" */
        label[nb++] = names + n;
        while (*b && *b != '|' && n < (int)sizeof names - 1) names[n++] = *b++;
        names[n++] = 0;
        if (*b != '|') break;
        b++;
    }
    int chosen = box ? 0 : 0;
    for (;;) {
        int widest, lines = message_lines(message, &widest);
        int bw[4], buttons_w = 0;
        for (int i = 0; i < nb; i++) { bw[i] = text_width(label[i], 1) + 24; if (bw[i] < 72) bw[i] = 72; buttons_w += bw[i] + 8; }
        int w = widest * 8 + 2 * D_PAD;
        if (w < buttons_w + 2 * D_PAD) w = buttons_w + 2 * D_PAD;
        if (w < text_width(title, 1) + 60) w = text_width(title, 1) + 60;
        if (box && w < 320) w = 320;
        if (w > p->width - 8) w = p->width - 8;
        int h = D_PAD + lines * 18 + (box ? 32 : 0) + 8 + 26 + D_PAD;
        int x = (p->width - w) / 2, y = (p->height - h) / 2;
        if (y < 12) y = 12;
        draw_box(p, x, y, w, h, title);
        draw_message(p, x + D_PAD, y + D_PAD, message);
        int by = y + h - D_PAD - 26, tby = y + D_PAD + lines * 18 + 4;
        if (box) text_box_draw(p, box, x + D_PAD, tby, w - 2 * D_PAD, 1);
        int bx[4], cx = x + w - D_PAD;
        for (int i = nb - 1; i >= 0; i--) { cx -= bw[i]; bx[i] = cx; cx -= 8; }
        for (int i = 0; i < nb; i++) ui_button(p, bx[i], by, bw[i], 26, label[i], i == chosen ? UI_ACTIVE : UI_NORMAL);
        window_show_part(p, x - 2, y - 10, w + 4, h + 12);

        struct event e;
        for (;;) {
            if (!wait_event(&e, 1000)) continue;
            if (EVENT_KIND(&e) >= EVENT_MESSAGE) { if (ui_other_event) ui_other_event(&e); continue; }   /* (Ed10 V8) not the dialog's */
            if (e.type == EVENT_RESIZE) { dialog_resize(&e); break; }
            if (e.type == EVENT_CLOSE) { redraw_program(); return -1; }
            if (e.type == EVENT_KEY) {
                if (e.key == KEY_ESCAPE) { redraw_program(); return -1; }
                if (e.key == '\n' || e.key == '\r') { redraw_program(); return chosen; }
                if (e.key == '\t' || (!box && e.key == KEY_RIGHT)) { chosen = (chosen + 1) % nb; break; }
                if (!box && e.key == KEY_LEFT) { chosen = (chosen + nb - 1) % nb; break; }
                if (box) { text_box_key(box, e.key); break; }
                continue;
            }
            if (e.type == EVENT_MOUSE_DOWN) {
                for (int i = 0; i < nb; i++)
                    if (ui_inside(e.x, e.y, bx[i], by, bw[i], 26)) { redraw_program(); return i; }
                if (box && ui_inside(e.x, e.y, x + D_PAD, tby, w - 2 * D_PAD, 22)) { text_box_click(box, e.x - x - D_PAD); break; }
            }
        }
    }
}

int ask_choice(const char *title, const char *message, const char *buttons) {
    return dialog(title, message, buttons, 0);
}

int ask_text(const char *title, const char *message, char *answer, int max) {
    struct text_box box;
    text_box_set(&box, answer);
    if (dialog(title, message, "OK|Cancel", &box) != 0) return 0;
    int n = 0;
    for (; n < box.len && n < max - 1; n++) answer[n] = box.text[n];
    answer[n] = 0;
    return 1;
}

void tell(const char *title, const char *message) { dialog(title, message, "OK", 0); }
