/* paint.h — drawing a laid-out page (Edition 8 V8): backgrounds, text in
   Crimson OS's font (bigger, bold, italic, underlined), pictures (scaled
   smoothly, see-through parts blended) and form controls. */
#ifndef PAINT_H
#define PAINT_H

struct layout;
struct dom_node;

struct paint_target { int width, height; unsigned *pixels; };

/* A stretch of text to highlight behind (find): item, first character, how many. */
struct paint_mark { int item, from, len; unsigned colour; };

struct paint_view {
    int x, y, w, h;                  /* where on the target the page goes */
    int scroll;                      /* how far down the page is scrolled */
    const unsigned char *font;       /* 256 x 16 bytes */
    struct dom_node *hover;          /* the link (<a>) under the mouse: drawn highlighted */
    struct dom_node *focus;          /* the form control being typed in */
    struct dom_node *chosen;         /* Tab's link or control */
    const struct paint_mark *marks;
    int nmarks;
    int dark;
    int still;                       /* (Ed10 V9) drawn in the middle of other work: an <svg> isn't drawn anew (paint_missed says one was wanted) */
};
extern int paint_missed;

void paint_page(struct paint_target *t, const struct layout *L, const struct paint_view *v);

#endif
