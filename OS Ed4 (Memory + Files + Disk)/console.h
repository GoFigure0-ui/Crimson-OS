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
void kprint_dec(uint32_t n);            /* prints like 42 */

/* Moves the view back (positive) or forward (negative) through history.
   Any new output jumps back to the bottom automatically. */
void console_scroll(int lines);

#endif
