/* web.c — getting web pages, plain (http) or encrypted (https), for fetch
   and the Browser (Edition 8 V5; first written for fetch in V4).

   https uses Mbed TLS (third_party/mbedtls). A site must prove who it is
   with a certificate that leads to one of the trusted root certificates
   built in (Mozilla's list), is in date, and names the site; if not, the
   page is refused and the reason given. There's no "continue anyway". */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "myos.h"
#include "web.h"
#include "image.h"
#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"
#include "psa/crypto.h"
#include "cacerts.h"

static char lc(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static int starts_ci(const char *s, const char *p) { while (*p) if (lc(*s++) != lc(*p++)) return 0; return 1; }

/* ---------- Addresses ---------- */
int web_parse_url(const char *s, struct web_url *u) {
    memset(u, 0, sizeof *u);
    while (*s == ' ') s++;
    u->port = 80;
    if (starts_ci(s, "https://")) { u->https = 1; u->port = 443; s += 8; }
    else if (starts_ci(s, "http://")) s += 7;
    else if (strstr(s, "://")) return 0;                     /* ftp:// and the like */
    int n = 0;
    while (*s && *s != '/' && *s != ':' && *s != '?' && *s != '#' && *s != ' ' && n < (int)sizeof u->host - 1)
        if (*s == '\t' || *s == '\r' || *s == '\n') s++;              /* (Ed10 V9: left out, as in every browser; a line's end in a request would start another) */
        else u->host[n++] = lc(*s++);
    u->host[n] = 0;
    if (!n) return 0;
    for (int i = 0; i < n; i++) if ((unsigned char)u->host[i] <= ' ' || u->host[i] == 127) return 0;
    if (*s == ':') { s++; u->port = (int)strtol(s, (char **)&s, 10); if (u->port <= 0 || u->port > 65535) return 0; }
    n = 0;
    if (*s != '/') u->path[n++] = '/';
    const char *stop = s + strlen(s);
    while (stop > s && (unsigned char)stop[-1] <= ' ') stop--;       /* (Ed10 V9: spaces at its end don't count) */
    while (s < stop && *s != '#' && n < (int)sizeof u->path - 1) {
        if (*s == '\t' || *s == '\r' || *s == '\n') { s++; continue; }
        if ((unsigned char)*s <= ' ' || *s == 127) {
            if (n + 3 >= (int)sizeof u->path) break;
            u->path[n++] = '%'; u->path[n++] = "0123456789ABCDEF"[*s >> 4 & 15]; u->path[n++] = "0123456789ABCDEF"[*s & 15]; s++;
        }
        else u->path[n++] = *s++;
    }
    u->path[n] = 0;
    return 1;
}

void web_url_text(const struct web_url *u, char *out, int max) {
    char port[12] = "";
    if (u->port != (u->https ? 443 : 80)) snprintf(port, sizeof port, ":%d", u->port);
    snprintf(out, (size_t)max, "%s://%s%s%s", u->https ? "https" : "http", u->host, port, u->path);
}

/* "a/b/../c" and "./" tidied, as browsers do. */
static void tidy_path(char *p) {
    char out[1100];
    int n = 0;
    const char *q = strchr(p, '?');
    const char *end = q ? q : p + strlen(p);
    const char *s = p;
    while (s < end) {
        if (*s == '/') { s++; continue; }
        const char *e = s;
        while (e < end && *e != '/') e++;
        int len = (int)(e - s);
        if (len == 1 && s[0] == '.') { }
        else if (len == 2 && s[0] == '.' && s[1] == '.') { while (n > 0 && out[n - 1] != '/') n--; if (n > 0) n--; }
        else { if (n + len + 2 >= (int)sizeof out) break; out[n++] = '/'; memcpy(out + n, s, (size_t)len); n += len; }
        if (e < end && e + 1 == end) { if (n + 1 < (int)sizeof out) out[n++] = '/'; }   /* kept the ending '/' */
        s = e;
    }
    if (!n) out[n++] = '/';
    out[n] = 0;
    if (q) snprintf(out + n, sizeof out - (size_t)n, "%s", q);
    strncpy(p, out, 1023);
    p[1023] = 0;
}

int web_resolve(const char *base, const char *href, char *out, int max) {
    while (*href == ' ' || *href == '\n' || *href == '\t' || *href == '\r') href++;
    if (!*href || *href == '#') return 0;
    if (starts_ci(href, "http://") || starts_ci(href, "https://")) {
        struct web_url u;
        if (!web_parse_url(href, &u)) return 0;
        web_url_text(&u, out, max);
        return 1;
    }
    if (starts_ci(href, "file:")) { snprintf(out, (size_t)max, "%s", href); return 1; }
    /* javascript:, mailto:, tel:, data: ... */
    for (const char *c = href; *c && *c != '/' && *c != '?' && *c != '#'; c++) if (*c == ':') return 0;
    if (starts_ci(base, "file:")) {                 /* a page read from the disk: links stay on the disk */
        char dir[1024];
        snprintf(dir, sizeof dir, "%s", base + 5);
        char *slash = strrchr(dir, '/');
        if (href[0] == '/') snprintf(out, (size_t)max, "file:%s", href);
        else { if (slash) slash[1] = 0; else dir[0] = 0; snprintf(out, (size_t)max, "file:%s%s", dir, href); }
        return 1;
    }
    struct web_url u;
    if (!web_parse_url(base, &u)) return 0;
    if (href[0] == '/' && href[1] == '/') {          /* //host/path: the same kind (http or https) */
        char full[1100];
        snprintf(full, sizeof full, "%s:%s", u.https ? "https" : "http", href);
        return web_resolve(base, full, out, max);
    }
    char path[1100];
    if (href[0] == '/') snprintf(path, sizeof path, "%s", href);
    else if (href[0] == '?') {
        snprintf(path, sizeof path, "%s", u.path);
        char *q = strchr(path, '?');
        if (q) *q = 0;
        size_t l = strlen(path);
        snprintf(path + l, sizeof path - l, "%s", href);
    } else {
        snprintf(path, sizeof path, "%s", u.path);
        char *q = strchr(path, '?');
        if (q) *q = 0;
        char *slash = strrchr(path, '/');
        if (slash) slash[1] = 0;
        size_t l = strlen(path);
        snprintf(path + l, sizeof path - l, "%s", href);
    }
    char *hash = strchr(path, '#');
    if (hash) *hash = 0;
    tidy_path(path);
    snprintf(u.path, sizeof u.path, "%s", path);
    web_url_text(&u, out, max);
    return 1;
}

/* ---------- Connections, plain or encrypted ----------
   (Ed8 V8) A connection is a struct of its own, so a page's pictures and
   stylesheets can share a few kept-open ones (HTTP/1.1 "keep-alive")
   instead of making a new encrypted connection for every one. */
struct conn {
    int sock, enc, open;
    char host[256];
    int port, https;
    long last;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    char spare[16384];          /* what came in past the end of the last answer */
    long spare_n;
};

int (*web_poll)(void);
void (*web_breathe)(void);
static int stopping;

void (*web_cookie_out)(const struct web_url *u, int first_party, char *hdr, int max);
void (*web_cookie_in)(const struct web_url *u, const char *value);

/* Waits for data in short steps (up to 20 s), asking web_poll() in between
   whether to stop. -31 = nothing came; -1000 = stopped. */
static long recv_some(struct conn *c, void *buf, long len) {
    long step = web_poll ? 30 : 100;                  /* (Ed11 V3: 100 before; the page scrolls in between) */
    for (long waited = 0; ; waited += step) {
        long n = net_recv(c->sock, buf, len, step);
        if (n != -31) return n;
        if (web_poll && web_poll()) { stopping = 1; return -1000; }
        if (waited >= 20000) return -31;
    }
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len) {
    struct conn *c = ctx;
    if (web_breathe) web_breathe();
    long n = net_send(c->sock, buf, (long)len);
    return n < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : (int)n;
}
static int bio_recv(void *ctx, unsigned char *buf, size_t len) {
    if (web_breathe) web_breathe();
    long n = recv_some(ctx, buf, (long)len);
    if (n == -31) return MBEDTLS_ERR_SSL_TIMEOUT;
    if (n < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    return (int)n;                                  /* 0: the other side closed */
}

static mbedtls_ctr_drbg_context drbg;
static mbedtls_entropy_context entropy;
static mbedtls_x509_crt roots;
static int tls_ready;

static void tls_error(struct web_page *pg, const char *what, int r) {
    char err[160];
    mbedtls_strerror(r, err, sizeof err);
    snprintf(pg->error, sizeof pg->error, "%s: %s", what, err);
}

/* Once: the random-number generator and the trusted roots. 0 = ready. */
static int tls_setup(struct web_page *pg) {
    if (tls_ready) return 0;
    unsigned char any;
    if (random_bytes(&any, 1) != 0) {                          /* (Ed11 V3) */
        snprintf(pg->error, sizeof pg->error, "https needs secret keys, and this computer has no random number generator to make them. "
                 "Crimson OS makes them from how you move the mouse: move it quickly in all directions for about ten seconds, then try again.");
        return -1;
    }
    if (psa_crypto_init() != PSA_SUCCESS) { snprintf(pg->error, sizeof pg->error, "Couldn't start the encryption library."); return -1; }
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    int r = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char *)"Crimson OS web", 14);
    if (r) {
        snprintf(pg->error, sizeof pg->error, "No good source of random numbers on this computer, so https is off for safety.");
        return -1;
    }
    mbedtls_x509_crt_init(&roots);
    r = mbedtls_x509_crt_parse(&roots, (const unsigned char *)ca_bundle, sizeof ca_bundle);
    if (r < 0) { tls_error(pg, "Couldn't read the trusted certificates", r); return -1; }
    tls_ready = 1;
    return 0;
}

static void close_conn(struct conn *c) {
    if (!c->open) return;
    if (c->enc) { mbedtls_ssl_close_notify(&c->ssl); mbedtls_ssl_free(&c->ssl); mbedtls_ssl_config_free(&c->conf); }
    net_close(c->sock);
    c->open = 0;
    c->spare_n = 0;
}

/* (Ed11 V3) Every program that opens 30 connections in ten seconds is stopped by Crimson OS, which asks
   you about it. The Browser is no exception, so it keeps count itself: pictures and the like wait when
   20 were opened in the last ten seconds (pool_conn). The rest is for pages. */
#define PACE_MS  10500
#define PACE_MAX 20
static long opened_at[32];
static int opened_n;
static int opened_lately(void) {
    int n = 0;
    for (int i = 0; i < 32 && i < opened_n; i++) if (uptime_ms() - opened_at[i] < PACE_MS) n++;
    return n;
}
static int connect_counted(const struct web_url *u) {
    opened_at[opened_n++ % 32] = uptime_ms();
    if (opened_n >= 64) opened_n -= 32;
    return net_connect(u->host, u->port);
}

/* Opens the connection (and the encryption, for https). 0 = ready. */
static int open_conn(struct conn *c, const struct web_url *u, struct web_page *pg) {
    c->enc = 0;
    c->open = 0;
    c->spare_n = 0;
    snprintf(c->host, sizeof c->host, "%s", u->host);
    c->port = u->port;
    c->https = u->https;
    if (web_breathe) web_breathe();
    c->sock = connect_counted(u);
    if (web_breathe) web_breathe();
    while (c->sock == -35 && web_close_idle(-1)) c->sock = connect_counted(u);   /* (none left: give up our own idle ones) */
    if (c->sock < 0) { snprintf(pg->error, sizeof pg->error, "Couldn't connect to %s: %s.", u->host, error_text(c->sock)); return -1; }
    c->open = 1;
    if (!u->https) return 0;
    if (tls_setup(pg)) { net_close(c->sock); c->open = 0; return -1; }
    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->conf);
    int r = mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (r) { tls_error(pg, "Encryption settings", r); net_close(c->sock); c->open = 0; return -1; }
    mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_REQUIRED);   /* no proof, no page */
    mbedtls_ssl_conf_ca_chain(&c->conf, &roots, NULL);
    mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &drbg);
    if ((r = mbedtls_ssl_setup(&c->ssl, &c->conf)) || (r = mbedtls_ssl_set_hostname(&c->ssl, u->host))) {
        tls_error(pg, "Encryption set-up", r);
        mbedtls_ssl_free(&c->ssl); mbedtls_ssl_config_free(&c->conf);
        net_close(c->sock); c->open = 0;
        return -1;
    }
    mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, NULL);
    while ((r = mbedtls_ssl_handshake(&c->ssl)) != 0) {
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        uint32_t flags = mbedtls_ssl_get_verify_result(&c->ssl);
        if (flags && flags != (uint32_t)-1) {
            char why[512];
            mbedtls_x509_crt_verify_info(why, sizeof why, "    ", flags);
            snprintf(pg->error, sizeof pg->error, "REFUSED: %s couldn't prove it is who it says:\n%s"
                     "(This is what a fake or broken site looks like, so Crimson OS won't show it.)", u->host, why);
            pg->refused = 1;
            struct date_time now;
            int dates = !(flags & ~(uint32_t)(MBEDTLS_X509_BADCERT_FUTURE | MBEDTLS_X509_BADCERT_EXPIRED));
            if (dates && date_time(&now) != 0) {
                snprintf(pg->error, sizeof pg->error, "REFUSED: this computer's clock can't be read, so nobody can tell whether the certificate of %s is still valid.\n"
                         "Set it in the Terminal, like this: date 2026-12-31 18:30\nThen try again.", u->host);
                pg->refused = 2;
            } else if (dates) {   /* (Ed11 V3) all is well but the dates: often it's this computer's clock */
                snprintf(pg->error, sizeof pg->error, "REFUSED: the certificate of %s %s on this computer's date, %d-%02d-%02d %02d:%02d.\n"
                         "If that isn't right, this computer's clock is wrong. Set it in the Terminal, like this: date 2026-12-31 18:30\nThen try again.\n"
                         "(If the date is right, this is what a fake or broken site looks like, so Crimson OS won't show it.)",
                         u->host, flags & MBEDTLS_X509_BADCERT_FUTURE ? "isn't valid yet" : "has run out", now.year, now.month, now.day, now.hour, now.minute);
                pg->refused = 2;
            }
        } else tls_error(pg, "The secure connection failed", r);
        mbedtls_ssl_free(&c->ssl); mbedtls_ssl_config_free(&c->conf);
        net_close(c->sock); c->open = 0;
        return -1;
    }
    c->enc = 1;
    /* Who we're talking to, and how. */
    const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(&c->ssl);
    char subject[160] = "?", issuer[160] = "?";
    if (peer) {
        mbedtls_x509_dn_gets(subject, sizeof subject, &peer->subject);
        mbedtls_x509_dn_gets(issuer, sizeof issuer, &peer->issuer);
    }
    snprintf(pg->secure, sizeof pg->secure, "%s, %s\n  certificate for %s\n  issued by %s",
             mbedtls_ssl_get_version(&c->ssl), mbedtls_ssl_get_ciphersuite(&c->ssl), subject, issuer);
    return 0;
}

static long conn_write(struct conn *c, const char *buf, long len) {
    long done = 0;
    while (done < len) {
        int r = c->enc ? mbedtls_ssl_write(&c->ssl, (const unsigned char *)buf + done, (size_t)(len - done))
                       : (int)net_send(c->sock, buf + done, len - done);
        if (c->enc && (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)) continue;
        if (r <= 0) return -1;
        done += r;
    }
    return done;
}

static long conn_read(struct conn *c, char *buf, long max) {
    if (c->spare_n) {                                 /* left over from before */
        long n = c->spare_n < max ? c->spare_n : max;
        memcpy(buf, c->spare, (size_t)n);
        memmove(c->spare, c->spare + n, (size_t)(c->spare_n - n));
        c->spare_n -= n;
        return n;
    }
    if (max > 65536) max = 65536;                   /* (the kernel takes up to 1 MB at a time) */
    for (;;) {
        int r = c->enc ? mbedtls_ssl_read(&c->ssl, (unsigned char *)buf, (size_t)max) : (int)recv_some(c, buf, max);
        if (c->enc && (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)) continue;
        if (c->enc && r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
        if (c->enc && r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
        return r;
    }
}

/* ---------- Headers ---------- */
static void say(void (*note)(const char *), const char *fmt, const char *a) {
    if (!note) return;
    char m[1200];
    snprintf(m, sizeof m, fmt, a);
    note(m);
}

static int header(const char *h, const char *end, const char *name, char *out, int max) {
    int nl = (int)strlen(name);
    for (const char *p = h; p < end; ) {
        const char *e = p;
        while (e < end && *e != '\n') e++;
        if (e - p > nl && starts_ci(p, name) && p[nl] == ':') {
            const char *v = p + nl + 1;
            while (v < e && *v == ' ') v++;
            int n = 0;
            while (v < e && *v != '\r' && n < max - 1) out[n++] = *v++;
            out[n] = 0;
            return 1;
        }
        p = e + 1;
    }
    return 0;
}

/* Every Set-Cookie: line, to whoever keeps cookies. */
static void take_cookies(const struct web_url *u, const char *h, const char *end) {
    if (!web_cookie_in) return;
    for (const char *p = h; p < end; ) {
        const char *e = p;
        while (e < end && *e != '\n') e++;
        if (e - p > 11 && starts_ci(p, "set-cookie:")) {
            char v[2048];
            const char *s = p + 11;
            while (s < e && *s == ' ') s++;
            int n = 0;
            while (s < e && *s != '\r' && n < (int)sizeof v - 1) v[n++] = *s++;
            v[n] = 0;
            web_cookie_in(u, v);
        }
        p = e + 1;
    }
}

/* (Ed10 V9) Which page asks, as every browser says it: all of its address to its own site, only the site's name to others,
   nothing from a secure page to one that isn't. A page may ask for less (web_referrer). */
int web_referrer;
const char *web_method, *web_origin; int web_no_cookies, web_stay;       /* (Ed10 V9: see web.h) */
const char *web_extra;                                          /* more header lines, for the next request (each ending in \r\n) */
int web_same_origin(const struct web_url *a, const struct web_url *b) { return a->https == b->https && a->port == b->port && !strcmp(a->host, b->host); }
/* What a Referrer-Policy says (the last word in it we know). */
int web_referrer_policy(const char *v) {
    static const struct { const char *k; int is; } known[] = { { "no-referrer-when-downgrade", 0 }, { "no-referrer", WEB_REFER_NONE }, { "never", WEB_REFER_NONE }, { "same-origin", WEB_REFER_SAME },
        { "origin-when-cross-origin", 0 }, { "strict-origin-when-cross-origin", 0 }, { "strict-origin", WEB_REFER_ORIGIN }, { "origin", WEB_REFER_ORIGIN }, { "unsafe-url", 0 }, { "default", 0 }, { "always", 0 } };
    int is = 0;
    while (v && *v) {
        while (*v == ' ' || *v == ',' || *v == '\t') v++;
        int l = 0;
        while (v[l] && v[l] != ',' && v[l] != ' ' && v[l] != '\t') l++;
        for (int i = 0; i < (int)(sizeof known / sizeof *known); i++) if ((int)strlen(known[i].k) == l && starts_ci(v, known[i].k)) { is = known[i].is; break; }
        v += l;
    }
    return is;
}
/* "https://www.cnn.com" (and ":8080", if it isn't the usual port). */
void web_origin_text(const struct web_url *u, char *out, int max) {
    if (u->port == (u->https ? 443 : 80)) snprintf(out, (size_t)max, "http%s://%s", u->https ? "s" : "", u->host);
    else snprintf(out, (size_t)max, "http%s://%s:%d", u->https ? "s" : "", u->host, u->port);
}
/* A header of the answer, all its lines joined by ", ". 1 = it's there. */
int web_header(const struct web_page *pg, const char *name, char *out, int max) {
    const char *end = pg->data ? strstr(pg->data, "\r\n\r\n") : 0;
    int n = 0, any = 0, nl = (int)strlen(name);
    out[0] = 0;
    for (const char *p = pg->data; end && p < end; ) {
        const char *e = memchr(p, '\n', (size_t)(end + 2 - p));
        if (!e) break;
        if (e - p > nl && starts_ci(p, name) && p[nl] == ':') {
            char v[4096];
            if (header(p, e, name, v, sizeof v)) { n += snprintf(out + n, (size_t)(max - n), "%s%s", any ? ", " : "", v); any = 1; if (n >= max) return 1; }
        }
        p = e + 1;
    }
    return any;
}
static void referer(const struct web_url *u, const char *from, char *out, int max) {
    struct web_url p;
    out[0] = 0;
    if (!from || web_referrer == WEB_REFER_NONE || !web_parse_url(from, &p) || (p.https && !u->https)) return;
    int same = web_same_origin(&p, u);
    if (!same && web_referrer == WEB_REFER_SAME) return;
    if (!same || web_referrer == WEB_REFER_ORIGIN) snprintf(p.path, sizeof p.path, "/");
    char *hash = strchr(p.path, '#'), text[1500];
    if (hash) *hash = 0;
    web_url_text(&p, text, sizeof text);
    for (const char *c = text; *c; c++) if ((unsigned char)*c <= ' ' || (unsigned char)*c >= 127) return;
    snprintf(out, (size_t)max, "Referer: %s\r\n", text);
}
static int request(char *req, int max, const struct web_url *u, const char *post, int keep, int first_party, const char *accept, const char *from) {
    char cookie[4096] = "", ref[1600], type[] = "Content-Type: application/x-www-form-urlencoded\r\n";
    const char *extra = web_extra ? web_extra : "";
    referer(u, from, ref, sizeof ref);
    char host[270];
    if (u->port == (u->https ? 443 : 80)) snprintf(host, sizeof host, "%s", u->host); else snprintf(host, sizeof host, "%s:%d", u->host, u->port);   /* (Ed10 V9: the port was left out) */
    for (const char *c = u->path; *c; c++) if ((unsigned char)*c <= ' ') return -1;   /* (web_parse_url sees to it) */
    struct web_url asks;
    char origin[300] = "";                                      /* which site asks, so that another can say no */
    if (web_origin && !strcmp(web_origin, "null")) strcpy(origin, "Origin: null\r\n");
    else if (web_origin && web_parse_url(web_origin, &asks) && (post || !web_same_origin(&asks, u))) { web_origin_text(&asks, origin + 8, sizeof origin - 12); memcpy(origin, "Origin: ", 8); strcpy(origin + strlen(origin), "\r\n"); }
    if (web_cookie_out && !web_no_cookies) web_cookie_out(u, first_party, cookie, sizeof cookie);
    int own = strstr(extra, "Accept: ") != 0;                    /* (a script says itself what it wants) */
    int n = snprintf(req, (size_t)max, "%s %s HTTP/1.%d\r\nHost: %s\r\nUser-Agent: CrimsonOS/8 (Browser)\r\n"
                     "%s%s%sAccept-Encoding: gzip, deflate\r\n%sConnection: %s\r\n%s%s%s%s",
                     web_method ? web_method : post ? "POST" : "GET", u->path, keep ? 1 : 0, host, own ? "" : "Accept: ", own ? "" : accept, own ? "" : "\r\n",
                     strstr(extra, "Accept-Language: ") ? "" : "Accept-Language: en\r\n", keep ? "keep-alive" : "close", cookie, ref, origin, extra);
    if (n >= max - 200) return -1;                               /* (too long) */
    if (post) n += snprintf(req + n, (size_t)(max - n), "%s", strstr(extra, "Content-Type:") ? "" : !web_origin ? type : *post ? "Content-Type: text/plain;charset=UTF-8\r\n" : "");   /* (Ed10 V9: a script's: plain words, unless it says) */
    if (post && (*post || !web_method || strcmp(web_method, "DELETE"))) n += snprintf(req + n, (size_t)(max - n), "Content-Length: %d\r\n", (int)strlen(post));
    n += snprintf(req + n, (size_t)(max - n), "\r\n");
    return n;
}

/* (Ed10 V7) "Content-Encoding: gzip" (or deflate): the body unpacked into a
   buffer of its own (pages are 4 to 8 times smaller on the way). 0 = fine
   (or nothing to do); -1 = it couldn't be unpacked. */
#define UNPACKED_MAX (24L << 20)
static int unpack(struct web_page *pg, const char *hdr_end) {
    char ce[40] = "";
    if (!header(pg->data, hdr_end, "Content-Encoding", ce, sizeof ce)) return 0;
    int gz = starts_ci(ce, "gzip") || starts_ci(ce, "x-gzip"), zl = starts_ci(ce, "deflate");
    if (!gz && !zl) return starts_ci(ce, "identity") || !ce[0] ? 0 : -1;   /* (one we didn't ask for) */
    const unsigned char *in = (const unsigned char *)pg->body;
    long inlen = pg->body_len, size = 0;
    if (gz) {                                   /* the gzip wrapper: 10 bytes, then optional fields */
        if (inlen < 18 || in[0] != 0x1F || in[1] != 0x8B || in[2] != 8) return -1;
        int flags = in[3];
        long at = 10;
        if (flags & 4) { if (at + 2 > inlen) return -1; at += 2 + (in[at] | in[at + 1] << 8); }
        if (flags & 8) { while (at < inlen && in[at]) at++; at++; }
        if (flags & 16) { while (at < inlen && in[at]) at++; at++; }
        if (flags & 2) at += 2;
        if (at >= inlen - 8) return -1;
        size = (long)(in[inlen - 4] | in[inlen - 3] << 8 | in[inlen - 2] << 16 | (unsigned long)in[inlen - 1] << 24);   /* (its size, mod 4 GB) */
        in += at; inlen -= at + 8;
    }
    long room = size > 0 && size < UNPACKED_MAX ? size : (inlen * 8 + 4096 < UNPACKED_MAX ? inlen * 8 + 4096 : UNPACKED_MAX);
    for (;;) {
        char *out = malloc((size_t)room + 1);
        if (!out) return -1;
        long n = image_inflate(in, inlen, (unsigned char *)out, room, zl);
        if (n < 0 && zl) n = image_inflate(in, inlen, (unsigned char *)out, room, 0);   /* (some send raw deflate) */
        if (n >= 0 && (n < room || (size > 0 && n == size))) {
            out[n] = 0;
            free(pg->unpacked);
            pg->unpacked = out;
            pg->body = out;
            pg->body_len = n;
            return 0;
        }
        free(out);
        if (n < 0 || room >= UNPACKED_MAX) return -1;            /* broken, or too big */
        room = room * 4 < UNPACKED_MAX ? room * 4 : UNPACKED_MAX;  /* (it filled the room: maybe more) */
    }
}

/* "Transfer-Encoding: chunked": the pieces joined up, in place. */
static long unchunk(char *b, long len) {
    long in = 0, out = 0;
    while (in < len) {
        char *end;
        long size = (long)strtoul(b + in, &end, 16);
        while (end < b + len && *end != '\n') end++;
        in = end - b + 1;
        if (size <= 0 || in >= len) break;
        if (size > len - in) size = len - in;
        memmove(b + out, b + in, (size_t)size);
        out += size;
        in += size + 2;                                         /* the piece and its \r\n */
    }
    b[out] = 0;
    return out;
}

/* Where an answer ends (RFC 9112, 6.3), as it comes in: after its headers
   (204, 304), after its last chunk and the lines after that, after
   Content-Length bytes, or else when they close. */
struct answer { long hdr, want, at; int chunked, trailer; };
static int answer_ended(struct answer *a, struct web_page *pg, long *total) {   /* 1 = all here (want: where it ends), -1 = nonsense */
    char *d = pg->data;
    while (!a->hdr) {
        d[*total] = 0;
        char *e = strstr(d, "\r\n\r\n");
        if (!e) return 0;
        const char *sp = strchr(d, ' ');
        int st = sp ? atoi(sp + 1) : 0;
        long h = e - d + 4;
        if (st >= 100 && st < 200 && st != 101) {               /* "103 Early Hints" and the like: the real one follows */
            memmove(d, d + h, (size_t)(*total - h));
            *total -= h;
            continue;
        }
        a->hdr = a->at = h; a->want = -1;
        char v[64];
        if (st == 204 || st == 304 || (web_method && !strcmp(web_method, "HEAD"))) a->want = h;
        else if (header(d, e, "Transfer-Encoding", v, sizeof v) && !starts_ci(v, "identity")) a->chunked = starts_ci(v, "chunked");   /* (it goes before Content-Length) */
        else if (header(d, e, "Content-Length", v, sizeof v) && v[0] >= '0' && v[0] <= '9') {
            long n = strtol(v, 0, 10);
            a->want = h + (n < 0 || n > (1L << 40) ? 1L << 40 : n);
        }
    }
    while (a->chunked && a->want < 0 && a->at < *total) {        /* from one chunk's size to the next */
        char *nl = memchr(d + a->at, '\n', (size_t)(*total - a->at));
        if (!nl) return *total - a->at > 4096 ? -1 : 0;
        long line = a->at, next = nl - d + 1;
        if (a->trailer) {                                        /* lines after the last chunk, then an empty one */
            a->at = next;
            if (d[line] == '\r' || d[line] == '\n') a->want = next;
            continue;
        }
        char *end;
        unsigned long n = strtoul(d + line, &end, 16);
        if (end == d + line || n > (1UL << 40)) return -1;
        if (n) a->at = next + (long)n + 2;
        else { a->trailer = 1; a->at = next; }
    }
    return a->want >= 0 && *total >= a->want;
}

/* ---------- Pages (one connection each, closed after) ---------- */
const char *web_from;                                           /* (Ed10 V9) the page a script's web_send() is for */
static struct conn main_conn;

static long get_once(const struct web_url *u, const char *post, struct web_page *pg, void (*note)(const char *)) {
    struct conn *c = &main_conn;
    say(note, u->https ? "Connecting securely to %s...  (Esc stops)" : "Connecting to %s...  (Esc stops)", u->host);
    if (web_poll && web_poll()) { stopping = 1; return -1; }
    long t0 = uptime_ms(), asked = asked_ms();
    int bad = open_conn(c, u, pg);
    asked = asked_ms() - asked;                                  /* (waiting for the user's yes isn't the page's time) */
    pg->ask_ms += asked;
    if (bad) return -1;
    pg->connect_ms = uptime_ms() - t0 - asked;
    long t1 = uptime_ms();
    static char req[12288];
    int n = request(req, sizeof req, u, post, 0, 1, "text/html, text/plain, */*", web_from);
    int plen = post ? (int)strlen(post) : 0;
    if (n < 0 || conn_write(c, req, n) < 0 || (plen && conn_write(c, post, plen) < 0)) {
        snprintf(pg->error, sizeof pg->error, "Couldn't send the request."); close_conn(c); return -1;
    }
    say(note, "Waiting for %s...  (Esc stops)", u->host);
    long total = 0, told = 0, told_at = uptime_ms();
    struct answer an = { 0, -1, 0, 0, 0 };
    for (;;) {
        int ended = answer_ended(&an, pg, &total);
        if (ended) { if (ended > 0) total = an.want; break; }
        if (total >= WEB_PAGE_MAX - 1) break;                       /* only the first 4 MB is kept */
        if (web_poll && web_poll()) { stopping = 1; close_conn(c); return -1; }
        if (note && total - told >= 32768 && uptime_ms() - told_at >= 300) {
            char m[300];
            snprintf(m, sizeof m, "Getting %s: %ld KB so far...  (Esc stops)", u->host, total / 1024);
            note(m);
            told = total; told_at = uptime_ms();
        }
        long r = conn_read(c, pg->data + total, WEB_PAGE_MAX - 1 - total);
        if (r == 0) break;
        if (r < 0) {
            if (stopping) { close_conn(c); return -1; }
            if (!total) { snprintf(pg->error, sizeof pg->error, "No answer came from %s.", u->host); close_conn(c); return -1; }
            break;
        }
        if (!total) pg->wait_ms = uptime_ms() - t1;
        total += r;
    }
    pg->cut = an.hdr && total < WEB_PAGE_MAX - 1 && (an.want >= 0 ? total < an.want : an.chunked);   /* they stopped too early */
    pg->receive_ms = uptime_ms() - t1 - pg->wait_ms;
    close_conn(c);
    pg->data[total] = 0;
    return total;
}

int web_get(const char *address, struct web_page *pg, void (*note)(const char *)) { return web_send(address, 0, pg, note); }

int (*web_may_follow)(const char *url);
void web_site_of(const char *host, char *out, int max) {
    int ip = 1;
    for (const char *c = host; *c; c++) if (!((*c >= '0' && *c <= '9') || *c == '.' || *c == ':')) ip = 0;
    const char *dot = strchr(host, '.');
    const char *site = !ip && dot && strchr(dot + 1, '.') ? dot + 1 : host;   /* (the same rule as web_resource's) */
    snprintf(out, (size_t)max, "%s", site);
    for (char *c = out; *c; c++) if (*c >= 'A' && *c <= 'Z') *c += 32;
}
int web_in_site(const char *host, const char *site) {
    size_t a = strlen(host), b = strlen(site);
    if (!b || a < b) return 0;
    for (size_t i = 0; i < b; i++) { char x = host[a - b + i], y = site[i]; if (x >= 'A' && x <= 'Z') x += 32; if (x != y) return 0; }
    return a == b || host[a - b - 1] == '.';
}

static void bad_forget(void);
int web_send(const char *address, const char *post, struct web_page *pg, void (*note)(const char *)) {
    pg->error[0] = pg->secure[0] = pg->type[0] = 0;
    pg->status = 0; pg->refused = 0; pg->stopped = 0; pg->body = 0; pg->body_len = pg->len = 0; pg->moved = 0;
    free(pg->unpacked); pg->unpacked = 0;
    stopping = 0;
    if (!pg->data && !(pg->data = malloc(WEB_PAGE_MAX))) { snprintf(pg->error, sizeof pg->error, "Not enough memory."); return -1; }
    if (!post) bad_forget();
    struct web_url u;
    if (!web_parse_url(address, &u)) { snprintf(pg->error, sizeof pg->error, "That doesn't look like a web address."); return -1; }
    long start = uptime_ms();
    pg->ask_ms = pg->moves_ms = pg->unpack_ms = pg->receive_ms = pg->cut = pg->moves = 0;
    for (int hop = 0; hop < 6; hop++) {
        web_url_text(&u, pg->url, sizeof pg->url);
        pg->secure[0] = 0;
        pg->status = 0; pg->body = 0; pg->body_len = 0; pg->type[0] = 0;     /* (Ed10 V9: the last answer isn't this address's) */
        long len = get_once(&u, post, pg, note);
        if (len < 0) {
            if (stopping) { pg->stopped = 1; snprintf(pg->error, sizeof pg->error, "Stopped."); }
            return -1;
        }
        pg->len = len;
        char *body = strstr(pg->data, "\r\n\r\n");
        if (!body) { snprintf(pg->error, sizeof pg->error, "That didn't look like a web page (no HTTP answer)."); return -1; }
        char *hdr_end = body;
        body += 4;
        const char *sp = strchr(pg->data, ' ');
        pg->status = sp ? atoi(sp + 1) : 0;
        header(pg->data, hdr_end, "Content-Type", pg->type, sizeof pg->type);
        if (!header(pg->data, hdr_end, "Referrer-Policy", pg->referrer, sizeof pg->referrer)) pg->referrer[0] = 0;
        if (!web_no_cookies) take_cookies(&u, pg->data, hdr_end);
        char loc[1100] = "", next[1100];
        if (pg->status >= 300 && pg->status < 400 && !web_stay && header(pg->data, hdr_end, "Location", loc, sizeof loc)) {
            if (hop == 5) break;
            if (!web_resolve(pg->url, loc, next, sizeof next) || !web_parse_url(next, &u)) {
                snprintf(pg->error, sizeof pg->error, "The page moved to %s, which can't be followed.", loc);
                return -1;
            }
            if (web_may_follow && !web_may_follow(next)) {       /* (Ed10 V8) another site: the Browser takes it from here */
                snprintf(pg->url, sizeof pg->url, "%s", next);
                pg->moved = 1;
                snprintf(pg->error, sizeof pg->error, "Moved to another site.");
                return -1;
            }
            say(note, "Moved to %s", next);
            web_extra = web_method = 0;
            post = 0;                                           /* a form's answer is fetched plainly */
            pg->moves++;
            pg->moves_ms = uptime_ms() - start - pg->ask_ms;
            continue;
        }
        pg->body = body;
        pg->body_len = len - (body - pg->data);
        char te[40] = "";
        if (header(pg->data, hdr_end, "Transfer-Encoding", te, sizeof te) && starts_ci(te, "chunked"))
            pg->body_len = unchunk(pg->body, pg->body_len);
        long tu = uptime_ms();
        if (unpack(pg, hdr_end) < 0) { snprintf(pg->error, sizeof pg->error, pg->cut ? "The page was cut short on the way." : "The page came packed in a way that couldn't be unpacked."); return -1; }
        pg->unpack_ms = uptime_ms() - tu;
        pg->ms = uptime_ms() - start - pg->ask_ms;
        return 0;
    }
    snprintf(pg->error, sizeof pg->error, "The page kept moving; gave up.");
    return -1;
}

/* ---------- A page's pictures and stylesheets (kept-open connections) ---------- */
#define POOL 6
static struct conn pool[POOL];

/* (Ed11 V3) Servers that couldn't be reached, or were refused. Without this, a page with 60
   pictures on one of them tried 60 times, and the watchdog took it for an attack. After two
   failures in a row it's left alone for 15 s, or until a page is opened. */
static struct { char host[256]; int port, https, fails; long when; char why[200]; } bad[8];
static void bad_forget(void) { memset(bad, 0, sizeof bad); }
static int bad_find(const struct web_url *u) {
    for (int i = 0; i < 8; i++) if (bad[i].fails && bad[i].port == u->port && bad[i].https == u->https && !strcmp(bad[i].host, u->host)) return i;
    return -1;
}
static void bad_note(const struct web_url *u, const char *why) {
    int i = bad_find(u);
    if (i < 0) {                                   /* a free place, or the oldest */
        i = 0;
        for (int k = 0; k < 8; k++) if (!bad[k].fails || (bad[i].fails && bad[k].when < bad[i].when)) i = k;
        snprintf(bad[i].host, sizeof bad[i].host, "%s", u->host);
        bad[i].port = u->port; bad[i].https = u->https; bad[i].fails = 0;
    }
    bad[i].fails++;
    bad[i].when = uptime_ms();
    snprintf(bad[i].why, sizeof bad[i].why, "%s", why);
}

static struct conn *pool_conn(const struct web_url *u, struct web_page *pg, int *reused) {
    struct conn *free_one = 0, *oldest = 0;
    for (int i = 0; i < POOL; i++) {
        struct conn *c = &pool[i];
        if (c->open && c->https == u->https && c->port == u->port && !strcmp(c->host, u->host)) { *reused = 1; c->last = uptime_ms(); return c; }
        if (!c->open && !free_one) free_one = c;
        if (c->open && (!oldest || c->last < oldest->last)) oldest = c;
    }
    int b = bad_find(u);
    if (b >= 0 && uptime_ms() - bad[b].when > 15000) { bad[b].fails = 0; b = -1; }
    if (b >= 0 && bad[b].fails >= 2) { snprintf(pg->error, sizeof pg->error, "%s", bad[b].why); return 0; }
    while (opened_lately() >= PACE_MAX) {          /* (Ed11 V3) not so fast */
        if (web_poll && web_poll()) { stopping = 1; return 0; }
        if (web_breathe) web_breathe();
        sleep_ms(30);
    }
    struct conn *c = free_one ? free_one : oldest;
    close_conn(c);
    *reused = 0;
    if (open_conn(c, u, pg)) {                     /* the server's fault? Not when you interrupted it, or this computer had none left */
        if (!stopping && c->sock != -33 && c->sock != -35 && c->sock != -36) bad_note(u, pg->error);
        return 0;
    }
    if (b >= 0) bad[b].fails = 0;
    c->last = uptime_ms();
    return c;
}

/* (One at a time: a goodbye nobody answers takes 2 s. All programs share 32 connections.) */
int web_close_idle(long ms) {
    for (int i = 0; i < POOL; i++)
        if (pool[i].open && uptime_ms() - pool[i].last > ms) { close_conn(&pool[i]); return 1; }
    return 0;
}
void web_close_all(void) { for (int i = 0; i < POOL; i++) close_conn(&pool[i]); }

/* Reads one HTTP/1.1 answer from c: headers, then exactly its body. -1 = failed. */
static long read_answer(struct conn *c, struct web_page *pg, long max, int *keep) {
    long total = 0, want;
    struct answer an = { 0, -1, 0, 0, 0 };
    *keep = 1;
    for (;;) {
        int ended = answer_ended(&an, pg, &total);
        if (ended > 0) break;
        if (ended < 0 || total >= max - 1) { *keep = 0; break; }
        if (web_poll && web_poll()) { stopping = 1; close_conn(c); return -1; }
        long room = max - 1 - total, ask = an.want >= 0 && an.want - total < room ? an.want - total : room;
        long r = conn_read(c, pg->data + total, ask);
        if (r == 0) { *keep = 0; break; }
        if (r < 0) { if (an.hdr && an.want < 0 && !an.chunked) { *keep = 0; break; } return -1; }
        total += r;
    }
    char v[64];
    want = an.want;
    if (an.hdr && header(pg->data, pg->data + an.hdr, "Connection", v, sizeof v) && starts_ci(v, "close")) *keep = 0;
    if (want >= 0 && total > want) {                             /* (more than this answer: keep it for the next) */
        long extra = total - want;
        if (extra <= (long)sizeof c->spare) { memcpy(c->spare, pg->data + want, (size_t)extra); c->spare_n = extra; }
        else *keep = 0;
        total = want;
    }
    pg->data[total] = 0;
    return an.hdr ? total : -1;
}

int web_resource(const char *address, const char *page_url, struct web_page *pg, const char *accept, long max) {
    pg->error[0] = pg->type[0] = 0;
    pg->status = 0; pg->body = 0; pg->body_len = pg->len = 0; pg->stopped = 0;
    free(pg->unpacked); pg->unpacked = 0;
    stopping = 0;
    if (max > WEB_PAGE_MAX) max = WEB_PAGE_MAX;
    if (!pg->data && !(pg->data = malloc(WEB_PAGE_MAX))) { snprintf(pg->error, sizeof pg->error, "Not enough memory."); return -1; }
    struct web_url u, page;
    if (!web_parse_url(address, &u)) { snprintf(pg->error, sizeof pg->error, "Not an address."); return -1; }
    int first_party = 0;
    if (page_url && web_parse_url(page_url, &page)) {              /* the same site (or a part of it)? */
        size_t a = strlen(u.host), b = strlen(page.host);
        const char *dot = strchr(page.host, '.');
        const char *site = dot && strchr(dot + 1, '.') ? dot + 1 : page.host;   /* www.cnn.com -> cnn.com */
        size_t sl = strlen(site);
        first_party = !strcmp(u.host, page.host) || (a >= sl && !strcmp(u.host + a - sl, site) && (a == sl || u.host[a - sl - 1] == '.'));
        (void)b;
    }
    for (int hop = 0; hop < 4; hop++) {
        web_url_text(&u, pg->url, sizeof pg->url);                 /* (Ed10 V9: who answered, even if it goes wrong) */
        pg->status = 0; pg->body = 0; pg->body_len = 0; pg->type[0] = 0;
        for (int attempt = 0; attempt < 2; attempt++) {
            int reused;
            struct conn *c = pool_conn(&u, pg, &reused);
            if (!c) {
                if (stopping) { pg->stopped = 1; snprintf(pg->error, sizeof pg->error, "Stopped."); }   /* (Ed11 V3: so it's tried again later) */
                return -1;
            }
            static char req[12288];
            int n = request(req, sizeof req, &u, 0, 1, first_party, accept, page_url);
            if (n < 0) { snprintf(pg->error, sizeof pg->error, "The address and cookies are too long."); return -1; }
            int keep;
            long len = -1;
            if (conn_write(c, req, n) >= 0) len = read_answer(c, pg, max, &keep);
            if (len < 0) {
                close_conn(c);
                if (stopping) { pg->stopped = 1; snprintf(pg->error, sizeof pg->error, "Stopped."); return -1; }
                if (reused) continue;                              /* an old connection the site had closed: once more */
                snprintf(pg->error, sizeof pg->error, "No answer.");
                return -1;
            }
            if (!keep) close_conn(c);
            pg->len = len;
            char *body = strstr(pg->data, "\r\n\r\n");
            if (!body) return -1;
            char *hdr_end = body;
            body += 4;
            const char *sp = strchr(pg->data, ' ');
            pg->status = sp ? atoi(sp + 1) : 0;
            header(pg->data, hdr_end, "Content-Type", pg->type, sizeof pg->type);
            if (first_party && !web_no_cookies) take_cookies(&u, pg->data, hdr_end);
            pg->body = body;
            pg->body_len = len - (body - pg->data);
            char te[40] = "";
            if (header(pg->data, hdr_end, "Transfer-Encoding", te, sizeof te) && starts_ci(te, "chunked"))
                pg->body_len = unchunk(pg->body, pg->body_len);
            if (unpack(pg, hdr_end) < 0) return -1;
            char loc[1100];
            if (pg->status >= 300 && pg->status < 400 && !web_stay && header(pg->data, hdr_end, "Location", loc, sizeof loc)) {
                char cur[1100], next[1100];
                web_url_text(&u, cur, sizeof cur);
                struct web_url was = u;
                if (!web_resolve(cur, loc, next, sizeof next) || !web_parse_url(next, &u)) return -1;
                if (!web_same_origin(&was, &u)) web_extra = 0;      /* (a script's own headers are for the site it asked) */
                break;                                             /* the next hop */
            }
            web_url_text(&u, pg->url, sizeof pg->url);
            return pg->status >= 200 && pg->status < 300 ? 0 : -1;
        }
    }
    return -1;
}
