/* fetch.c — web pages, plain (http) or encrypted (https), in the terminal
   (Edition 8 V4; since V5 the getting and reading is shared with the
   Browser, in apps/web).

     fetch <address>          shows the page as text
     fetch <address> <file>   saves it, exactly as it came

   https uses Mbed TLS (third_party/mbedtls). A site must prove who it is
   with a certificate that leads to one of the trusted root certificates
   built in (Mozilla's list), is in date, and names the site; if not,
   fetch refuses and says why. There's no "continue anyway".

   The first time, Crimson OS asks whether fetch may use the internet. */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "myos.h"
#include "web.h"

static char lc(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static int starts_ci(const char *s, const char *p) { while (*p) if (lc(*s++) != lc(*p++)) return 0; return 1; }

static void note(const char *m) {
    if (starts_ci(m, "Moved to ")) printf("(moved to %s)\n", m + 9);
}

/* The page as text, wrapped to the terminal, at most `max` lines. */
static void show(const struct web_doc *d, int max) {
    struct web_line *l;
    long n = web_wrap(d, 78, &l);
    if (d->title[0]) printf("%s\n\n", d->title);
    for (long i = 0; i < n && i < max; i++) {
        if (l[i].len == 1 && d->text[l[i].start] == WEB_RULE) { print("------------------------------------------------------------------------------\n"); continue; }
        char line[90];
        int k = 0;
        while (k < l[i].indent && k < 40) line[k++] = ' ';
        memcpy(line + k, d->text + l[i].start, (size_t)l[i].len);
        line[k + l[i].len] = 0;
        print(line);
        print_char('\n');
    }
    if (n > max) print("[...more: see it all in the Browser, or save it with  fetch <address> <file>]\n");
    if (d->ads_hidden) printf("(%d advert%s left out)\n", d->ads_hidden, d->ads_hidden == 1 ? "" : "s");
    free(l);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        print("usage: fetch <address> [file]   e.g. fetch info.cern.ch, fetch https://www.cnn.com\n"
              "Shows a web page as text, or saves it into the file.\n");
        return 0;
    }
    static struct web_page pg;
    if (web_get(argv[1], &pg, note)) { printf("%s\n", pg.error); return 1; }
    if (pg.secure[0]) printf("Secure: %s\n", pg.secure);
    printf("From %s: %d%s, %ld bytes%s%s in %ld ms\n", pg.url, pg.status, pg.status == 200 ? " OK" : "", pg.body_len,
           pg.type[0] ? ", " : "", pg.type, pg.ms);
    if (pg.len >= WEB_PAGE_MAX - 1) print("(the page is bigger than 4 MB: only the start was kept)\n");
    if (argc > 2) {
        long r = file_write(argv[2], pg.body, pg.body_len);
        if (r < 0) { printf("Couldn't save it: %s\n", error_text(r)); return 1; }
        printf("Saved it in %s.\n", argv[2]);
        return 0;
    }
    print_char('\n');
    int html = starts_ci(pg.type, "text/html") || starts_ci(pg.type, "application/xhtml") || !pg.type[0];
    if (!html && !starts_ci(pg.type, "text/")) { print("(it isn't text: save it with  fetch <address> <file>)\n"); return 0; }
    struct web_doc d;
    if (web_read_html(pg.body, pg.body_len, html, &d)) { print("Not enough memory to read it.\n"); return 1; }
    show(&d, 60);
    web_doc_free(&d);
    return 0;
}
