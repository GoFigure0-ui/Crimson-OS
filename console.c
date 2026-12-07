/* console.c — VGA text mode (80x25 at 0xB8000) plus serial output on COM1,
   with a scrollback history.

   Every line of text is stored in `history`, a ring of CONSOLE_HISTORY lines.
   Lines are numbered from 0 since the last clear; line L lives in slot
   L % CONSOLE_HISTORY, so the oldest lines get overwritten as new ones arrive.
   The screen normally shows the newest 25 lines. Scrolling back just redraws
   the screen from older lines in the history. */

#include <stddef.h>
#include <stdbool.h>
#include "console.h"
#include "io.h"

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

/* ---------- Screen and history state ---------- */
#define W CONSOLE_COLS
#define H CONSOLE_ROWS

static volatile uint16_t *const vga = (uint16_t *)0xB8000;
static uint16_t history[CONSOLE_HISTORY][W];

static uint32_t cur = 0;          /* line number the cursor is on */
static uint32_t top = 0;          /* line number shown on screen row 0 (when not scrolled) */
static size_t   col = 0;
static uint32_t view_offset = 0;  /* how many lines the view is scrolled back */
static uint8_t  color = 0x0F;

static uint16_t cell(char c, uint8_t attr) { return (uint16_t)(uint8_t)c | (uint16_t)attr << 8; }
static uint16_t *hline(uint32_t line) { return history[line % CONSOLE_HISTORY]; }

static uint32_t oldest_line(void) {
    return cur >= CONSOLE_HISTORY ? cur - (CONSOLE_HISTORY - 1) : 0;
}

static void vga_enable_cursor(void) {
    outb(0x3D4, 0x0A); outb(0x3D5, (inb(0x3D5) & 0xC0) | 14);
    outb(0x3D4, 0x0B); outb(0x3D5, (inb(0x3D5) & 0xE0) | 15);
}

/* Hidden (moved off-screen) while scrolled back, since it isn't where you'd type. */
static void update_cursor(void) {
    uint16_t pos = view_offset ? (uint16_t)(W * H) : (uint16_t)((cur - top) * W + col);
    outb(0x3D4, 0x0F); outb(0x3D5, (uint8_t)(pos & 0xFF));
    outb(0x3D4, 0x0E); outb(0x3D5, (uint8_t)(pos >> 8));
}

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
        vga[W - n + i] = cell(text[i], 0x70);  /* black on light gray */
}

/* Redraws the whole screen from history, based on top and view_offset. */
static void redraw(void) {
    uint32_t first = top - view_offset;
    for (uint32_t r = 0; r < H; r++) {
        uint32_t line = first + r;
        for (size_t x = 0; x < W; x++)
            vga[r * W + x] = (line <= cur) ? hline(line)[x] : cell(' ', color);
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
        for (size_t i = 0; i < W * (H - 1); i++) vga[i] = vga[i + W];
        for (size_t x = 0; x < W; x++) vga[(H - 1) * W + x] = cell(' ', color);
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
        vga[(cur - top) * W + col] = cell(' ', color);
    } else {
        uint16_t v = cell(c, color);
        hline(cur)[col] = v;
        vga[(cur - top) * W + col] = v;
        if (++col == W) new_line();
    }
    update_cursor();
}

/* ---------- Public functions ---------- */
void console_init(void) {
    serial_init();
    vga_enable_cursor();
    console_clear();
}

void console_clear(void) {
    for (size_t l = 0; l < CONSOLE_HISTORY; l++)
        for (size_t x = 0; x < W; x++) history[l][x] = cell(' ', color);
    cur = top = 0;
    col = 0;
    view_offset = 0;
    redraw();
}

void console_set_color(uint8_t c) { color = c; }

void console_scroll(int lines) {
    int32_t max = (int32_t)(top - oldest_line());   /* can't go further back than this */
    int32_t target = (int32_t)view_offset + lines;
    if (target < 0) target = 0;
    if (target > max) target = max;
    if ((uint32_t)target != view_offset) {
        view_offset = (uint32_t)target;
        redraw();
    }
}

void kputc(char c) {
    screen_putc(c);
    if (c == '\n')      { serial_putc('\r'); serial_putc('\n'); }
    else if (c == '\b') { serial_putc('\b'); serial_putc(' '); serial_putc('\b'); }
    else                serial_putc(c);
}

/* Moves the cursor one place left without erasing anything, going up to the
   end of the line above if needed (for editing a line that has wrapped).
   On a serial terminal, a bare backspace does the same. */
void console_cursor_left(void) {
    snap_to_bottom();
    if (col > 0) col--;
    else if (cur > top) { cur--; col = W - 1; }
    update_cursor();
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
static uint16_t frame[H][W];        /* what the program wants */
static uint16_t shown[H][W];        /* what's on the screen now */
static bool fullscreen = false;

static void serial_puts(const char *s) { while (*s) serial_putc(*s++); }

static void serial_goto(size_t row, size_t column) {
    char seq[16];
    size_t n = 0;
    seq[n++] = 0x1B; seq[n++] = '[';
    size_t r = row + 1, c = column + 1;
    if (r >= 10) seq[n++] = (char)('0' + r / 10);
    seq[n++] = (char)('0' + r % 10);
    seq[n++] = ';';
    if (c >= 10) seq[n++] = (char)('0' + c / 10);
    seq[n++] = (char)('0' + c % 10);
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
    for (size_t r = 0; r < H; r++) {
        bool changed = false;
        for (size_t x = 0; x < W; x++) if (frame[r][x] != shown[r][x]) { changed = true; break; }
        if (!changed) continue;
        serial_goto(r, 0);
        uint8_t attr = 0;                   /* the terminal is in plain mode here */
        for (size_t x = 0; x < W; x++) {
            uint16_t v = frame[r][x];
            vga[r * W + x] = v;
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
    uint16_t pos = (uint16_t)(cursor_row * W + cursor_column);
    outb(0x3D4, 0x0F); outb(0x3D5, (uint8_t)(pos & 0xFF));
    outb(0x3D4, 0x0E); outb(0x3D5, (uint8_t)(pos >> 8));
    serial_goto(cursor_row, cursor_column);
}

void console_fullscreen_end(void) {
    fullscreen = false;
    serial_puts("\x1b[0m\x1b[2J\x1b[H");
    view_offset = 0;
    redraw();                       /* the normal console, from its history */
}
