/* ui.c — the boot screen: the logo, the tagline and the boot messages.

   The desktop itself (windows, taskbar, menu) is in wm.c. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "ui.h"
#include "gfx.h"
#include "console.h"
#include "timer.h"
#include "wm.h"
#include "version.h"

#define C_BG    0x000000
#define C_FG    0xC2C3C7

static bool on = false;          /* graphics mode */
static int  sw, sh;              /* screen size */

/* ---------- The logo ----------
   "CRIMSON OS" in big square pixels, 54 x 7 of them, in crimson (the
   desktop's red). Until Edition 7 V7 it said "MyOS". */
#define LOGO_W 54
#define LOGO_H 7
#define C_LOGO 0xFF004D
static const char *const logo[LOGO_H] = {
    ".###..####..###.#...#..####..###..#...#.....###...####",
    "#...#.#...#..#..##.##.#.....#...#.##..#....#...#.#....",
    "#.....#...#..#..#.#.#.#.....#...#.#.#.#....#...#.#....",
    "#.....####...#..#.#.#..###..#...#.#..##....#...#..###.",
    "#.....#.#....#..#...#.....#.#...#.#...#....#...#.....#",
    "#...#.#..#...#..#...#.....#.#...#.#...#....#...#.....#",
    ".###..#...#.###.#...#.####...###..#...#.....###..####.",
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

static const char *const tagline = "EDITION " OS_EDITION;
#define TAG_SPACING 4

static int tagline_x(void) {
    int n = 0;
    while (tagline[n]) n++;
    return (sw - (n * FONT_W + (n - 1) * TAG_SPACING)) / 2;
}

/* ---------- Public ---------- */
void ui_init(void) {
    if (!gfx_active()) return;
    on = true;
    sw = (int)gfx_width();
    sh = (int)gfx_height();

    /* The main console is the desktop's first terminal window: same size,
       and (before the desktop starts) drawn where that window's text goes. */
    size_t cols, rows;
    wm_first_window_size(&cols, &rows);
    console_set_area(32 + 10, 32 + 16, cols, rows);

    /* The boot screen's layout: logo and tagline in the middle, boot
       messages at the bottom left (shown from the very first one). */
    block = sw / (LOGO_W + 16);   /* the logo fills most of the width */
    logo_x = (sw - LOGO_W * block) / 2;
    int group = LOGO_H * block + sh / 25 + FONT_H;
    logo_top = sh * 45 / 100 - group / 2;
    tagline_y = logo_top + LOGO_H * block + sh / 25;
    console_boot_log(sw * 4 / 100, sh - sh * 6 / 100 - 5 * FONT_H, 5);
}

void ui_boot_start(void) {
    if (!on) return;
    boot_start = timer_ticks();

    /* The logo rises from the bottom edge of the screen and slows to a
       stop ("ease out"), fading in on the way. */
    const uint32_t D = 160;                      /* 1.6 s */
    int rise = sh - logo_top;                    /* starts just below the screen */
    int prev = logo_top + rise;
    for (;;) {
        uint32_t t = timer_ticks() - boot_start;
        if (t > D) t = D;
        uint32_t u = D - t;
        int top = logo_top + (int)((uint64_t)rise * u * u * u / ((uint64_t)D * D * D));
        int k = (int)(t * 256 / (D * 6 / 10));
        draw_logo(top, prev, dim(C_LOGO, k));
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
    /* (Ed7 V10) How to get safe mode, small and dim at the bottom. */
    static const char hint[] = "Hold S for safe mode";
    gfx_text((sw - (int)(sizeof hint - 1) * FONT_W) / 2, sh - 2 * FONT_H, hint, 0x5F5E5A, C_BG, 0);
}

static const char *volatile step = "";
static volatile uint32_t step_since;
static void draw_step(const char *what, uint32_t seconds) {
    char line[48];
    int n = 0, y = tagline_y + 3 * FONT_H;
    while (what[n] && n < 32) { line[n] = what[n]; n++; }
    if (seconds) {
        line[n++] = ' ';
        if (seconds >= 100) line[n++] = (char)('0' + seconds / 100 % 10);
        if (seconds >= 10) line[n++] = (char)('0' + seconds / 10 % 10);
        line[n++] = (char)('0' + seconds % 10);
        line[n++] = ' '; line[n++] = 's';
    }
    line[n] = '\0';
    gfx_fill(0, y, sw, FONT_H, C_BG);
    gfx_text((sw - n * FONT_W) / 2, y, line, 0x5F5E5A, C_BG, 0);
}
/* From the timer: a step that takes long counts its seconds. If they stop too, it's not
   just the step but the whole PC that hangs. */
static void step_tick(void) {
    uint32_t t = timer_ticks() - step_since;
    if (step[0] && t >= 4 * TIMER_HZ && t % TIMER_HZ == 0) draw_step(step, t / TIMER_HZ);
}
void ui_boot_step(const char *what) {
    static bool ticking;
    if (!on) return;
    step = "";
    draw_step(what, 0);
    step_since = timer_ticks();
    step = what;
    if (!ticking) ticking = timer_on_tick(step_tick);
}

/* Keep the boot screen up for at least 7.2 seconds in all, so it can be
   enjoyed (and S held for safe mode). */
void ui_boot_wait(void) {
    if (!on) return;
    uint32_t shown = timer_ticks() - boot_start;
    if (shown < 720) timer_sleep_ms((720 - shown) * 10);   /* sleeps: the CPU rests */
}

void ui_boot_finish(void) {
    if (!on) return;
    ui_boot_wait();

    gfx_fill(0, sh - 2 * FONT_H, sw, FONT_H, C_BG);    /* (the safe-mode hint) */
    /* Fade the logo and tagline out. */
    for (int k = 240; k >= 0; k -= 24) {
        draw_logo(logo_top, logo_top, dim(C_LOGO, k));
        gfx_text(tagline_x(), tagline_y, tagline, dim(C_FG, k), C_BG, TAG_SPACING);
        timer_sleep_ms(20);
    }

    console_lock();                  /* no boot messages drawn over the desktop */
    gfx_fill(0, 0, sw, sh, C_BG);
    console_boot_log_off();
    if (!wm_start()) {
        /* No memory for the desktop: just the text, as in Edition 5. */
        console_set_color(0x0E);
        kprint("Couldn't start the desktop (not enough memory); using a plain screen.\n");
        console_set_color(0x0F);
    }
    console_unlock();
    console_flush();
}

void ui_set_window(const char *new_title, const char *new_task) {
    wm_set_title(new_title, new_task);
}
