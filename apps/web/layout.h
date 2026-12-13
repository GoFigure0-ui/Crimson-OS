/* layout.h — putting a styled page tree on the page (Edition 8 V8).

   The result is a list of things to draw, top to bottom: rectangles
   (backgrounds and borders), runs of text (already in the screen's
   characters, with their colour and style), pictures and form controls.
   Each remembers the page element it came from, so a click or the mouse
   pointer can be traced back to a link or a text box. */
#ifndef LAYOUT_H
#define LAYOUT_H

struct dom_node;
struct web_image;

enum { LI_RECT, LI_TEXT, LI_IMAGE, LI_CONTROL, LI_MARKER, LI_BGIMAGE };   /* (LI_BGIMAGE: Ed10 V6, a box's background picture) */
enum { LF_BOLD = 1, LF_ITALIC = 2, LF_UNDERLINE = 4, LF_STRIKE = 8 };
#define LF_FIXED 0x80                 /* (Ed9 V3.3) position: fixed: stays put when the page scrolls */
#define LF_MASK 0x40                  /* (Ed10 V6) LI_BGIMAGE: a mask; its colour painted where the picture is solid */

/* (Ed9 V3.3) How tall the window onto the page is (for position: fixed
   and bottom: of the first screen). */
void layout_set_view_height(int h);

struct layout_item {
    unsigned char kind, flags, scale;
    int x, y, w, h;
    unsigned color;
    struct dom_node *node;            /* the element (text: the element holding it) */
    const unsigned char *text;        /* LI_TEXT, LI_MARKER: code page 437 */
    int len;
};

struct layout {
    struct layout_item *items;
    int n, room;
    int width, height;                /* of the whole page, in pixels */
    unsigned background;              /* the page's own background */
    struct layout_block *mem;         /* (text storage) */
};

/* Lays out the page `width` pixels wide. dark = Crimson's colours instead of
   the page's; zoom = 1 normal, 2 large. Needs css_compute() first. */
void layout_page(struct layout *L, struct dom_node *doc, int width, int dark, int zoom);
void layout_free(struct layout *L);

/* The colours used in Crimson's own (dark) colours. */
#define LAYOUT_DARK_TEXT 0xC2C3C7
#define LAYOUT_DARK_LINK 0xFF5577

#endif
