/* cookies.c — the Browser's cookies (Edition 8 V8); see cookies.h. */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "myos.h"
#include "web.h"
#include "cookies.h"

#define FILE_PATH  "/private/browser/cookies"
#define BLOCK_PATH "/private/browser/blocked"
#define MAX_COOKIES 1500

struct cookie {
    char domain[64];            /* without a leading dot */
    char path[64];
    char name[64];
    char *value;
    long expires;               /* seconds since 1970; 0 = until the Browser closes */
    unsigned char host_only, secure;
};

static struct cookie jar[MAX_COOKIES];
static int ncookies, changed;
int cookies_enabled = 1;
static char blocked[64][64];
static int nblocked;

static char lc(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static int ieq_n(const char *a, const char *b, size_t n) { for (size_t i = 0; i < n; i++) if (lc(a[i]) != lc(b[i])) return 0; return 1; }

/* ---------- Time ---------- */
static long days_from_civil(long y, long m, long d) {               /* days since 1970-01-01 */
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    long yoe = y - era * 400;
    long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
static long now(void) {
    struct date_time t;
    if (date_time(&t)) return 0;
    return days_from_civil(t.year, t.month, t.day) * 86400 + t.hour * 3600 + t.minute * 60 + t.second;
}
/* "Wed, 21 Oct 2026 07:28:00 GMT" (or with dashes) */
static long parse_date(const char *s) {
    static const char *const mon[12] = { "jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec" };
    long day = -1, month = -1, year = -1, h = 0, mi = 0, se = 0;
    while (*s) {
        while (*s && !((*s >= '0' && *s <= '9') || (lc(*s) >= 'a' && lc(*s) <= 'z'))) s++;
        if (!*s) break;
        if (*s >= '0' && *s <= '9') {
            long v = strtol(s, (char **)&s, 10);
            if (*s == ':') { h = v; mi = strtol(s + 1, (char **)&s, 10); if (*s == ':') se = strtol(s + 1, (char **)&s, 10); }
            else if (day < 0 && v <= 31) day = v;
            else year = v < 100 ? (v < 70 ? 2000 + v : 1900 + v) : v;
        } else {
            for (int i = 0; i < 12; i++) if (ieq_n(s, mon[i], 3)) month = i + 1;
            while (*s && lc(*s) >= 'a' && lc(*s) <= 'z') s++;
        }
    }
    if (day < 0 || month < 0 || year < 0) return 0;
    return days_from_civil(year, month, day) * 86400 + h * 3600 + mi * 60 + se;
}

/* ---------- Matching ---------- */
static int domain_match(const char *host, const struct cookie *c) {
    size_t h = strlen(host), d = strlen(c->domain);
    if (h == d) return !strcmp(host, c->domain);
    if (c->host_only || h < d) return 0;
    return host[h - d - 1] == '.' && !strcmp(host + h - d, c->domain);
}

static int path_match(const char *path, const char *cpath) {
    size_t l = strlen(cpath);
    if (!l) return 1;
    if (strncmp(path, cpath, l)) return 0;
    return path[l] == 0 || path[l] == '/' || path[l] == '?' || cpath[l - 1] == '/';
}

static int is_blocked(const char *host) {
    for (int i = 0; i < nblocked; i++) {
        size_t h = strlen(host), b = strlen(blocked[i]);
        if (!strcmp(host, blocked[i]) || (h > b && host[h - b - 1] == '.' && !strcmp(host + h - b, blocked[i]))) return 1;
    }
    return 0;
}

static void drop(int i) {
    free(jar[i].value);
    jar[i] = jar[--ncookies];
    changed = 1;
}

void cookies_out(const struct web_url *u, int first_party, char *hdr, int max) {
    hdr[0] = 0;
    if (!cookies_enabled || !first_party || is_blocked(u->host)) return;
    long t = now();
    int n = 0;
    for (int i = 0; i < ncookies; i++) {
        struct cookie *c = &jar[i];
        if (c->expires && t && c->expires < t) { drop(i--); continue; }
        if (!domain_match(u->host, c) || !path_match(u->path, c->path) || (c->secure && !u->https)) continue;
        size_t need = strlen(c->name) + strlen(c->value) + 4;
        if (n + (int)need + 12 >= max) break;
        n += snprintf(hdr + n, (size_t)(max - n), "%s%s=%s", n ? "; " : "Cookie: ", c->name, c->value);
    }
    if (n) snprintf(hdr + n, (size_t)(max - n), "\r\n");
}

void cookies_in(const struct web_url *u, const char *v) {
    if (!cookies_enabled || is_blocked(u->host)) return;
    struct cookie c;
    memset(&c, 0, sizeof c);
    const char *eq = strchr(v, '='), *semi = strchr(v, ';');
    if (!eq || (semi && semi < eq)) return;
    const char *name = v;
    while (*name == ' ') name++;
    size_t nl = (size_t)(eq - name);
    while (nl && name[nl - 1] == ' ') nl--;
    if (!nl || nl >= sizeof c.name) return;
    memcpy(c.name, name, nl);
    const char *val = eq + 1, *vend = semi ? semi : val + strlen(val);
    if (vend - val > 3000) return;
    c.value = malloc((size_t)(vend - val) + 1);
    if (!c.value) return;
    memcpy(c.value, val, (size_t)(vend - val));
    c.value[vend - val] = 0;
    if (strlen(u->host) >= sizeof c.domain) { free(c.value); return; }
    snprintf(c.domain, sizeof c.domain, "%s", u->host);
    c.host_only = 1;
    /* the path: up to the last '/' of the page's */
    snprintf(c.path, sizeof c.path, "%s", u->path);
    char *q = strchr(c.path, '?');
    if (q) *q = 0;
    char *last = strrchr(c.path, '/');
    if (last && last != c.path) *last = 0; else snprintf(c.path, sizeof c.path, "/");
    long max_age = -1;
    for (const char *a = semi; a && *a; ) {
        a++;
        while (*a == ' ') a++;
        const char *e = strchr(a, ';');
        size_t l = e ? (size_t)(e - a) : strlen(a);
        const char *ae = memchr(a, '=', l);
        size_t kl = ae ? (size_t)(ae - a) : l;
        const char *av = ae ? ae + 1 : "";
        size_t vl = ae ? l - kl - 1 : 0;
        char value[128];
        if (vl > 127) vl = 127;
        memcpy(value, av, vl);
        value[vl] = 0;
        if (kl == 6 && ieq_n(a, "domain", 6) && vl) {
            const char *d = value[0] == '.' ? value + 1 : value;
            for (char *k = (char *)d; *k; k++) *k = lc(*k);
            size_t h = strlen(u->host), dl = strlen(d);
            /* only the site itself or a parent of it, and never a bare "com" */
            static const char *const suffixes[] = { "co.uk", "org.uk", "ac.uk", "gov.uk", "com.au", "net.au", "org.au", "co.jp",
                "co.nz", "com.br", "co.in", "github.io", "gitlab.io", "blogspot.com", "herokuapp.com", "netlify.app",
                "vercel.app", "pages.dev", "workers.dev", "appspot.com", "cloudfront.net", "azurewebsites.net", 0 };
            for (int k = 0; suffixes[k]; k++) if (!strcmp(d, suffixes[k])) { free(c.value); return; }
            if (dl >= 64 || !strchr(d, '.') || dl > h || (dl < h && (u->host[h - dl - 1] != '.' || strcmp(u->host + h - dl, d))) || (dl == h && strcmp(u->host, d))) { free(c.value); return; }
            snprintf(c.domain, sizeof c.domain, "%s", d);
            c.host_only = 0;
        } else if (kl == 4 && ieq_n(a, "path", 4) && vl && value[0] == '/') snprintf(c.path, sizeof c.path, "%s", value);
        else if (kl == 7 && ieq_n(a, "expires", 7)) { if (max_age < 0) c.expires = parse_date(value); }
        else if (kl == 7 && ieq_n(a, "max-age", 7)) { max_age = strtol(value, 0, 10); c.expires = max_age <= 0 ? 1 : now() + max_age; }
        else if (kl == 6 && ieq_n(a, "secure", 6)) c.secure = 1;
        a = e;
    }
    /* replace the same cookie; an expiry in the past deletes it */
    long t = now();
    for (int i = 0; i < ncookies; i++)
        if (!strcmp(jar[i].name, c.name) && !strcmp(jar[i].domain, c.domain) && !strcmp(jar[i].path, c.path)) { drop(i); break; }
    if (c.expires && t && c.expires < t) { free(c.value); return; }
    if (ncookies == MAX_COOKIES) drop(0);
    jar[ncookies++] = c;
    if (c.expires) changed = 1;
}

/* ---------- Saving (only ones meant to last) ---------- */
void cookies_save(void) {
    if (!changed) return;
    long room = 64;
    for (int i = 0; i < ncookies; i++) if (jar[i].expires) room += (long)strlen(jar[i].value) + 260;
    char *b = malloc(room);
    if (!b) return;
    long n = 0;
    for (int i = 0; i < ncookies; i++) {
        struct cookie *c = &jar[i];
        if (!c->expires) continue;
        n += snprintf(b + n, (size_t)(room - n), "%s\t%d\t%s\t%d\t%ld\t%s\t%s\n", c->domain, c->host_only, c->path, c->secure, c->expires, c->name, c->value);
    }
    file_write(FILE_PATH, b, n);
    free(b);
    char bl[64 * 66];
    long k = 0;
    for (int i = 0; i < nblocked; i++) k += snprintf(bl + k, sizeof bl - (size_t)k, "%s\n", blocked[i]);
    file_write(BLOCK_PATH, bl, k);
    changed = 0;
}

void cookies_load(void) {
    long size = file_size(FILE_PATH);
    if (size > 0 && size < 4 << 20) {
        char *b = malloc(size + 1);
        if (b) {
            long got = file_read(FILE_PATH, 0, b, size);
            if (got < 0) got = 0;
            b[got] = 0;
            long t = now();
            for (char *line = b; *line && ncookies < MAX_COOKIES; ) {
                char *e = strchr(line, '\n');
                if (e) *e = 0;
                char *f[7];
                int nf = 0;
                f[nf++] = line;
                for (char *c = line; *c && nf < 7; c++) if (*c == '\t') { *c = 0; f[nf++] = c + 1; }
                if (nf == 7) {
                    struct cookie *c = &jar[ncookies];
                    memset(c, 0, sizeof *c);
                    snprintf(c->domain, sizeof c->domain, "%s", f[0]);
                    c->host_only = (unsigned char)atoi(f[1]);
                    snprintf(c->path, sizeof c->path, "%s", f[2]);
                    c->secure = (unsigned char)atoi(f[3]);
                    c->expires = strtol(f[4], 0, 10);
                    snprintf(c->name, sizeof c->name, "%s", f[5]);
                    size_t vl = strlen(f[6]);
                    c->value = malloc(vl + 1);
                    if (c->value && (!t || c->expires > t)) { memcpy(c->value, f[6], vl + 1); ncookies++; }
                    else free(c->value);
                }
                if (!e) break;
                line = e + 1;
            }
            free(b);
        }
    }
    char bl[64 * 66];
    long got = file_read(BLOCK_PATH, 0, bl, sizeof bl - 1);
    if (got > 0) {
        bl[got] = 0;
        for (char *line = bl; *line && nblocked < 64; ) {
            char *e = strchr(line, '\n');
            if (e) *e = 0;
            if (*line) snprintf(blocked[nblocked++], 64, "%s", line);
            if (!e) break;
            line = e + 1;
        }
    }
}

/* ---------- The cookies page ---------- */
int cookies_sites(char (*site)[64], int *count, int max) {
    int n = 0;
    for (int i = 0; i < ncookies; i++) {
        int k;
        for (k = 0; k < n; k++) if (!strcmp(site[k], jar[i].domain)) break;
        if (k == n) { if (n == max) continue; snprintf(site[n], 64, "%s", jar[i].domain); count[n++] = 0; }
        count[k]++;
    }
    return n;
}

void cookies_forget(const char *site) {
    for (int i = 0; i < ncookies; i++)
        if (!site || !strcmp(jar[i].domain, site)) { int was = jar[i].expires != 0; drop(i--); changed |= was; }
    changed = 1;
    cookies_save();
}

int cookies_blocked(const char *site) {
    for (int i = 0; i < nblocked; i++) if (!strcmp(blocked[i], site)) return 1;
    return 0;
}

void cookies_block(const char *site, int block) {
    if (block && !cookies_blocked(site) && nblocked < 64) { snprintf(blocked[nblocked++], 64, "%s", site); cookies_forget(site); }
    if (!block) for (int i = 0; i < nblocked; i++) if (!strcmp(blocked[i], site)) { memmove(blocked[i], blocked[i + 1], (size_t)(nblocked - i - 1) * 64); nblocked--; break; }
    changed = 1;
    cookies_save();
}
