/* console.c — the text console: VGA text mode (80x25 at 0xB8000), or text
   drawn on the graphics screen, plus serial output on COM1, with a
   scrollback history.

   Every line of text is stored in `history`, a ring of CONSOLE_HISTORY lines.
   Lines are numbered from 0 since the last clear; line L lives in slot
   L % CONSOLE_HISTORY, so the oldest lines get overwritten as new ones arrive.
   The screen normally shows the newest H lines. Scrolling back just redraws
   the screen from older lines in the history. */

#include <stddef.h>
#include <stdbool.h>
#include "console.h"
#include "io.h"
#include "gfx.h"
#include "timer.h"
#include "thread.h"

/* ---------- Serial ---------- */
#define COM1 0x3F8

static bool serial_ok = false;

/* Sets up COM1 and checks it's really there: in "loopback" mode the chip
   hands back whatever we send it. Without a port, reads return 0xFF. */
static void serial_init(void) {
    outb(COM1 + 1, 0x00);  /* disable serial interrupts */
    outb(COM1 + 3, 0x80);  /* enable divisor latch */
    outb(COM1 + 0, 0x03);  /* divisor 3 -> 38400 baud */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);  /* 8 bits, no parity, 1 stop bit */
    outb(COM1 + 2, 0xC7);  /* enable FIFO */
    outb(COM1 + 4, 0x1E);  /* loopback mode, for the test */
    outb(COM1 + 0, 0xAE);  /* send a test byte... */
    serial_ok = (inb(COM1 + 0) == 0xAE);  /* ...and see if it comes back */
    outb(COM1 + 4, 0x0B);  /* normal mode: RTS/DSR set, OUT2 (lets it raise IRQ 4) */
}
static void serial_putc(char c) {
    if (!serial_ok) return;
    /* Wait for room to send, but give up rather than hang if the port stops. */
    for (uint32_t i = 0; i < 100000 && (inb(COM1 + 5) & 0x20) == 0; i++) { }
    outb(COM1, (uint8_t)c);
}

bool console_serial_present(void) { return serial_ok; }

bool serial_has_char(void) { return serial_ok && (inb(COM1 + 5) & 0x01); }
char serial_read_char(void) { return (char)inb(COM1); }

void serial_enable_rx_irq(void) {
    if (serial_ok) outb(COM1 + 1, 0x01);  /* interrupt when a byte arrives */
}

/* ---------- Screen and history state ----------
   In text mode the screen is 80x25 character cells at 0xB8000, which the
   video card turns into a picture itself. In graphics mode MyOS draws the
   letters: `scr` is then a grid in memory with the same layout, and
   render() draws the cells that changed into the console's area of the
   screen (where the terminal window is). Rendering happens at most ~33
   times a second from the timer, or straight away while waiting for a
   key, so printing lots of text doesn't redraw the screen for each line. */
static size_t W = 80, H = 25;
static uint16_t *scr = (uint16_t *)0xB8000;
static uint16_t history[CONSOLE_HISTORY][CONSOLE_MAX_COLS];

static uint32_t cur = 0;          /* line number the cursor is on */
static uint32_t top = 0;          /* line number shown on screen row 0 (when not scrolled) */
static size_t   col = 0;
static uint32_t view_offset = 0;  /* how many lines the view is scrolled back */
static uint8_t  color = 0x0F;

/* Graphics mode only */
static bool     graphics = false;
static uint16_t grid[CONSOLE_MAX_ROWS * CONSOLE_MAX_COLS];
static uint32_t drawn[CONSOLE_MAX_ROWS * CONSOLE_MAX_COLS];  /* what's on screen; bit 16 = cursor */
static int      area_x, area_y;       /* top-left pixel of the text */
static size_t   cursor_pos;           /* cell index; W*H or more = hidden */
static bool     blink_on = true;
static volatile int  busy = 0;        /* >0 while the grid is being changed */
static volatile bool changed = false; /* something may need drawing */
static uint32_t tick_count = 0, last_render = 0;
static bool     fullscreen = false;   /* a program (the editor) owns the screen */
static bool     boot_log = false;     /* show only the last lines, small and dim */
static int      log_x, log_y;
static size_t   log_lines;

/* Colours for the 16 text attributes. The standard VGA ones, except light
   and dark gray, which match the Edition 6 desktop. */
static const uint32_t palette[16] = {
    0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xC2C3C7,
    0x5F5E5A, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF,
};

/* Changing the grid: the timer mustn't draw it half-changed, and with
   threads, two of them mustn't change it at the same moment. Interrupts
   stay off for the (short) change, so nothing can switch threads midway. */
#define BEGIN() uint64_t irq_flags_ = irq_save(); busy++
#define END()   do { changed = true; busy--; irq_restore(irq_flags_); } while (0)

static uint16_t cell(char c, uint8_t attr) { return (uint16_t)(uint8_t)c | (uint16_t)attr << 8; }
static uint16_t *hline(uint32_t line) { return history[line % CONSOLE_HISTORY]; }

static uint32_t oldest_line(void) {
    return cur >= CONSOLE_HISTORY ? cur - (CONSOLE_HISTORY - 1) : 0;
}

static void vga_enable_cursor(void) {
    outb(0x3D4, 0x0A); outb(0x3D5, (inb(0x3D5) & 0xC0) | 14);
    outb(0x3D4, 0x0B); outb(0x3D5, (inb(0x3D5) & 0xE0) | 15);
}

static void set_cursor(size_t pos) {
    if (graphics) {
        if (pos != cursor_pos) blink_on = true;   /* stays visible while typing */
        cursor_pos = pos;
        return;
    }
    outb(0x3D4, 0x0F); outb(0x3D5, (uint8_t)(pos & 0xFF));
    outb(0x3D4, 0x0E); outb(0x3D5, (uint8_t)(pos >> 8));
}

/* Hidden (moved off-screen) while scrolled back, since it isn't where you'd type. */
static void update_cursor(void) {
    if (fullscreen) return;            /* the editor has its own cursor */
    set_cursor(view_offset ? W * H : (cur - top) * W + col);
}

/* ---------- Drawing the grid (graphics mode) ---------- */
static void draw_cell(size_t i, uint16_t v, bool with_cursor) {
    int x = area_x + (int)(i % W) * FONT_W, y = area_y + (int)(i / W) * FONT_H;
    uint32_t fg = palette[(v >> 8) & 0x0F], bg = palette[(v >> 12) & 0x0F];
    gfx_char(x, y, (uint8_t)v, fg, bg);
    if (with_cursor) gfx_fill(x, y + 14, FONT_W, 2, fg);   /* an underline, like text mode */
}

/* The boot screen's version: the last few lines, in dark gray, except
   warnings (yellow) and errors (red), which keep their colour. */
static void render_log(void) {
    uint32_t last = cur;
    bool empty = true;
    for (size_t x = 0; x < W; x++) if ((hline(cur)[x] & 0xFF) != ' ') { empty = false; break; }
    if (empty && cur > 0) last = cur - 1;
    int max_chars = ((int)gfx_width() - log_x) / FONT_W;
    for (size_t k = 0; k < log_lines; k++) {
        int64_t line = (int64_t)last - (int64_t)(log_lines - 1) + (int64_t)k;
        int y = log_y + (int)k * FONT_H;
        for (int x = 0; x < max_chars; x++) {
            uint16_t v = cell(' ', 0);
            if (line >= (int64_t)oldest_line() && line >= 0 && (size_t)x < W) v = hline((uint32_t)line)[x];
            uint8_t fg = (v >> 8) & 0x0F;
            uint32_t rgb = (fg == 0x0E || fg == 0x0C || fg == 0x04 || fg == 0x06) ? palette[fg] : 0x5F5E5A;
            gfx_char(log_x + x * FONT_W, y, (uint8_t)v, rgb, 0x000000);
        }
    }
}

static void render(void) {
    changed = false;
    last_render = tick_count;
    if (boot_log) { render_log(); return; }
    size_t n = W * H;
    for (size_t i = 0; i < n; i++) {
        bool c = (i == cursor_pos) && blink_on;
        uint32_t key = scr[i] | (c ? 0x10000u : 0);
        if (drawn[i] != key) { draw_cell(i, scr[i], c); drawn[i] = key; }
    }
}

/* From the timer, 100 times a second. */
static void console_tick(void) {
    tick_count++;
    if (!boot_log && tick_count % 50 == 0 && cursor_pos < W * H) {   /* blink once a second */
        blink_on = !blink_on;
        changed = true;
    }
    if (busy || !changed || tick_count - last_render < 3) return;
    render();
}

void console_flush(void) {
    if (!graphics) return;
    uint64_t flags;
    __asm__ volatile ("pushfq; pop %0; cli" : "=r"(flags) :: "memory");
    if (!busy && changed) render();
    __asm__ volatile ("push %0; popfq" :: "r"(flags) : "memory", "cc");
}

void console_panic_flush(void) {
    if (!graphics) return;
    busy = 0;
    changed = true;
    render();
}

void console_lock(void)   { uint64_t f = irq_save(); busy++; irq_restore(f); }
void console_unlock(void) { uint64_t f = irq_save(); busy--; irq_restore(f); }
bool console_busy(void)   { return busy != 0; }

void console_set_area(int x, int y, size_t cols, size_t rows) {
    if (cols > CONSOLE_MAX_COLS) cols = CONSOLE_MAX_COLS;
    if (rows > CONSOLE_MAX_ROWS) rows = CONSOLE_MAX_ROWS;
    area_x = x; area_y = y;
    W = cols; H = rows;
    scr = grid;
    graphics = true;
}

void console_boot_log(int x, int y, size_t lines) {
    BEGIN();
    log_x = x; log_y = y; log_lines = lines;
    boot_log = true;
    END();
}

void console_boot_log_off(void) {
    BEGIN();
    boot_log = false;
    for (size_t i = 0; i < W * H; i++) drawn[i] = 0xFFFFFFFF;   /* draw everything */
    END();
    console_flush();
}

size_t console_rows(void) { return H; }
size_t console_cols(void) { return W; }

static void draw_scroll_indicator(void) {
    /* e.g. " Scrolled back 24 lines (PgDn to return) " in the top-right corner */
    char text[64];
    size_t n = 0;
    const char *a = " Scrolled back ", *b = " lines (PgDn to return) ";
    for (const char *p = a; *p; p++) text[n++] = *p;
    char digits[11]; int d = 0; uint32_t v = view_offset;
    do { digits[d++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (d--) text[n++] = digits[d];
    for (const char *p = b; *p; p++) text[n++] = *p;
    for (size_t i = 0; i < n; i++)
        scr[W - n + i] = cell(text[i], 0x70);  /* black on light gray */
}

/* Redraws the whole screen from history, based on top and view_offset. */
static void redraw(void) {
    if (fullscreen) return;            /* comes back at console_fullscreen_end() */
    uint32_t first = top - view_offset;
    for (uint32_t r = 0; r < H; r++) {
        uint32_t line = first + r;
        for (size_t x = 0; x < W; x++)
            scr[r * W + x] = (line <= cur) ? hline(line)[x] : cell(' ', color);
    }
    if (view_offset) draw_scroll_indicator();
    update_cursor();
}

static void snap_to_bottom(void) {
    if (view_offset) { view_offset = 0; redraw(); }
}

static void new_line(void) {
    col = 0;
    cur++;
    uint16_t *l = hline(cur);
    for (size_t x = 0; x < W; x++) l[x] = cell(' ', color);

    if (cur - top >= H) {  /* past the bottom: shift the screen up one line */
        top++;
        if (!fullscreen) {
            for (size_t i = 0; i < W * (H - 1); i++) scr[i] = scr[i + W];
            for (size_t x = 0; x < W; x++) scr[(H - 1) * W + x] = cell(' ', color);
        }
    }
}

static void screen_putc(char c) {
    snap_to_bottom();
    if (c == '\n') {
        new_line();
    } else if (c == '\b') {
        if (col > 0) col--;
        else if (cur > top) { cur--; col = W - 1; }
        hline(cur)[col] = cell(' ', color);
        if (!fullscreen) scr[(cur - top) * W + col] = cell(' ', color);
    } else {
        uint16_t v = cell(c, color);
        hline(cur)[col] = v;
        if (!fullscreen) scr[(cur - top) * W + col] = v;
        if (++col == W) new_line();
    }
    update_cursor();
}

/* ---------- Public functions ---------- */
void console_init(void) {
    serial_init();
    if (graphics) {
        for (size_t i = 0; i < W * H; i++) drawn[i] = 0xFFFFFFFF;
        timer_on_tick(console_tick);
    } else {
        vga_enable_cursor();
    }
    console_clear();
}

void console_clear(void) {
    BEGIN();
    for (size_t l = 0; l < CONSOLE_HISTORY; l++)
        for (size_t x = 0; x < W; x++) history[l][x] = cell(' ', color);
    cur = top = 0;
    col = 0;
    view_offset = 0;
    redraw();
    END();
}

void console_set_color(uint8_t c) { color = c; }

void console_scroll(int lines) {
    int32_t max = (int32_t)(top - oldest_line());   /* can't go further back than this */
    int32_t target = (int32_t)view_offset + lines;
    if (target < 0) target = 0;
    if (target > max) target = max;
    if ((uint32_t)target != view_offset) {
        BEGIN();
        view_offset = (uint32_t)target;
        redraw();
        END();
    }
}

void kputc(char c) {
    BEGIN();
    screen_putc(c);
    END();
    if (c == '\n')      { serial_putc('\r'); serial_putc('\n'); }
    else if (c == '\b') { serial_putc('\b'); serial_putc(' '); serial_putc('\b'); }
    else                serial_putc(c);
}

/* Moves the cursor one place left without erasing anything, going up to the
   end of the line above if needed (for editing a line that has wrapped).
   On a serial terminal, a bare backspace does the same. */
void console_cursor_left(void) {
    BEGIN();
    snap_to_bottom();
    if (col > 0) col--;
    else if (cur > top) { cur--; col = W - 1; }
    update_cursor();
    END();
    serial_putc('\b');
}

void kprint(const char *s) {
    for (; *s; s++) kputc(*s);
}

void kprint_hex(uint32_t n) {
    const char *digits = "0123456789ABCDEF";
    kprint("0x");
    for (int shift = 28; shift >= 0; shift -= 4)
        kputc(digits[(n >> shift) & 0xF]);
}

void kprint_hex64(uint64_t n) {
    const char *digits = "0123456789ABCDEF";
    kprint("0x");
    for (int shift = 60; shift >= 0; shift -= 4)
        kputc(digits[(n >> shift) & 0xF]);
}

void kprint_dec(uint32_t n) {
    char buf[11];
    int i = 0;
    do { buf[i++] = (char)('0' + n % 10); n /= 10; } while (n);
    while (i--) kputc(buf[i]);
}

/* ---------- Full-screen mode ----------
   For programs like the editor that draw the whole screen themselves.
   They build each frame with console_cell() and show it with
   console_present(), which only touches the rows that changed: on the
   screen directly, and over serial as terminal escape codes (move to the
   row, print it), so a terminal shows the same picture.
   The scrollback history isn't touched, so leaving puts it all back. */
static uint16_t frame[CONSOLE_MAX_ROWS][CONSOLE_MAX_COLS];   /* what the program wants */
static uint16_t shown[CONSOLE_MAX_ROWS][CONSOLE_MAX_COLS];   /* what's on the screen now */

static void serial_puts(const char *s) { while (*s) serial_putc(*s++); }

static size_t put_number(char *out, size_t v) {
    char d[20]; size_t n = 0, k = 0;
    do { d[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) out[k++] = d[--n];
    return k;
}

static void serial_goto(size_t row, size_t column) {
    char seq[48];
    size_t n = 0;
    seq[n++] = 0x1B; seq[n++] = '[';
    n += put_number(seq + n, row + 1);
    seq[n++] = ';';
    n += put_number(seq + n, column + 1);
    seq[n++] = 'H';
    seq[n] = '\0';
    serial_puts(seq);
}

void console_fullscreen_begin(void) {
    fullscreen = true;
    for (size_t r = 0; r < H; r++)
        for (size_t x = 0; x < W; x++) { frame[r][x] = cell(' ', 0x07); shown[r][x] = 0; }  /* 0: redraw all */
    serial_puts("\x1b[2J");        /* clear the terminal */
}

void console_cell(size_t column, size_t row, char c, uint8_t attr) {
    if (column < W && row < H) frame[row][column] = cell(c, attr);
}

void console_present(size_t cursor_column, size_t cursor_row) {
    BEGIN();
    for (size_t r = 0; r < H; r++) {
        bool changed = false;
        for (size_t x = 0; x < W; x++) if (frame[r][x] != shown[r][x]) { changed = true; break; }
        if (!changed) continue;
        serial_goto(r, 0);
        uint8_t attr = 0;                   /* the terminal is in plain mode here */
        for (size_t x = 0; x < W; x++) {
            uint16_t v = frame[r][x];
            scr[r * W + x] = v;
            shown[r][x] = v;
            /* Light-on-dark text plainly; anything with a background colour
               (the bars) in reverse video. */
            uint8_t a = (v >> 12) ? 7 : 0;
            if (a != attr) { serial_puts(a ? "\x1b[7m" : "\x1b[0m"); attr = a; }
            if (r == H - 1 && x == W - 1) break;   /* the last cell would scroll some terminals */
            serial_putc((char)(v & 0xFF));
        }
        if (attr) serial_puts("\x1b[0m");
    }
    set_cursor(cursor_row * W + cursor_column);
    END();
    console_flush();               /* show it now: the editor draws once per key */
    serial_goto(cursor_row, cursor_column);
}

void console_fullscreen_end(void) {
    serial_puts("\x1b[0m\x1b[2J\x1b[H");
    BEGIN();
    fullscreen = false;
    view_offset = 0;
    redraw();                       /* the normal console, from its history */
    END();
}
