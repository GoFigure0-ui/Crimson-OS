/* fetch.c — web pages, plain (http) or encrypted (https) (Edition 8 V4).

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
#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"
#include "psa/crypto.h"
#include "cacerts.h"

#define PAGE_MAX (4L << 20)

struct url { char host[256]; int port; char path[1024]; int https; };

static int starts(const char *s, const char *p) { while (*p) if (*s++ != *p++) return 0; return 1; }
static char lc(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static int starts_ci(const char *s, const char *p) { while (*p) if (lc(*s++) != lc(*p++)) return 0; return 1; }

static int parse_url(const char *s, struct url *u) {
    memset(u, 0, sizeof *u);
    u->port = 80;
    if (starts(s, "https://")) { u->https = 1; u->port = 443; s += 8; }
    else if (starts(s, "http://")) s += 7;
    int n = 0;
    while (*s && *s != '/' && *s != ':' && *s != '?' && n < (int)sizeof u->host - 1) u->host[n++] = *s++;
    u->host[n] = 0;
    if (!n) return 0;
    if (*s == ':') { s++; u->port = (int)strtol(s, (char **)&s, 10); if (u->port <= 0 || u->port > 65535) return 0; }
    n = 0;
    if (*s != '/') u->path[n++] = '/';
    while (*s && n < (int)sizeof u->path - 1) u->path[n++] = *s++;
    u->path[n] = 0;
    return 1;
}

/* ---------- One connection, plain or encrypted ---------- */
static int sock = -1;

static int bio_send(void *ctx, const unsigned char *buf, size_t len) {
    (void)ctx;
    long n = net_send(sock, buf, (long)len);
    return n < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : (int)n;
}
static int bio_recv(void *ctx, unsigned char *buf, size_t len) {
    (void)ctx;
    long n = net_recv(sock, buf, (long)len, 20000);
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

/* Once: the random-number generator and the trusted roots. 0 = ready. */
static int tls_setup(void) {
    if (tls_ready) return 0;
    char err[160];
    if (psa_crypto_init() != PSA_SUCCESS) { print("Couldn't start the encryption library.\n"); return -1; }
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    int r = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char *)"Crimson OS fetch", 16);
    if (r) {
        print("No good source of random numbers on this computer, so https is off for safety.\n");
        return -1;
    }
    mbedtls_x509_crt_init(&roots);
    r = mbedtls_x509_crt_parse(&roots, (const unsigned char *)ca_bundle, sizeof ca_bundle);
    if (r < 0) { mbedtls_strerror(r, err, sizeof err); printf("Couldn't read the trusted certificates: %s\n", err); return -1; }
    tls_ready = 1;
    return 0;
}

static void say_tls_error(const char *what, int r) {
    char err[160];
    mbedtls_strerror(r, err, sizeof err);
    printf("%s: %s\n", what, err);
}

/* Opens the connection (and the encryption, for https). 0 = ready. */
static int open_conn(const struct url *u, int *encrypted) {
    *encrypted = 0;
    sock = net_connect(u->host, u->port);
    if (sock < 0) { printf("Couldn't connect to %s: %s.\n", u->host, error_text(sock)); return -1; }
    if (!u->https) return 0;
    if (tls_setup()) { net_close(sock); return -1; }
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);
    int r = mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (r) { say_tls_error("Encryption settings", r); net_close(sock); return -1; }
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);   /* no proof, no page */
    mbedtls_ssl_conf_ca_chain(&conf, &roots, NULL);
    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
    if ((r = mbedtls_ssl_setup(&ssl, &conf)) || (r = mbedtls_ssl_set_hostname(&ssl, u->host))) {
        say_tls_error("Encryption set-up", r); net_close(sock); return -1;
    }
    mbedtls_ssl_set_bio(&ssl, NULL, bio_send, bio_recv, NULL);
    while ((r = mbedtls_ssl_handshake(&ssl)) != 0) {
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        uint32_t flags = mbedtls_ssl_get_verify_result(&ssl);
        if (flags && flags != (uint32_t)-1) {
            char why[512];
            mbedtls_x509_crt_verify_info(why, sizeof why, "    ", flags);
            printf("REFUSED: %s couldn't prove it is who it says:\n%s", u->host, why);
            print("(This is what a fake or broken site looks like, so Crimson OS won't show it.)\n");
        } else say_tls_error("The secure connection failed", r);
        mbedtls_ssl_free(&ssl); mbedtls_ssl_config_free(&conf);
        net_close(sock);
        return -1;
    }
    *encrypted = 1;
    /* Who we're talking to, and how. */
    const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(&ssl);
    char subject[256] = "?", issuer[256] = "?";
    if (peer) {
        mbedtls_x509_dn_gets(subject, sizeof subject, &peer->subject);
        mbedtls_x509_dn_gets(issuer, sizeof issuer, &peer->issuer);
    }
    printf("Secure: %s, %s\n  certificate for %s\n  issued by %s\n",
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
        int r = enc ? mbedtls_ssl_read(&ssl, (unsigned char *)buf, (size_t)max) : (int)net_recv(sock, buf, max, 20000);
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
static char *page;

static long get(const struct url *u) {
    int enc;
    if (open_conn(u, &enc)) return -1;
    char req[1600];
    int n = snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: CrimsonOS/8 (fetch)\r\n"
                     "Accept: text/html, text/plain, */*\r\nConnection: close\r\n\r\n", u->path, u->host);
    if (conn_write(enc, req, n) < 0) { print("Couldn't send the request.\n"); close_conn(enc); return -1; }
    long total = 0;
    for (;;) {
        if (total >= PAGE_MAX - 1) { print("(the page is bigger than 4 MB: only the start was kept)\n"); break; }
        long r = conn_read(enc, page + total, PAGE_MAX - 1 - total);
        if (r == 0) break;
        if (r < 0) { if (!total) { print("No answer came.\n"); close_conn(enc); return -1; } break; }
        total += r;
    }
    close_conn(enc);
    page[total] = 0;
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

/* A few common UTF-8 characters, in plain ASCII. */
static const char *utf8(const unsigned char *s, int *len) {
    static const struct { unsigned char b[3]; const char *a; } map[] = {
        { { 0xE2, 0x80, 0x99 }, "'" }, { { 0xE2, 0x80, 0x98 }, "'" }, { { 0xE2, 0x80, 0x9C }, "\"" },
        { { 0xE2, 0x80, 0x9D }, "\"" }, { { 0xE2, 0x80, 0x93 }, "-" }, { { 0xE2, 0x80, 0x94 }, "-" },
        { { 0xE2, 0x80, 0xA6 }, "..." }, { { 0xC2, 0xA0, 0 }, " " }, { { 0xC2, 0xA9, 0 }, "(c)" } };
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++) {
        int n = map[i].b[2] ? 3 : 2;
        if (s[0] == map[i].b[0] && s[1] == map[i].b[1] && (n == 2 || s[2] == map[i].b[2])) { *len = n; return map[i].a; }
    }
    *len = (s[0] & 0xE0) == 0xC0 ? 2 : (s[0] & 0xF0) == 0xE0 ? 3 : (s[0] & 0xF8) == 0xF0 ? 4 : 1;
    return "?";
}

/* HTML as plain text: tags dropped (block ones start new lines), scripts
   and styles skipped, &amp; and friends decoded, spaces squeezed. */
static void print_html(const char *s, const char *end, int lines) {
    int col = 0, shown = 0, blank = 1, space = 0;
    static const char *const block[] = { "p", "br", "div", "h1", "h2", "h3", "h4", "h5", "h6", "li", "tr", "title",
        "ul", "ol", "table", "pre", "hr", "blockquote", "section", "article", "header", "footer", "nav", "main" };
    while (s < end && shown < lines) {
        if (*s == '<') {
            const char *t = s + 1;
            int closing = *t == '/';
            if (closing) t++;
            char tag[12]; int k = 0;
            while (t < end && k < 11 && ((*t >= 'a' && *t <= 'z') || (*t >= 'A' && *t <= 'Z') || (*t >= '0' && *t <= '9'))) tag[k++] = lc(*t++);
            tag[k] = 0;
            if (!closing && (!strcmp(tag, "script") || !strcmp(tag, "style") || !strcmp(tag, "svg") || !strcmp(tag, "noscript"))) {
                char close[16];
                snprintf(close, sizeof close, "</%s", tag);
                while (s < end && !starts_ci(s, close)) s++;
            }
            while (s < end && *s != '>') s++;
            if (s < end) s++;
            for (unsigned b = 0; b < sizeof block / sizeof block[0]; b++)
                if (!strcmp(tag, block[b])) {
                    if (col) { print_char('\n'); col = 0; shown++; blank = 0; }
                    else if (!blank && (tag[0] == 'p' || tag[0] == 'h')) { print_char('\n'); shown++; blank = 1; }
                    space = 0;
                    if (!strcmp(tag, "li") && !closing) { print("  - "); col = 4; }
                    break;
                }
            continue;
        }
        char c = *s;
        const char *rep = 0;
        int adv = 1;
        if (c == '&') {
            static const struct { const char *e; const char *c; } ent[] = {
                { "&amp;", "&" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" }, { "&#39;", "'" },
                { "&apos;", "'" }, { "&nbsp;", " " }, { "&#x27;", "'" }, { "&mdash;", "-" }, { "&ndash;", "-" },
                { "&rsquo;", "'" }, { "&lsquo;", "'" }, { "&ldquo;", "\"" }, { "&rdquo;", "\"" }, { "&hellip;", "..." } };
            for (unsigned e = 0; e < sizeof ent / sizeof ent[0]; e++)
                if (starts_ci(s, ent[e].e)) { rep = ent[e].c; adv = (int)strlen(ent[e].e); break; }
        } else if ((unsigned char)c >= 0x80) rep = utf8((const unsigned char *)s, &adv);
        s += adv;
        if (!rep && (c == '\r' || c == '\n' || c == '\t' || c == ' ')) { space = col > 0; continue; }
        if (!rep && (unsigned char)c < 32) continue;
        if (rep && rep[0] == ' ' && !rep[1]) { space = col > 0; continue; }
        if (space) { if (col >= 76) { print_char('\n'); col = 0; shown++; } else { print_char(' '); col++; } space = 0; }
        if (rep) { print(rep); col += (int)strlen(rep); }
        else { print_char(c); col++; }
        blank = 0;
    }
    if (col) print_char('\n');
    if (shown >= lines) print("[...more: save the whole page with  fetch <address> <file>]\n");
}

int main(int argc, char **argv) {
    if (argc < 2) {
        print("usage: fetch <address> [file]   e.g. fetch info.cern.ch, fetch https://www.cnn.com\n"
              "Shows a web page as text, or saves it into the file.\n");
        return 0;
    }
    struct url u;
    if (!parse_url(argv[1], &u)) { print("That doesn't look like a web address.\n"); return 1; }
    page = malloc(PAGE_MAX);
    if (!page) { print("Not enough memory.\n"); return 1; }
    for (int hop = 0; hop < 5; hop++) {
        long start = uptime_ms();
        long len = get(&u);
        if (len < 0) return 1;
        char *body = strstr(page, "\r\n\r\n");
        if (!body) { print("That didn't look like a web page (no HTTP answer).\n"); return 1; }
        char *hdr_end = body;
        body += 4;
        int status = 0;
        const char *sp = strchr(page, ' ');
        if (sp) status = atoi(sp + 1);
        char type[100] = "", loc[1100] = "";
        header(page, hdr_end, "Content-Type", type, sizeof type);
        if (status >= 300 && status < 400 && header(page, hdr_end, "Location", loc, sizeof loc)) {
            printf("(moved to %s)\n", loc);
            struct url next;
            if (loc[0] == '/') { next = u; strncpy(next.path, loc, sizeof next.path - 1); }
            else if (!parse_url(loc, &next)) { print("Couldn't follow that.\n"); return 1; }
            u = next;
            continue;
        }
        long blen = len - (body - page);
        printf("From %s: %d%s, %ld bytes%s%s in %ld ms\n", u.host, status, status == 200 ? " OK" : "", blen,
               type[0] ? ", " : "", type, uptime_ms() - start);
        if (argc > 2) {
            long r = file_write(argv[2], body, blen);
            if (r < 0) { printf("Couldn't save it: %s\n", error_text(r)); return 1; }
            printf("Saved it in %s.\n", argv[2]);
        } else {
            print_char('\n');
            if (starts_ci(type, "text/html") || !type[0]) print_html(body, page + len, 60);
            else if (starts_ci(type, "text/")) { int lines = 0; for (char *c = body; c < page + len && lines < 60; c++) { if (*c != '\r') print_char(*c); if (*c == '\n') lines++; } }
            else print("(it isn't text: save it with  fetch <address> <file>)\n");
        }
        return 0;
    }
    print("Too many moves; giving up.\n");
    return 1;
}
