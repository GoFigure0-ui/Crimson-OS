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
        u->host[n++] = lc(*s++);
    u->host[n] = 0;
    if (!n) return 0;
    if (*s == ':') { s++; u->port = (int)strtol(s, (char **)&s, 10); if (u->port <= 0 || u->port > 65535) return 0; }
    n = 0;
    if (*s != '/') u->path[n++] = '/';
    while (*s && *s != '#' && n < (int)sizeof u->path - 1) {
        if (*s == ' ') { if (n + 3 >= (int)sizeof u->path) break; u->path[n++] = '%'; u->path[n++] = '2'; u->path[n++] = '0'; s++; }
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

/* ---------- One connection, plain or encrypted ---------- */
static int sock = -1;
int (*web_poll)(void);
static int stopping;

/* Waits for data in short steps (up to 20 s), asking web_poll() in between
   whether to stop. -31 = nothing came; -1000 = stopped. */
static long recv_some(void *buf, long len) {
    for (long waited = 0; ; waited += 100) {
        long n = net_recv(sock, buf, len, 100);
        if (n != -31) return n;
        if (web_poll && web_poll()) { stopping = 1; return -1000; }
        if (waited >= 20000) return -31;
    }
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len) {
    (void)ctx;
    long n = net_send(sock, buf, (long)len);
    return n < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : (int)n;
}
static int bio_recv(void *ctx, unsigned char *buf, size_t len) {
    (void)ctx;
    long n = recv_some(buf, (long)len);
    if (n == -31) return MBEDTLS_ERR_SSL_TIMEOUT;
    if (n < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    return (int)n;                                  /* 0: the other side closed */
}

static mbedtls_ssl_context ssl;
static mbedtls_ssl_config conf;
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

/* Opens the connection (and the encryption, for https). 0 = ready. */
static int open_conn(const struct web_url *u, int *encrypted, struct web_page *pg) {
    *encrypted = 0;
    sock = net_connect(u->host, u->port);
    if (sock < 0) { snprintf(pg->error, sizeof pg->error, "Couldn't connect to %s: %s.", u->host, error_text(sock)); return -1; }
    if (!u->https) return 0;
    if (tls_setup(pg)) { net_close(sock); return -1; }
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);
    int r = mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (r) { tls_error(pg, "Encryption settings", r); net_close(sock); return -1; }
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);   /* no proof, no page */
    mbedtls_ssl_conf_ca_chain(&conf, &roots, NULL);
    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
    if ((r = mbedtls_ssl_setup(&ssl, &conf)) || (r = mbedtls_ssl_set_hostname(&ssl, u->host))) {
        tls_error(pg, "Encryption set-up", r);
        mbedtls_ssl_free(&ssl); mbedtls_ssl_config_free(&conf);
        net_close(sock);
        return -1;
    }
    mbedtls_ssl_set_bio(&ssl, NULL, bio_send, bio_recv, NULL);
    while ((r = mbedtls_ssl_handshake(&ssl)) != 0) {
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        uint32_t flags = mbedtls_ssl_get_verify_result(&ssl);
        if (flags && flags != (uint32_t)-1) {
            char why[512];
            mbedtls_x509_crt_verify_info(why, sizeof why, "    ", flags);
            snprintf(pg->error, sizeof pg->error, "REFUSED: %s couldn't prove it is who it says:\n%s"
                     "(This is what a fake or broken site looks like, so Crimson OS won't show it.)", u->host, why);
            pg->refused = 1;
        } else tls_error(pg, "The secure connection failed", r);
        mbedtls_ssl_free(&ssl); mbedtls_ssl_config_free(&conf);
        net_close(sock);
        return -1;
    }
    *encrypted = 1;
    /* Who we're talking to, and how. */
    const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(&ssl);
    char subject[160] = "?", issuer[160] = "?";
    if (peer) {
        mbedtls_x509_dn_gets(subject, sizeof subject, &peer->subject);
        mbedtls_x509_dn_gets(issuer, sizeof issuer, &peer->issuer);
    }
    snprintf(pg->secure, sizeof pg->secure, "%s, %s\n  certificate for %s\n  issued by %s",
             mbedtls_ssl_get_version(&ssl), mbedtls_ssl_get_ciphersuite(&ssl), subject, issuer);
    return 0;
}

static long conn_write(int enc, const char *buf, long len) {
    long done = 0;
    while (done < len) {
        int r = enc ? mbedtls_ssl_write(&ssl, (const unsigned char *)buf + done, (size_t)(len - done))
                    : (int)net_send(sock, buf + done, len - done);
        if (enc && (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)) continue;
        if (r <= 0) return -1;
        done += r;
    }
    return done;
}

static long conn_read(int enc, char *buf, long max) {
    if (max > 65536) max = 65536;                   /* (the kernel takes up to 1 MB at a time) */
    for (;;) {
        int r = enc ? mbedtls_ssl_read(&ssl, (unsigned char *)buf, (size_t)max) : (int)recv_some(buf, max);
        if (enc && (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)) continue;
        if (enc && r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
        if (enc && r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
        return r;
    }
}

static void close_conn(int enc) {
    if (enc) { mbedtls_ssl_close_notify(&ssl); mbedtls_ssl_free(&ssl); mbedtls_ssl_config_free(&conf); }
    net_close(sock);
    sock = -1;
}

/* ---------- Pages ---------- */
static void say(void (*note)(const char *), const char *fmt, const char *a) {
    if (!note) return;
    char m[1200];
    snprintf(m, sizeof m, fmt, a);
    note(m);
}

static long get_once(const struct web_url *u, const char *post, struct web_page *pg, void (*note)(const char *)) {
    int enc;
    say(note, u->https ? "Connecting securely to %s...  (Esc stops)" : "Connecting to %s...  (Esc stops)", u->host);
    if (web_poll && web_poll()) { stopping = 1; return -1; }
    if (open_conn(u, &enc, pg)) return -1;
    char req[1800];
    int plen = post ? (int)strlen(post) : 0;
    int n = snprintf(req, sizeof req, "%s %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: CrimsonOS/8 (Browser)\r\n"
                     "Accept: text/html, text/plain, */*\r\nAccept-Language: en\r\nConnection: close\r\n",
                     post ? "POST" : "GET", u->path, u->host);
    if (post) n += snprintf(req + n, sizeof req - (size_t)n, "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: %d\r\n", plen);
    n += snprintf(req + n, sizeof req - (size_t)n, "\r\n");
    if (conn_write(enc, req, n) < 0 || (plen && conn_write(enc, post, plen) < 0)) {
        snprintf(pg->error, sizeof pg->error, "Couldn't send the request."); close_conn(enc); return -1;
    }
    say(note, "Waiting for %s...  (Esc stops)", u->host);
    long total = 0, told = 0, told_at = uptime_ms();
    for (;;) {
        if (total >= WEB_PAGE_MAX - 1) break;                       /* only the first 4 MB is kept */
        if (web_poll && web_poll()) { stopping = 1; close_conn(enc); return -1; }
        if (note && total - told >= 32768 && uptime_ms() - told_at >= 300) {
            char m[300];
            snprintf(m, sizeof m, "Getting %s: %ld KB so far...  (Esc stops)", u->host, total / 1024);
            note(m);
            told = total; told_at = uptime_ms();
        }
        long r = conn_read(enc, pg->data + total, WEB_PAGE_MAX - 1 - total);
        if (r == 0) break;
        if (r < 0) {
            if (stopping) { close_conn(enc); return -1; }
            if (!total) { snprintf(pg->error, sizeof pg->error, "No answer came from %s.", u->host); close_conn(enc); return -1; }
            break;
        }
        total += r;
    }
    close_conn(enc);
    pg->data[total] = 0;
    return total;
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

int web_get(const char *address, struct web_page *pg, void (*note)(const char *)) { return web_send(address, 0, pg, note); }

int web_send(const char *address, const char *post, struct web_page *pg, void (*note)(const char *)) {
    pg->error[0] = pg->secure[0] = pg->type[0] = 0;
    pg->status = 0; pg->refused = 0; pg->stopped = 0; pg->body = 0; pg->body_len = pg->len = 0;
    stopping = 0;
    if (!pg->data && !(pg->data = malloc(WEB_PAGE_MAX))) { snprintf(pg->error, sizeof pg->error, "Not enough memory."); return -1; }
    struct web_url u;
    if (!web_parse_url(address, &u)) { snprintf(pg->error, sizeof pg->error, "That doesn't look like a web address."); return -1; }
    long start = uptime_ms();
    for (int hop = 0; hop < 6; hop++) {
        web_url_text(&u, pg->url, sizeof pg->url);
        pg->secure[0] = 0;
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
        char loc[1100] = "", next[1100];
        if (pg->status >= 300 && pg->status < 400 && header(pg->data, hdr_end, "Location", loc, sizeof loc)) {
            if (hop == 5) break;
            if (!web_resolve(pg->url, loc, next, sizeof next) || !web_parse_url(next, &u)) {
                snprintf(pg->error, sizeof pg->error, "The page moved to %s, which can't be followed.", loc);
                return -1;
            }
            say(note, "Moved to %s", next);
            post = 0;                                           /* a form's answer is fetched plainly */
            continue;
        }
        pg->body = body;
        pg->body_len = len - (body - pg->data);
        char te[40] = "";
        if (header(pg->data, hdr_end, "Transfer-Encoding", te, sizeof te) && starts_ci(te, "chunked"))
            pg->body_len = unchunk(pg->body, pg->body_len);
        pg->ms = uptime_ms() - start;
        return 0;
    }
    snprintf(pg->error, sizeof pg->error, "The page kept moving; gave up.");
    return -1;
}
