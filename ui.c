/* ui.c — the boot screen, the terminal window and the taskbar.

   Colours (from the Edition 6 design): black background, light gray text
   and borders, dark gray for quieter things, and red for what's active. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "ui.h"
#include "gfx.h"
#include "console.h"
#include "timer.h"
#include "rtc.h"
#include "mouse.h"

#define C_BG    0x000000
#define C_FG    0xC2C3C7
#define C_DIM   0x5F5E5A
#define C_RED   0xFF004D
#define C_WHITE 0xFFFFFF

static bool on = false;          /* graphics mode */
static bool desktop = false;     /* the desktop is showing (boot screen done) */
static int  sw, sh;              /* screen size */
static int  win_x, win_y, win_w, win_h;
static int  tb_y, tb_h;          /* the taskbar */
static char title[48] = "TERMINAL";
static char task[24]  = "Terminal";
static int  last_minute = -1;

/* ---------- The logo ----------
   "MyOS" in big square pixels, 23 x 9 of them ('y' hangs below the line). */
#define LOGO_W 23
#define LOGO_H 9
static const char *const logo[LOGO_H] = {
    "#...#........###...####",
    "##.##.......#...#.#....",
    "#.#.#.#...#.#...#.#....",
    "#...#.#...#.#...#..###.",
    "#...#.#...#.#...#.....#",
    "#...#.#...#.#...#.....#",
    "#...#..####..###..####.",
    "..........#............",
    "......####.............",
};
static int block, logo_x, logo_top, tagline_y;
static uint32_t boot_start;

/* The colour `rgb` at brightness k out of 256 (for fading in and out). */
static uint32_t dim(uint32_t rgb, int k) {
    if (k >= 256) return rgb;
    if (k <= 0) return 0;
    uint32_t r = ((rgb >> 16) & 0xFF) * (uint32_t)k / 256;
    uint32_t g = ((rgb >> 8) & 0xFF) * (uint32_t)k / 256;
    uint32_t b = (rgb & 0xFF) * (uint32_t)k / 256;
    return r << 16 | g << 8 | b;
}

/* Draws the logo with its top at `top`, also blanking what's left of it at
   `prev_top`. Each screen row is written once, in its final colours, so
   the moving logo never flickers. */
static void draw_logo(int top, int prev_top, uint32_t rgb) {
    int h = LOGO_H * block;
    int y0 = top < prev_top ? top : prev_top;
    int y1 = (top > prev_top ? top : prev_top) + h;
    for (int y = y0; y < y1; y++) {
        int r = y - top;
        int row = (r >= 0 && r < h) ? r / block : -1;
        int x = 0;
        while (x < LOGO_W) {
            bool lit = row >= 0 && logo[row][x] == '#';
            int start = x;
            while (x < LOGO_W && ((row >= 0 && logo[row][x] == '#') == lit)) x++;
            gfx_fill(logo_x + start * block, y, (x - start) * block, 1, lit ? rgb : C_BG);
        }
    }
}

static const char *const tagline = "EDITION 6";
#define TAG_SPACING 4

static int tagline_x(void) {
    int n = 0;
    while (tagline[n]) n++;
    return (sw - (n * FONT_W + (n - 1) * TAG_SPACING)) / 2;
}

/* ---------- The desktop ---------- */
static int text_len(const char *s) { int n = 0; while (s[n]) n++; return n; }

/* The window's top edge: the border line with the title set into it. */
static void draw_title(void) {
    gfx_fill(win_x + 4, win_y - 7, win_w - 8, 16, C_BG);
    gfx_fill(win_x + 4, win_y, win_w - 8, 2, C_FG);
    int tx = win_x + 12;
    gfx_fill(tx, win_y - 7, text_len(title) * FONT_W + 16, 16, C_RED);
    gfx_text(tx + 8, win_y - 7, title, C_BG, C_RED, 0);
}

static void draw_clock(bool force) {
    struct rtc_time t;
    if (!rtc_read(&t)) return;
    if (!force && t.minute == last_minute) return;
    last_minute = t.minute;
    char s[6] = { (char)('0' + t.hour / 10), (char)('0' + t.hour % 10), ':',
                  (char)('0' + t.minute / 10), (char)('0' + t.minute % 10), 0 };
    gfx_text(sw - 16 - 5 * FONT_W, tb_y + (tb_h - FONT_H) / 2, s, C_FG, C_BG, 0);
}

static void draw_taskbar(void) {
    gfx_fill(0, tb_y, sw, tb_h, C_BG);
    gfx_fill(0, tb_y, sw, 1, C_DIM);
    int ty = tb_y + (tb_h - FONT_H) / 2;
    int x = 12;
    gfx_fill(x, ty - 1, 4 * FONT_W + 12, FONT_H + 2, C_RED);       /* the MyOS button */
    gfx_text(x + 6, ty, "MyOS", C_BG, C_RED, 0);
    x += 4 * FONT_W + 12 + 16;
    gfx_fill(x, ty, 24 * FONT_W, FONT_H, C_BG);
    gfx_text(x, ty, task, C_WHITE, C_BG, 0);                         /* the open window */
    draw_clock(true);
}

static void draw_desktop(void) {
    gfx_fill(0, 0, sw, sh, C_BG);
    gfx_frame(win_x, win_y, win_w, win_h, 2, C_FG);
    draw_title();
    draw_taskbar();
}

/* From the timer: keeps the clock right. Skipped while something else is
   drawing; it tries again on the next tick. */
static void ui_tick(void) {
    static uint32_t n = 0, seen = 0;
    if (!desktop || console_busy()) return;
    if (mouse_present() && mouse_changes() != seen) {      /* the pointer follows the mouse */
        seen = mouse_changes();
        int x, y; uint8_t b;
        mouse_get(&x, &y, &b);
        gfx_pointer(true, x, y);
    }
    if (++n < 100) return;
    n = 0;
    draw_clock(false);
}

/* ---------- Public ---------- */
void ui_init(void) {
    if (!gfx_active()) return;
    on = true;
    sw = (int)gfx_width();
    sh = (int)gfx_height();

    /* The terminal window fills the screen above the taskbar, with a margin. */
    tb_h = 32;
    tb_y = sh - tb_h;
    win_x = 16; win_y = 16;
    win_w = sw - 32;
    win_h = tb_y - 12 - win_y;
    int cols = (win_w - 20) / FONT_W, rows = (win_h - 26) / FONT_H;
    if (cols > CONSOLE_MAX_COLS) cols = CONSOLE_MAX_COLS;
    if (rows > CONSOLE_MAX_ROWS) rows = CONSOLE_MAX_ROWS;
    int ax = win_x + (win_w - cols * FONT_W) / 2;
    int ay = win_y + 16 + ((win_h - 26) - rows * FONT_H) / 2;
    console_set_area(ax, ay, (size_t)cols, (size_t)rows);

    /* The boot screen's layout: logo and tagline in the middle, boot
       messages at the bottom left (shown from the very first one). */
    block = sw / 56;
    logo_x = (sw - LOGO_W * block) / 2;
    int group = LOGO_H * block + sh / 25 + FONT_H;
    logo_top = sh * 45 / 100 - group / 2;
    tagline_y = logo_top + LOGO_H * block + sh / 25;
    console_boot_log(sw * 4 / 100, sh - sh * 6 / 100 - 5 * FONT_H, 5);
    timer_on_tick(ui_tick);
}

void ui_boot_start(void) {
    if (!on) return;
    boot_start = timer_ticks();

    /* The logo rises from a little below and slows to a stop ("ease out"),
       fading in on the way. */
    const uint32_t D = 90;                       /* 0.9 s */
    int rise = sh / 10;
    int prev = logo_top + rise;
    for (;;) {
        uint32_t t = timer_ticks() - boot_start;
        if (t > D) t = D;
        uint32_t u = D - t;
        int top = logo_top + (int)((uint64_t)rise * u * u * u / ((uint64_t)D * D * D));
        int k = (int)(t * 256 / (D * 6 / 10));
        draw_logo(top, prev, dim(C_FG, k));
        prev = top;
        if (t == D) break;
        __asm__ volatile ("hlt");                /* until the next tick */
    }

    /* Then the tagline, one letter at a time. */
    int x = tagline_x();
    for (const char *p = tagline; *p; p++) {
        timer_sleep_ms(45);
        gfx_char(x, tagline_y, (uint8_t)*p, C_FG, C_BG);
        x += FONT_W + TAG_SPACING;
    }
}

void ui_boot_finish(void) {
    if (!on) return;
    /* Keep the boot screen up for at least 7.2 seconds in all, so it can be enjoyed. */
    uint32_t shown = timer_ticks() - boot_start;
    if (shown < 720) timer_sleep_ms((720 - shown) * 10);   /* sleeps: the CPU rests */

    /* Fade the logo and tagline out. */
    for (int k = 240; k >= 0; k -= 24) {
        draw_logo(logo_top, logo_top, dim(C_FG, k));
        gfx_text(tagline_x(), tagline_y, tagline, dim(C_FG, k), C_BG, TAG_SPACING);
        timer_sleep_ms(20);
    }

    console_lock();                  /* no boot messages drawn over the desktop */
    draw_desktop();
    if (mouse_present()) {
        int x, y; uint8_t b;
        mouse_get(&x, &y, &b);
        gfx_pointer(true, x, y);
    }
    desktop = true;
    console_boot_log_off();
    console_unlock();
    console_flush();
}

void ui_set_window(const char *new_title, const char *new_task) {
    if (!new_title) new_title = "TERMINAL";
    if (!new_task) new_task = "Terminal";
    /* Titles are shown in capitals, and cut short if they're long. */
    size_t max = sizeof title - 1;
    if (on && (size_t)((win_w - 48) / FONT_W) < max) max = (size_t)((win_w - 48) / FONT_W);
    size_t i = 0;
    for (; new_title[i] && i < max; i++) {
        char c = new_title[i];
        title[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
    }
    title[i] = '\0';
    for (i = 0; new_task[i] && i < sizeof task - 1; i++) task[i] = new_task[i];
    task[i] = '\0';
    if (!on || !desktop) return;
    console_lock();
    draw_title();
    draw_taskbar();
    console_unlock();
}
