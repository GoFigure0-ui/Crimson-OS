/* console.h — text output to the screen (VGA) and serial port (COM1). */
#ifndef CONSOLE_H
#define CONSOLE_H

#include <stdint.h>

#define CONSOLE_ROWS    25
#define CONSOLE_COLS    80
#define CONSOLE_HISTORY 200   /* lines kept for scrolling back */

void console_init(void);
void console_clear(void);             /* blank the screen and history, cursor to top-left */
void console_set_color(uint8_t color);  /* high 4 bits = background, low 4 = foreground */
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
#include <stddef.h>
void console_fullscreen_begin(void);
void console_cell(size_t column, size_t row, char c, uint8_t attr);
void console_present(size_t cursor_column, size_t cursor_row);
void console_fullscreen_end(void);

/* The serial port (COM1), for typing into MyOS from another machine or a
   terminal. console_init() checks whether the port exists. */
#include <stdbool.h>
bool console_serial_present(void);
bool serial_has_char(void);       /* a received byte is waiting */
char serial_read_char(void);      /* take it (check serial_has_char first) */
void serial_enable_rx_irq(void);  /* raise IRQ 4 when a byte arrives */

#endif
