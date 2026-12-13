/* css.h — page styles (Edition 8 V8): stylesheets, matched to the page
   tree, give each element its look: colours, bold and italic, sizes,
   margins and padding, borders, alignment, and how it's laid out.

   What's understood is a useful core of CSS: selectors by tag, class, id,
   attribute, descendant and child (and :first-child, :last-child, :root,
   :link); colours (names, #hex, rgb(), hsl()); lengths in px, em, rem, %,
   pt, vw and vh; custom properties and var(); @media by screen width.
   Floats and clear, and simple grids (grid-template-columns with px, %, fr,
   auto, minmax() and repeat(), gaps, grid-column: span N) are understood.
   (Ed9 V3.3) position absolute and fixed (with top/right/bottom/left and
   inset), flex-grow and the flex shorthand, white-space: nowrap.
   The rest (animations, grid areas, transforms...) is skipped, and the
   page still reads top to bottom. */
#ifndef CSS_H
#define CSS_H

struct dom_node;

enum { D_INLINE, D_BLOCK, D_INLINE_BLOCK, D_LIST_ITEM, D_TABLE, D_ROW_GROUP, D_ROW, D_CELL, D_FLEX, D_NONE };
enum { TA_LEFT, TA_CENTER, TA_RIGHT };
enum { LS_DISC, LS_CIRCLE, LS_SQUARE, LS_DECIMAL, LS_NONE };

/* A length: unit 0 = none/auto, 'p' = pixels, '%' = of the containing width.
   (Ed10 V3) add: pixels added to a % (calc(50% - 10px) is 50 '%' add -10). */
struct css_len { short v; char unit; short add; };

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
    struct css_len min_height;                     /* (Ed10 V6) */
    struct css_var *vars;                          /* custom properties (--x), passed down */
    unsigned char clear;                           /* 1 left, 2 right, 3 both */
    unsigned char bfc;                             /* 1 overflow not visible, 2 display:flow-root: contains its floats */
    unsigned char grid;                            /* display: grid / inline-grid */
    unsigned char grid_n;                          /* grid-template-columns: how many tracks (0 = none given) */
    unsigned char grid_fit;                        /* repeat(auto-fit, ...) rather than auto-fill */
    unsigned char grid_span;                       /* grid-column: span N (0 or 1 = one; 255 = the whole row) */
    short grid_min;                                /* repeat(auto-fill|auto-fit, minmax(Npx, ...)): N px (then grid_n = 0) */
    short col_gap, row_gap;                        /* px */
#define CSS_GRID_MAX 16
    struct css_len grid_cols[CSS_GRID_MAX];        /* unit 'p' px, '%', 'f' fr (v = fr x 100), 'a' auto */
    unsigned short aspect;                         /* aspect-ratio: width/height x 1000 (0 = none) */
    unsigned char object_fit;                      /* pictures: 0 fill (stretch), 1 cover (crop), 2 contain (fit inside) */
    /* (Ed9 V3.3) Positions: absolute ones sit against their nearest
       positioned ancestor, fixed ones against the window. */
    unsigned char pos;                             /* POS_STATIC, POS_RELATIVE, POS_ABSOLUTE, POS_FIXED, POS_STICKY */
    struct css_len off[4];                         /* top, right, bottom, left (unit 0 = auto) */
    unsigned char grow;                            /* flex-grow (0 = don't grow) */
    unsigned char nowrap;                          /* white-space: nowrap */
    unsigned char collapsed;                       /* max-height: 0 (a folded-away menu or sheet: not shown) */
    /* (Ed10 V3) opacity: 0 hides an element and all in it (keeping its
       space), unless it's animated (we don't animate: it would stay hidden).
       A closed <details> shows only its <summary>. */
    unsigned char opacity0, animated, transparent, closed_details;
    /* (Ed10 V4) Flexbox. grow and shrink are x100 (flex-grow: 1 is 100);
       basis unit 0 = auto. justify: FJ_*; align (items and self): FA_*. */
    unsigned short fgrow, fshrink;
    struct css_len basis;
    unsigned char fwrap, freverse, justify, align_items, align_self;
    short order;
    /* (Ed10 V6) background-image (its first url()) and how it's placed. */
    const char *bg_url;
    struct css_len bg_x, bg_y;                     /* background-position ('%' or px; unit 0 = 0) */
    struct css_len bg_w, bg_h;                     /* background-size lengths (unit 0 = auto) */
    unsigned char bg_size;                         /* BG_LENGTHS, BG_COVER, BG_CONTAIN */
    unsigned char bg_repeat;                       /* 1 across, 2 down (3: repeat, the default) */
    unsigned char border_clear;                    /* (Ed10 V6) sides (bit i) whose border is transparent: space, not drawn */
    const char *mask_url;                          /* (Ed10 V6) mask-image: the box's colour shows only where it's solid (icons) */
};
enum { BG_LENGTHS, BG_COVER, BG_CONTAIN };
enum { POS_STATIC, POS_RELATIVE, POS_ABSOLUTE, POS_FIXED, POS_STICKY };
enum { FJ_START, FJ_END, FJ_CENTER, FJ_BETWEEN, FJ_AROUND, FJ_EVENLY };
enum { FA_AUTO, FA_STRETCH, FA_START, FA_END, FA_CENTER };      /* (align-self auto: the container's align-items) */

struct css_sheet;
struct css_sheet *css_new(void);
/* Adds a stylesheet's text. Viewport width decides @media rules. */
void css_add(struct css_sheet *s, const char *text, long len, int viewport_w);
/* Works out every element's style (n->style) in the tree. */
void css_compute(struct dom_node *doc, struct css_sheet *s, int viewport_w, int viewport_h);
void css_free(struct css_sheet *s);
int  css_rule_count(const struct css_sheet *s);

/* (Ed8 V8, for JavaScript) Does element n match the selector list (e.g.
   "div.card > a, #top")? 1 yes, 0 no, -1 a selector we can't read. And the
   elements under root that match, in page order (how many; -1 as before). */
int css_matches(struct dom_node *n, const char *sel);
int css_media(const char *query, int viewport_w);            /* (Ed10 V6) does a media query (list) hold? */
int css_query(struct dom_node *root, const char *sel, struct dom_node **out, int max);

/* (Ed10 V1) What the page's styles asked for that wasn't understood (for
   the Browser's page report): selectors dropped, at-rules skipped and
   properties not known, each with how often; and how many elements
   there are and how many the styles hid. */
#define CSS_REPORT_ITEMS 64
struct css_report {
    int selectors, dropped, elements, hidden;
    int hid_why[6];                       /* what hid them: CSS_HID_... (only the outermost of each hidden part) */
    struct { char what[40]; int n; } item[CSS_REPORT_ITEMS];
    int nitems, others;                   /* others: different things past the list's end */
    /* (Ed10 V2) Where the last css_compute's time went, in processor cycles:
       CSS_T_MATCH finding the rules, _SORT putting them in order, _INLINE
       style="" attributes, _VARS custom properties, _APPLY declarations,
       _REST everything else. And how many rules were tried and matched. */
    unsigned long long t[6];
    long tried, matched, shared;
    /* (Ed10 V3) The biggest hidden parts: the element, how many elements
       are in it, and what hid it (the rule's selector, or another reason). */
    struct { char what[80]; char why[120]; int size; } big[8];
    int nbig;
};
enum { CSS_T_MATCH, CSS_T_SORT, CSS_T_INLINE, CSS_T_VARS, CSS_T_APPLY, CSS_T_REST };
enum { CSS_HID_DISPLAY, CSS_HID_ATTR, CSS_HID_DIALOG, CSS_HID_FOLDED, CSS_HID_TINY, CSS_HID_DETAILS };
const struct css_report *css_report_of(const struct css_sheet *s);

/* (for the layout) Parses "12px", "50%"... */
int css_parse_color(const char *v, unsigned *out);

#endif
