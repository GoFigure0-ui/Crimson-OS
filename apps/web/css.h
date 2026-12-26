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
/* (Ed10 V9) lim: what that may not go under (1: lo) or over (2: hi), in px: min(100%, 640px) is 100 '%', at most 640. */
/* f: hundredths of a % (33.33% is 33 and 33: cut to whole ones, a page's columns were pixels off). */
struct css_len { short v; char unit; unsigned char lim; short add, lo, hi, f; };
/* A length in % of `base` (screen pixels), in screen pixels. */
static inline int css_pct(const struct css_len *l, int base, int zoom) {
    int x = (int)((long)base * (l->v * 100L + l->f) / 10000) + l->add * zoom;
    if ((l->lim & 2) && x > l->hi * zoom) x = l->hi * zoom;
    if ((l->lim & 1) && x < l->lo * zoom) x = l->lo * zoom;
    return x;
}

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
    /* (Ed10 V9) Where a grid item goes: start and end lines (0 = not said, -1 = the last), how many it
       spans, and the name of its area; and for the grid itself, grid-template-areas (its text), how many
       rows it names, and grid-auto-flow: column. */
    unsigned char grid_span, grid_rspan;           /* (0 = not said) */
    short gcs, gce, grs, gre;
    unsigned area;                                 /* grid-area: a name (css_name_hash; 0 = none) */
    const char *grid_areas;
    unsigned char grid_rows, grid_flow_col;
    short grid_minp;                               /* (Ed10 V9) ...said in %, x 100: of the grid's own width (0 = not; grid_min is 1 then) */
    unsigned char grid_soft;                       /* (Ed10 V9) ...said as min(100%, Npx): never wider than its box */
    short grid_min;                                /* repeat(auto-fill|auto-fit, minmax(Npx, ...)): N px (then grid_n = 0) */
    short col_gap, row_gap;                        /* px */
#define CSS_GRID_MAX 24                            /* (Ed10 V9: was 16; BBC uses 24) */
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
    unsigned char turn;                            /* (Ed10 V9) an <svg> turned or mirrored by transform: quarter turns to the right (0-3), + 4 mirrored left to right first */
    unsigned char nil;                             /* (Ed10 V9) drawn as nothing: bits 1 transform, 2 scale, 4 clip-path, 8 content-visibility, 16 filter */
    unsigned char opacity0, animated, transparent, closed_details;
    unsigned char in_moved;                        /* (Ed10 V9) fixed, in a box that transform moves: pos is POS_ABSOLUTE, against that box */
    unsigned char fade0;                           /* (Ed10 V9) opacity: 0 in its own style="": a script's fade */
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
    /* (Ed10 V9) Layers: z-index (zset: one is given), what a box cuts off (1 across, 2 down: overflow
       hidden or clip), max-height, and transform: translate(). */
    short pad_pct[4];                              /* padding in %, x 100: layout works it out (0 = none) */
    unsigned char bg_see;                          /* how see-through its background is: 0 solid .. 255 not there (rgba, opacity) */
    unsigned char opacity;                         /* 255 - opacity x 255 (for its background; the rest is drawn solid) */
    unsigned char no_click;                        /* pointer-events: none (passed down) */
    const char *content;                           /* (Ed10 V9) content: for ::before and ::after: its text ("" too); 0 = none, no box */
    unsigned char container;                       /* (Ed10 V9) container-type: @container rules can ask how wide it is */
    unsigned cont_name[2];                         /* container-name (css_name_hash) */
    unsigned char zset, cut;
    short z;
    struct css_len max_height, tx, ty;
    unsigned char border_box;                      /* (Ed10 V9) box-sizing: border-box. Widths and heights in px have the padding and border
                                                      taken off already (css_compute); this is for the ones in % */
    unsigned char fill_k, stroke_k, stop_k;        /* svg paint from the styles: 0 not said, 1 none, 2 a colour (top byte: how see-through), 3 currentColor */
    unsigned fill, stroke, stop;
    int stroke_w;                                  /* stroke-width x 1000 + 1 (0: not said) */
    unsigned char ph_set, ph_see; unsigned ph_color;   /* ::placeholder: its colour, and how see-through */
    short line;                                    /* (Ed10 V9) line-height in px, if it's much taller than the letters (how a word is centred in a bar); else 0 */
    unsigned char lines;                           /* (Ed10 V9) -webkit-line-clamp: no more lines than this, if overflow is hidden (0: any) */
    unsigned char min_fit;                         /* (Ed10 V9) min-width: the same */
    unsigned char width_fit;                       /* width: 1 max-content, 2 fit-content, 3 min-content */
    unsigned char packed;                          /* align-content: not normal or stretch */
    unsigned char contents;                        /* (Ed10 V9) display: contents (display is D_INLINE): no box, what's in it counts as its parent's */
    unsigned char inline_flex;                     /* (Ed10 V9) display: inline-flex (display is D_INLINE_BLOCK) */
    const char *mask_url;                          /* (Ed10 V6) mask-image: the box's colour shows only where it's solid (icons) */
};
enum { BG_LENGTHS, BG_COVER, BG_CONTAIN };
enum { POS_STATIC, POS_RELATIVE, POS_ABSOLUTE, POS_FIXED, POS_STICKY };
enum { FJ_START, FJ_END, FJ_CENTER, FJ_BETWEEN, FJ_AROUND, FJ_EVENLY };
enum { FA_AUTO, FA_STRETCH, FA_START, FA_END, FA_CENTER };      /* (align-self auto: the container's align-items) */

unsigned css_name_hash(const char *s, int n);        /* (Ed10 V9) a grid area's name as a number (never 0) */

struct css_sheet;
struct css_sheet *css_new(void);
/* Adds a stylesheet's text. Viewport width decides @media rules. */
void css_add(struct css_sheet *s, const char *text, long len, int viewport_w);
/* (Ed10 V9) A page's sheets, all at once, in its order: css_fill into a new css_sheet; later, when some may have
   come or gone, css_update: 1 = the sheet is as if made of these now (only what was new was read, and the elements
   that can matter to are marked for css_compute_touched), 0 = it has to be made anew. */
struct css_text { const char *text; long len; };
void css_fill(struct css_sheet *s, const struct css_text *t, int n, int viewport_w);
int  css_update(struct css_sheet *s, struct dom_node *doc, const struct css_text *t, int n, int viewport_w);
/* What styles point to is kept, however often they're worked out, until this says the page was laid out anew:
   what's laid out can always be drawn. */
void css_laid(struct css_sheet *s);
extern void (*css_breathe)(void);                    /* called every few ms by whatever takes long, here and in layout.c (0 = nothing) */
/* Works out every element's style (n->style) in the tree. */
void css_compute(struct dom_node *doc, struct css_sheet *s, int viewport_w, int viewport_h);
/* (Ed10 V9) After laying out: 1 if some container's width decides an @container rule differently than
   css_compute took it (then: css_compute and lay out again). */
int  css_containers_moved(struct dom_node *doc, const struct css_sheet *s);
void css_compute_moved(struct dom_node *doc, struct css_sheet *s, int viewport_w, int viewport_h);   /* ...only what those containers can change */
/* (Ed10 V9) What a script changed, so that only what it can reach is worked out again (css_compute_touched;
   everything, if that can't be told). Of an element in the page: an attribute came, went or changed (old or
   now 0: not there); a child of its parent came (just after) or goes (just before); all that's in it comes or
   goes (call on both sides); it isn't empty any more, or is now. */
void css_touch_all(void);
void css_touch_attr(struct dom_node *n, const char *name, const char *old, const char *now);
void css_touch_child(struct dom_node *c, int come);
void css_touch_inside(struct dom_node *n);
void css_touch_empty(struct dom_node *n);
int  css_touched_all(const struct dom_node *doc, const struct css_sheet *s, int viewport_w, int viewport_h);   /* 1 = css_compute_touched would do everything */
void css_compute_touched(struct dom_node *doc, struct css_sheet *s, int viewport_w, int viewport_h);
void css_report_hidden(struct dom_node *doc, struct css_sheet *s);   /* counts what's hidden, for css_report_of */
void css_free(struct css_sheet *s);
unsigned css_runs(void);                                 /* (Ed10 V9) goes up each time styles are worked out */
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
/* (Ed10 V9, for the report) The rules that say something about an element's `props` (" display width "), as text
   (pe: 1 its ::before's, 2 its ::after's). */
void css_explain(struct css_sheet *s, struct dom_node *n, int pe, const char *props, char *out, int max);

/* An attribute's value (an svg's fill="var(--x)") with its var()s put in, for element n. */
const char *css_resolve(const struct dom_node *n, const char *v, char *buf, int max);
/* (for the layout) Parses "12px", "50%"... */
int css_parse_color(const char *v, unsigned *out);
extern int css_see;                                     /* (Ed10 V9) how see-through the colour just read is: 0 solid .. 255 */

#endif
