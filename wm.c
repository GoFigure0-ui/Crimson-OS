/* wm.c — the window manager.

   One thread, the "desktop" thread, does all the drawing. It sleeps until
   something happens (the mouse moved or clicked, a console changed, a
   second passed), then:
     1. handles mouse clicks and drags: focusing and raising windows,
        moving them by the title bar, the close box, the taskbar and the
        sidebar (opened with the MyOS button);
     2. copies each window's console grid and redraws the characters that
        changed;
     3. copies the changed parts of the back buffer to the screen, and
        puts the pointer on top.

   Overlapping windows are drawn with the "painter's algorithm": to redraw
   an area, paint the background, then every window touching it from the
   bottom one to the top one, then the taskbar and the menu, with drawing
   clipped to the area. A character that changes in a window that's
   partly covered gets its little area redrawn that way; in an uncovered
   spot it's simply drawn.

   Look (from the Edition 6 design): black background, light gray text and
   borders, dark gray for inactive things, red for what's active; window
   titles are set into the top border. */

#include <stdint.h>
#include "wm.h"
#include "gfx.h"
#include "console.h"
#include "thread.h"
#include "timer.h"
#include "mouse.h"
#include "rtc.h"
#include "pmm.h"
#include "string.h"
#include "keyboard.h"
#include "shell.h"
#include "fs.h"
#include "process.h"
#include "monitor.h"
#include "security.h"
#include "sound.h"
#include "hotkeys.h"

#define C_BG    0x000000
#define C_FG    0xC2C3C7
#define C_DIM   0x5F5E5A
#define C_RED   0xFF004D
#define C_WHITE 0xFFFFFF

#define MAX_WINDOWS 16
#define TITLE_MAX   40
#define TASK_MAX    16
#define TB_H        32           /* taskbar height */
#define MENU_LABEL  "Crimson OS"  /* the button that opens the sidebar */
#define MENU_W      ((int)(sizeof MENU_LABEL - 1) * FONT_W + 12)
#define PAD_X       10           /* border + gap, left and right of the text */
#define PAD_TOP     16           /* top border + title, above the text */
#define PAD_BOTTOM  10
#define TITLE_UP    7            /* the title box sticks up this far above the border */

struct window {
    bool     used;
    int      x, y, w, h;         /* the border's rectangle */
    char     title[TITLE_MAX];   /* in capitals */
    char     task[TASK_MAX];     /* name on the taskbar */
    struct console *con;
    int      shell;              /* its shell thread */
    size_t   cols, rows;
    uint16_t *cells;             /* copy of the console grid */
    uint32_t *drawn;             /* what's drawn: cell | 0x10000 for the cursor */
    uint32_t mem, mem_pages;     /* where cells and drawn live */
    bool     closing;            /* asked to close; waiting for its threads to end */
    uint32_t close_at;           /* after this, a busy shell is stopped */
    bool     retitle;            /* the title changed: redraw it */
    bool     minimized;          /* hidden; its taskbar button brings it back */
    bool     maximized;          /* filling the desktop */
    int      saved_x, saved_y;   /* where it was before maximizing */
    size_t   saved_cols, saved_rows;
    /* A program's window (Ed7 V3): a picture the program draws, instead
       of text. Its console only carries the keys. */
    uint32_t *canvas;            /* cw x ch pixels; NULL for a terminal */
    int      cw, ch;
    int      ch_x0, ch_y0, ch_x1, ch_y1;   /* the part that changed (x1 = 0: none) */
    struct wm_event ev[32];      /* mouse events waiting for the program */
    int      ev_head, ev_tail;
    bool     resizable;          /* (Ed7 V4) the program can take a new size */
    bool     owned;              /* (Ed9 V10) a program's second, third... window: no threads of its own */
    volatile bool remove_req;    /* (Ed9 V10) its program closed it (or ended) */
};
#define EV_MAX 32
#define CV_SIDE   6              /* a program window's picture: border + gap around it */
#define CV_TOP    14
#define CV_BOTTOM 6
#define CV_MIN_W  200            /* the smallest a resizable program window gets */
#define CV_MIN_H  120
/* A program copies into its picture while the desktop may be giving the
   picture a new size: this keeps the two apart. */
static struct mutex canvas_lock = MUTEX_INIT;

#define MIN_COLS 20              /* the smallest a window can be made */
#define MIN_ROWS 5

static struct window wins[MAX_WINDOWS];
static int  order[MAX_WINDOWS];  /* window indexes, bottom first */
static int  norder = 0;
static int  focused = -1;
static bool running = false;
static int  sw, sh, tb_y;
static int  terminal_count = 0;

static volatile bool pending = false;   /* something to look at */
static int  wake_obj;

/* Dragging */
static int  drag = -1, drag_dx, drag_dy;

/* Resizing: which window, which edges (left/right/bottom), where it
   started, and the outline shown while the button is held. */
#define EDGE_L 1
#define EDGE_R 2
#define EDGE_B 4
static int  rs = -1, rs_edges, rs_px, rs_py, rs_x, rs_w, rs_h;
static bool outline = false;
static int  ol_x, ol_y, ol_w, ol_h;
static size_t ol_cols, ol_rows;

/* Double-clicking a title bar maximizes */
static int  last_title_win = -1;
static uint32_t last_title_tick;
static uint8_t buttons = 0;
static int  mx, my;               /* the pointer */

/* The sidebar: see "The sidebar" below. */
static bool sb_open = false;
#define SB_W 240
static void draw_sidebar(void);

/* The kernel's question (wm_ask), when one is showing. */
static bool ask_open = false;
static int  ask_x, ask_y, ask_w, ask_h;
static void draw_ask(void);

/* After the sidebar starts something, the second click of a double-click
   is ignored: it would land on the window behind and bury the new one. */
static uint32_t swallow_until;
static int  swallow_x, swallow_y;

/* The window whose picture is being clicked or dragged in (it gets the
   mouse until the button is let go). */
static int  capture = -1;
static int  cap_x, cap_y;         /* where its program last heard the pointer was */
static int  hov_x = -1, hov_y = -1, hov_in;   /* (Ed8 V5) the pointer over the focused window, no button held */

static int  last_minute = -1;

/* ---------- Small helpers ---------- */
static int text_len(const char *s) { int n = 0; while (s[n]) n++; return n; }
static bool inside(int px, int py, int x, int y, int w, int h) { return px >= x && py >= y && px < x + w && py < y + h; }
static bool overlap(int ax, int ay, int aw, int ah, int bx, int by, int bw, int bh) {
    return ax < bx + bw && bx < ax + aw && ay < by + bh && by < ay + ah;
}

/* Everything a window covers, the title box included. */
static void full_rect(const struct window *w, int *x, int *y, int *ww, int *hh) {
    *x = w->x; *y = w->y - TITLE_UP; *ww = w->w; *hh = w->h + TITLE_UP;
}
/* The title-bar buttons, right to left: 0 = [x] close, 1 = [^] maximize, 2 = [_] minimize. */
#define BTN_CLOSE 0
#define BTN_MAX   1
#define BTN_MIN   2
static void button_pos(const struct window *w, int k, int *x, int *y) {
    if (w->canvas && !w->resizable && k == BTN_MIN) k = BTN_MAX;   /* fixed-size programs: just [_][x] */
    *x = w->x + w->w - 12 - 24 * (k + 1);
    *y = w->y - TITLE_UP;
}

/* ---------- Areas to copy to the screen ---------- */
#define MAX_DIRTY 12
static struct { int x, y, w, h; } dirty[MAX_DIRTY];
static int ndirty = 0;

static void mark(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    if (ndirty == MAX_DIRTY) {                    /* full: merge everything into one */
        int x0 = dirty[0].x, y0 = dirty[0].y, x1 = x0 + dirty[0].w, y1 = y0 + dirty[0].h;
        for (int i = 1; i < ndirty; i++) {
            if (dirty[i].x < x0) x0 = dirty[i].x;
            if (dirty[i].y < y0) y0 = dirty[i].y;
            if (dirty[i].x + dirty[i].w > x1) x1 = dirty[i].x + dirty[i].w;
            if (dirty[i].y + dirty[i].h > y1) y1 = dirty[i].y + dirty[i].h;
        }
        dirty[0].x = x0; dirty[0].y = y0; dirty[0].w = x1 - x0; dirty[0].h = y1 - y0;
        ndirty = 1;
    }
    dirty[ndirty].x = x; dirty[ndirty].y = y; dirty[ndirty].w = w; dirty[ndirty].h = h;
    ndirty++;
}

static void present_all(void) {
    for (int i = 0; i < ndirty; i++) gfx_present(dirty[i].x, dirty[i].y, dirty[i].w, dirty[i].h);
    ndirty = 0;
}

/* ---------- Drawing pieces (all clipped by the caller) ---------- */
static void draw_cell(struct window *w, size_t i, uint16_t v, bool cursor) {
    int x = w->x + PAD_X + (int)(i % w->cols) * FONT_W;
    int y = w->y + PAD_TOP + (int)(i / w->cols) * FONT_H;
    uint32_t fg = console_palette((uint8_t)(v >> 8)), bg = console_palette((uint8_t)(v >> 12));
    gfx_char(x, y, (uint8_t)v, fg, bg);
    if (cursor) gfx_fill(x, y + 14, FONT_W, 2, fg);
}

static void draw_title(struct window *w, bool active) {
    /* Only the title and the close box stick up above the border; what's
       between them stays whatever is behind (compose() draws that first). */
    gfx_fill(w->x, w->y, w->w, 2, active ? C_FG : C_DIM);           /* the top border */
    int tx = w->x + 12;
    int len = text_len(w->title);
    int max = (w->w - 120) / FONT_W;
    if (len > max) len = max;
    char t[TITLE_MAX];
    memcpy(t, w->title, (size_t)len);
    t[len] = '\0';
    if (active) {
        gfx_fill(tx, w->y - TITLE_UP, len * FONT_W + 16, 16, C_RED);
        gfx_text(tx + 8, w->y - TITLE_UP, t, C_BG, C_RED, 0);
    } else {
        gfx_fill(tx, w->y - TITLE_UP, len * FONT_W + 16, 16, C_BG);
        gfx_text(tx + 8, w->y - TITLE_UP, t, C_DIM, C_BG, 0);
    }
    static const char *const labels[3] = { "[x]", "[^]", "[_]" };
    for (int k = 0; k < 3; k++) {                                   /* [_][^][x] */
        if (w->canvas && !w->resizable && k == BTN_MAX) continue;
        int bx, by;
        button_pos(w, k, &bx, &by);
        gfx_text(bx, by, (k == BTN_MAX && w->maximized) ? "[v]" : labels[k], active ? C_FG : C_DIM, C_BG, 0);
    }
}

/* The parts of window w inside rx,ry,rw,rh. */
static void draw_window(struct window *w, int rx, int ry, int rw, int rh) {
    bool active = (w == &wins[focused]);
    uint32_t border = active ? C_FG : C_DIM;
    gfx_frame(w->x, w->y, w->w, w->h, 2, border);
    gfx_fill(w->x + 2, w->y + 2, w->w - 4, w->h - 4, C_BG);
    draw_title(w, active);
    if (w->canvas) {                         /* a program's picture */
        gfx_blit(w->x + CV_SIDE, w->y + CV_TOP, w->cw, w->ch, w->canvas, w->cw);
        if (!w->resizable || w->maximized) return;
    }
    if (!w->maximized) {                     /* a little grip in the corner you can drag */
        gfx_fill(w->x + w->w - 7, w->y + w->h - 5, 2, 2, border);
        gfx_fill(w->x + w->w - 5, w->y + w->h - 7, 2, 2, border);
        gfx_fill(w->x + w->w - 5, w->y + w->h - 5, 2, 2, border);
    }
    if (w->canvas) return;
    /* Only the characters in the area. */
    int c0 = (rx - (w->x + PAD_X)) / FONT_W, c1 = (rx + rw - (w->x + PAD_X) + FONT_W - 1) / FONT_W;
    int r0 = (ry - (w->y + PAD_TOP)) / FONT_H, r1 = (ry + rh - (w->y + PAD_TOP) + FONT_H - 1) / FONT_H;
    if (c0 < 0) c0 = 0;
    if (r0 < 0) r0 = 0;
    if (c1 > (int)w->cols) c1 = (int)w->cols;
    if (r1 > (int)w->rows) r1 = (int)w->rows;
    for (int r = r0; r < r1; r++)
        for (int c = c0; c < c1; c++) {
            size_t i = (size_t)r * w->cols + (size_t)c;
            uint32_t d = w->drawn[i];
            if (d == 0xFFFFFFFF) d = w->cells[i];
            draw_cell(w, i, (uint16_t)d, d & 0x10000);
        }
}

static void draw_clock(void) {
    struct rtc_time t;
    if (!rtc_read(&t)) return;
    last_minute = t.minute;
    char s[6] = { (char)('0' + t.hour / 10), (char)('0' + t.hour % 10), ':',
                  (char)('0' + t.minute / 10), (char)('0' + t.minute % 10), 0 };
    gfx_text(sw - 16 - 5 * FONT_W, tb_y + (TB_H - FONT_H) / 2, s, C_FG, C_BG, 0);
}

/* A minimized window's name is shown in [brackets]. */
static void task_label(const struct window *w, char *out) {
    size_t n = 0;
    if (w->minimized) out[n++] = '[';
    for (const char *p = w->task; *p; p++) out[n++] = *p;
    if (w->minimized) out[n++] = ']';
    out[n] = '\0';
}

/* ---------- The player on the taskbar (Ed11 V1) ----------
   Left of the clock: a record, which opens the Sound app, and three buttons for whatever is playing. */
#define PB_W   28                /* a button */
#define PB_H   20
#define REC    27                /* the record */
static int  pb_x(int k) { return sw - 16 - 5 * FONT_W - 20 - (3 - k) * (PB_W + 2); }    /* k: 0 back, 1 play or pause, 2 next */
static int  rec_x(void) { return pb_x(0) - 6 - REC; }
static bool pb_shown(void) { return sw >= 640; }
static int  tray_x(void) { return (pb_shown() ? rec_x() : sw - 16 - 5 * FONT_W) - (security_safe_mode() ? 11 * FONT_W : 0); }   /* where the window buttons have to end */
static volatile bool player_changed;
void wm_player_changed(void) { player_changed = true; if (running) { pending = true; thread_wake(&wake_obj); } }

/* A triangle pointing right (or left), h high and half as wide. */
static void draw_arrow(int x, int y, int h, bool to_left, uint32_t c) {
    for (int i = 0; i < h; i++) {
        int w = (i < h / 2 ? i : h - 1 - i) + 1;
        gfx_fill(to_left ? x + h / 2 - w : x, y + i, w, 1, c);
    }
}
static void draw_player(void) {
    if (!pb_shown()) return;
    int state = sound_player_state(), y = tb_y + (TB_H - PB_H) / 2 + 1, ay = y + 4, h = PB_H - 8;
    uint32_t c = state ? C_RED : C_DIM;
    for (int k = 0; k < 3; k++) gfx_frame(pb_x(k), y, PB_W, PB_H, 1, c);
    draw_arrow(pb_x(0) + 7, ay, h, true, c); draw_arrow(pb_x(0) + 14, ay, h, true, c);
    if (state == PLAYER_PLAYING) { gfx_fill(pb_x(1) + 9, ay, 3, h, c); gfx_fill(pb_x(1) + 16, ay, 3, h, c); }
    else draw_arrow(pb_x(1) + 11, ay, h, false, c);
    draw_arrow(pb_x(2) + 8, ay, h, false, c); draw_arrow(pb_x(2) + 15, ay, h, false, c);
    int rx = rec_x(), ry = tb_y + (TB_H - REC) / 2 + 1, m = REC / 2;
    for (int j = 0; j < REC; j++) for (int i = 0; i < REC; i++) {
        int d = 4 * ((i - m) * (i - m) + (j - m) * (j - m));             /* (4 x the distance squared, so half pixels count) */
        bool rim = d >= 25 * 25 && d < 27 * 27, groove = d >= 17 * 17 && d < 19 * 19 && (i < m) == (j < m), label = d >= 9 * 9 && d < 11 * 11;
        if (rim || groove || label || d <= 4) gfx_fill(rx + i, ry + j, 1, 1, C_RED);
    }
}
/* A click on it; false if it was somewhere else. */
static void focus_window(int i);
static bool press_player(int x, int y) {
    if (!pb_shown() || y < tb_y) return false;
    if (x >= rec_x() - 2 && x < rec_x() + REC + 2) {
        static uint32_t started;
        int id = apps_window_of(SOUND_APP);
        if (id >= 0 && id < MAX_WINDOWS && wins[id].used) focus_window(id);
        else if (!started || timer_ticks() - started > 2 * TIMER_HZ) { started = timer_ticks(); apps_spawn(SOUND_APP, ""); }
        return true;
    }
    for (int k = 0; k < 3; k++)
        if (x >= pb_x(k) && x < pb_x(k) + PB_W) { sound_player_ask(k == 0 ? PLAYER_BACK : k == 1 ? PLAYER_TOGGLE : PLAYER_NEXT); return true; }
    return false;
}

/* Taskbar buttons: x and width of window i's button; false if there's no room. */
static bool task_button(int i, int *bx, int *bw) {
    int x = 12 + MENU_W + 16;
    for (int k = 0; k < MAX_WINDOWS; k++) {
        if (!wins[k].used) continue;
        char label[TASK_MAX + 2];
        task_label(&wins[k], label);
        int w = text_len(label) * FONT_W + 16;
        if (k == i) {
            if (x + w > tray_x() - 8) return false;
            *bx = x; *bw = w;
            return true;
        }
        x += w + 4;
    }
    return false;
}

static void draw_taskbar(void) {
    gfx_fill(0, tb_y, sw, TB_H, C_BG);
    gfx_fill(0, tb_y, sw, 1, C_DIM);
    int ty = tb_y + (TB_H - FONT_H) / 2;
    gfx_fill(12, ty - 1, MENU_W, FONT_H + 2, sb_open ? C_FG : C_RED);   /* the Crimson OS button */
    gfx_text(18, ty, MENU_LABEL, C_BG, sb_open ? C_FG : C_RED, 0);
    for (int i = 0; i < MAX_WINDOWS; i++) {
        int bx, bw;
        if (!wins[i].used || !task_button(i, &bx, &bw)) continue;
        bool active = i == focused;
        char label[TASK_MAX + 2];
        task_label(&wins[i], label);
        gfx_text(bx + 8, ty, label, active ? C_WHITE : C_DIM, C_BG, 0);
        if (active) gfx_fill(bx + 8, ty + FONT_H + 1, text_len(label) * FONT_W, 2, C_RED);
    }
    draw_clock();
    draw_player();
    if (security_safe_mode())                                 /* (Ed7 V10) so it's never forgotten */
        gfx_text(tray_x() + FONT_W, tb_y + (TB_H - FONT_H) / 2, "SAFE MODE", C_BG, C_RED, 0);
}

/* The outline shown while resizing, with the new size in characters. */
static void draw_outline(void) {
    gfx_frame(ol_x, ol_y, ol_w, ol_h, 2, C_RED);
    char t[16]; size_t n = 0;
    size_t v = ol_cols; char d[8]; int k = 0;
    do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) t[n++] = d[--k];
    t[n++] = ' '; t[n++] = 'x'; t[n++] = ' ';
    v = ol_rows;
    do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) t[n++] = d[--k];
    t[n] = '\0';
    gfx_fill(ol_x + 2, ol_y + 2, (int)n * FONT_W + 8, FONT_H + 4, C_RED);
    gfx_text(ol_x + 6, ol_y + 4, t, C_BG, C_RED, 0);
}

/* Redraws everything inside x,y,w,h, bottom to top. */
static void compose(int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > sw) w = sw - x;
    if (y + h > sh) h = sh - y;
    if (w <= 0 || h <= 0) return;
    gfx_clip(x, y, w, h);
    gfx_fill(x, y, w, h, C_BG);
    for (int k = 0; k < norder; k++) {
        struct window *win = &wins[order[k]];
        if (win->minimized) continue;
        int fx, fy, fw, fh;
        full_rect(win, &fx, &fy, &fw, &fh);
        if (overlap(x, y, w, h, fx, fy, fw, fh)) draw_window(win, x, y, w, h);
    }
    if (outline && overlap(x, y, w, h, ol_x, ol_y, ol_w, ol_h)) draw_outline();
    if (overlap(x, y, w, h, 0, tb_y, sw, TB_H)) draw_taskbar();
    if (sb_open && overlap(x, y, w, h, 0, 0, SB_W, tb_y)) draw_sidebar();
    if (ask_open && overlap(x, y, w, h, ask_x, ask_y, ask_w, ask_h)) draw_ask();
    gfx_clip_off();
    mark(x, y, w, h);
}

static void compose_window(int i) {
    int fx, fy, fw, fh;
    full_rect(&wins[i], &fx, &fy, &fw, &fh);
    compose(fx, fy, fw, fh);
}

static void compose_taskbar(void) { compose(0, tb_y, sw, TB_H); }

/* Is x,y,w,h of window i under any window above it (or the menu)? */
static bool covered(int i, int x, int y, int w, int h) {
    bool above = false;
    for (int k = 0; k < norder; k++) {
        if (order[k] == i) { above = true; continue; }
        if (!above || wins[order[k]].minimized) continue;
        int fx, fy, fw, fh;
        full_rect(&wins[order[k]], &fx, &fy, &fw, &fh);
        if (overlap(x, y, w, h, fx, fy, fw, fh)) return true;
    }
    if (sb_open && overlap(x, y, w, h, 0, 0, SB_W, tb_y)) return true;
    if (ask_open && overlap(x, y, w, h, ask_x, ask_y, ask_w, ask_h)) return true;
    if (outline && overlap(x, y, w, h, ol_x, ol_y, ol_w, ol_h)) return true;
    return y + h > tb_y;                                   /* behind the taskbar */
}

/* ---------- Windows ---------- */
static int window_of(const struct console *c) {
    for (int i = 0; i < MAX_WINDOWS; i++) if (wins[i].used && wins[i].con == c) return i;
    return -1;
}

static void raise(int i) {
    int k = 0;
    while (k < norder && order[k] != i) k++;
    if (k == norder) return;
    for (; k < norder - 1; k++) order[k] = order[k + 1];
    order[norder - 1] = i;
}

/* Copies the console into the window's cells and marks them as drawn, so
   compose() draws the current text (after a resize or un-minimizing). */
static void refresh_contents(int i) {
    struct window *w = &wins[i];
    size_t cur;
    console_snapshot(w->con, w->cells, &cur);
    size_t n = w->cols * w->rows;
    for (size_t k = 0; k < n; k++) w->drawn[k] = w->cells[k] | (k == cur ? 0x10000u : 0);
}

/* The top window that isn't minimized, or -1. */
static int top_visible(void) {
    for (int k = norder - 1; k >= 0; k--) if (!wins[order[k]].minimized) return order[k];
    return -1;
}

static void focus_window(int i) {
    int old = focused;
    if (i >= 0 && wins[i].minimized) {        /* un-minimize it */
        wins[i].minimized = false;
        if (!wins[i].canvas) refresh_contents(i);
    }
    if (i >= 0) raise(i);
    focused = i;
    console_set_focus(i >= 0 ? wins[i].con : NULL);
    if (old >= 0 && old != i && wins[old].used) compose_window(old);
    if (i >= 0) compose_window(i);
    compose_taskbar();
}

/* A new window showing console c; -1 if there's no room or memory. */
static int add_window(struct console *c, int x, int y, const char *title, const char *task) {
    int i = -1;
    for (int k = 0; k < MAX_WINDOWS; k++) if (!wins[k].used) { i = k; break; }
    if (i < 0) return -1;
    struct window *w = &wins[i];
    memset(w, 0, sizeof *w);
    w->cols = console_width(c);
    w->rows = console_height(c);
    size_t n = w->cols * w->rows;
    w->mem_pages = (uint32_t)((n * 6 + PAGE_SIZE - 1) / PAGE_SIZE);
    w->mem = pmm_alloc_pages(w->mem_pages);
    if (!w->mem) return -1;
    w->drawn = (uint32_t *)(uintptr_t)w->mem;
    w->cells = (uint16_t *)(w->drawn + n);
    for (size_t k = 0; k < n; k++) w->drawn[k] = 0xFFFFFFFF;
    size_t cur;
    console_snapshot(c, w->cells, &cur);
    w->con = c;
    w->w = (int)w->cols * FONT_W + 2 * PAD_X;
    w->h = (int)w->rows * FONT_H + PAD_TOP + PAD_BOTTOM;
    w->x = x; w->y = y;
    size_t k;
    for (k = 0; title[k] && k < TITLE_MAX - 1; k++) w->title[k] = title[k];
    w->title[k] = '\0';
    for (k = 0; task[k] && k < TASK_MAX - 1; k++) w->task[k] = task[k];
    w->task[k] = '\0';
    w->used = true;
    order[norder++] = i;
    return i;
}

static void remove_window(int i) {
    struct window *w = &wins[i];
    int fx, fy, fw, fh;
    full_rect(w, &fx, &fy, &fw, &fh);
    int k = 0;
    while (k < norder && order[k] != i) k++;
    for (; k < norder - 1; k++) order[k] = order[k + 1];
    if (norder) norder--;
    w->used = false;
    pmm_free_pages(w->mem, w->mem_pages);
    console_destroy(w->con);          /* (the main console is kept) */
    if (drag == i) drag = -1;
    if (capture == i) capture = -1;
    if (rs == i) { rs = -1; outline = false; }
    if (focused == i) focused = -1;
    compose(fx, fy, fw, fh);
    if (focused < 0) focus_window(top_visible());
    else { console_set_focus(wins[focused].con); compose_taskbar(); }
}

static void minimize_window(int i) {
    struct window *w = &wins[i];
    if (w->minimized) return;
    w->minimized = true;
    if (drag == i) drag = -1;
    compose_window(i);
    if (focused == i) { focused = -1; focus_window(top_visible()); }
    else compose_taskbar();
}

/* Gives window i a new place and size in characters (within limits).
   False if there's no memory for its bigger copy of the text. */
static bool set_geometry(int i, int x, int y, size_t cols, size_t rows) {
    struct window *w = &wins[i];
    size_t max_cols = (size_t)(sw - 2 * PAD_X) / FONT_W, max_rows = (size_t)(tb_y - PAD_TOP - PAD_BOTTOM - TITLE_UP) / FONT_H;
    if (max_cols > CONSOLE_MAX_COLS) max_cols = CONSOLE_MAX_COLS;
    if (max_rows > CONSOLE_MAX_ROWS) max_rows = CONSOLE_MAX_ROWS;
    if (cols < MIN_COLS) cols = MIN_COLS;
    if (rows < MIN_ROWS) rows = MIN_ROWS;
    if (cols > max_cols) cols = max_cols;
    if (rows > max_rows) rows = max_rows;
    int ox, oy, ow, oh;
    full_rect(w, &ox, &oy, &ow, &oh);
    if (cols != w->cols || rows != w->rows) {
        size_t n = cols * rows;
        uint32_t pages = (uint32_t)((n * 6 + PAGE_SIZE - 1) / PAGE_SIZE);
        uint32_t mem = pmm_alloc_pages(pages);
        if (!mem) return false;
        pmm_free_pages(w->mem, w->mem_pages);
        w->mem = mem; w->mem_pages = pages;
        w->drawn = (uint32_t *)(uintptr_t)mem;
        w->cells = (uint16_t *)(w->drawn + n);
        console_resize(w->con, cols, rows);
        w->cols = console_width(w->con);
        w->rows = console_height(w->con);
        w->w = (int)w->cols * FONT_W + 2 * PAD_X;
        w->h = (int)w->rows * FONT_H + PAD_TOP + PAD_BOTTOM;
    }
    w->x = x; w->y = y;
    refresh_contents(i);
    int nx, ny, nw, nh;
    full_rect(w, &nx, &ny, &nw, &nh);
    int x0 = ox < nx ? ox : nx, y0 = oy < ny ? oy : ny;
    int x1 = ox + ow > nx + nw ? ox + ow : nx + nw, y1 = oy + oh > ny + nh ? oy + oh : ny + nh;
    compose(x0, y0, x1 - x0, y1 - y0);
    return true;
}

/* Fills the desktop, or goes back to where it was. */
static bool set_canvas_size(int i, int x, int y, int cw, int ch);
static void toggle_maximize(int i) {
    struct window *w = &wins[i];
    if (w->canvas) {                         /* a program's picture: only if it can change size */
        if (!w->resizable) return;
        if (w->maximized) {
            w->maximized = false;
            set_canvas_size(i, w->saved_x, w->saved_y, (int)w->saved_cols, (int)w->saved_rows);
            return;
        }
        w->saved_x = w->x; w->saved_y = w->y;
        w->saved_cols = (size_t)w->cw; w->saved_rows = (size_t)w->ch;
        w->maximized = true;
        if (!set_canvas_size(i, 4, TITLE_UP + 2, sw - 8 - 2 * CV_SIDE, tb_y - TITLE_UP - 6 - CV_TOP - CV_BOTTOM))
            w->maximized = false;
        return;
    }
    if (w->maximized) {
        w->maximized = false;
        set_geometry(i, w->saved_x, w->saved_y, w->saved_cols, w->saved_rows);
        return;
    }
    w->saved_x = w->x; w->saved_y = w->y;
    w->saved_cols = w->cols; w->saved_rows = w->rows;
    w->maximized = true;
    size_t cols = (size_t)(sw - 8 - 2 * PAD_X) / FONT_W;
    size_t rows = (size_t)(tb_y - TITLE_UP - 6 - PAD_TOP - PAD_BOTTOM) / FONT_H;
    if (!set_geometry(i, 4, TITLE_UP + 2, cols, rows)) w->maximized = false;
}

/* Asks the window's shell to finish (it reads a "close" key and exits);
   a second click, or a shell busy for 2 seconds, stops its threads. */
static void close_window(int i) {
    struct window *w = &wins[i];
    if (w->closing) { thread_kill_console(w->con); return; }
    w->closing = true;
    w->close_at = timer_ticks() + 2 * TIMER_HZ;
    console_push_key(w->con, KEY_CLOSE);
}

/* Each window's shell; starts in the top folder with the window's console. */
struct start { struct console *con; char command[FS_PATH_MAX + 16]; bool asked; };
static struct start starts[MAX_WINDOWS];
static bool next_terminal_asked;          /* (Ed9 V3.1) the next terminal is one a program asked for */

static void terminal_thread(void *arg) {
    struct start *s = arg;
    thread_set_console(s->con);
    thread_set_cwd(0);
    /* (Ed9 V3.1) A program asked for this terminal and its command: that
       command runs "unattended" (nobody typed it), so it can't change
       /scripts, /presets or /system. What you type afterwards is yours. */
    if (s->asked) thread_set_unattended(true);
    for (const char *p = s->command; *p; p++) console_push_key(s->con, *p);
    shell_run();                      /* returns after 'exit' or the close box */
}

static bool start_shell(int i, const char *command) {
    struct start *s = &starts[i];
    s->con = wins[i].con;
    size_t k = 0;
    for (; command && command[k] && k < sizeof s->command - 1; k++) s->command[k] = command[k];
    s->command[k] = '\0';
    s->asked = next_terminal_asked;
    char name[THREAD_NAME_MAX] = "shell: ";
    size_t n = 7;
    for (const char *p = wins[i].task; *p && n < sizeof name - 1; p++) name[n++] = *p;
    name[n] = '\0';
    /* A new thread starts on its creator's console. Lend it the window's
       for the moment of creation, so it's on it from the start: otherwise
       check_closing() could see an empty window and close it before the
       shell has run once, leaving the shell on a console that's gone. */
    void *mine = thread_console();
    thread_set_console(s->con);
    wins[i].shell = thread_create(name, terminal_thread, s);
    thread_set_console(mine);
    return wins[i].shell > 0;
}

bool wm_new_terminal(size_t cols, size_t rows, const char *command) {
    struct console *c = console_create(cols, rows);
    if (!c) return false;
    terminal_count++;
    char task[TASK_MAX] = "Terminal ";
    size_t n = 9;
    if (terminal_count >= 10) task[n++] = (char)('0' + terminal_count / 10 % 10);
    task[n++] = (char)('0' + terminal_count % 10);
    task[n] = '\0';
    char title[TITLE_MAX] = "TERMINAL ";
    memcpy(title + 9, task + 9, n - 9 + 1);
    /* Each new one a little further down and right, wrapping around. */
    int step = (terminal_count - 2) % 8;
    int x = 120 + step * 32, y = 72 + step * 28;
    int i = add_window(c, x, y, title, task);
    if (i < 0) { console_destroy(c); return false; }
    if (!start_shell(i, command)) { remove_window(i); return false; }
    focus_window(i);
    return true;
}

void wm_set_title(const char *title, const char *task) {
    if (!running) return;
    int i = window_of(console_current());
    if (i < 0) return;
    struct window *w = &wins[i];
    if (!title) { title = "TERMINAL"; task = "Terminal"; }
    size_t k;
    for (k = 0; title[k] && k < TITLE_MAX - 1; k++) {
        char ch = title[k];
        w->title[k] = (ch >= 'a' && ch <= 'z') ? (char)(ch - 32) : ch;
    }
    w->title[k] = '\0';
    if (task) {
        for (k = 0; task[k] && k < TASK_MAX - 1; k++) w->task[k] = task[k];
        w->task[k] = '\0';
    }
    w->retitle = true;                /* the desktop thread redraws it */
    pending = true;
    thread_wake(&wake_obj);
}

/* ---------- The mouse ---------- */
/* ---------- Program windows ---------- */
static void push_event(struct window *w, int type, int x, int y, int value) {
    uint64_t f = irq_save();
    int last = (w->ev_head + EV_MAX - 1) % EV_MAX;
    if (type == WM_EV_MOVE && w->ev_head != w->ev_tail && w->ev[last].type == WM_EV_MOVE) {
        w->ev[last].x = x; w->ev[last].y = y;     /* moves pile up into one */
    } else {
        int next = (w->ev_head + 1) % EV_MAX;
        if (next != w->ev_tail) {                 /* full: dropped */
            w->ev[w->ev_head].type = type; w->ev[w->ev_head].x = x;
            w->ev[w->ev_head].y = y; w->ev[w->ev_head].value = value;
            w->ev_head = next;
        }
    }
    irq_restore(f);
}

bool wm_take_event(int id, struct wm_event *e) {
    if (id < 0 || id >= MAX_WINDOWS || !wins[id].used || !wins[id].canvas) return false;
    struct window *w = &wins[id];
    uint64_t f = irq_save();
    bool got = w->ev_head != w->ev_tail;
    if (got) { *e = w->ev[w->ev_tail]; w->ev_tail = (w->ev_tail + 1) % EV_MAX; }
    irq_restore(f);
    return got;
}

uint32_t *wm_window_pixels(int id, int *w, int *h) {
    if (id < 0 || id >= MAX_WINDOWS || !wins[id].used || !wins[id].canvas) return NULL;
    *w = wins[id].cw; *h = wins[id].ch;
    return wins[id].canvas;
}

/* Copies part of a program's picture (pw x ph pixels) into its window.
   1 if the window has a different size by now (it was just resized: the
   program hears about it as an event and draws again). */
int wm_window_put(int id, const uint32_t *src, int pw, int ph, int x, int y, int w, int h) {
    mutex_lock(&canvas_lock);
    int cw, ch;
    uint32_t *canvas = wm_window_pixels(id, &cw, &ch);
    if (!canvas || cw != pw || ch != ph) { mutex_unlock(&canvas_lock); return canvas ? 1 : -1; }
    if (w == 0 && h == 0) { x = 0; y = 0; w = cw; h = ch; }
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > cw) w = cw - x;
    if (y + h > ch) h = ch - y;
    if (w > 0 && h > 0)
        for (int row = y; row < y + h; row++)
            memcpy(canvas + (size_t)row * cw + x, src + (size_t)row * cw + x, (size_t)w * 4);
    mutex_unlock(&canvas_lock);
    if (w > 0 && h > 0) wm_window_changed(id, x, y, w, h);
    return 0;
}

/* (Ed10 V8) A Browser tab's page, into the part of the Browser's window
   lent to it: part (x, y, w, h) of its picture (pw x ph; all of it if w
   and h are 0) goes to (ox + x, oy + y). Clipped to the picture and to
   the window. */
int wm_window_put_area(int id, const uint32_t *src, int pw, int ph, int x, int y, int w, int h, int ox, int oy) {
    if (w == 0 && h == 0) { x = 0; y = 0; w = pw; h = ph; }
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > pw) w = pw - x;
    if (y + h > ph) h = ph - y;
    mutex_lock(&canvas_lock);
    int cw, ch;
    uint32_t *canvas = wm_window_pixels(id, &cw, &ch);
    if (!canvas) { mutex_unlock(&canvas_lock); return -1; }
    int dx = ox + x, dy = oy + y;
    if (dx < 0) { x -= dx; w += dx; dx = 0; }
    if (dy < 0) { y -= dy; h += dy; dy = 0; }
    if (dx + w > cw) w = cw - dx;
    if (dy + h > ch) h = ch - dy;
    if (w > 0 && h > 0)
        for (int row = 0; row < h; row++)
            memcpy(canvas + (size_t)(dy + row) * cw + dx, src + (size_t)(y + row) * pw + x, (size_t)w * 4);
    mutex_unlock(&canvas_lock);
    if (w > 0 && h > 0) wm_window_changed(id, dx, dy, w, h);
    return 0;
}

/* The program read its close event: it decides for itself now (it may
   ask about saving), so the desktop doesn't stop it after 2 seconds. */
void wm_close_seen(int id) {
    if (id >= 0 && id < MAX_WINDOWS && wins[id].used) wins[id].closing = false;
}

/* A program asks for a terminal running `command` (Files opening a text
   file in the editor, say). Only the desktop thread makes windows, so it
   waits in this little queue until the desktop's next round. */
#define TREQ_MAX 4
static char treq[TREQ_MAX][FS_PATH_MAX + 16];
static int  treq_n = 0;

bool wm_request_terminal(const char *command) {
    if (!running) return false;
    uint64_t f = irq_save();
    bool ok = treq_n < TREQ_MAX;
    if (ok) {
        size_t k;
        for (k = 0; command[k] && k < sizeof treq[0] - 1; k++) treq[treq_n][k] = command[k];
        treq[treq_n][k] = '\0';
        treq_n++;
    }
    irq_restore(f);
    if (ok) { pending = true; thread_wake(&wake_obj); }
    return ok;
}

static void answer_terminal_requests(void) {
    while (treq_n) {
        char cmd[FS_PATH_MAX + 16];
        uint64_t f = irq_save();
        memcpy(cmd, treq[0], sizeof cmd);
        for (int k = 1; k < treq_n; k++) memcpy(treq[k - 1], treq[k], sizeof cmd);
        treq_n--;
        irq_restore(f);
        next_terminal_asked = true;
        wm_new_terminal(80, 25, cmd);
        next_terminal_asked = false;
    }
}

void wm_window_changed(int id, int x, int y, int w, int h) {
    if (id < 0 || id >= MAX_WINDOWS || !wins[id].used || !wins[id].canvas) return;
    struct window *win = &wins[id];
    uint64_t f = irq_save();
    if (win->ch_x1 == 0) { win->ch_x0 = x; win->ch_y0 = y; win->ch_x1 = x + w; win->ch_y1 = y + h; }
    else {
        if (x < win->ch_x0) win->ch_x0 = x;
        if (y < win->ch_y0) win->ch_y0 = y;
        if (x + w > win->ch_x1) win->ch_x1 = x + w;
        if (y + h > win->ch_y1) win->ch_y1 = y + h;
    }
    irq_restore(f);
    pending = true;
    thread_wake(&wake_obj);
}

/* A program asks for a window from its own thread; the desktop thread
   makes it (only it changes the window list) and answers. */
static struct {
    volatile int state;                  /* 0 idle, 1 asked, 2 answered */
    int w, h, owner, result;
    bool resizable, owned;
    char title[TITLE_MAX];
    struct console *con;
} oreq;
static struct mutex oreq_lock = MUTEX_INIT;

static int open_window(int w, int h, const char *title, bool resizable, bool owned);
int wm_open_window(int w, int h, const char *title, bool resizable) { return open_window(w, h, title, resizable, false); }
/* (Ed9 V10) A program's next window: its own keys (a console of its own),
   but the program's threads stay with its first. */
int wm_open_extra_window(int w, int h, const char *title, bool resizable) { return open_window(w, h, title, resizable, true); }
static int open_window(int w, int h, const char *title, bool resizable, bool owned) {
    if (!running) return -1;
    int max_w = sw - 2 * CV_SIDE - 8, max_h = tb_y - CV_TOP - CV_BOTTOM - TITLE_UP - 8;
    if (resizable) {                     /* it copes with any size: make it fit */
        if (w > max_w) w = max_w;
        if (h > max_h) h = max_h;
        if (w < CV_MIN_W) w = CV_MIN_W;
        if (h < CV_MIN_H) h = CV_MIN_H;
    }
    if (w < 64 || h < 32 || w > max_w || h > max_h) return -1;
    struct console *c = console_create(MIN_COLS, MIN_ROWS);
    if (!c) return -1;
    mutex_lock(&oreq_lock);
    void *old = thread_console();
    if (!owned) thread_set_console(c);   /* first, so the window never looks empty of threads */
    oreq.w = w; oreq.h = h; oreq.con = c; oreq.owner = thread_id(); oreq.resizable = resizable; oreq.owned = owned;
    size_t k;
    for (k = 0; title[k] && k < TITLE_MAX - 1; k++) oreq.title[k] = title[k];
    oreq.title[k] = '\0';
    oreq.state = 1;
    pending = true;
    thread_wake(&wake_obj);
    for (;;) {
        uint64_t f = irq_save();
        if (oreq.state == 2) { irq_restore(f); break; }
        thread_wait(&oreq, TIMER_HZ);
        irq_restore(f);
    }
    int id = oreq.result;
    oreq.state = 0;
    mutex_unlock(&oreq_lock);
    if (id < 0) { if (!owned) thread_set_console(old); console_destroy(c); }
    return id;
}

/* (Ed9 V10) Closing a program's extra window (only the desktop thread
   changes the window list: it's marked, and goes on the next round). */
void wm_close_window(int id) {
    if (id < 0 || id >= MAX_WINDOWS || !wins[id].used || !wins[id].owned) return;
    wins[id].remove_req = true;
    pending = true;
    thread_wake(&wake_obj);
}
void *wm_window_console(int id) {
    return id >= 0 && id < MAX_WINDOWS && wins[id].used ? wins[id].con : NULL;
}
/* A window's title and taskbar name, by window (wm_set_title: the caller's). */
void wm_set_window_title(int id, const char *title) {
    if (id < 0 || id >= MAX_WINDOWS || !wins[id].used || !title) return;
    struct window *w = &wins[id];
    size_t k;
    for (k = 0; title[k] && k < TITLE_MAX - 1; k++) {
        char ch = title[k];
        w->title[k] = (ch >= 'a' && ch <= 'z') ? (char)(ch - 32) : ch;
    }
    w->title[k] = '\0';
    for (k = 0; title[k] && k < TASK_MAX - 1; k++) w->task[k] = title[k];
    w->task[k] = '\0';
    w->retitle = true;
    pending = true;
    thread_wake(&wake_obj);
}

static int add_program_window(void) {
    int i = -1;
    for (int k = 0; k < MAX_WINDOWS; k++) if (!wins[k].used) { i = k; break; }
    if (i < 0) return -1;
    struct window *w = &wins[i];
    memset(w, 0, sizeof *w);
    w->cw = oreq.w; w->ch = oreq.h;
    w->mem_pages = (uint32_t)(((size_t)w->cw * w->ch * 4 + PAGE_SIZE - 1) / PAGE_SIZE);
    w->mem = pmm_alloc_pages(w->mem_pages);
    if (!w->mem) return -1;
    w->canvas = (uint32_t *)(uintptr_t)w->mem;
    memset(w->canvas, 0, (size_t)w->cw * w->ch * 4);
    w->con = oreq.con;
    w->shell = oreq.owner;
    w->resizable = oreq.resizable;
    w->owned = oreq.owned;
    w->w = w->cw + 2 * CV_SIDE;
    w->h = w->ch + CV_TOP + CV_BOTTOM;
    static int opened = 0;                   /* each one a little further along */
    int step = opened++ % 6;
    w->x = (sw - w->w) / 2 + step * 24;
    w->y = (tb_y - w->h) / 2 + step * 20;
    if (w->x + w->w > sw) w->x = sw - w->w;
    if (w->y + w->h > tb_y) w->y = tb_y - w->h;
    if (w->x < 0) w->x = 0;
    if (w->y < TITLE_UP + 2) w->y = TITLE_UP + 2;
    size_t k;
    for (k = 0; oreq.title[k] && k < TITLE_MAX - 1; k++) {
        char c = oreq.title[k];
        w->title[k] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
    }
    w->title[k] = '\0';
    for (k = 0; oreq.title[k] && k < TASK_MAX - 1; k++) w->task[k] = oreq.title[k];
    w->task[k] = '\0';
    w->used = true;
    order[norder++] = i;
    return i;
}

static void answer_open_request(void) {
    if (oreq.state != 1) return;
    int i = add_program_window();
    if (i >= 0) focus_window(i);
    oreq.result = i;
    oreq.state = 2;
    thread_wake(&oreq);
}

/* Draws the part of a program's picture that changed. */
static void update_canvas(struct window *w) {
    uint64_t f = irq_save();
    int x0 = w->ch_x0, y0 = w->ch_y0, x1 = w->ch_x1, y1 = w->ch_y1;
    w->ch_x1 = 0;
    irq_restore(f);
    if (x1 == 0 || w->minimized) return;
    compose(w->x + CV_SIDE + x0, w->y + CV_TOP + y0, x1 - x0, y1 - y0);
}

/* Gives a resizable program window a new place and picture size. The old
   picture is kept in the top-left corner until the program, told by a
   resize event, draws the new one. */
static bool set_canvas_size(int i, int x, int y, int cw, int ch) {
    struct window *w = &wins[i];
    if (cw < CV_MIN_W) cw = CV_MIN_W;
    if (ch < CV_MIN_H) ch = CV_MIN_H;
    if (cw > sw - 8 - 2 * CV_SIDE) cw = sw - 8 - 2 * CV_SIDE;
    if (ch > tb_y - TITLE_UP - 6 - CV_TOP - CV_BOTTOM) ch = tb_y - TITLE_UP - 6 - CV_TOP - CV_BOTTOM;
    int ox, oy, ow, oh;
    full_rect(w, &ox, &oy, &ow, &oh);
    if (cw != w->cw || ch != w->ch) {
        uint32_t pages = (uint32_t)(((size_t)cw * ch * 4 + PAGE_SIZE - 1) / PAGE_SIZE);
        uint32_t mem = pmm_alloc_pages(pages);
        if (!mem) return false;
        uint32_t *canvas = (uint32_t *)(uintptr_t)mem;
        memset(canvas, 0, (size_t)cw * ch * 4);
        mutex_lock(&canvas_lock);
        int keep_w = cw < w->cw ? cw : w->cw, keep_h = ch < w->ch ? ch : w->ch;
        for (int r = 0; r < keep_h; r++)
            memcpy(canvas + (size_t)r * cw, w->canvas + (size_t)r * w->cw, (size_t)keep_w * 4);
        pmm_free_pages(w->mem, w->mem_pages);
        w->mem = mem; w->mem_pages = pages;
        w->canvas = canvas;
        w->cw = cw; w->ch = ch;
        w->ch_x1 = 0;
        mutex_unlock(&canvas_lock);
        w->w = cw + 2 * CV_SIDE;
        w->h = ch + CV_TOP + CV_BOTTOM;
        push_event(w, WM_EV_RESIZE, cw, ch, 0);
    }
    w->x = x; w->y = y;
    int nx, ny, nw, nh;
    full_rect(w, &nx, &ny, &nw, &nh);
    int x0 = ox < nx ? ox : nx, y0 = oy < ny ? oy : ny;
    int x1 = ox + ow > nx + nw ? ox + ow : nx + nw, y1 = oy + oh > ny + nh ? oy + oh : ny + nh;
    compose(x0, y0, x1 - x0, y1 - y0);
    return true;
}

/* ---------- The sidebar (Ed7 V3) ----------
   The MyOS button opens it: a panel down the left side with three
   sections that fold away when you click their heading:
     APPS      big things with windows of their own: the terminal, the
               editor, and programs that open a window (like calendar);
     PROGRAMS  small programs that work in a terminal (hello, guess...);
     SCRIPTS   your scripts in /scripts, and your rerun presets.
   Then About, Restart and Shut down at the bottom. The list is made
   afresh each time it opens, so new scripts and presets show up. It
   scrolls with the wheel when it's longer than the screen. Keys work
   too while it's open: Up/Down, Enter, Left/Right to fold, Esc. */
#define SB_ROW    22
#define SB_MAX    96
#define SB_TOP    12
#define SB_FOOT_N 4
enum { R_HEAD, R_ITEM };
enum { A_NONE, A_TERMINAL, A_SPAWN, A_MONITOR };
struct sb_row {
    uint8_t kind, section, action;
    char label[32];
    char note[12];               /* shown dim after the label, e.g. "rerun" */
    char arg[64];                /* what to type in the new terminal, or the program */
};
static struct sb_row sb_rows[SB_MAX];
static int  sb_n = 0;
static int  sb_vis[SB_MAX];      /* the rows showing (folded sections hide theirs) */
static int  sb_nvis = 0;
static bool sb_folded[3];
static int  sb_hot = -1;         /* highlighted: a visible row, or sb_nvis + k for the footer */
static int  sb_scroll = 0;       /* rows scrolled past at the top */
static int  sb_last_mx = -1, sb_last_my = -1;
static struct console *sb_keys;  /* keys typed while it's open come here */
static const char *const sb_section_names[3] = { "APPS", "PROGRAMS", "SCRIPTS" };
static const char *sb_foot[SB_FOOT_N] = { "About Crimson OS", "Restart", "Restart in safe mode", "Shut down" };

static int sb_foot_y(void) { return tb_y - 10 - SB_FOOT_N * SB_ROW; }       /* first footer row */
static int sb_fit(void)    { return (sb_foot_y() - 10 - SB_TOP) / SB_ROW; } /* list rows that fit */

static void sb_copy(char *dst, size_t max, const char *src, size_t n) {
    if (n > max - 1) n = max - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void sb_add(uint8_t kind, uint8_t section, uint8_t action, const char *label, size_t label_len,
                   const char *note, const char *arg) {
    if (sb_n == SB_MAX) return;
    struct sb_row *r = &sb_rows[sb_n++];
    r->kind = kind; r->section = section; r->action = action;
    sb_copy(r->label, sizeof r->label, label, label_len);
    sb_copy(r->note, sizeof r->note, note, strlen(note));
    sb_copy(r->arg, sizeof r->arg, arg, strlen(arg));
}

/* "word" + ' ' + name + "\n" into out. */
static void sb_command(char *out, size_t max, const char *word, const char *name, size_t len) {
    size_t n = 0;
    for (; *word && n < max - 2; word++) out[n++] = *word;
    if (n && n < max - 2) out[n++] = ' ';
    for (size_t i = 0; i < len && n < max - 2; i++) out[n++] = name[i];
    out[n++] = '\n';
    out[n] = '\0';
}

static bool sb_add_preset(const char *name, size_t name_len, const char *cmd, size_t cmd_len, void *ctx) {
    (void)cmd; (void)cmd_len; (void)ctx;
    char arg[64];
    sb_command(arg, sizeof arg, "rerun", name, name_len);
    sb_add(R_ITEM, 2, A_TERMINAL, name, name_len, "rerun", arg);
    return sb_n < SB_MAX;
}

static void sb_layout(void) {
    sb_nvis = 0;
    for (int i = 0; i < sb_n; i++)
        if (sb_rows[i].kind == R_HEAD || !sb_folded[sb_rows[i].section]) sb_vis[sb_nvis++] = i;
    int max = sb_nvis - sb_fit();
    if (sb_scroll > max) sb_scroll = max;
    if (sb_scroll < 0) sb_scroll = 0;
    if (sb_hot >= sb_nvis + SB_FOOT_N) sb_hot = -1;
}

static void sb_build(void) {
    sb_foot[2] = security_safe_mode() ? "Restart normally" : "Restart in safe mode";
    sb_n = 0;
    char name[32], arg[64];
    bool windowed;
    int count = apps_count();
    sb_add(R_HEAD, 0, A_NONE, "", 0, "", "");
    sb_add(R_ITEM, 0, A_TERMINAL, "Terminal", 8, "", "");
    sb_add(R_ITEM, 0, A_MONITOR, "Monitor", 7, "built in", "");
    for (int i = 0; i < count; i++) {
        if (!apps_info(i, name, &windowed) || !windowed) continue;
        char label[32];
        size_t n = strlen(name);
        sb_copy(label, sizeof label, name, n);
        if (label[0] >= 'a' && label[0] <= 'z') label[0] = (char)(label[0] - 32);
        if (!strcmp(name, SOUND_APP)) { sb_copy(label, sizeof label, "Sound", 5); n = 5; }   /* (Ed11 V1) its name is mixer: `sound` is a command */
        sb_add(R_ITEM, 0, A_SPAWN, label, n, "", name);
    }
    sb_add(R_HEAD, 1, A_NONE, "", 0, "", "");
    for (int i = 0; i < count; i++) {
        if (!apps_info(i, name, &windowed) || windowed) continue;
        sb_command(arg, sizeof arg, "", name, strlen(name));
        sb_add(R_ITEM, 1, A_TERMINAL, name, strlen(name), "", arg);
    }
    sb_add(R_HEAD, 2, A_NONE, "", 0, "", "");
    int before = sb_n;
    size_t cursor = 0;
    struct fs_entry e;
    while (sb_n < SB_MAX && fs_list("/scripts", &cursor, &e)) {
        if (e.is_dir) continue;
        size_t n = strlen(e.name);
        sb_command(arg, sizeof arg, "run", e.name, n);
        sb_add(R_ITEM, 2, A_TERMINAL, e.name, n, "", arg);
    }
    shell_preset_each(sb_add_preset, NULL);
    if (sb_n == before) sb_add(R_ITEM, 2, A_NONE, "(none yet)", 10, "", "");
    sb_layout();
}

/* y of visible row v on screen (it may be scrolled off). */
static int sb_row_y(int v) {
    if (v >= sb_nvis) return sb_foot_y() + (v - sb_nvis) * SB_ROW;
    return SB_TOP + (v - sb_scroll) * SB_ROW;
}

static int sb_section_size(int section) {
    int n = 0;
    for (int i = 0; i < sb_n; i++) if (sb_rows[i].kind == R_ITEM && sb_rows[i].section == section) n++;
    return n;
}

static void draw_sidebar(void) {
    gfx_fill(0, 0, SB_W, tb_y, C_BG);
    gfx_fill(SB_W - 2, 0, 2, tb_y, C_FG);
    int fit = sb_fit(), foot = sb_foot_y();
    for (int v = sb_scroll; v < sb_nvis && v < sb_scroll + fit; v++) {
        const struct sb_row *r = &sb_rows[sb_vis[v]];
        int y = sb_row_y(v), ty = y + (SB_ROW - 2 - FONT_H) / 2;
        bool hot = v == sb_hot;
        uint32_t bg = hot ? C_RED : C_BG;
        if (hot) gfx_fill(6, y, SB_W - 22, SB_ROW - 2, C_RED);
        if (r->kind == R_HEAD) {
            char t[24];
            size_t n = 0;
            t[n++] = sb_folded[r->section] ? '>' : 'v';
            t[n++] = ' ';
            for (const char *p = sb_section_names[r->section]; *p; p++) t[n++] = *p;
            int size = sb_section_size(r->section);
            if (sb_folded[r->section] && size > 0) {
                t[n++] = ' '; t[n++] = '(';
                if (size >= 10) t[n++] = (char)('0' + size / 10 % 10);
                t[n++] = (char)('0' + size % 10);
                t[n++] = ')';
            }
            t[n] = '\0';
            gfx_text(14, ty, t, hot ? C_BG : C_RED, bg, 0);
        } else {
            uint32_t fg = r->action == A_NONE ? C_DIM : (hot ? C_BG : C_FG);
            int wdt = gfx_text(34, ty, r->label, fg, bg, 0);
            if (r->note[0]) gfx_text(34 + wdt + FONT_W, ty, r->note, hot ? C_BG : C_DIM, bg, 0);
        }
    }
    if (sb_nvis > fit) {                                    /* a scroll bar */
        int track = fit * SB_ROW, th = track * fit / sb_nvis;
        if (th < 12) th = 12;
        int ty = SB_TOP + (track - th) * sb_scroll / (sb_nvis - fit);
        gfx_fill(SB_W - 10, SB_TOP, 2, track, C_DIM);
        gfx_fill(SB_W - 11, ty, 4, th, C_FG);
    }
    gfx_fill(10, foot - 6, SB_W - 28, 1, C_DIM);
    for (int k = 0; k < SB_FOOT_N; k++) {
        int y = foot + k * SB_ROW, ty = y + (SB_ROW - 2 - FONT_H) / 2;
        bool hot = sb_hot == sb_nvis + k;
        if (hot) gfx_fill(6, y, SB_W - 22, SB_ROW - 2, C_RED);
        gfx_text(14, ty, sb_foot[k], hot ? C_BG : C_FG, hot ? C_RED : C_BG, 0);
    }
}

static void compose_sidebar(void) { compose(0, 0, SB_W, tb_y); }

static void show_sidebar(bool open) {
    if (open == sb_open) return;
    sb_open = open;
    if (open) {
        sb_build();
        sb_hot = -1;
        sb_last_mx = mx; sb_last_my = my;
        console_set_focus(sb_keys);
        while (console_take_key(sb_keys)) { }               /* nothing old */
    } else {
        console_set_focus(focused >= 0 ? wins[focused].con : NULL);
    }
    compose_sidebar();
    compose_taskbar();
}

/* The visible row (or footer row) at y, or -1. */
static int sb_row_at(int y) {
    int foot = sb_foot_y();
    if (y >= foot && y < foot + SB_FOOT_N * SB_ROW) return sb_nvis + (y - foot) / SB_ROW;
    if (y < SB_TOP || y >= SB_TOP + sb_fit() * SB_ROW) return -1;
    int v = sb_scroll + (y - SB_TOP) / SB_ROW;
    return v < sb_nvis ? v : -1;
}

static void sb_fold(int section, bool fold) {
    if (sb_folded[section] == fold) return;
    sb_folded[section] = fold;
    sb_layout();
    for (int v = 0; v < sb_nvis; v++)                       /* keep the heading highlighted */
        if (sb_rows[sb_vis[v]].kind == R_HEAD && sb_rows[sb_vis[v]].section == section) sb_hot = v;
}

static void sb_activate(int v) {
    if (v < 0) return;
    if (v >= sb_nvis) {                                     /* the footer */
        int k = v - sb_nvis;
        show_sidebar(false);
        swallow_until = timer_ticks() + TIMER_HZ / 2;
        swallow_x = mx; swallow_y = my;
        if (k == 0) wm_new_terminal(80, 25, "about\n");
        else if (k == 1) shell_reboot();
        else if (k == 2) { if (security_safe_mode()) shell_reboot(); else shell_reboot_safe(); }
        else shell_power_off();
        return;
    }
    const struct sb_row *r = &sb_rows[sb_vis[v]];
    if (r->kind == R_HEAD) { sb_fold(r->section, !sb_folded[r->section]); compose_sidebar(); return; }
    if (r->action == A_NONE) return;
    char arg[64];
    memcpy(arg, r->arg, sizeof arg);
    uint8_t action = r->action;
    show_sidebar(false);
    swallow_until = timer_ticks() + TIMER_HZ / 2;
    swallow_x = mx; swallow_y = my;
    if (action == A_TERMINAL) wm_new_terminal(80, 25, arg[0] ? arg : NULL);
    else if (action == A_MONITOR) monitor_open();
    else apps_spawn(arg, "");
}

/* Keeps the highlighted row on screen. */
static void sb_reveal(void) {
    if (sb_hot < 0 || sb_hot >= sb_nvis) return;
    if (sb_hot < sb_scroll) sb_scroll = sb_hot;
    if (sb_hot >= sb_scroll + sb_fit()) sb_scroll = sb_hot - sb_fit() + 1;
}

static void sb_key(char k) {
    int total = sb_nvis + SB_FOOT_N;
    if (k == KEY_ESC) { show_sidebar(false); return; }
    if (k == KEY_DOWN) sb_hot = sb_hot < 0 || sb_hot >= total - 1 ? 0 : sb_hot + 1;
    else if (k == KEY_UP) sb_hot = sb_hot <= 0 ? total - 1 : sb_hot - 1;
    else if ((k == '\n' || k == '\r' || k == ' ') && sb_hot >= 0) { sb_activate(sb_hot); return; }
    else if ((k == KEY_LEFT || k == KEY_RIGHT) && sb_hot >= 0 && sb_hot < sb_nvis)
        sb_fold(sb_rows[sb_vis[sb_hot]].section, k == KEY_LEFT);
    else return;
    sb_reveal();
    compose_sidebar();
}

static void sb_scroll_by(int rows) {
    int old = sb_scroll;
    sb_scroll += rows;
    sb_layout();
    if (sb_scroll == old) return;
    if (mx < SB_W) sb_hot = sb_row_at(my);                 /* the row now under the pointer */
    compose_sidebar();
}

/* ---------- The kernel's question (Ed7 V8) ----------
   A program's thread asks (through security.c) and waits; the desktop
   thread shows the question and gives the answer back. */
#define ASK_TEXT 1000           /* (Ed8 V7: room for the install question) */
static struct {
    volatile int state;              /* 0 idle, 1 asked, 2 answered */
    char title[40], text[ASK_TEXT];
    char buttons[5][16];               /* (Ed8 V7: up to 5) */
    int  n, def, chosen, answer;
} ask;
static struct mutex ask_lock = MUTEX_INIT;
static struct console *ask_keys;
static volatile int raise_req = -1;

void wm_raise(int id) {
    raise_req = id;
    pending = true;
    thread_wake(&wake_obj);
}
static int desktop_tid = -1;

#define ASK_WRAP 95                     /* characters per line (draw_ask's line[96]) */
static uint32_t ask_opened;             /* (Ed9 V3.1) when it appeared: keys and clicks wait a moment */
#define ASK_DELAY_MS 750

static int ask_lines(int *widest) {
    int lines = 1, cur = 0;
    *widest = 0;
    for (const char *p = ask.text; *p; p++) {
        if (*p == '\n') { lines++; cur = 0; continue; }
        if (cur == ASK_WRAP) { lines++; cur = 0; }        /* (Ed9 V3.1) counted as draw_ask wraps it */
        if (++cur > *widest) *widest = cur;
    }
    return lines;
}

/* (Ed9 V3.1) Keys already being typed, or a click meant for the window
   underneath, mustn't answer a question that has only just appeared. */
static bool ask_ready(void) {
    return (timer_ticks() - ask_opened) * (1000 / TIMER_HZ) >= ASK_DELAY_MS;
}

static void ask_button_box(int k, int *bx, int *by, int *bw) {
    *bw = 0;
    int total = 0;
    for (int i = 0; i < ask.n; i++) total += (int)strlen(ask.buttons[i]) * FONT_W + 24 + 8;
    int x = ask_x + ask_w - 16 - total + 8;
    for (int i = 0; i < k; i++) x += (int)strlen(ask.buttons[i]) * FONT_W + 24 + 8;
    *bx = x; *by = ask_y + ask_h - 16 - 24; *bw = (int)strlen(ask.buttons[k]) * FONT_W + 24;
}

static void draw_ask(void) {
    gfx_fill(ask_x, ask_y, ask_w, ask_h, C_BG);
    gfx_frame(ask_x, ask_y, ask_w, ask_h, 3, C_RED);           /* red, thicker than any window's */
    int tw = (int)strlen(ask.title) * FONT_W + 16;
    gfx_fill(ask_x + 12, ask_y - 8, tw, 16, C_RED);
    gfx_text(ask_x + 20, ask_y - 8, ask.title, C_BG, C_RED, 0);
    char line[ASK_WRAP + 1];
    int y = ask_y + 18, n = 0;
    int last_y = ask_y + ask_h - 16 - 24 - 8 - FONT_H;      /* (Ed9 V3.1) text never covers the buttons */
    for (const char *p = ask.text; y <= last_y; p++) {
        if (*p == '\n' || !*p || n == (int)sizeof line - 1) {
            line[n] = '\0';
            gfx_text(ask_x + 18, y, line, y == ask_y + 18 ? C_WHITE : C_FG, C_BG, 0);
            y += FONT_H + 2; n = 0;
            if (!*p) break;
            if (*p != '\n') line[n++] = *p;
        } else line[n++] = *p;
    }
    for (int k = 0; k < ask.n; k++) {
        int bx, by, bw;
        ask_button_box(k, &bx, &by, &bw);
        bool on = k == ask.chosen;
        gfx_fill(bx, by, bw, 24, on ? C_RED : C_BG);
        if (!on) gfx_frame(bx, by, bw, 24, 1, C_FG);
        gfx_text(bx + 12, by + 4, ask.buttons[k], on ? C_BG : C_FG, on ? C_RED : C_BG, 0);
    }
}

static void show_ask(void) {
    int widest, lines = ask_lines(&widest);
    int bw = 0;
    for (int i = 0; i < ask.n; i++) bw += (int)strlen(ask.buttons[i]) * FONT_W + 32;
    ask_w = widest * FONT_W + 36;
    if (ask_w < bw + 32) ask_w = bw + 32;
    if (ask_w < 420) ask_w = 420;
    if (ask_w > sw - 40) ask_w = sw - 40;
    int most = (tb_y - 40 - 18 - 18 - 24 - 16) / (FONT_H + 2);   /* (Ed9 V3.1) it always fits on screen */
    if (lines > most) lines = most;
    ask_h = 18 + lines * (FONT_H + 2) + 18 + 24 + 16;
    ask_x = (sw - ask_w) / 2;
    ask_y = (tb_y - ask_h) / 2;
    if (ask_y < 16) ask_y = 16;
    ask_opened = timer_ticks();
    if (sb_open) show_sidebar(false);
    ask_open = true;
    console_set_focus(ask_keys);
    while (console_take_key(ask_keys)) { }
    compose(ask_x, ask_y - 8, ask_w, ask_h + 8);
}

static void answer_ask(int k) {
    ask_open = false;
    compose(ask_x, ask_y - 8, ask_w, ask_h + 8);
    console_set_focus(focused >= 0 ? wins[focused].con : NULL);
    ask.answer = k;
    ask.state = 2;
    thread_wake(&ask);
}

static bool ask_press(int x, int y) {
    if (!ask_ready()) return true;                    /* (swallowed: too soon) */
    for (int k = 0; k < ask.n; k++) {
        int bx, by, bw;
        ask_button_box(k, &bx, &by, &bw);
        if (inside(x, y, bx, by, bw, 24)) { answer_ask(k); return true; }
    }
    return false;
}

static void ask_key(char k) {
    if (!ask_ready()) return;                         /* (Ed9 V3.1) typed before it appeared: ignored */
    if (k == KEY_ESC) { answer_ask(ask.n - 1); return; }  /* Esc = the last button: every question's "no" */
    if (k == '\n' || k == '\r') { answer_ask(ask.chosen); return; }
    /* (Ed9 V3.1) The choice stops at the ends: no wrapping round from
       Deny to "Always allow". */
    if (k == KEY_LEFT) { if (ask.chosen > 0) ask.chosen--; }
    else if (k == KEY_RIGHT || k == '\t') { if (ask.chosen < ask.n - 1) ask.chosen++; }
    else return;
    compose(ask_x, ask_y, ask_w, ask_h);
}

int wm_ask(const char *title, const char *text, const char *const *buttons, int nbuttons, int def) {
    if (!running || nbuttons < 1 || nbuttons > 5 || thread_id() == desktop_tid) return -1;   /* (the desktop can't wait for itself) */
    mutex_lock(&ask_lock);
    size_t k;
    for (k = 0; title[k] && k < sizeof ask.title - 1; k++) ask.title[k] = title[k];
    ask.title[k] = '\0';
    for (k = 0; text[k] && k < sizeof ask.text - 1; k++) ask.text[k] = text[k];
    ask.text[k] = '\0';
    for (int i = 0; i < nbuttons; i++) {
        for (k = 0; buttons[i][k] && k < sizeof ask.buttons[0] - 1; k++) ask.buttons[i][k] = buttons[i][k];
        ask.buttons[i][k] = '\0';
    }
    ask.n = nbuttons;
    ask.def = ask.chosen = def;
    ask.state = 1;
    pending = true;
    thread_wake(&wake_obj);
    for (;;) {
        uint64_t f = irq_save();
        if (ask.state == 2) { irq_restore(f); break; }
        thread_wait(&ask, TIMER_HZ);
        irq_restore(f);
    }
    int answer = ask.answer;
    ask.state = 0;
    mutex_unlock(&ask_lock);
    return answer;
}

/* ---------- Resizing ---------- */
/* Redraws the strips where the outline is (with it, or without it once
   `outline` is false). */
static void compose_outline(void) {
    compose(ol_x, ol_y, ol_w, 2);
    compose(ol_x, ol_y + ol_h - 2, ol_w, 2);
    compose(ol_x, ol_y, 2, ol_h);
    compose(ol_x + ol_w - 2, ol_y, 2, ol_h);
    compose(ol_x + 2, ol_y + 2, 12 * FONT_W, FONT_H + 4);          /* the size label */
}

/* The outline for the pointer at px,py, snapped to whole characters. */
static void resize_to(int px, int py) {
    struct window *w = &wins[rs];
    int dx = px - rs_px, dy = py - rs_py;
    int nw = rs_w, nh = rs_h;
    if (rs_edges & EDGE_R) nw = rs_w + dx;
    if (rs_edges & EDGE_L) nw = rs_w - dx;
    if (rs_edges & EDGE_B) nh = rs_h + dy;
    if (w->canvas) {                         /* a program's picture: any size, in pixels */
        int cw = nw - 2 * CV_SIDE, ch = nh - CV_TOP - CV_BOTTOM;
        int max_w = sw - 8 - 2 * CV_SIDE, max_h = tb_y - w->y - CV_TOP - CV_BOTTOM;
        if (cw > max_w) cw = max_w;
        if (ch > max_h) ch = max_h;
        if (cw < CV_MIN_W) cw = CV_MIN_W;
        if (ch < CV_MIN_H) ch = CV_MIN_H;
        nw = cw + 2 * CV_SIDE;
        nh = ch + CV_TOP + CV_BOTTOM;
        int nx = (rs_edges & EDGE_L) ? rs_x + rs_w - nw : rs_x;
        if (outline && nx == ol_x && nw == ol_w && nh == ol_h) return;
        if (outline) { outline = false; compose_outline(); }
        outline = true;
        ol_x = nx; ol_y = w->y; ol_w = nw; ol_h = nh;
        ol_cols = (size_t)cw; ol_rows = (size_t)ch;
        compose_outline();
        return;
    }
    int cols = (nw - 2 * PAD_X) / FONT_W, rows = (nh - PAD_TOP - PAD_BOTTOM) / FONT_H;
    int max_cols = (sw - 2 * PAD_X) / FONT_W, max_rows = (tb_y - w->y - PAD_TOP - PAD_BOTTOM) / FONT_H;
    if (max_cols > CONSOLE_MAX_COLS) max_cols = CONSOLE_MAX_COLS;
    if (max_rows > CONSOLE_MAX_ROWS) max_rows = CONSOLE_MAX_ROWS;
    if (cols < MIN_COLS) cols = MIN_COLS;
    if (rows < MIN_ROWS) rows = MIN_ROWS;
    if (cols > max_cols) cols = max_cols;
    if (rows > max_rows) rows = max_rows;
    nw = cols * FONT_W + 2 * PAD_X;
    nh = rows * FONT_H + PAD_TOP + PAD_BOTTOM;
    int nx = (rs_edges & EDGE_L) ? rs_x + rs_w - nw : rs_x;
    if (outline && nx == ol_x && nw == ol_w && nh == ol_h) return;
    if (outline) { outline = false; compose_outline(); }   /* take the old one away */
    outline = true;
    ol_x = nx; ol_y = w->y; ol_w = nw; ol_h = nh;
    ol_cols = (size_t)cols; ol_rows = (size_t)rows;
    compose_outline();                       /* and show the new one */
}

static void finish_resize(void) {
    if (rs < 0) return;
    int i = rs;
    rs = -1;
    if (!outline) return;
    outline = false;
    compose_outline();                       /* the outline goes */
    if (wins[i].canvas) set_canvas_size(i, ol_x, ol_y, (int)ol_cols, (int)ol_rows);
    else set_geometry(i, ol_x, ol_y, ol_cols, ol_rows);
}

/* Which edges of window w are under px,py (within a few pixels). */
static int edges_at(const struct window *w, int px, int py) {
    if ((w->canvas && !w->resizable) || w->maximized || py < w->y + (w->canvas ? CV_TOP : PAD_TOP)) return 0;
    int e = 0;
    if (px < w->x + 6) e |= EDGE_L;
    if (px >= w->x + w->w - 6) e |= EDGE_R;
    if (py >= w->y + w->h - 6) e |= EDGE_B;
    if (px >= w->x + w->w - 14 && py >= w->y + w->h - 14) e |= EDGE_R | EDGE_B;   /* the corner grip */
    return e;
}

static bool ask_press(int x, int y);
static void press(int x, int y) {
    if (ask_open) { ask_press(x, y); return; }        /* nothing else until it's answered */
    if ((int32_t)(timer_ticks() - swallow_until) < 0 &&
        x > swallow_x - 10 && x < swallow_x + 10 && y > swallow_y - 10 && y < swallow_y + 10) return;
    if (sb_open) {
        if (x < SB_W && y < tb_y) { sb_activate(sb_row_at(y)); return; }
        show_sidebar(false);
        if (inside(x, y, 12, tb_y, MENU_W, TB_H)) return;   /* the button closes it */
    }
    if (y >= tb_y) {                                         /* the taskbar */
        if (inside(x, y, 12, tb_y, MENU_W, TB_H)) { show_sidebar(true); return; }   /* (not while asking: see press()) */
        for (int i = 0; i < MAX_WINDOWS; i++) {
            int bx, bw;
            if (!wins[i].used || !task_button(i, &bx, &bw) || x < bx || x >= bx + bw) continue;
            /* The active window's button minimizes it; any other brings it up. */
            if (i == focused && !wins[i].minimized) minimize_window(i);
            else focus_window(i);
            return;
        }
        press_player(x, y);
        return;
    }
    for (int k = norder - 1; k >= 0; k--) {                  /* the top window under the pointer */
        int i = order[k];
        struct window *w = &wins[i];
        if (w->minimized) continue;
        int fx, fy, fw, fh;
        full_rect(w, &fx, &fy, &fw, &fh);
        if (!inside(x, y, fx, fy, fw, fh)) continue;
        if (i != focused) focus_window(i);
        for (int k = 0; k < 3; k++) {                        /* the title-bar buttons, with a little slack */
            if (w->canvas && !w->resizable && k == BTN_MAX) continue;
            int bx, by;
            button_pos(w, k, &bx, &by);
            if (!inside(x, y, bx - 1, by - 3, 26, 22)) continue;
            if (k == BTN_CLOSE) close_window(i);
            else if (k == BTN_MAX) toggle_maximize(i);
            else minimize_window(i);
            return;
        }
        if (w->canvas && inside(x, y, w->x + CV_SIDE, w->y + CV_TOP, w->cw, w->ch)) {   /* in its picture */
            capture = i;
            cap_x = x; cap_y = y;
            push_event(w, WM_EV_DOWN, x - w->x - CV_SIDE, y - w->y - CV_TOP, buttons | (kbd_ctrl_held() ? 0x100 : 0));
            return;
        }
        int e = edges_at(w, x, y);
        if (e) {                                             /* an edge or the corner: resize */
            rs = i; rs_edges = e; rs_px = x; rs_py = y;
            rs_x = w->x; rs_w = w->w; rs_h = w->h;
            return;
        }
        if (y < w->y + PAD_TOP - 2) {                        /* the title bar */
            uint32_t now = timer_ticks();
            if (last_title_win == i && now - last_title_tick < TIMER_HZ * 4 / 10 && (!w->canvas || w->resizable)) {   /* double-click */
                last_title_win = -1;
                toggle_maximize(i);
                return;
            }
            last_title_win = i;
            last_title_tick = now;
            if (!w->maximized) { drag = i; drag_dx = x - w->x; drag_dy = y - w->y; }
        }
        return;
    }
}

static void move_window(int i, int x, int y) {
    struct window *w = &wins[i];
    /* Keep the title bar on screen, so it can always be grabbed again. */
    if (y < TITLE_UP) y = TITLE_UP;
    if (y > tb_y - PAD_TOP) y = tb_y - PAD_TOP;
    if (x > sw - 60) x = sw - 60;
    if (x < 60 - w->w) x = 60 - w->w;
    if (x == w->x && y == w->y) return;
    int ox, oy, ow, oh;
    full_rect(w, &ox, &oy, &ow, &oh);
    w->x = x; w->y = y;
    int nx, ny, nw, nh;
    full_rect(w, &nx, &ny, &nw, &nh);
    if (overlap(ox, oy, ow, oh, nx, ny, nw, nh)) {           /* one area covering both */
        int x0 = ox < nx ? ox : nx, y0 = oy < ny ? oy : ny;
        int x1 = ox + ow > nx + nw ? ox + ow : nx + nw, y1 = oy + oh > ny + nh ? oy + oh : ny + nh;
        compose(x0, y0, x1 - x0, y1 - y0);
    } else {
        compose(ox, oy, ow, oh);
        compose(nx, ny, nw, nh);
    }
}

static void handle_mouse(void) {
    struct mouse_event e;
    while (mouse_next_event(&e)) {
        mx = e.x; my = e.y;
        if (e.wheel && sb_open && mx < SB_W) sb_scroll_by(e.wheel * 2);   /* positive = down */
        else if (e.wheel) {                                  /* scroll the window under the pointer */
            for (int k = norder - 1; k >= 0; k--) {
                struct window *w = &wins[order[k]];
                if (w->minimized || !inside(mx, my, w->x, w->y, w->w, w->h)) continue;
                if (w->canvas) push_event(w, WM_EV_WHEEL, mx - w->x - CV_SIDE, my - w->y - CV_TOP, e.wheel);
                else console_scroll_by(w->con, -e.wheel * 3);
                break;
            }
        }
        bool down = (e.buttons & MOUSE_LEFT) && !(buttons & MOUSE_LEFT);
        bool up = !(e.buttons & MOUSE_LEFT) && (buttons & MOUSE_LEFT);
        buttons = e.buttons;
        if (down) press(mx, my);
        else if (capture >= 0) {                             /* the program sees its drags */
            struct window *w = &wins[capture];
            push_event(w, up ? WM_EV_UP : WM_EV_MOVE, mx - w->x - CV_SIDE, my - w->y - CV_TOP, e.buttons);
        }
        if (up) { drag = -1; capture = -1; finish_resize(); }
    }
    uint8_t b;
    mouse_get(&mx, &my, &b);
    if (drag >= 0 && (b & MOUSE_LEFT)) move_window(drag, mx - drag_dx, my - drag_dy);
    if (rs >= 0 && (b & MOUSE_LEFT)) resize_to(mx, my);
    /* The mouse queue only holds presses and the wheel: a program drawing
       with a held button hears about each new place from here. */
    if (capture >= 0 && (b & MOUSE_LEFT) && (mx != cap_x || my != cap_y)) {
        struct window *w = &wins[capture];
        cap_x = mx; cap_y = my;
        push_event(w, WM_EV_MOVE, mx - w->x - CV_SIDE, my - w->y - CV_TOP, b);
    }
    /* (Ed8 V5) The focused program also hears the pointer pass over its
       picture with no button held (the Browser shows where a link goes),
       and once more when it leaves. Programs tell these from drags by the
       buttons, which are 0. */
    if (capture < 0 && !(b & MOUSE_LEFT) && rs < 0 && drag < 0 && focused >= 0 && (mx != hov_x || my != hov_y)) {
        struct window *w = &wins[focused];
        hov_x = mx; hov_y = my;
        bool in = w->canvas && !w->minimized && inside(mx, my, w->x + CV_SIDE, w->y + CV_TOP, w->cw, w->ch);
        if (in || hov_in) push_event(w, WM_EV_MOVE, mx - w->x - CV_SIDE, my - w->y - CV_TOP, 0);
        hov_in = in;
    }
    if (sb_open && (mx != sb_last_mx || my != sb_last_my)) {   /* highlight the row under the pointer */
        sb_last_mx = mx; sb_last_my = my;
        int v = mx < SB_W ? sb_row_at(my) : -1;
        if (v != sb_hot && (v >= 0 || mx < SB_W)) { sb_hot = v; compose_sidebar(); }
    }
}

/* ---------- Window contents ---------- */
static void update_window(int i) {
    struct window *w = &wins[i];
    if (w->canvas) { update_canvas(w); return; }
    if (w->minimized) return;                 /* caught up when it comes back */
    size_t cursor;
    console_snapshot(w->con, w->cells, &cursor);
    size_t n = w->cols * w->rows;
    for (size_t k = 0; k < n; k++) {
        uint32_t key = w->cells[k] | (k == cursor ? 0x10000u : 0);
        if (w->drawn[k] == key) continue;
        w->drawn[k] = key;
        int x = w->x + PAD_X + (int)(k % w->cols) * FONT_W;
        int y = w->y + PAD_TOP + (int)(k / w->cols) * FONT_H;
        if (covered(i, x, y, FONT_W, FONT_H)) { compose(x, y, FONT_W, FONT_H); continue; }
        draw_cell(w, k, w->cells[k], k == cursor);
        mark(x, y, FONT_W, FONT_H);
    }
}

/* Windows whose shell ended ('exit', the close box, or 'kill') go away. */
static void check_closing(void) {
    uint32_t now = timer_ticks();
    for (int i = 0; i < MAX_WINDOWS; i++) {
        struct window *w = &wins[i];
        if (!w->used) continue;
        if (w->owned) {                       /* (Ed9 V10) goes only when its program says, or ends */
            if (w->remove_req) remove_window(i);
            continue;
        }
        if (thread_count_on_console(w->con) == 0) {
            remove_window(i);
            process_reap();                   /* its programs' memory back now, and they're not "playing" any more (Ed11 V1: a terminal's too) */
            continue;
        }
        if (!w->closing || (int32_t)(now - w->close_at) < 0) continue;
        /* Still there after 2 seconds: if it's waiting for a key (say, the
           editor asking whether to save), that's an answer pending; leave
           it. Otherwise it's busy: stop it. (Ed11 V1) If the shell has gone,
           what it started in the background keeps the window: stop that. */
        if (w->canvas || !thread_alive(w->shell) || !thread_waiting_on(w->shell, console_key_queue(w->con))) {
            thread_kill_console(w->con);
        } else {
            w->closing = false;           /* they chose to stay */
        }
    }
}

/* ---------- The desktop thread ---------- */
static void wake(void) {
    pending = true;
    thread_wake(&wake_obj);
}

static void panic_draw(void) {
    for (int k = 0; k < norder; k++) {
        if (wins[order[k]].canvas) continue;
        size_t cur;
        console_snapshot(wins[order[k]].con, wins[order[k]].cells, &cur);
        size_t n = wins[order[k]].cols * wins[order[k]].rows;
        for (size_t j = 0; j < n; j++) wins[order[k]].drawn[j] = wins[order[k]].cells[j];
    }
    compose(0, 0, sw, sh);
    present_all();
}

void wm_first_window_size(size_t *cols, size_t *rows) {
    int w = (int)gfx_width(), h = (int)gfx_height();
    int c = (w - 64 - 2 * PAD_X) / FONT_W;          /* room for a margin around it */
    int r = (h - TB_H - 64 - PAD_TOP - PAD_BOTTOM) / FONT_H;
    if (c > 120) c = 120;
    if (r > 34) r = 34;
    *cols = (size_t)c;
    *rows = (size_t)r;
}

bool wm_running(void) { return running; }

bool wm_start(void) {
    if (!gfx_active() || !gfx_use_back_buffer()) return false;
    sw = (int)gfx_width();
    sh = (int)gfx_height();
    tb_y = sh - TB_H;
    sb_keys = console_create(MIN_COLS, MIN_ROWS);
    ask_keys = console_create(MIN_COLS, MIN_ROWS);
    if (!sb_keys || !ask_keys) return false;

    /* The first terminal shows the main console (with the boot messages)
       and gets its own shell thread, like every other terminal. */
    terminal_count = 1;
    int i = add_window(console_main(), 32, 32, "TERMINAL", "Terminal");
    if (i < 0) return false;
    running = true;
    console_desktop_mode(wake, panic_draw);
    mouse_set_listener(wake);
    if (!start_shell(i, NULL)) { running = false; return false; }
    focused = i;
    console_set_focus(wins[i].con);
    compose(0, 0, sw, sh);
    present_all();
    return true;
}

/* ---------- Shortcuts (Ed11 V2, hotkeys.c) ---------- */
static volatile uint8_t hk_queue[8];
static volatile unsigned hk_head, hk_tail;
void wm_hotkey(int what) {
    uint64_t f = irq_save();
    if (hk_head - hk_tail < 8) hk_queue[hk_head++ % 8] = (uint8_t)what;
    irq_restore(f);
    wake();
}
/* The next window (way 1) or the one before (-1), in the taskbar's order. */
static void switch_window(int way) {
    int i = focused >= 0 ? focused : way > 0 ? -1 : MAX_WINDOWS;
    for (int n = 0; n < MAX_WINDOWS; n++) {
        i = (i + way + MAX_WINDOWS) % MAX_WINDOWS;
        if (wins[i].used) { focus_window(i); return; }
    }
}
static void handle_hotkeys(void) {
    while (hk_tail != hk_head) {
        int what = hk_queue[hk_tail++ % 8];
        if (ask_open) continue;                              /* first the answer */
        if (what == WM_MENU) {
            show_sidebar(!sb_open);
            if (sb_open) { sb_hot = 0; sb_reveal(); compose_sidebar(); }
            continue;
        }
        if (sb_open) show_sidebar(false);
        if (what == WM_NEXT || what == WM_BEFORE) { switch_window(what == WM_NEXT ? 1 : -1); continue; }
        if (focused < 0 || !wins[focused].used || wins[focused].minimized) continue;
        if (what == WM_CLOSE) close_window(focused);
        else if (what == WM_MINIMIZE) minimize_window(focused);
        else if (what == WM_MAXIMIZE) toggle_maximize(focused);
    }
}

void wm_run(void) {
    thread_set_console(NULL);
    thread_set_name("desktop");
    desktop_tid = thread_id();
    thread_protect();
    uint32_t last_clock = timer_ticks();
    for (;;) {
        uint64_t f = irq_save();
        if (!pending) thread_wait(&wake_obj, TIMER_HZ);     /* at least once a second, for the clock */
        pending = false;
        irq_restore(f);

        handle_mouse();
        handle_hotkeys();
        if (ask.state == 1 && !ask_open) show_ask();
        if (ask_open) { char k; while (ask_open && (k = console_take_key(ask_keys))) ask_key(k); }
        if (sb_open) { char k; while (sb_open && (k = console_take_key(sb_keys))) sb_key(k); }
        answer_open_request();
        answer_terminal_requests();
        if (raise_req >= 0) {                                /* wm_raise() */
            int id = raise_req;
            raise_req = -1;
            if (id < MAX_WINDOWS && wins[id].used) focus_window(id);
        }
        check_closing();
        console_take_any_change();
        for (int k = 0; k < norder; k++) update_window(order[k]);
        for (int i = 0; i < MAX_WINDOWS; i++)                /* titles changed by programs */
            if (wins[i].used && wins[i].retitle) { wins[i].retitle = false; compose_window(i); compose_taskbar(); }
        if (player_changed) { player_changed = false; compose_taskbar(); }
        if (timer_ticks() - last_clock >= TIMER_HZ) {
            last_clock = timer_ticks();
            struct rtc_time t;
            if (rtc_read(&t) && t.minute != last_minute) compose_taskbar();
        }
        present_all();
        if (mouse_present()) gfx_pointer(true, mx, my);
    }
}
