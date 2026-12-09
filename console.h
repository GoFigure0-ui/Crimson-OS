/* console.h — text output to the screen (VGA text mode, or text drawn on the
   graphics screen) and the serial port (COM1). */
#ifndef CONSOLE_H
#define CONSOLE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define CONSOLE_HISTORY  200   /* lines kept for scrolling back */
#define CONSOLE_MAX_ROWS 70    /* the biggest the text area can be */
#define CONSOLE_MAX_COLS 240

/* The size of the text area: 80x25 in text mode, bigger in graphics mode. */
size_t console_rows(void);
size_t console_cols(void);

/* Graphics mode: call before console_init() to say where on the screen the
   text goes (top-left pixel) and how many characters fit. */
void console_set_area(int x, int y, size_t cols, size_t rows);

void console_init(void);
void console_clear(void);             /* blank the screen and history, cursor to top-left */
void console_set_color(uint8_t color);  /* high 4 bits = background, low 4 = foreground */
uint8_t console_get_color(void);
void kputc(char c);
void kprint(const char *s);
void kprint_hex(uint32_t n);            /* prints like 0x0000002A */
void kprint_hex64(uint64_t n);          /* prints like 0x000000000000002A */
void kprint_dec(uint32_t n);            /* prints like 42 */
void console_cursor_left(void);         /* cursor back one place, without erasing */

/* Moves the view back (positive) or forward (negative) through history.
   Any new output jumps back to the bottom automatically. */
void console_scroll(int lines);

/* Full-screen mode, for programs that draw the whole screen (the editor).
   Between begin and end, build a frame with console_cell() and show it
   with console_present(); normal output (kprint) shouldn't be used.
   console_fullscreen_end() brings back the normal console as it was. */
void console_fullscreen_begin(void);
void console_cell(size_t column, size_t row, char c, uint8_t attr);
void console_present(size_t cursor_column, size_t cursor_row);
void console_fullscreen_end(void);

/* Graphics mode. Text appears on screen a moment after it's printed (up
   to 33 times a second); console_flush() shows it straight away. */
void console_flush(void);
void console_panic_flush(void);   /* after a crash, ignoring everything */
/* While the boot screen is up, only the last `lines` lines show, small and
   dim, at x,y. console_boot_log_off() brings back the normal text area. */
void console_boot_log(int x, int y, size_t lines);
void console_boot_log_off(void);
/* For drawing elsewhere on the screen without the timer drawing text at
   the same moment. */
void console_lock(void);
void console_unlock(void);
bool console_busy(void);

/* ---------- Several consoles (the desktop's terminal windows) ----------
   Each thread prints to and reads keys from its own console (see
   thread_console()); the functions above all act on that one. */
struct console;
struct console *console_main(void);       /* the first one, made at boot */
struct console *console_current(void);    /* the running thread's */
struct console *console_create(size_t cols, size_t rows);   /* NULL if out of memory */
void            console_destroy(struct console *c);
size_t          console_width(const struct console *c);
size_t          console_height(const struct console *c);
void            console_scroll_by(struct console *c, int lines);
void            console_resize(struct console *c, size_t cols, size_t rows);
uint32_t        console_palette(uint8_t attr_colour);   /* 0xRRGGBB of colour 0-15 */

/* Typed keys: drivers push into the focused console (c = NULL) */
void            console_push_key(struct console *c, char key);
char            console_read_key(void);   /* waits for a key in the running thread's console */
bool            console_key_waiting(void);
char            console_peek_key(void);
char            console_take_key(struct console *c);   /* the next key of console c, or 0; doesn't wait */   /* the next key without taking it; 0 if none */
const void     *console_key_queue(const struct console *c);   /* what a key reader waits on */
void            console_set_focus(struct console *c);
struct console *console_focus(void);

/* For the desktop (wm.c), which draws the consoles once it's running. */
void console_desktop_mode(void (*wake)(void), void (*panic_draw)(void));
bool console_take_any_change(void);
/* Copies the grid (W*H cells) and says where the visible cursor is
   (W*H: none). True if it changed since the last copy. */
bool console_snapshot(struct console *c, uint16_t *cells, size_t *cursor);

/* lineedit.c keeps each console's command history here. */
void **console_history_slot(void);

/* The serial port (COM1), for typing into MyOS from another machine or a
   terminal. console_init() checks whether the port exists. */
bool console_serial_present(void);
bool serial_has_char(void);       /* a received byte is waiting */
char serial_read_char(void);      /* take it (check serial_has_char first) */
void serial_enable_rx_irq(void);  /* raise IRQ 4 when a byte arrives */

#endif
