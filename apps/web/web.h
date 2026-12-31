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
    int   refused;          /* 1 = the site couldn't prove who it is; 2 = only the dates don't fit (this computer's clock?) */
    int   stopped;          /* 1 = web_poll() said stop */
    long  ms;               /* how long it took */
    long  connect_ms, wait_ms;   /* (Ed10 V7) of ms: connecting (and the TLS handshake), then waiting for the first byte */
    long  ask_ms;           /* waiting for the user to allow the internet (not in ms) */
    long  moves_ms; int moves;   /* of ms: being sent on to other addresses first, and how often */
    long  receive_ms, unpack_ms;
    int   cut;              /* 1 = they stopped before the end they had promised */
    char *unpacked;         /* (Ed10 V7) a gzip/deflate body, unpacked (body points here then) */
    char  referrer[100];    /* (Ed10 V9) Referrer-Policy (web_send) */
    int   moved;            /* (Ed10 V8) web_may_follow() said no: url is where it moved to */
};
#define WEB_PAGE_MAX (4L << 20)

/* Gets the page, following up to 5 moves. 0 = got an answer (any status);
   -1 = failed (pg->error says why). note(), if given, hears what's going
   on ("Connecting to ...", "Moved to ..."). */
int web_get(const char *address, struct web_page *pg, void (*note)(const char *));
/* (Ed8 V6) The same, sending a form: post = its fields ("a=1&b=2"), or 0 for an ordinary GET. */
int web_send(const char *address, const char *post, struct web_page *pg, void (*note)(const char *));
/* (Ed8 V6) Called often while waiting for a page; return 1 to stop loading. */
extern int (*web_poll)(void);
extern void (*web_breathe)(void);      /* (Ed10 V9) called between the steps of making a connection, which can take a second (0 = nothing) */
/* (Ed10 V8) Asked before web_send() follows a move to `url`; 0 = don't:
   it returns -1 with pg->moved set and pg->url the new address (a Browser
   tab, kept to one site, hands a move to another site to the Browser). */
extern int (*web_may_follow)(const char *url);
/* (Ed10 V8) A host's site, as cookies count it: www.cnn.com -> cnn.com
   (a host with one dot, or an IP address, is its own site). */
void web_site_of(const char *host, char *out, int max);
/* 1 if host is site or a part of it (news.cnn.com in cnn.com). */
int  web_in_site(const char *host, const char *site);

/* (Ed8 V8) A page's pictures and stylesheets: fetched over a few connections
   kept open between them (HTTP/1.1), with what the page_url's site sends as
   cookies (only to the same site). accept: e.g. "image/png,image/jpeg,image/gif".
   0 = got it (status 2xx); max = the most bytes kept. */
int  web_resource(const char *address, const char *page_url, struct web_page *pg, const char *accept, long max);
/* (Ed10 V9) For the next request: more header lines ("Name: value\r\n" each), and the page a web_send() is
   for; set them back to 0 after. Requests say which page they're for (Referer), as far as its policy
   (web_referrer) lets them: 0 = the usual, or nothing, only to its own site, only the site's name. */
extern const char *web_extra, *web_from;
/* Also for the next request, and set back after: another method (0 = GET, or POST with a form); the page a
   script's request is for: its site is named to other sites (Origin; "null": as that); 1 = no cookies, either
   way; 1 = an answer that sends us elsewhere is the answer (who asks decides whether to go there). */
extern const char *web_method, *web_origin;
extern int web_no_cookies, web_stay;
void web_origin_text(const struct web_url *u, char *out, int max);
int  web_header(const struct web_page *pg, const char *name, char *out, int max);
enum { WEB_REFER_NONE = 1, WEB_REFER_SAME, WEB_REFER_ORIGIN };
extern int web_referrer;
int  web_referrer_policy(const char *v);
int  web_same_origin(const struct web_url *a, const struct web_url *b);
int  web_close_idle(long ms);                /* closes one kept connection not used for ms. 1 = it closed one */
void web_close_all(void);

/* (Ed8 V8) Cookies: web.c asks for the Cookie: header to send (fill hdr with
   "Cookie: ...\r\n", or leave it empty), and hands over each Set-Cookie:
   that comes back. first_party = the page's own site. Unset = no cookies. */
extern void (*web_cookie_out)(const struct web_url *u, int first_party, char *hdr, int max);
extern void (*web_cookie_in)(const struct web_url *u, const char *value);

/* ---------- Reading HTML (html.c) ----------
   The page as text: one byte per character (code page 437), '\n' ends a
   line, WEB_RULE alone on a line is a horizontal line. For every character,
   a style and the link it belongs to (0 = none, n = links[n - 1]). */
#define WEB_RULE   0x01
#define WEB_BULLET 0x07          /* the round bullet in code page 437 */
#define WEB_BLANK  0xFF          /* a form's text box, one per place (a blank that isn't a space) */
#define WEB_FIELD  0x8000        /* link numbers from here up are form fields: WEB_FIELD + field number */

/* (Ed8 V6) Forms: a page's text boxes and buttons. Hidden fields and the
   chosen <select> options are sent but not shown. */
enum { WF_TEXT, WF_PASSWORD, WF_HIDDEN, WF_SUBMIT };
struct web_field {
    int  form, type, size;  /* size: a text box's width in characters */
    long start;             /* where it is in the text (-1 = not shown) */
    char name[64], value[256], hint[64];
};
struct web_form { char action[1100]; int post; };
extern int web_hide_ads;     /* 1 (the default): leave out what's plainly an advert */
enum { WS_NORMAL = 0, WS_HEAD = 1, WS_BOLD = 2, WS_DIM = 4, WS_PRE = 8 };
struct web_doc {
    unsigned char  *text, *style;
    unsigned short *link;
    long len, room;
    char **links; int nlinks, links_room;
    char title[160];
    int  ads_hidden;         /* parts that looked like adverts, left out */
    struct web_field *fields; int nfields, fields_room;
    struct web_form  *forms;  int nforms, forms_room;
    long script_bytes;       /* how much of the page was JavaScript */
    char refresh[1100];      /* <meta http-equiv="refresh">: where the page sends you */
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

/* (Ed8 V8) Characters, for the page tree: the next character of a page as
   Unicode (UTF-8, or else Windows' Western European); an &entity; at s (0 if
   it isn't one; *ps moves past it); and how a character is written in code
   page 437 ("" = not at all; one[] is used for single characters). */
unsigned web_next_char(const unsigned char **ps, const unsigned char *end);
unsigned web_entity(const char **ps, const char *end);
const char *web_spell(unsigned cp, char one[2]);
/* (Ed8 V8) class="..." plus id="..." (space-separated) that plainly mean an advert. */
int web_looks_like_ad(const char *classid);

#endif
