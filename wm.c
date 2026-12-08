/* wm.c — the window manager.

   One thread, the "desktop" thread, does all the drawing. It sleeps until
   something happens (the mouse moved or clicked, a console changed, a
   second passed), then:
     1. handles mouse clicks and drags: focusing and raising windows,
        moving them by the title bar, the close box, the taskbar and the
        MyOS menu;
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

#define C_BG    0x000000
#define C_FG    0xC2C3C7
#define C_DIM   0x5F5E5A
#define C_RED   0xFF004D
#define C_WHITE 0xFFFFFF

#define MAX_WINDOWS 16
#define TITLE_MAX   40
#define TASK_MAX    16
#define TB_H        32           /* taskbar height */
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
};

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
static uint8_t buttons = 0;
static int  mx, my;               /* the pointer */

/* The MyOS menu */
static bool menu_open = false;
static int  menu_hover = -1;
static const char *const menu_items[] = { "New terminal", "About MyOS", "Restart", "Shut down" };
#define MENU_N 4
#define MENU_W 200
#define MENU_ITEM_H 22
static int  menu_x, menu_y, menu_h;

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
static void close_box(const struct window *w, int *x, int *y) { *x = w->x + w->w - 12 - 24; *y = w->y - TITLE_UP; }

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
    int max = (w->w - 72) / FONT_W;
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
    int cx, cy;                                                     /* the close box: [x] */
    close_box(w, &cx, &cy);
    gfx_fill(cx, cy, 24, 16, C_BG);
    gfx_text(cx, cy, "[x]", active ? C_FG : C_DIM, C_BG, 0);
}

/* The parts of window w inside rx,ry,rw,rh. */
static void draw_window(struct window *w, int rx, int ry, int rw, int rh) {
    bool active = (w == &wins[focused]);
    uint32_t border = active ? C_FG : C_DIM;
    gfx_frame(w->x, w->y, w->w, w->h, 2, border);
    gfx_fill(w->x + 2, w->y + 2, w->w - 4, w->h - 4, C_BG);
    draw_title(w, active);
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

/* Taskbar buttons: x and width of window i's button; false if there's no room. */
static bool task_button(int i, int *bx, int *bw) {
    int x = 12 + 4 * FONT_W + 12 + 16;
    for (int k = 0; k < MAX_WINDOWS; k++) {
        if (!wins[k].used) continue;
        int w = text_len(wins[k].task) * FONT_W + 16;
        if (k == i) {
            if (x + w > sw - 80) return false;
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
    gfx_fill(12, ty - 1, 4 * FONT_W + 12, FONT_H + 2, menu_open ? C_FG : C_RED);   /* the MyOS button */
    gfx_text(18, ty, "MyOS", C_BG, menu_open ? C_FG : C_RED, 0);
    for (int i = 0; i < MAX_WINDOWS; i++) {
        int bx, bw;
        if (!wins[i].used || !task_button(i, &bx, &bw)) continue;
        bool active = i == focused;
        gfx_text(bx + 8, ty, wins[i].task, active ? C_WHITE : C_DIM, C_BG, 0);
        if (active) gfx_fill(bx + 8, ty + FONT_H + 1, text_len(wins[i].task) * FONT_W, 2, C_RED);
    }
    draw_clock();
}

static void draw_menu(void) {
    gfx_fill(menu_x, menu_y, MENU_W, menu_h, C_BG);
    gfx_frame(menu_x, menu_y, MENU_W, menu_h, 1, C_FG);
    gfx_fill(menu_x + 10, menu_y - 8, 6 * FONT_W, 16, C_BG);       /* the title, set into the border */
    gfx_text(menu_x + 18, menu_y - 8, "MYOS", C_FG, C_BG, 0);
    for (int k = 0; k < MENU_N; k++) {
        int iy = menu_y + 14 + k * MENU_ITEM_H;
        bool hot = k == menu_hover;
        if (hot) gfx_fill(menu_x + 4, iy, MENU_W - 8, MENU_ITEM_H - 2, C_RED);
        gfx_text(menu_x + 14, iy + (MENU_ITEM_H - 2 - FONT_H) / 2, menu_items[k],
                 hot ? C_BG : C_FG, hot ? C_RED : C_BG, 0);
    }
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
        int fx, fy, fw, fh;
        full_rect(win, &fx, &fy, &fw, &fh);
        if (overlap(x, y, w, h, fx, fy, fw, fh)) draw_window(win, x, y, w, h);
    }
    if (overlap(x, y, w, h, 0, tb_y, sw, TB_H)) draw_taskbar();
    if (menu_open && overlap(x, y, w, h, menu_x, menu_y - 8, MENU_W, menu_h + 8)) draw_menu();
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
        if (!above) continue;
        int fx, fy, fw, fh;
        full_rect(&wins[order[k]], &fx, &fy, &fw, &fh);
        if (overlap(x, y, w, h, fx, fy, fw, fh)) return true;
    }
    if (menu_open && overlap(x, y, w, h, menu_x, menu_y - 8, MENU_W, menu_h + 8)) return true;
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

static void focus_window(int i) {
    int old = focused;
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
    if (focused == i) focused = -1;
    compose(fx, fy, fw, fh);
    if (focused < 0 && norder > 0) focus_window(order[norder - 1]);
    else { console_set_focus(focused >= 0 ? wins[focused].con : NULL); compose_taskbar(); }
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
struct start { struct console *con; char command[64]; };
static struct start starts[MAX_WINDOWS];

static void terminal_thread(void *arg) {
    struct start *s = arg;
    thread_set_console(s->con);
    thread_set_cwd(0);
    for (const char *p = s->command; *p; p++) console_push_key(s->con, *p);
    shell_run();                      /* returns after 'exit' or the close box */
}

static bool start_shell(int i, const char *command) {
    struct start *s = &starts[i];
    s->con = wins[i].con;
    size_t k = 0;
    for (; command && command[k] && k < sizeof s->command - 1; k++) s->command[k] = command[k];
    s->command[k] = '\0';
    char name[THREAD_NAME_MAX] = "shell: ";
    size_t n = 7;
    for (const char *p = wins[i].task; *p && n < sizeof name - 1; p++) name[n++] = *p;
    name[n] = '\0';
    wins[i].shell = thread_create(name, terminal_thread, s);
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
static void open_menu(bool open) {
    if (open == menu_open) return;
    menu_open = open;
    menu_hover = -1;
    compose(menu_x, menu_y - 8, MENU_W, menu_h + 8);
    compose_taskbar();
}

static void menu_action(int k) {
    open_menu(false);
    switch (k) {
        case 0: wm_new_terminal(80, 25, NULL); break;
        case 1: wm_new_terminal(80, 25, "about\n"); break;
        case 2: shell_reboot(); break;
        case 3: shell_power_off(); break;
    }
}

static void press(int x, int y) {
    if (menu_open) {
        if (inside(x, y, menu_x, menu_y, MENU_W, menu_h)) {
            int k = (y - menu_y - 14) / MENU_ITEM_H;
            if (k >= 0 && k < MENU_N && y >= menu_y + 14) menu_action(k);
            return;
        }
        open_menu(false);
        if (inside(x, y, 12, tb_y, 4 * FONT_W + 12, TB_H)) return;   /* the button closes it */
    }
    if (y >= tb_y) {                                         /* the taskbar */
        if (inside(x, y, 12, tb_y, 4 * FONT_W + 12, TB_H)) { open_menu(true); return; }
        for (int i = 0; i < MAX_WINDOWS; i++) {
            int bx, bw;
            if (wins[i].used && task_button(i, &bx, &bw) && x >= bx && x < bx + bw) { focus_window(i); return; }
        }
        return;
    }
    for (int k = norder - 1; k >= 0; k--) {                  /* the top window under the pointer */
        int i = order[k];
        struct window *w = &wins[i];
        int fx, fy, fw, fh;
        full_rect(w, &fx, &fy, &fw, &fh);
        if (!inside(x, y, fx, fy, fw, fh)) continue;
        if (i != focused) focus_window(i);
        int cx, cy;
        close_box(w, &cx, &cy);
        if (inside(x, y, cx - 3, cy - 3, 30, 22)) { close_window(i); return; }   /* a little slack around it */
        if (y < w->y + PAD_TOP - 2) { drag = i; drag_dx = x - w->x; drag_dy = y - w->y; }   /* the title bar */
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
        if (e.wheel) {                                       /* scroll the window under the pointer */
            for (int k = norder - 1; k >= 0; k--) {
                struct window *w = &wins[order[k]];
                if (inside(mx, my, w->x, w->y, w->w, w->h)) { console_scroll_by(w->con, -e.wheel * 3); break; }
            }
        }
        bool down = (e.buttons & MOUSE_LEFT) && !(buttons & MOUSE_LEFT);
        bool up = !(e.buttons & MOUSE_LEFT) && (buttons & MOUSE_LEFT);
        buttons = e.buttons;
        if (down) press(mx, my);
        if (up) drag = -1;
    }
    uint8_t b;
    mouse_get(&mx, &my, &b);
    if (drag >= 0 && (b & MOUSE_LEFT)) move_window(drag, mx - drag_dx, my - drag_dy);
    if (menu_open) {                                         /* highlight the item under the pointer */
        int k = -1;
        if (inside(mx, my, menu_x, menu_y + 14, MENU_W, MENU_N * MENU_ITEM_H)) k = (my - menu_y - 14) / MENU_ITEM_H;
        if (k != menu_hover) { menu_hover = k; compose(menu_x, menu_y, MENU_W, menu_h); }
    }
}

/* ---------- Window contents ---------- */
static void update_window(int i) {
    struct window *w = &wins[i];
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
        if (thread_count_on_console(w->con) == 0) { remove_window(i); continue; }
        if (!w->closing || (int32_t)(now - w->close_at) < 0) continue;
        /* Still there after 2 seconds: if it's waiting for a key (say, the
           editor asking whether to save), that's an answer pending; leave
           it. Otherwise it's busy: stop it. */
        if (thread_alive(w->shell) && !thread_waiting_on(w->shell, console_key_queue(w->con))) {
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
    menu_h = 14 + MENU_N * MENU_ITEM_H + 6;
    menu_x = 8;
    menu_y = tb_y - 6 - menu_h;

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

void wm_run(void) {
    thread_set_console(NULL);
    thread_set_name("desktop");
    uint32_t last_clock = timer_ticks();
    for (;;) {
        uint64_t f = irq_save();
        if (!pending) thread_wait(&wake_obj, TIMER_HZ);     /* at least once a second, for the clock */
        pending = false;
        irq_restore(f);

        handle_mouse();
        check_closing();
        console_take_any_change();
        for (int k = 0; k < norder; k++) update_window(order[k]);
        for (int i = 0; i < MAX_WINDOWS; i++)                /* titles changed by programs */
            if (wins[i].used && wins[i].retitle) { wins[i].retitle = false; compose_window(i); compose_taskbar(); }
        if (timer_ticks() - last_clock >= TIMER_HZ) {
            last_clock = timer_ticks();
            struct rtc_time t;
            if (rtc_read(&t) && t.minute != last_minute) compose_taskbar();
        }
        present_all();
        if (mouse_present()) gfx_pointer(true, mx, my);
    }
}
