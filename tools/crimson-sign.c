/* crimson-sign.c — makes Crimson OS program packages, on the Mac (Ed8 V7).

     crimson-sign key   <secret-file> <public-file>
         Makes the Crimson OS signing key: 32 random bytes (the secret; keep
         it to yourself, never in git) and the public key that goes into
         the kernel (hex). Won't overwrite a secret that's already there.
     crimson-sign pack  <program> <name> <windowed 0|1> <publisher> <about> <out.crimson> [secret-file]
         Packs a program. With the secret it's signed; without, it isn't.
     crimson-sign check <file.crimson> <public-file>
         Says what a package is and whether the Crimson OS key signed it.

   The signing itself is ed25519.c, the same code the kernel checks with. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include "ed25519.h"
#include "package.h"

static int die(const char *m) { fprintf(stderr, "crimson-sign: %s\n", m); return 1; }

static unsigned char *slurp(const char *path, long *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    *len = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)*len + 1);
    if (b && fread(b, 1, (size_t)*len, f) != (size_t)*len) { free(b); b = 0; }
    fclose(f);
    return b;
}

static int read_secret(const char *path, uint8_t seed[32]) {
    long n;
    unsigned char *b = slurp(path, &n);
    if (!b || n != 32) { free(b); return 0; }
    memcpy(seed, b, 32);
    free(b);
    return 1;
}

static int read_public(const char *path, uint8_t key[32]) {
    long n;
    unsigned char *b = slurp(path, &n);
    if (!b) return 0;
    int ok = n >= 64;
    for (int i = 0; ok && i < 32; i++) {
        unsigned v;
        if (sscanf((char *)b + 2 * i, "%2x", &v) != 1) ok = 0;
        key[i] = (uint8_t)v;
    }
    free(b);
    return ok;
}

static void hex(FILE *f, const uint8_t *b, int n) { for (int i = 0; i < n; i++) fprintf(f, "%02x", b[i]); }

static int make_key(const char *secret, const char *pub) {
    struct stat st;
    if (stat(secret, &st) == 0) return die("there's already a secret key there; not replacing it (that would orphan every program signed with it)");
    uint8_t seed[32], key[32];
    int r = open("/dev/urandom", O_RDONLY);
    if (r < 0 || read(r, seed, 32) != 32) return die("couldn't read /dev/urandom");
    close(r);
    int fd = open(secret, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0 || write(fd, seed, 32) != 32) return die("couldn't write the secret key");
    close(fd);
    ed25519_public_key(seed, key);
    FILE *f = fopen(pub, "w");
    if (!f) return die("couldn't write the public key");
    hex(f, key, 32);
    fputc('\n', f);
    fclose(f);
    printf("Secret key: %s (only on this Mac; keep it private)\nPublic key: %s = ", secret, pub);
    hex(stdout, key, 32);
    printf("\n");
    return 0;
}

static int valid_name(const char *n) {
    size_t l = strlen(n);
    if (!l || l > 30) return 0;
    for (const char *c = n; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '_')) return 0;
    return 1;
}

static int pack(int argc, char **argv) {
    if (argc < 8) return die("usage: crimson-sign pack <program> <name> <windowed 0|1> <publisher> <about> <out.crimson> [secret-file]");
    long n;
    unsigned char *elf = slurp(argv[2], &n);
    if (!elf) return die("can't read the program");
    bool windows = n >= 2 && elf[0] == 'M' && elf[1] == 'Z';     /* (Ed9 V3) a Windows .exe */
    if (!windows && (n < 4 || memcmp(elf, "\x7f" "ELF", 4))) return die("that isn't a program (an ELF file or a Windows .exe)");
    if (n + PACKAGE_HEADER > (long)PACKAGE_MAX) return die("the program is too big (16 MB at most)");
    if (!valid_name(argv[3])) return die("names are 1-30 of a-z, 0-9, '-' and '_'");
    struct package h;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, PACKAGE_MAGIC, 8);
    h.header_size = PACKAGE_HEADER;
    h.program_size = (uint32_t)n;
    strncpy(h.name, argv[3], sizeof h.name - 1);
    h.windowed = argv[4][0] == '1';
    h.format = windows ? PKG_WINDOWS : PKG_ELF;
    strncpy(h.publisher, argv[5], sizeof h.publisher - 1);
    strncpy(h.about, argv[6], sizeof h.about - 1);
    unsigned char *file = malloc((size_t)n + PACKAGE_HEADER);
    if (!file) return die("out of memory");
    uint8_t seed[32];
    int sign = argc > 8;
    if (sign) {
        if (!read_secret(argv[8], seed)) return die("can't read the secret key (32 bytes)");
        ed25519_public_key(seed, h.key);
    }
    memcpy(file, &h, sizeof h);
    memcpy(file + PACKAGE_HEADER, elf, (size_t)n);
    if (sign) {
        uint8_t sig[64];
        ed25519_sign(seed, file, (size_t)n + PACKAGE_HEADER, sig);    /* (signature bytes are 0 here) */
        memcpy(((struct package *)file)->signature, sig, 64);
        memset(seed, 0, sizeof seed);
    }
    FILE *f = fopen(argv[7], "wb");
    if (!f || fwrite(file, 1, (size_t)n + PACKAGE_HEADER, f) != (size_t)n + PACKAGE_HEADER) return die("can't write the package");
    fclose(f);
    printf("%s: %s, %ld KB, %s\n", argv[7], h.name, (n + PACKAGE_HEADER + 1023) / 1024, sign ? "signed" : "NOT signed");
    return 0;
}

static int check(int argc, char **argv) {
    if (argc < 4) return die("usage: crimson-sign check <file.crimson> <public-file>");
    long n;
    unsigned char *file = slurp(argv[2], &n);
    uint8_t crimson[32];
    if (!file) return die("can't read it");
    if (!read_public(argv[3], crimson)) return die("can't read the public key");
    struct package h;
    if (n < PACKAGE_HEADER) return die("too short to be a package");
    memcpy(&h, file, sizeof h);
    if (memcmp(h.magic, PACKAGE_MAGIC, 8) || h.header_size != PACKAGE_HEADER || (long)h.program_size != n - PACKAGE_HEADER)
        return die("not a Crimson OS package (or damaged)");
    h.name[31] = h.publisher[63] = h.about[255] = 0;
    printf("%s (%s), from %s: %s\n", h.name, h.windowed ? "window" : "terminal", h.publisher, h.about);
    static const uint8_t zero[32];
    if (!memcmp(h.key, zero, 32)) { printf("NOT signed\n"); return 0; }
    struct ed25519_check c;
    ed25519_check_start(&c, h.signature, h.key);
    memset(((struct package *)file)->signature, 0, 64);
    ed25519_check_add(&c, file, (size_t)n);
    int ok = ed25519_check_done(&c);
    if (!ok) printf("BROKEN signature: changed since it was signed\n");
    else if (memcmp(h.key, crimson, 32)) printf("signed, but not with the Crimson OS key\n");
    else printf("signed with the Crimson OS key\n");
    return ok ? 0 : 2;
}

int main(int argc, char **argv) {
    if (argc >= 4 && !strcmp(argv[1], "key")) return make_key(argv[2], argv[3]);
    if (argc >= 2 && !strcmp(argv[1], "pack")) return pack(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "check")) return check(argc, argv);
    return die("usage: crimson-sign key|pack|check ... (see tools/crimson-sign.c)");
}
