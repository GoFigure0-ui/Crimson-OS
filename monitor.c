/* monitor.c — the Monitor (Edition 7 V9).

   A window built into Crimson OS, drawn by the kernel itself:
     PROGRAMS  every running program as a tree (who started whom), with
               its memory, CPU, files opened and written, and whether it's
               sandboxed or trusted. Click one to see what it's done
               lately; Quit, Sandbox (or let it out) and Trust act on it.
     ACTIVITY  the security log, newest first: programs starting, what
               they were allowed or refused, and the watchdog's alerts.
   Its thread is protected (thread_protect): `stop` and `kill` can't end
   it. Closing the window only hides it; the watchdog (process.c) keeps
   watching either way. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "monitor.h"
#include "wm.h"
#include "process.h"
#include "security.h"
#include "thread.h"
#include "console.h"
#include "keyboard.h"
#include "timer.h"
#include "pmm.h"
#include "gfx.h"
#include "string.h"

#define C_BG    0x000000
#define C_FG    0xC2C3C7
#define C_DIM   0x5F5E5A
#define C_RED   0xFF004D
#define C_WHITE 0xFFFFFF
#define C_ROW   0x141414

#define MAXP 16

static volatile int mon_tid = -1;
static int  win = -1;
static uint32_t *px;
static uint32_t px_mem, px_pages;
static int  W, H;
static int  tab;                     /* 0 programs, 1 activity */
static int  sel_id = -1;             /* the chosen program's id */
static int  scroll;                  /* activity: entries scrolled past */

/* ---------- Drawing into our picture ---------- */
static void fill(int x, int y, int w, int h, uint32_t c) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    for (int r = 0; r < h; r++) {
        uint32_t *p = px + (size_t)(y + r) * W + x;
        for (int i = 0; i < w; i++) p[i] = c;
    }
}
static void frame(int x, int y, int w, int h, uint32_t c) {
    fill(x, y, w, 1, c); fill(x, y + h - 1, w, 1, c); fill(x, y, 1, h, c); fill(x + w - 1, y, 1, h, c);
}
/* Text, cut off at `max` characters (0: no limit). Returns its width. */
static int text(int x, int y, const char *s, uint32_t fg, uint32_t bg, int max) {
    int x0 = x;
    for (int k = 0; s[k] && (!max || k < max); k++, x += 8) {
        if (x + 8 > W || y + 16 > H || x < 0 || y < 0) continue;
        const uint8_t *g = font8x16 + (uint8_t)s[k] * 16;
        for (int r = 0; r < 16; r++) {
            uint32_t *p = px + (size_t)(y + r) * W + x;
            for (int i = 0; i < 8; i++) p[i] = (g[r] & (0x80 >> i)) ? fg : bg;
        }
    }
    return x - x0;
}
static void button(int x, int y, int w, const char *label, bool on) {
    fill(x, y, w, 24, on ? C_RED : C_BG);
    if (!on) frame(x, y, w, 24, C_FG);
    text(x + (w - (int)strlen(label) * 8) / 2, y + 4, label, on ? C_BG : C_FG, on ? C_RED : C_BG, 0);
}
static bool in(int px_, int py, int x, int y, int w, int h) { return px_ >= x && py >= y && px_ < x + w && py < y + h; }

static char *put(char *o, const char *s) { while (*s) *o++ = *s++; *o = '\0'; return o; }
static char *num(char *o, uint64_t v) {
    char t[24]; int k = 0;
    do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) *o++ = t[--k];
    *o = '\0';
    return o;
}

/* ---------- The picture's memory ---------- */
static bool make_picture(int w, int h) {
    uint32_t pages = (uint32_t)(((size_t)w * h * 4 + PAGE_SIZE - 1) / PAGE_SIZE);
    uint32_t mem = pmm_alloc_pages(pages);
    if (!mem) return false;
    if (px_mem) pmm_free_pages(px_mem, px_pages);
    px_mem = mem; px_pages = pages;
    px = (uint32_t *)(uintptr_t)mem;
    W = w; H = h;
    return true;
}

/* ---------- What's running ---------- */
static struct process_info progs[MAXP];
static int nprogs;
static int order[MAXP], depth[MAXP], norder;
static struct { int id; uint32_t ticks, at; int pct; } cpu[MAXP];

static int find(int id) { for (int i = 0; i < nprogs; i++) if (progs[i].id == id) return i; return -1; }

static void add_tree(int i, int d) {             /* i, then the programs it started */
    if (norder == MAXP) return;
    order[norder] = i; depth[norder++] = d;
    for (int k = 0; k < nprogs; k++) if (progs[k].parent == progs[i].id && k != i) add_tree(k, d + 1);
}

static void refresh(void) {
    nprogs = (int)process_snapshot(progs, MAXP);
    norder = 0;
    for (int i = 0; i < nprogs; i++) if (progs[i].parent < 0 || find(progs[i].parent) < 0) add_tree(i, 0);
    uint32_t now = timer_ticks();
    for (int i = 0; i < nprogs; i++) {           /* CPU: share of the time since we last looked */
        int slot = -1;
        for (int k = 0; k < MAXP; k++) if (cpu[k].id == progs[i].id) slot = k;
        if (slot < 0) {
            for (int k = 0; k < MAXP; k++) if (cpu[k].id <= 0 || find(cpu[k].id) < 0) { slot = k; break; }
            if (slot < 0) continue;
            cpu[slot].id = progs[i].id; cpu[slot].ticks = progs[i].cpu_ticks; cpu[slot].at = now; cpu[slot].pct = 0;
            continue;
        }
        uint32_t dt = now - cpu[slot].at;
        if (dt >= TIMER_HZ) {
            cpu[slot].pct = (int)((progs[i].cpu_ticks - cpu[slot].ticks) * 100 / dt);
            if (cpu[slot].pct > 100) cpu[slot].pct = 100;
            cpu[slot].ticks = progs[i].cpu_ticks; cpu[slot].at = now;
        }
    }
    if (sel_id >= 0 && find(sel_id) < 0) sel_id = -1;
}
static int cpu_of(int id) { for (int k = 0; k < MAXP; k++) if (cpu[k].id == id) return cpu[k].pct; return 0; }

/* ---------- Drawing it all ---------- */
#define ROW 20
#define LIST_Y 66
static int detail_y(void) { return H - 104; }

static void draw_top(void) {
    fill(0, 0, W, 40, C_BG);
    button(10, 8, 100, "Programs", tab == 0);
    button(118, 8, 100, "Activity", tab == 1);
    char t[120], *o = num(t, (uint64_t)nprogs);
    o = put(o, nprogs == 1 ? " program   memory " : " programs   memory ");
    uint32_t used = pmm_usable_pages() - pmm_free_page_count();
    o = num(o, (uint64_t)used * 4 / 1024); o = put(o, " of ");
    o = num(o, (uint64_t)pmm_usable_pages() * 4 / 1024); o = put(o, " MB   watchdog: on");
    int x = W - 10 - (int)strlen(t) * 8;
    if (x > 230) text(x, 12, t, C_DIM, C_BG, 0);
    fill(0, 39, W, 1, C_DIM);
}

static void draw_programs(void) {
    text(12, 44, "PROGRAM", C_DIM, C_BG, 0);
    text(W - 470, 44, "ID", C_DIM, C_BG, 0);
    text(W - 420, 44, "MEMORY", C_DIM, C_BG, 0);
    text(W - 330, 44, "CPU", C_DIM, C_BG, 0);
    text(W - 280, 44, "FILES", C_DIM, C_BG, 0);
    text(W - 205, 44, "NET", C_DIM, C_BG, 0);
    text(W - 160, 44, "STATUS", C_DIM, C_BG, 0);
    if (!norder) text(12, LIST_Y + 4, "No programs are running. (The desktop, terminals and the Monitor are part of Crimson OS.)", C_DIM, C_BG, (W - 24) / 8);
    for (int r = 0; r < norder; r++) {
        int y = LIST_Y + r * ROW;
        if (y + ROW > detail_y() - 8) break;
        struct process_info *q = &progs[order[r]];
        bool on = q->id == sel_id;
        uint32_t bg = on ? C_RED : (r % 2 ? C_ROW : C_BG), fg = on ? C_BG : C_FG, dim = on ? C_BG : C_DIM;
        fill(6, y, W - 12, ROW, bg);
        int x = 12 + depth[r] * 18;
        if (depth[r]) x += text(x - 14, y + 2, "\xC0", dim, bg, 0) - 8;      /* the line from its parent */
        text(x, y + 2, q->name, fg, bg, (W - 480 - x) / 8);
        char t[40], *o;
        num(t, (uint64_t)q->id); text(W - 470, y + 2, t, dim, bg, 0);
        o = num(t, q->memory_kb >= 10240 ? q->memory_kb / 1024 : q->memory_kb); put(o, q->memory_kb >= 10240 ? " MB" : " KB");
        text(W - 420, y + 2, t, fg, bg, 0);
        o = num(t, (uint64_t)cpu_of(q->id)); put(o, "%"); text(W - 330, y + 2, t, fg, bg, 0);
        o = num(t, q->opened); o = put(o, " / "); num(o, q->wrote); text(W - 280, y + 2, t, fg, bg, 0);
        num(t, (uint64_t)q->open_conns); text(W - 205, y + 2, q->open_conns ? t : "-", q->open_conns ? fg : dim, bg, 0);
        const char *st = q->sandboxed ? "sandboxed" : q->trusted ? "trusted" : q->refused ? "refused some" : "running";
        text(W - 160, y + 2, st, q->sandboxed || q->refused ? (on ? C_BG : C_RED) : fg, bg, 0);
    }
    /* The chosen one, in detail, with what can be done. */
    int y = detail_y();
    fill(0, y - 6, W, 1, C_DIM);
    int i = sel_id >= 0 ? find(sel_id) : -1;
    if (i < 0) { text(12, y + 4, "Click a program to see what it has been doing.", C_DIM, C_BG, 0); return; }
    struct process_info *q = &progs[i];
    char t[200], *o = put(t, q->name);
    o = put(o, "  (ID "); o = num(o, (uint64_t)q->id); o = put(o, "), started by ");
    int pi = q->parent >= 0 ? find(q->parent) : -1;
    o = put(o, pi >= 0 ? progs[pi].name : q->parent >= 0 ? "a program that has ended" : "you");
    if (q->windows) o = put(o, ". A Windows program");                   /* (Ed9 V3) */
    if (q->level) o = put(o, q->level == 3 ? ", installed in the strict sandbox" : q->level == 2 ? ", installed with the internet only"
                                                                                 : ", installed in the mild sandbox");
    text(12, y, t, C_WHITE, C_BG, (W - 24) / 8);
    o = put(t, "Opened "); o = num(o, q->opened); o = put(o, " files, wrote "); o = num(o, q->wrote);
    o = put(o, ", looked in "); o = num(o, q->listed); o = put(o, " folders, started "); o = num(o, q->launched);
    o = put(o, " programs, refused "); o = num(o, q->refused); put(o, " times.");
    text(12, y + 20, t, C_FG, C_BG, (W - 24) / 8);
    o = put(t, "Internet: "); o = num(o, q->conns); o = put(o, q->conns == 1 ? " connection made, " : " connections made, ");
    o = num(o, (uint64_t)q->open_conns); o = put(o, " open now ("); o = num(o, q->net_in / 1024); o = put(o, " KB in, ");
    o = num(o, q->net_out / 1024); o = put(o, " KB out).   Last: "); put(o, q->last[0] ? q->last : "(nothing yet)");
    text(12, y + 40, t, C_DIM, C_BG, (W - 24) / 8);
    button(12, y + 66, 80, "Quit", false);
    button(100, y + 66, 170, q->sandboxed ? "Let out of sandbox" : "Sandbox", false);
    button(278, y + 66, 80, "Trust", q->trusted);
    text(372, y + 70, q->trusted ? "Trusted: the watchdog leaves it alone." : "Sandbox: only its own folder. Trust: no watchdog.", C_DIM, C_BG, (W - 384) / 8);
}

static void draw_activity(void) {
    int rows = (H - LIST_Y - 10) / 18;
    text(12, 44, "TIME", C_DIM, C_BG, 0);
    text(70, 44, "WHAT HAPPENED (newest first; refusals, alerts and your decisions are saved in /system/security.log)", C_DIM, C_BG, (W - 82) / 8);
    struct security_entry e;
    int shown = 0;
    for (int k = scroll; shown < rows && security_entry(k, &e); k++, shown++) {
        int y = LIST_Y + shown * 18;
        bool alert = e.kind == LOG_ALERT;
        uint32_t bg = alert ? C_RED : C_BG;
        if (alert) fill(6, y - 1, W - 12, 18, C_RED);
        char t[16], *o;
        uint32_t s = e.tick / TIMER_HZ;
        o = num(t, s / 60); *o++ = ':'; if (s % 60 < 10) *o++ = '0'; num(o, s % 60);
        text(12, y, t, alert ? C_BG : C_DIM, bg, 0);
        const char *mark = alert ? "ALERT" : e.kind == LOG_REFUSED ? "REFUSED" : "ok";
        text(70, y, mark, alert ? C_BG : e.kind == LOG_REFUSED ? C_RED : C_DIM, bg, 0);
        int x = 140;
        x += text(x, y, e.name, alert ? C_BG : C_WHITE, bg, 0);
        x += text(x, y, ": ", alert ? C_BG : C_FG, bg, 0);
        text(x, y, e.what, alert ? C_BG : C_FG, bg, (W - x - 8) / 8);
    }
    if (!shown) text(12, LIST_Y, "Nothing has happened yet.", C_DIM, C_BG, 0);
}

static void draw(void) {
    fill(0, 0, W, H, C_BG);
    draw_top();
    if (tab == 0) draw_programs(); else draw_activity();
    wm_window_put(win, px, W, H, 0, 0, 0, 0);
}

/* ---------- Clicks and keys ---------- */
static void click(int x, int y) {
    if (in(x, y, 10, 8, 100, 24)) { tab = 0; return; }
    if (in(x, y, 118, 8, 100, 24)) { tab = 1; scroll = 0; return; }
    if (tab != 0) return;
    if (y >= LIST_Y && y < detail_y() - 8) {
        int r = (y - LIST_Y) / ROW;
        sel_id = r < norder ? progs[order[r]].id : -1;
        return;
    }
    int i = sel_id >= 0 ? find(sel_id) : -1;
    if (i < 0) return;
    int by = detail_y() + 66;
    if (in(x, y, 12, by, 80, 24)) process_action(sel_id, PA_QUIT);
    else if (in(x, y, 100, by, 170, 24)) process_action(sel_id, progs[i].sandboxed ? PA_UNSANDBOX : PA_SANDBOX);
    else if (in(x, y, 278, by, 80, 24)) process_action(sel_id, PA_TRUST);
}

static void key(char k) {
    if (k == '\t') { tab = !tab; scroll = 0; return; }
    if (tab == 1) {
        if (k == KEY_DOWN) scroll++;
        if (k == KEY_UP && scroll > 0) scroll--;
        if (k == KEY_PAGE_DOWN) scroll += 10;
        if (k == KEY_PAGE_UP) scroll = scroll > 10 ? scroll - 10 : 0;
        return;
    }
    int r = -1;
    for (int k2 = 0; k2 < norder; k2++) if (progs[order[k2]].id == sel_id) r = k2;
    if (k == KEY_DOWN && r + 1 < norder) sel_id = progs[order[r + 1]].id;
    if (k == KEY_UP && r > 0) sel_id = progs[order[r - 1]].id;
}

/* ---------- Its thread ---------- */
static void monitor_thread(void *arg) {
    (void)arg;
    thread_protect();
    thread_set_name("monitor");
    thread_set_cwd(0);
    win = wm_open_window(860, 500, "Monitor", true);
    int w = 0, h = 0;
    if (win < 0 || !wm_window_pixels(win, &w, &h) || !make_picture(w, h)) {
        if (px_mem) { pmm_free_pages(px_mem, px_pages); px_mem = 0; }
        mon_tid = -1;
        thread_exit();
    }
    uint32_t last_draw = 0, last_log = (uint32_t)-1;
    bool dirty = true;
    for (;;) {
        struct wm_event e;
        while (wm_take_event(win, &e)) {
            if (e.type == WM_EV_RESIZE && make_picture(e.x, e.y)) dirty = true;
            if (e.type == WM_EV_DOWN) { click(e.x, e.y); dirty = true; }
            if (e.type == WM_EV_WHEEL && tab == 1) { scroll += e.value * 3; if (scroll < 0) scroll = 0; dirty = true; }
        }
        char k;
        while ((k = console_take_key(console_current()))) {
            if (k == KEY_CLOSE) {                     /* closing only hides it */
                wm_close_seen(win);
                pmm_free_pages(px_mem, px_pages);
                px_mem = 0;
                mon_tid = -1;
                win = -1;
                thread_exit();
            }
            key(k);
            dirty = true;
        }
        uint32_t now = timer_ticks();
        if (security_log_count() != last_log) { last_log = security_log_count(); dirty = true; }
        if (dirty || now - last_draw >= TIMER_HZ) {
            refresh();
            draw();
            last_draw = now;
            dirty = false;
        }
        thread_sleep_ticks(3);
    }
}

void monitor_open(void) {
    uint64_t f = irq_save();
    int t = mon_tid;
    bool running = t > 0 && thread_alive(t);
    if (!running) mon_tid = 0;                         /* (starting) */
    irq_restore(f);
    if (running) { if (win >= 0) wm_raise(win); return; }
    if (t == 0) return;                                /* someone else is starting it */
    int id = thread_create("monitor", monitor_thread, NULL);
    mon_tid = id > 0 ? id : -1;
}

void cmd_monitor(const char *args) {
    (void)args;
    if (!wm_running()) { kprint("The Monitor needs the desktop. ('programs' and 'security' show the same in text.)\n"); return; }
    monitor_open();
}
