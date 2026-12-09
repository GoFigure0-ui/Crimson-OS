/* console.c — text consoles: VGA text mode (80x25 at 0xB8000), or text
   drawn on the graphics screen, with a scrollback history, a queue of
   typed keys, and (for the main console) a copy of everything on the
   serial port.

   In the desktop each terminal window has its own console. Every thread
   prints to and reads keys from "its" console (thread_console()), which it
   inherits from whoever started it, so 'bg' jobs print into the window
   they were started from. Keys go to the console that has the focus.

   Every line of text is stored in `history`, a ring of CONSOLE_HISTORY
   lines. Lines are numbered from 0 since the last clear; line L lives in
   slot L % CONSOLE_HISTORY. The screen grid normally shows the newest H
   lines; scrolling back redraws the grid from older lines.

   Who draws the grid on screen:
     - text mode: nobody needs to, the video card shows 0xB8000 itself;
     - graphics, during boot: the timer, for the boot screen's message lines;
     - graphics, on the desktop: the desktop thread (wm.c), which is told
       when something changed and copies each console's grid to draw it. */

#include <stddef.h>
#include <stdbool.h>
#include "console.h"
#include "io.h"
#include "gfx.h"
#include "timer.h"
#include "thread.h"
#include "pmm.h"
#include "string.h"
#include "heap.h"
#include "keyboard.h"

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

/* ---------- One console ---------- */
#define KEY_QUEUE 4096

struct console {
    size_t   W, H;
    uint16_t *scr;                        /* the screen grid: 0xB8000, or `grid` */
    uint32_t cur, top;                    /* line the cursor is on; line shown on row 0 */
    size_t   col;
    uint32_t view_offset;                 /* lines scrolled back */
    uint8_t  color;
    bool     serial;                      /* copy output to the serial port */
    bool     fullscreen;                  /* a program (the editor) owns the screen */
    size_t   cursor_pos;                  /* cell index; W*H or more = hidden */
    volatile bool changed;                /* the grid or cursor changed since the desktop looked */
    void    *line_history;                /* lineedit.c's command history for this console */
    volatile uint32_t khead, ktail;       /* typed keys waiting */
    volatile char keys[KEY_QUEUE];
    uint16_t history[CONSOLE_HISTORY][CONSOLE_MAX_COLS];
    uint16_t grid[CONSOLE_MAX_ROWS * CONSOLE_MAX_COLS];
    uint16_t frame[CONSOLE_MAX_ROWS][CONSOLE_MAX_COLS];   /* full-screen: what the program wants */
    uint16_t shown[CONSOLE_MAX_ROWS][CONSOLE_MAX_COLS];   /* full-screen: what's on screen */
};

#define CONSOLE_PAGES ((sizeof(struct console) + PAGE_SIZE - 1) / PAGE_SIZE)

static struct console main_con;
static struct console *focus = &main_con;     /* where typed keys go (NULL: nowhere) */

/* Graphics, before the desktop: the main console drawn straight on screen. */
static bool     graphics = false;
static bool     desktop = false;              /* wm.c draws the consoles now */
static void   (*desktop_wake)(void);
static void   (*desktop_panic)(void);
static volatile bool any_changed = false;
static uint32_t drawn[CONSOLE_MAX_ROWS * CONSOLE_MAX_COLS];  /* main console, bit 16 = cursor */
static int      area_x, area_y;
static bool     blink_on = true;
static volatile int busy = 0;                 /* >0 while something is being changed or drawn */
static uint32_t tick_count = 0, last_render = 0;
static bool     boot_log = false;             /* boot screen: only the last lines, small and dim */
static int      log_x, log_y;
static size_t   log_lines;

/* Colours for the 16 text attributes. The standard VGA ones, except light
   and dark gray, which match the Edition 6 desktop. */
static const uint32_t palette[16] = {
    0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xC2C3C7,
    0x5F5E5A, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF,
};
uint32_t console_palette(uint8_t i) { return palette[i & 0x0F]; }

/* The console the running thread uses. */
static struct console *me(void) {
    struct console *c = thread_console();
    return c ? c : &main_con;
}

/* Changing a console: interrupts stay off for the (short) change, so no
   other thread and no drawing can see it half-done. */
#define BEGIN() uint64_t irq_flags_ = irq_save(); busy++
#define END(c)  do { (c)->changed = true; any_changed = true; busy--; irq_restore(irq_flags_); } while (0)

static uint16_t cell(char c, uint8_t attr) { return (uint16_t)(uint8_t)c | (uint16_t)attr << 8; }
static uint16_t *hline(struct console *c, uint32_t line) { return c->history[line % CONSOLE_HISTORY]; }

static uint32_t oldest_line(struct console *c) {
    return c->cur >= CONSOLE_HISTORY ? c->cur - (CONSOLE_HISTORY - 1) : 0;
}

static void vga_enable_cursor(void) {
    outb(0x3D4, 0x0A); outb(0x3D5, (inb(0x3D5) & 0xC0) | 14);
    outb(0x3D4, 0x0B); outb(0x3D5, (inb(0x3D5) & 0xE0) | 15);
}

static void set_cursor(struct console *c, size_t pos) {
    if (pos != c->cursor_pos) blink_on = true;   /* stays visible while typing */
    c->cursor_pos = pos;
    if (!graphics) {
        outb(0x3D4, 0x0F); outb(0x3D5, (uint8_t)(pos & 0xFF));
        outb(0x3D4, 0x0E); outb(0x3D5, (uint8_t)(pos >> 8));
    }
}

/* Hidden (moved off-screen) while scrolled back, since it isn't where you'd type. */
static void update_cursor(struct console *c) {
    if (c->fullscreen) return;            /* the editor has its own cursor */
    set_cursor(c, c->view_offset ? c->W * c->H : (c->cur - c->top) * c->W + c->col);
}

/* ---------- Drawing the main console before the desktop ---------- */
static void draw_cell(size_t i, uint16_t v, bool with_cursor) {
    size_t W = main_con.W;
    int x = area_x + (int)(i % W) * FONT_W, y = area_y + (int)(i / W) * FONT_H;
    uint32_t fg = palette[(v >> 8) & 0x0F], bg = palette[(v >> 12) & 0x0F];
    gfx_char(x, y, (uint8_t)v, fg, bg);
    if (with_cursor) gfx_fill(x, y + 14, FONT_W, 2, fg);   /* an underline, like text mode */
}

/* The boot screen's version: the last few lines, in dark gray, except
   warnings (yellow) and errors (red), which keep their colour. */
static void render_log(void) {
    struct console *c = &main_con;
    uint32_t last = c->cur;
    bool empty = true;
    for (size_t x = 0; x < c->W; x++) if ((hline(c, c->cur)[x] & 0xFF) != ' ') { empty = false; break; }
    if (empty && c->cur > 0) last = c->cur - 1;
    int max_chars = ((int)gfx_width() - log_x) / FONT_W;
    for (size_t k = 0; k < log_lines; k++) {
        int64_t line = (int64_t)last - (int64_t)(log_lines - 1) + (int64_t)k;
        int y = log_y + (int)k * FONT_H;
        for (int x = 0; x < max_chars; x++) {
            uint16_t v = cell(' ', 0);
            if (line >= (int64_t)oldest_line(c) && line >= 0 && (size_t)x < c->W) v = hline(c, (uint32_t)line)[x];
            uint8_t fg = (v >> 8) & 0x0F;
            uint32_t rgb = (fg == 0x0E || fg == 0x0C || fg == 0x04 || fg == 0x06) ? palette[fg] : 0x5F5E5A;
            gfx_char(log_x + x * FONT_W, y, (uint8_t)v, rgb, 0x000000);
        }
    }
}

static void render(void) {
    main_con.changed = false;
    any_changed = false;
    last_render = tick_count;
    if (boot_log) { render_log(); return; }
    size_t n = main_con.W * main_con.H;
    for (size_t i = 0; i < n; i++) {
        bool cur = (i == main_con.cursor_pos) && blink_on;
        uint32_t key = main_con.scr[i] | (cur ? 0x10000u : 0);
        if (drawn[i] != key) { draw_cell(i, main_con.scr[i], cur); drawn[i] = key; }
    }
}

/* From the timer, 100 times a second. */
static void console_tick(void) {
    tick_count++;
    if (!boot_log && focus && tick_count % 50 == 0 && focus->cursor_pos < focus->W * focus->H) {   /* blink */
        blink_on = !blink_on;
        focus->changed = true;
        any_changed = true;
    }
    if (busy || !any_changed || tick_count - last_render < 3) return;
    if (desktop) {
        last_render = tick_count;
        if (desktop_wake) desktop_wake();
        return;
    }
    render();
}

void console_flush(void) {
    if (!graphics) return;
    uint64_t f = irq_save();
    if (desktop) {
        if (any_changed && desktop_wake) desktop_wake();
    } else if (!busy && any_changed) {
        render();
    }
    irq_restore(f);
}

void console_panic_flush(void) {
    if (!graphics) return;
    busy = 0;
    if (desktop) { if (desktop_panic) desktop_panic(); return; }
    main_con.changed = true;
    render();
}

void console_lock(void)   { uint64_t f = irq_save(); busy++; irq_restore(f); }
void console_unlock(void) { uint64_t f = irq_save(); busy--; irq_restore(f); }
bool console_busy(void)   { return busy != 0; }

void console_set_area(int x, int y, size_t cols, size_t rows) {
    if (cols > CONSOLE_MAX_COLS) cols = CONSOLE_MAX_COLS;
    if (rows > CONSOLE_MAX_ROWS) rows = CONSOLE_MAX_ROWS;
    area_x = x; area_y = y;
    main_con.W = cols; main_con.H = rows;
    main_con.scr = main_con.grid;
    graphics = true;
}

void console_boot_log(int x, int y, size_t lines) {
    BEGIN();
    log_x = x; log_y = y; log_lines = lines;
    boot_log = true;
    END(&main_con);
}

void console_boot_log_off(void) {
    BEGIN();
    boot_log = false;
    for (size_t i = 0; i < main_con.W * main_con.H; i++) drawn[i] = 0xFFFFFFFF;   /* draw everything */
    END(&main_con);
}

size_t console_rows(void) { return me()->H; }
size_t console_cols(void) { return me()->W; }

static void draw_scroll_indicator(struct console *c) {
    /* e.g. " Scrolled back 24 lines (PgDn to return) " in the top-right corner */
    char text[64];
    size_t n = 0;
    const char *a = " Scrolled back ", *b = c->W >= 60 ? " lines (PgDn to return) " : " lines ";
    for (const char *p = a; *p; p++) text[n++] = *p;
    char digits[11]; int d = 0; uint32_t v = c->view_offset;
    do { digits[d++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (d--) text[n++] = digits[d];
    for (const char *p = b; *p; p++) text[n++] = *p;
    if (n > c->W) n = c->W;
    for (size_t i = 0; i < n; i++)
        c->scr[c->W - n + i] = cell(text[i], 0x70);  /* black on light gray */
}

/* Redraws the whole grid from history, based on top and view_offset. */
static void redraw(struct console *c) {
    if (c->fullscreen) return;            /* comes back at console_fullscreen_end() */
    uint32_t first = c->top - c->view_offset;
    for (uint32_t r = 0; r < c->H; r++) {
        uint32_t line = first + r;
        for (size_t x = 0; x < c->W; x++)
            c->scr[r * c->W + x] = (line <= c->cur) ? hline(c, line)[x] : cell(' ', c->color);
    }
    if (c->view_offset) draw_scroll_indicator(c);
    update_cursor(c);
}

static void snap_to_bottom(struct console *c) {
    if (c->view_offset) { c->view_offset = 0; redraw(c); }
}

static void new_line(struct console *c) {
    c->col = 0;
    c->cur++;
    uint16_t *l = hline(c, c->cur);
    for (size_t x = 0; x < c->W; x++) l[x] = cell(' ', c->color);

    if (c->cur - c->top >= c->H) {  /* past the bottom: shift the screen up one line */
        c->top++;
        if (!c->fullscreen) {
            memmove(c->scr, c->scr + c->W, c->W * (c->H - 1) * sizeof(uint16_t));
            for (size_t x = 0; x < c->W; x++) c->scr[(c->H - 1) * c->W + x] = cell(' ', c->color);
        }
    }
}

static void screen_putc(struct console *c, char ch) {
    snap_to_bottom(c);
    if (ch == '\n') {
        new_line(c);
    } else if (ch == '\b') {
        if (c->col > 0) c->col--;
        else if (c->cur > c->top) { c->cur--; c->col = c->W - 1; }
        hline(c, c->cur)[c->col] = cell(' ', c->color);
        if (!c->fullscreen) c->scr[(c->cur - c->top) * c->W + c->col] = cell(' ', c->color);
    } else {
        uint16_t v = cell(ch, c->color);
        hline(c, c->cur)[c->col] = v;
        if (!c->fullscreen) c->scr[(c->cur - c->top) * c->W + c->col] = v;
        if (++c->col == c->W) new_line(c);
    }
    update_cursor(c);
}

static void clear(struct console *c) {
    for (size_t l = 0; l < CONSOLE_HISTORY; l++)
        for (size_t x = 0; x < c->W; x++) c->history[l][x] = cell(' ', c->color);
    c->cur = c->top = 0;
    c->col = 0;
    c->view_offset = 0;
    redraw(c);
}

/* ---------- Public functions ---------- */
void console_init(void) {
    serial_init();
    struct console *c = &main_con;
    if (!graphics) { c->W = 80; c->H = 25; c->scr = (uint16_t *)0xB8000; }
    c->color = 0x0F;
    c->serial = true;
    c->cursor_pos = c->W * c->H;
    if (graphics) {
        for (size_t i = 0; i < c->W * c->H; i++) drawn[i] = 0xFFFFFFFF;
        timer_on_tick(console_tick);
    } else {
        vga_enable_cursor();
    }
    BEGIN();
    clear(c);
    END(c);
}

void console_clear(void) {
    struct console *c = me();
    BEGIN();
    clear(c);
    END(c);
}

void console_set_color(uint8_t color) { me()->color = color; }
uint8_t console_get_color(void) { return me()->color; }

void console_scroll_by(struct console *c, int lines) {
    int32_t max = (int32_t)(c->top - oldest_line(c));   /* can't go further back than this */
    int32_t target = (int32_t)c->view_offset + lines;
    if (target < 0) target = 0;
    if (target > max) target = max;
    if ((uint32_t)target != c->view_offset && !c->fullscreen) {
        BEGIN();
        c->view_offset = (uint32_t)target;
        redraw(c);
        END(c);
    }
}

void console_scroll(int lines) { console_scroll_by(me(), lines); }

void kputc(char ch) {
    struct console *c = me();
    BEGIN();
    screen_putc(c, ch);
    END(c);
    if (!c->serial) return;
    if (ch == '\n')      { serial_putc('\r'); serial_putc('\n'); }
    else if (ch == '\b') { serial_putc('\b'); serial_putc(' '); serial_putc('\b'); }
    else                 serial_putc(ch);
}

/* Moves the cursor one place left without erasing anything, going up to the
   end of the line above if needed (for editing a line that has wrapped).
   On a serial terminal, a bare backspace does the same. */
void console_cursor_left(void) {
    struct console *c = me();
    BEGIN();
    snap_to_bottom(c);
    if (c->col > 0) c->col--;
    else if (c->cur > c->top) { c->cur--; c->col = c->W - 1; }
    update_cursor(c);
    END(c);
    if (c->serial) serial_putc('\b');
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
   console_present(), which only touches the rows that changed: in the
   grid, and over serial as terminal escape codes (move to the row, print
   it), so a terminal shows the same picture.
   The scrollback history isn't touched, so leaving puts it all back. */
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
    struct console *c = me();
    c->fullscreen = true;
    for (size_t r = 0; r < c->H; r++)
        for (size_t x = 0; x < c->W; x++) { c->frame[r][x] = cell(' ', 0x07); c->shown[r][x] = 0; }  /* 0: redraw all */
    if (c->serial) serial_puts("\x1b[2J");        /* clear the terminal */
}

void console_cell(size_t column, size_t row, char ch, uint8_t attr) {
    struct console *c = me();
    if (column < c->W && row < c->H) c->frame[row][column] = cell(ch, attr);
}

void console_present(size_t cursor_column, size_t cursor_row) {
    struct console *c = me();
    BEGIN();
    for (size_t r = 0; r < c->H; r++) {
        bool row_changed = false;
        for (size_t x = 0; x < c->W; x++) if (c->frame[r][x] != c->shown[r][x]) { row_changed = true; break; }
        if (!row_changed) continue;
        if (c->serial) serial_goto(r, 0);
        uint8_t attr = 0;                   /* the terminal is in plain mode here */
        for (size_t x = 0; x < c->W; x++) {
            uint16_t v = c->frame[r][x];
            c->scr[r * c->W + x] = v;
            c->shown[r][x] = v;
            if (!c->serial) continue;
            /* Light-on-dark text plainly; anything with a background colour
               (the bars) in reverse video. */
            uint8_t a = (v >> 12) ? 7 : 0;
            if (a != attr) { serial_puts(a ? "\x1b[7m" : "\x1b[0m"); attr = a; }
            if (r == c->H - 1 && x == c->W - 1) break;   /* the last cell would scroll some terminals */
            serial_putc((char)(v & 0xFF));
        }
        if (attr) serial_puts("\x1b[0m");
    }
    set_cursor(c, cursor_row * c->W + cursor_column);
    END(c);
    console_flush();               /* show it now: the editor draws once per key */
    if (c->serial) serial_goto(cursor_row, cursor_column);
}

void console_fullscreen_end(void) {
    struct console *c = me();
    if (c->serial) serial_puts("\x1b[0m\x1b[2J\x1b[H");
    BEGIN();
    c->fullscreen = false;
    c->view_offset = 0;
    redraw(c);                      /* the normal console, from its history */
    END(c);
}

/* ---------- Typed keys ----------
   Each console has its own queue; key drivers push into the focused one,
   and threads read from their own. */
void console_push_key(struct console *c, char k) {
    if (!c) c = focus;
    if (!c) return;                        /* no window has the focus */
    uint64_t f = irq_save();
    uint32_t next = (c->khead + 1) % KEY_QUEUE;
    if (k && next != c->ktail) {           /* drop the key if the queue is full */
        c->keys[c->khead] = k;
        c->khead = next;
        thread_wake((const void *)c->keys);   /* whoever is waiting for a key */
        if (desktop_wake) desktop_wake();     /* the desktop may be the one (its sidebar) */
    }
    irq_restore(f);
}

char console_take_key(struct console *c) {
    uint64_t f = irq_save();
    char k = 0;
    if (c->khead != c->ktail) { k = c->keys[c->ktail]; c->ktail = (c->ktail + 1) % KEY_QUEUE; }
    irq_restore(f);
    return k;
}

const void *console_key_queue(const struct console *c) { return (const void *)c->keys; }

char console_peek_key(void) {
    struct console *c = me();
    uint64_t f = irq_save();
    char k = c->khead != c->ktail ? c->keys[c->ktail] : 0;
    irq_restore(f);
    return k;
}

bool console_key_waiting(void) {
    struct console *c = me();
    return c->khead != c->ktail;
}

char console_read_key(void) {
    struct console *c = me();
    for (;;) {
        /* Check the queue with interrupts off, so a key can't slip in
           between "it's empty" and "wait". */
        uint64_t f = irq_save();
        if (c->khead != c->ktail) {
            char k = c->keys[c->ktail];
            c->ktail = (c->ktail + 1) % KEY_QUEUE;
            irq_restore(f);
            return k;
        }
        irq_restore(f);
        console_flush();                /* show what's been printed before waiting */
        f = irq_save();
        if (c->khead == c->ktail)
            thread_wait((const void *)c->keys, TIMER_HZ);   /* other threads run, or the CPU rests */
        irq_restore(f);
    }
}

/* ---------- For the desktop (wm.c) ---------- */
struct console *console_main(void)    { return &main_con; }
struct console *console_current(void) { return me(); }
struct console *console_focus(void)   { return focus; }
size_t console_width(const struct console *c)  { return c->W; }
size_t console_height(const struct console *c) { return c->H; }
void **console_history_slot(void)     { return &me()->line_history; }

struct console *console_create(size_t cols, size_t rows) {
    if (cols > CONSOLE_MAX_COLS) cols = CONSOLE_MAX_COLS;
    if (rows > CONSOLE_MAX_ROWS) rows = CONSOLE_MAX_ROWS;
    uint32_t mem = pmm_alloc_pages((uint32_t)CONSOLE_PAGES);
    if (!mem) return NULL;
    struct console *c = (struct console *)(uintptr_t)mem;
    memset(c, 0, sizeof *c);
    c->W = cols; c->H = rows;
    c->scr = c->grid;
    c->color = 0x0F;
    c->cursor_pos = cols * rows;
    BEGIN();
    clear(c);
    END(c);
    return c;
}

void console_destroy(struct console *c) {
    if (!c || c == &main_con) return;
    uint64_t f = irq_save();
    if (focus == c) focus = NULL;
    irq_restore(f);
    kfree(c->line_history);
    pmm_free_pages((uint32_t)(uintptr_t)c, (uint32_t)CONSOLE_PAGES);
}

/* A new size (e.g. the window was resized). The text keeps its line
   breaks; the view jumps to the bottom. A full-screen program (the
   editor) gets a KEY_RESIZE key, so it draws itself again at the new size. */
void console_resize(struct console *c, size_t cols, size_t rows) {
    if (cols > CONSOLE_MAX_COLS) cols = CONSOLE_MAX_COLS;
    if (rows > CONSOLE_MAX_ROWS) rows = CONSOLE_MAX_ROWS;
    if (cols < 1 || rows < 1) return;
    BEGIN();
    c->W = cols; c->H = rows;
    if (c->col >= cols) c->col = cols - 1;
    c->top = c->cur >= rows - 1 ? c->cur - (rows - 1) : 0;     /* the cursor's line at the bottom */
    if (c->top < oldest_line(c)) c->top = oldest_line(c);
    c->view_offset = 0;
    c->cursor_pos = cols * rows;
    if (c->fullscreen) {
        for (size_t r = 0; r < rows; r++)
            for (size_t x = 0; x < cols; x++) { c->frame[r][x] = cell(' ', 0x07); c->shown[r][x] = 0; }
        for (size_t i = 0; i < cols * rows; i++) c->scr[i] = cell(' ', 0x07);
    } else {
        redraw(c);
    }
    END(c);
    if (c->fullscreen) console_push_key(c, KEY_RESIZE);
}

void console_set_focus(struct console *c) {
    uint64_t f = irq_save();
    struct console *old = focus;
    focus = c;                             /* NULL: no window has the focus; keys are dropped */
    if (old) old->changed = true;          /* its cursor goes away */
    if (focus) focus->changed = true;
    any_changed = true;
    blink_on = true;
    irq_restore(f);
}

/* Takes a copy of the grid (with interrupts off, so it's never half-
   changed). *cursor is the cell with a visible cursor, or W*H if none:
   only the focused console's cursor shows, blinking. Returns true if
   anything changed since the last copy. */
bool console_snapshot(struct console *c, uint16_t *cells, size_t *cursor) {
    uint64_t f = irq_save();
    bool was = c->changed;
    c->changed = false;
    memcpy(cells, c->scr, c->W * c->H * sizeof(uint16_t));
    *cursor = (c == focus && blink_on) ? c->cursor_pos : c->W * c->H;
    irq_restore(f);
    return was;
}

void console_desktop_mode(void (*wake)(void), void (*panic_draw)(void)) {
    uint64_t f = irq_save();
    desktop_wake = wake;
    desktop_panic = panic_draw;
    desktop = true;
    boot_log = false;
    any_changed = true;
    main_con.changed = true;
    irq_restore(f);
}

bool console_take_any_change(void) {
    uint64_t f = irq_save();
    bool was = any_changed;
    any_changed = false;
    irq_restore(f);
    return was;
}
