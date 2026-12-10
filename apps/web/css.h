/* css.h — page styles (Edition 8 V8): stylesheets, matched to the page
   tree, give each element its look: colours, bold and italic, sizes,
   margins and padding, borders, alignment, and how it's laid out.

   What's understood is a useful core of CSS: selectors by tag, class, id,
   attribute, descendant and child (and :first-child, :last-child, :root,
   :link); colours (names, #hex, rgb(), hsl()); lengths in px, em, rem, %,
   pt, vw and vh; custom properties and var(); @media by screen width.
   The rest (animations, grids, absolute positions...) is skipped, and the
   page still reads top to bottom. */
#ifndef CSS_H
#define CSS_H

struct dom_node;

enum { D_INLINE, D_BLOCK, D_INLINE_BLOCK, D_LIST_ITEM, D_TABLE, D_ROW_GROUP, D_ROW, D_CELL, D_FLEX, D_NONE };
enum { TA_LEFT, TA_CENTER, TA_RIGHT };
enum { LS_DISC, LS_CIRCLE, LS_SQUARE, LS_DECIMAL, LS_NONE };

/* A length: unit 0 = none/auto, 'p' = pixels, '%' = of the containing width. */
struct css_len { short v; char unit; };

struct css_var;
struct css_style {
    unsigned char display, align, list, pre, bold, italic, underline, strike, hidden;
    unsigned char flex_row, floating, fixed;      /* flex-direction: row; float; position fixed/absolute */
    short size;                                    /* font size in px (16 = normal) */
    unsigned color, background;                    /* 0xRRGGBB */
    unsigned char has_background;
    short margin[4], padding[4];                   /* top, right, bottom, left, in px */
    unsigned char margin_auto;                     /* 1 = left auto, 2 = right auto */
    unsigned char border[4];                       /* widths in px */
    unsigned border_color[4];
    struct css_len width, min_width, max_width, height;
    struct css_var *vars;                          /* custom properties (--x), passed down */
};

struct css_sheet;
struct css_sheet *css_new(void);
/* Adds a stylesheet's text. Viewport width decides @media rules. */
void css_add(struct css_sheet *s, const char *text, long len, int viewport_w);
/* Works out every element's style (n->style) in the tree. */
void css_compute(struct dom_node *doc, struct css_sheet *s, int viewport_w, int viewport_h);
void css_free(struct css_sheet *s);
int  css_rule_count(const struct css_sheet *s);

/* (for the layout) Parses "12px", "50%"... */
int css_parse_color(const char *v, unsigned *out);

#endif
