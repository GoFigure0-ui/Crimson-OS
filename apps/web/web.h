/* web.h — fetching and reading web pages, shared by fetch and the Browser
   (Edition 8 V5). web.c gets pages over http or https (Mbed TLS); html.c
   turns HTML into text with links, in the PC's own characters (code page
   437, so "ñ" and "é" show as themselves). */
#ifndef WEB_H
#define WEB_H

struct web_url { char host[256]; int port; char path[1024]; int https; };

int  web_parse_url(const char *s, struct web_url *u);              /* 1 = it's an address */
void web_url_text(const struct web_url *u, char *out, int max);     /* back to "https://host/path" */
/* A link (href) on page `base`, as a full address. 0 = not one we can follow
   (javascript:, mailto: and the like, or a place on the same page). */
int  web_resolve(const char *base, const char *href, char *out, int max);

/* What web_get() brings back. data is one 4 MB buffer, made on first use. */
struct web_page {
    char  url[1100];        /* where it really came from (after moves) */
    int   status;           /* 200 = OK */
    char  type[100];        /* Content-Type, e.g. "text/html; charset=utf-8" */
    char *data; long len;   /* the whole answer, headers and all */
    char *body; long body_len;
    char  secure[400];      /* "TLSv1.3, ..., certificate for ..." or "" if not encrypted */
    char  error[700];       /* why it failed, if it did */
    int   refused;          /* 1 = the site couldn't prove who it is */
    long  ms;               /* how long it took */
};
#define WEB_PAGE_MAX (4L << 20)

/* Gets the page, following up to 5 moves. 0 = got an answer (any status);
   -1 = failed (pg->error says why). note(), if given, hears what's going
   on ("Connecting to ...", "Moved to ..."). */
int web_get(const char *address, struct web_page *pg, void (*note)(const char *));

/* ---------- Reading HTML (html.c) ----------
   The page as text: one byte per character (code page 437), '\n' ends a
   line, WEB_RULE alone on a line is a horizontal line. For every character,
   a style and the link it belongs to (0 = none, n = links[n - 1]). */
#define WEB_RULE   0x01
#define WEB_BULLET 0x07          /* the round bullet in code page 437 */
enum { WS_NORMAL = 0, WS_HEAD = 1, WS_BOLD = 2, WS_DIM = 4, WS_PRE = 8 };
struct web_doc {
    unsigned char  *text, *style;
    unsigned short *link;
    long len, room;
    char **links; int nlinks, links_room;
    char title[160];
    int  ads_hidden;         /* parts that looked like adverts, left out */
};
/* html = 0: plain text. 0 = done, -1 = out of memory. */
int  web_read_html(const char *src, long len, int html, struct web_doc *d);
void web_doc_free(struct web_doc *d);

/* Lines of at most `cols` characters, broken between words. A list item's
   later lines start `indent` characters in, under its text. */
struct web_line { long start; int len, indent; };
/* Returns how many lines; *lines is made with malloc (free() it). */
long web_wrap(const struct web_doc *d, int cols, struct web_line **lines);

/* A character (Unicode) in code page 437, or 0 if there isn't one. */
unsigned char web_cp437(unsigned cp);

#endif
