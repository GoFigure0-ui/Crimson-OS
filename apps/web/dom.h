/* dom.h — a web page as a tree (Edition 8 V8): elements with attributes,
   and the text between them. The Browser's styles (css.c), layout
   (layout.c) and, later, JavaScript all work on this tree.

   Text is kept as UTF-8, with &entities; already decoded; it becomes the
   screen's characters (code page 437) only when it's drawn. */
#ifndef DOM_H
#define DOM_H

enum { DOM_DOCUMENT, DOM_ELEMENT, DOM_TEXT };

struct dom_attr { char *name, *value; };
struct css_style;
struct web_image;

struct dom_node {
    int type;
    char tag[32];                         /* elements: lower case, e.g. "div" (Ed10 V5: 31 letters, was 15: custom elements' names are long) */
    struct dom_attr *attrs;
    int nattrs, attrs_room;
    char *text;                           /* text nodes (and script/style contents) */
    struct dom_node *parent, *first, *last, *next, *prev;
    struct css_style *style;              /* worked out by css.c */
    /* Forms: what's been typed or chosen */
    char *value;                          /* text boxes (0 = the value= attribute) */
    int checked;                          /* tick boxes, radio buttons: -1 = as the page says */
    /* Pictures */
    struct web_image *image;
    int image_state;                      /* 0 not asked for, 1 loading/failed later, 2 have it, 3 failed */
    void *js;                             /* JavaScript's handle on it */
    int mmin, mmax; unsigned mgen;        /* (layout.c: its measured widths, and for which layout) */
    unsigned flags;
    int static_item;                      /* (layout.c, Ed9 V3.3) an absolute box's place in the flow: an item number + 1 */
};

struct dom_node *dom_parse(const char *html, long len);   /* the document, or 0 if out of memory */
void dom_free(struct dom_node *n);                          /* a node and everything in it */

struct dom_node *dom_new(int type, const char *tag);
struct dom_node *dom_new_text(const char *utf8, long len);
void dom_append(struct dom_node *parent, struct dom_node *child);
void dom_insert_before(struct dom_node *parent, struct dom_node *child, struct dom_node *before);
void dom_remove(struct dom_node *child);                    /* takes it out (doesn't free it) */

const char *dom_attr(const struct dom_node *n, const char *name);   /* 0 if it hasn't got it */
void dom_set_attr(struct dom_node *n, const char *name, const char *value);
void dom_remove_attr(struct dom_node *n, const char *name);
int  dom_has_class(const struct dom_node *n, const char *cls);

/* Walking the tree in document order (0 at the end); `within` limits it to a subtree. */
struct dom_node *dom_next(struct dom_node *n, struct dom_node *within);
struct dom_node *dom_find(struct dom_node *root, const char *tag);   /* the first such element */
struct dom_node *dom_by_id(struct dom_node *root, const char *id);
struct dom_node *dom_ancestor(struct dom_node *n, const char *tag);  /* n or its nearest enclosing `tag` */

/* All the text inside, joined (malloc'd; free it). */
char *dom_text_content(const struct dom_node *n);
/* Parses html as the contents of `parent` (innerHTML). What was there goes
   into graveyard (if given: JavaScript may still hold it), else is freed. */
void dom_set_inner_html(struct dom_node *parent, const char *html, long len, struct dom_node *graveyard);
/* The HTML for n's contents (outer = n too). malloc'd. */
char *dom_html(const struct dom_node *n, int outer);

#endif
