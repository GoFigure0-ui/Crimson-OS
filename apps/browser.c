/* browser.c — the Browser (Edition 8 V5): web pages in a window, as text,
   with links you can click.

     browser [address]

   Pages come over http or https (apps/web/web.c, with Mbed TLS: a secure
   site must prove who it is, or the page is refused). They're shown as
   text (apps/web/html.c): no pictures, no scripts, and adverts left out
   where they're plain to see. Accented letters show as themselves.

   Mouse: click a link to follow it; the wheel scrolls.
   Keys:  arrows, Page Up/Down, Space, Home/End scroll; Tab picks the next
          link and Enter follows it; Backspace goes back; Ctrl+L types an
          address; Ctrl+R loads the page again. */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "myos.h"
#include "web.h"

#define BAR_H    34
#define STATUS_H 22
#define LINE_H   18
#define MARGIN   12
#define SCROLL_W 10
#define LINK_COLOUR 0xFF5577
#define HISTORY  50

static struct picture pic;
static const unsigned char *font;
static struct web_page pg;
static struct web_doc doc;
static struct web_line *lines;
static long nlines, top;
static char url[1100];                     /* the page shown ("about:start", "file:/x", "https://...") */
static char history[HISTORY][1100];
static int hist_n, hist_at = -1;
static struct text_box address;
static int typing;                         /* the address box has the keys */
static int fresh;                          /* ... and the first letter typed replaces the address */
static int hover;                          /* the link under the mouse (0 = none) */
static long chosen = -1;                   /* Tab's link: where it starts in the text */
static char status[300];
static int status_bad;                     /* show the status in red */

/* ---------- Where things are ---------- */
static int content_y(void) { return BAR_H + 6; }
static int rows(void) { int r = (pic.height - STATUS_H - content_y() - 4) / LINE_H; return r < 1 ? 1 : r; }
static int cols(void) { int c = (pic.width - 2 * MARGIN - SCROLL_W) / 8; return c < 8 ? 8 : c; }
static int btn_x(int i) { return 6 + i * 34; }                       /* back, forward, reload */
static int go_x(void) { return pic.width - 6 - 40; }
static int addr_x(void) { return btn_x(3) + 2; }
static int addr_w(void) { return go_x() - 6 - addr_x(); }

/* ---------- Drawing ---------- */
static void glyph(int x, int y, unsigned char c, unsigned fg, int bold) {
    const unsigned char *g = font + c * 16;
    for (int r = 0; r < 16; r++) {
        int py = y + r;
        if (py < 0 || py >= pic.height) continue;
        unsigned *row = pic.pixels + (long)py * pic.width;
        for (int i = 0; i < 8 + bold; i++) {
            int on = (i < 8 && (g[r] & (0x80 >> i))) || (bold && i > 0 && (g[r] & (0x80 >> (i - 1))));
            int px = x + i;
            if (on && px >= 0 && px < pic.width) row[px] = fg;
        }
    }
}

static void text_at(int x, int y, const char *s, unsigned fg, int max_chars) {
    for (int i = 0; s[i] && i < max_chars; i++) glyph(x + i * 8, y, (unsigned char)s[i], fg, 0);
}

static void keep_in_range(void) {
    long most = nlines - rows();
    if (top > most) top = most;
    if (top < 0) top = 0;
}

static void draw_page(void) {
    int y0 = content_y(), h = pic.height - STATUS_H - y0;
    fill_rect(&pic, 0, y0, pic.width, h, UI_BG);
    keep_in_range();
    int r = rows();
    for (int i = 0; i < r && top + i < nlines; i++) {
        const struct web_line *l = &lines[top + i];
        int y = y0 + 2 + i * LINE_H;
        if (l->len == 1 && doc.text[l->start] == WEB_RULE) {
            fill_rect(&pic, MARGIN, y + 8, cols() * 8, 1, UI_DIM);
            continue;
        }
        for (int c = 0; c < l->len; c++) {
            long at = l->start + c;
            int st = doc.style[at], ln = doc.link[at], x = MARGIN + (l->indent + c) * 8;
            unsigned fg = (st & (WS_HEAD | WS_BOLD)) ? UI_WHITE : (st & WS_DIM) ? UI_DIM : UI_FG;
            if (ln) {
                int picked = chosen >= 0 && doc.link[chosen] == ln;
                fg = picked ? UI_BG : ln == hover ? UI_WHITE : LINK_COLOUR;
                if (picked) fill_rect(&pic, x, y - 1, 8, 18, LINK_COLOUR);
                fill_rect(&pic, x, y + 15, 8, 1, fg);
            }
            glyph(x, y, doc.text[at], fg, (st & WS_HEAD) != 0);
        }
    }
    /* The scroll bar. */
    int sx = pic.width - SCROLL_W - 2;
    if (nlines > r) {
        int th = (int)((long)h * r / nlines);
        if (th < 20) th = 20;
        int ty = y0 + (int)((long)(h - th) * top / (nlines - r));
        fill_rect(&pic, sx + 3, y0, 2, h, 0x202020);
        fill_rect(&pic, sx, ty, SCROLL_W - 2, th, UI_DIM);
    }
}

static void draw_status(void) {
    int y = pic.height - STATUS_H;
    fill_rect(&pic, 0, y, pic.width, STATUS_H, 0x111111);
    fill_rect(&pic, 0, y, pic.width, 1, 0x333333);
    int room = (pic.width - 16) / 8;
    char right[40] = "";
    if (doc.ads_hidden && !hover) snprintf(right, sizeof right, "%d advert%s left out", doc.ads_hidden, doc.ads_hidden == 1 ? "" : "s");
    int rl = (int)strlen(right);
    if (rl) text_at(pic.width - 8 - rl * 8, y + 4, right, UI_DIM, rl);
    char msg[1200];
    unsigned fg = status_bad ? UI_RED : UI_FG;
    if (hover && hover <= doc.nlinks) {
        const char *href = doc.links[hover - 1];
        if (!web_resolve(url, href, msg, sizeof msg)) snprintf(msg, sizeof msg, "%s", href);
        fg = UI_WHITE;
    } else snprintf(msg, sizeof msg, "%s", status);
    text_at(8, y + 4, msg, fg, room - (rl ? rl + 2 : 0));
}

static void draw_bar(void) {
    fill_rect(&pic, 0, 0, pic.width, BAR_H + 6, UI_BG);
    ui_button(&pic, btn_x(0), 6, 30, 24, "\x1B", hist_at > 0 ? UI_NORMAL : UI_OFF);
    ui_button(&pic, btn_x(1), 6, 30, 24, "\x1A", hist_at < hist_n - 1 ? UI_NORMAL : UI_OFF);
    ui_button(&pic, btn_x(2), 6, 30, 24, "R", UI_NORMAL);
    text_box_draw(&pic, &address, addr_x(), 7, addr_w(), typing);
    ui_button(&pic, go_x(), 6, 40, 24, "Go", UI_NORMAL);
    fill_rect(&pic, 0, BAR_H + 2, pic.width, 1, 0x333333);
}

static void draw_all(void) {
    draw_bar();
    draw_page();
    draw_status();
    window_show(&pic);
}

static void show_status(void) {
    draw_status();
    window_show_part(&pic, 0, pic.height - STATUS_H, pic.width, STATUS_H);
}

static void say(const char *m, int bad) {
    snprintf(status, sizeof status, "%s", m);
    status_bad = bad;
    show_status();
}

/* While a page loads: what's going on. */
static void loading_note(const char *m) { say(m, 0); }

/* ---------- Pages ---------- */
static void layout(void) {
    long keep = (lines && top < nlines) ? lines[top].start : 0;
    free(lines);
    lines = 0;
    nlines = web_wrap(&doc, cols(), &lines);
    top = 0;
    for (long i = 0; i < nlines; i++) if (lines[i].start <= keep) top = i; else break;
    keep_in_range();
}

static void set_doc(const char *src, long len, int html) {
    web_doc_free(&doc);
    if (web_read_html(src, len, html, &doc)) {
        web_doc_free(&doc);
        static const char none[] = "<h1>Not enough memory</h1><p>This page is too big to show.";
        web_read_html(none, sizeof none - 1, 1, &doc);
    }
    hover = 0;
    chosen = -1;
    free(lines);
    lines = 0;
    top = 0;
    layout();
    char t[200];
    snprintf(t, sizeof t, "%s", doc.title[0] ? doc.title : "Browser");
    window_title(t, "Browser");
}

/* Text for an HTML page we make ourselves: & < > made safe. */
static int escaped(char *out, int max, const char *s) {
    int n = 0;
    for (; *s && n < max - 6; s++) {
        const char *e = *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;" : *s == '\n' ? "<br>" : 0;
        if (e) { int l = (int)strlen(e); memcpy(out + n, e, (size_t)l); n += l; }
        else out[n++] = *s;
    }
    out[n] = 0;
    return n;
}

static void show_problem(const char *heading, const char *message) {
    static char html[3000];
    char m[1600], h[200];
    escaped(m, sizeof m, message);
    escaped(h, sizeof h, heading);
    int n = snprintf(html, sizeof html, "<title>%s</title><h1>%s</h1><p>%s</p>", h, h, m);
    set_doc(html, n, 1);
}

static const char start_page[] =
    "<title>Crimson Browser</title>"
    "<h1>Crimson Browser</h1>"
    "<p>Type an address above and press Enter, or try one of these:</p>"
    "<ul>"
    "<li><a href=\"http://info.cern.ch/\">info.cern.ch</a> - the first website there ever was (1991)</li>"
    "<li><a href=\"https://lite.cnn.com/\">lite.cnn.com</a> - CNN's news in plain text, without the adverts</li>"
    "<li><a href=\"https://text.npr.org/\">text.npr.org</a> - NPR's news in plain text</li>"
    "<li><a href=\"https://en.wikipedia.org/wiki/Special:Random\">A random Wikipedia article</a></li>"
    "<li><a href=\"https://es.wikipedia.org/wiki/Espa%C3%B1a\">Espa&ntilde;a</a> on the Spanish Wikipedia (to see the accents)</li>"
    "<li><a href=\"https://news.ycombinator.com/\">Hacker News</a></li>"
    "<li><a href=\"https://example.com/\">example.com</a></li>"
    "</ul>"
    "<h2>How it works</h2>"
    "<p>Pages are shown as text: no pictures, no scripts, and adverts are left out where they're plain to see. "
    "A secure site (https) must prove who it is with a certificate, or Crimson OS won't show it. "
    "The bottom line says which pages are secure.</p>"
    "<h2>Keys</h2>"
    "<ul><li>Click a link to follow it; the mouse wheel scrolls.</li>"
    "<li>Arrows, Page Up, Page Down, Space, Home and End scroll.</li>"
    "<li>Tab picks the next link; Enter follows it.</li>"
    "<li>Backspace goes back. Ctrl+L types an address. Ctrl+R loads the page again.</li></ul>";

static int ends_ci(const char *s, const char *e) {
    int a = (int)strlen(s), b = (int)strlen(e);
    if (b > a) return 0;
    for (int i = 0; i < b; i++) {
        char x = s[a - b + i], y = e[i];
        if (x >= 'A' && x <= 'Z') x += 32;
        if (x != y) return 0;
    }
    return 1;
}
static int starts_ci(const char *s, const char *p) {
    for (; *p; s++, p++) { char x = *s; if (x >= 'A' && x <= 'Z') x += 32; if (x != *p) return 0; }
    return 1;
}

/* Opens `where`; remember = 1 adds it to the history. */
static void open_page(const char *where, int remember) {
    char want[1100];
    snprintf(want, sizeof want, "%s", where);
    status[0] = 0;
    status_bad = 0;
    typing = 0;
    if (!want[0] || starts_ci(want, "about:")) {
        snprintf(url, sizeof url, "about:start");
        set_doc(start_page, sizeof start_page - 1, 1);
        snprintf(status, sizeof status, "The Browser's own page.");
    } else if (starts_ci(want, "file:")) {
        const char *path = want + 5;
        long size = file_size(path);
        snprintf(url, sizeof url, "%s", want);
        if (size < 0) {
            char m[300];
            snprintf(m, sizeof m, "%s: %s", path, error_text(size));
            show_problem("Can't open that file", m);
            say("That file couldn't be read.", 1);
        } else {
            if (!pg.data) pg.data = malloc(WEB_PAGE_MAX);
            if (size > WEB_PAGE_MAX - 1) size = WEB_PAGE_MAX - 1;
            long got = pg.data ? file_read(path, 0, pg.data, size) : -1;
            if (got < 0) show_problem("Can't open that file", "It couldn't be read.");
            else set_doc(pg.data, got, ends_ci(path, ".html") || ends_ci(path, ".htm"));
            snprintf(status, sizeof status, "A file on this computer.");
        }
    } else {
        say("Loading...", 0);
        if (web_get(want, &pg, loading_note)) {
            snprintf(url, sizeof url, "%s", pg.url[0] ? pg.url : want);
            show_problem(pg.refused ? "Not a safe site" : "Can't open this page", pg.error);
            snprintf(status, sizeof status, "%s", pg.refused ? "REFUSED: the site couldn't prove who it is." : "The page couldn't be loaded.");
            status_bad = 1;
        } else {
            snprintf(url, sizeof url, "%s", pg.url);
            int html = starts_ci(pg.type, "text/html") || starts_ci(pg.type, "application/xhtml") || !pg.type[0];
            if (html || starts_ci(pg.type, "text/")) set_doc(pg.body, pg.body_len, html);
            else {
                char m[300];
                snprintf(m, sizeof m, "This is a \"%s\" file, and the Browser shows only pages and text. "
                         "To keep it, use  fetch <address> <file>  in a terminal.", pg.type);
                show_problem("Not a page", m);
            }
            /* The bottom line: how safe, and how it went. */
            char head[120] = "";
            if (pg.status != 200) snprintf(head, sizeof head, " - the site answered %d", pg.status);
            if (pg.secure[0]) {
                char version[40];
                int n = 0;
                while (pg.secure[n] && pg.secure[n] != ',' && n < 39) { version[n] = pg.secure[n]; n++; }
                version[n] = 0;
                const char *by = strstr(pg.secure, "issued by ");
                const char *o = by ? strstr(by, "O=") : 0;
                char org[60] = "";
                if (o) { int k = 0; o += 2; while (*o && *o != ',' && k < 59) org[k++] = *o++; org[k] = 0; }
                snprintf(status, sizeof status, "Secure (%s%s%s), %ld KB in %ld ms%s", version, org[0] ? ", vouched for by " : "",
                         org, (pg.body_len + 1023) / 1024, pg.ms, head);
            } else
                snprintf(status, sizeof status, "Not encrypted (http): others on the network could read or change it. %ld KB in %ld ms%s",
                         (pg.body_len + 1023) / 1024, pg.ms, head);
            if (pg.len >= WEB_PAGE_MAX - 1) {
                size_t l = strlen(status);
                snprintf(status + l, sizeof status - l, " (only the first 4 MB)");
            }
        }
    }
    text_box_set(&address, url);
    if (remember && (hist_at < 0 || strcmp(history[hist_at], url))) {
        hist_n = hist_at + 1;
        if (hist_n == HISTORY) { memmove(history[0], history[1], sizeof history[0] * (HISTORY - 1)); hist_n--; }
        snprintf(history[hist_n], sizeof history[0], "%s", url);
        hist_at = hist_n++;
    }
    draw_all();
}

static void back(void)    { if (hist_at > 0) { hist_at--; open_page(history[hist_at], 0); } }
static void forward(void) { if (hist_at < hist_n - 1) { hist_at++; open_page(history[hist_at], 0); } }

static void follow(int link) {
    if (link < 1 || link > doc.nlinks) return;
    const char *href = doc.links[link - 1];
    char to[1100];
    if (web_resolve(url, href, to, sizeof to)) { open_page(to, 1); return; }
    if (starts_ci(href, "mailto:")) say("That's an email address: Crimson OS can't send email yet.", 1);
    else if (starts_ci(href, "javascript:")) say("That needs JavaScript, which the Browser doesn't run.", 1);
    else say("The Browser can't open that kind of link.", 1);
}

/* The link at a point in the window, if any. */
static int link_at(int x, int y) {
    int y0 = content_y() + 2;
    if (y < y0 || x < MARGIN || y >= pic.height - STATUS_H) return 0;
    long li = top + (y - y0) / LINE_H;
    if (li >= nlines) return 0;
    int c = (x - MARGIN) / 8 - lines[li].indent;
    if (c < 0 || c >= lines[li].len) return 0;
    return doc.link[lines[li].start + c];
}

/* Tab: the next link after the chosen one (or from the top of the window). */
static void next_link(void) {
    long from = chosen >= 0 ? chosen : (top < nlines ? lines[top].start : 0);
    int cur = chosen >= 0 ? doc.link[chosen] : 0;
    long i = from;
    while (i < doc.len && doc.link[i] && doc.link[i] == cur) i++;
    for (; i < doc.len; i++) if (doc.link[i]) break;
    if (i >= doc.len) { chosen = -1; say("No more links on this page (Tab starts again from the top).", 0); top = 0; return; }
    chosen = i;
    long li = 0;
    for (long k = 0; k < nlines; k++) if (lines[k].start <= i) li = k; else break;
    if (li < top || li >= top + rows()) top = li - rows() / 3;
    keep_in_range();
    char to[1100];
    const char *href = doc.links[doc.link[i] - 1];
    if (!web_resolve(url, href, to, sizeof to)) snprintf(to, sizeof to, "%s", href);
    snprintf(status, sizeof status, "Enter: %s", to);
    status_bad = 0;
}

static void press(int x, int y) {
    if (y < BAR_H) {
        if (ui_inside(x, y, btn_x(0), 6, 30, 24)) back();
        else if (ui_inside(x, y, btn_x(1), 6, 30, 24)) forward();
        else if (ui_inside(x, y, btn_x(2), 6, 30, 24)) open_page(url, 0);
        else if (ui_inside(x, y, go_x(), 6, 40, 24)) open_page(address.text, 1);
        else if (ui_inside(x, y, addr_x(), 7, addr_w(), 22)) { typing = 1; fresh = 0; text_box_click(&address, x - addr_x()); }
        return;
    }
    typing = 0;
    if (x >= pic.width - SCROLL_W - 4 && y < pic.height - STATUS_H) {       /* the scroll bar: jump there */
        int y0 = content_y(), h = pic.height - STATUS_H - y0;
        top = (long)(y - y0) * nlines / (h > 0 ? h : 1) - rows() / 2;
        keep_in_range();
        return;
    }
    int l = link_at(x, y);
    if (l) follow(l);
}

static void key(int k) {
    if (typing) {
        if (fresh && k > ' ' && k <= '~') text_box_set(&address, "");
        fresh = 0;
        int r = text_box_key(&address, k);
        if (r == 1) {
            char want[1100];
            snprintf(want, sizeof want, "%s", address.text);
            open_page(want, 1);
        } else if (r == -1) { typing = 0; text_box_set(&address, url); }
        return;
    }
    int page = rows() - 2 > 1 ? rows() - 2 : 1;
    switch (k) {
    case KEY_UP:        top--; break;
    case KEY_DOWN:      top++; break;
    case KEY_PAGE_UP:   top -= page; break;
    case KEY_PAGE_DOWN: case ' ': top += page; break;
    case KEY_HOME:      top = 0; break;
    case KEY_END:       top = nlines; break;
    case '\t':          next_link(); break;
    case '\n': case '\r': if (chosen >= 0) follow(doc.link[chosen]); return;
    case '\b': case KEY_LEFT: back(); return;
    case KEY_RIGHT:     forward(); return;
    case KEY_CTRL('l'): typing = 1; fresh = 1; address.cursor = address.len; break;
    case KEY_CTRL('r'): open_page(url, 0); return;
    case KEY_ESCAPE:    chosen = -1; break;
    default:
        if (k > ' ' && k <= '~') {                    /* typing starts a new address */
            typing = 1;
            text_box_set(&address, "");
            text_box_key(&address, k);
        }
        break;
    }
    keep_in_range();
}

int main(int argc, char **argv) {
    if (window_open_resizable(900, 640, "Browser", &pic) != 0) {
        print("The Browser needs the desktop. (In a terminal, `fetch <address>` shows pages as text.)\n");
        return 1;
    }
    font = font_8x16();
    ui_picture = &pic;
    ui_redraw = draw_all;
    open_page(argc > 1 ? argv[1] : "about:start", 1);

    struct event e;
    for (;;) {
        if (!wait_event(&e, 1000)) continue;
        switch (e.type) {
        case EVENT_MOUSE_DOWN: press(e.x, e.y); break;
        case EVENT_MOUSE_MOVE: {
            int l = e.y >= BAR_H ? link_at(e.x, e.y) : 0;
            if (l == hover) continue;
            hover = l;
            draw_page();
            draw_status();
            window_show_part(&pic, 0, content_y(), pic.width, pic.height - content_y());
            continue;
        }
        case EVENT_WHEEL:  top += e.key * 3; keep_in_range(); break;
        case EVENT_KEY:    key(e.key); break;
        case EVENT_RESIZE: window_resize(&pic, e.x, e.y); layout(); break;
        case EVENT_CLOSE:  return 0;
        default: continue;
        }
        draw_all();
    }
}
