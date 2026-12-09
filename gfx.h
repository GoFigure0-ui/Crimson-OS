/* gfx.h — drawing on the graphics screen (the "framebuffer") the bootloader
   sets up.

   The framebuffer is a block of memory where each pixel of the screen is a
   few bytes; writing there changes the picture. The bootloader picks the
   screen mode before MyOS starts (see the Multiboot header in boot.s, and
   boot/loader.c or grub.cfg). If it left the screen in text mode instead, gfx_init() says so and
   MyOS carries on in text mode, as before.

   Colours are given as 0xRRGGBB, like on the web. */
#ifndef GFX_H
#define GFX_H

#include <stdint.h>
#include <stdbool.h>

/* Reads the screen details from the bootloader's Multiboot information. True if
   there's a graphics screen MyOS can draw on (it's then cleared to black). */
bool gfx_init(uint32_t magic, uint32_t info_addr);
bool gfx_active(void);

uint32_t gfx_width(void);
uint32_t gfx_height(void);
uint32_t gfx_bpp(void);                 /* bits per pixel */

#define FONT_W 8                        /* every character is 8 x 16 pixels */
#define FONT_H 16

void gfx_fill(int x, int y, int w, int h, uint32_t rgb);
/* One character (code page 437) with its background. */
void gfx_char(int x, int y, uint8_t c, uint32_t fg, uint32_t bg);
/* A string; `spacing` extra pixels between letters. Returns the width drawn. */
int  gfx_text(int x, int y, const char *s, uint32_t fg, uint32_t bg, int spacing);
/* Outline of a rectangle, `thick` pixels wide, drawn inside x,y,w,h. */
void gfx_frame(int x, int y, int w, int h, int thick, uint32_t rgb);

/* A picture: w x h pixels (0xRRGGBB), `stride` pixels from one row to the
   next. Needs the back buffer. */
void gfx_blit(int x, int y, int w, int h, const uint32_t *pixels, int stride);

/* Drawing only inside x,y,w,h until gfx_clip_off(). */
void gfx_clip(int x, int y, int w, int h);
void gfx_clip_off(void);

/* From now on, draw into a copy of the screen in RAM; gfx_present()
   shows an area of it. False if there's no memory for it. */
bool gfx_use_back_buffer(void);
void gfx_present(int x, int y, int w, int h);

/* The mouse pointer (a crosshair), on top of everything: shows it
   centred on x,y, or hides it. Needs the back buffer. */
void gfx_pointer(bool visible, int x, int y);

/* The font itself: 16 bytes per character (font8x16.c). */
extern const uint8_t font8x16[256 * 16];

#endif
