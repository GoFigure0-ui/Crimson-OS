/* programs.c — installing downloaded programs (Edition 8 V7); see programs.h. */
#include <stdint.h>
#include <stddef.h>
#include "programs.h"
#include "package.h"
#include "ed25519.h"
#include "signing.h"
#include "security.h"
#include "process.h"
#include "shell.h"
#include "fs.h"
#include "pmm.h"
#include "wm.h"
#include "console.h"
#include "thread.h"
#include "string.h"
#include "heap.h"
#include "apps/build/crimson_key.h"        /* crimson_key[32]: the Crimson OS public key (keys/) */

#define DIR   "/system/programs"
#define LIST  DIR "/list"
#define MAX_INSTALLED 64

static struct installed list[MAX_INSTALLED];
static int count;
static bool loaded;
static struct mutex lock = MUTEX_INIT;

static const char *const trust_names[] = { "signed", "full", "mild", "net", "strict" };
const char *programs_trust_name(int t) { return t >= 0 && t <= TRUST_STRICT ? trust_names[t] : "?"; }

static char windows_reason[100];       /* (Ed9 V3) why the last .exe can't run */
static struct installed last_installed;  /* (Ed9 V3) the one just installed, for the shell's message */

const char *programs_error(int code) {
    switch (code) {
    case PROG_WINDOWS_CANT: return windows_reason[0] ? windows_reason : "it's a Windows program Crimson can't run";
    case PROG_CANCELLED:   return "not installed: you said no";
    case PROG_NOT_PACKAGE: return "that isn't a Crimson OS program (or it's damaged)";
    case PROG_BROKEN_SIG:  return "its signature doesn't match: it was changed after it was signed";
    case PROG_NAME_TAKEN:  return "Crimson OS already has a command or program by that name";
    case PROG_SAFE_MODE:   return "safe mode installs and runs only programs signed by Crimson OS";
    case PROG_FULL:        return "too many programs are installed";
    case PROG_NO_ROOM:     return "it couldn't be saved";
    case PROG_NOT_FOUND:   return "no installed program has that name";
    }
    return "it didn't work";
}

/* ---------- A little text building (the kernel has no printf) ---------- */
struct text { char *b; size_t n, max; };
static void put(struct text *t, const char *s) { while (*s && t->n < t->max - 1) t->b[t->n++] = *s++; t->b[t->n] = 0; }
static void put_n(struct text *t, const char *s, size_t k) { for (size_t i = 0; i < k && s[i] && t->n < t->max - 1; i++) t->b[t->n++] = s[i]; t->b[t->n] = 0; }
static void put_num(struct text *t, uint32_t v) {
    char d[12]; int k = 0;
    do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k && t->n < t->max - 1) t->b[t->n++] = d[--k];
    t->b[t->n] = 0;
}
static void put_hex(struct text *t, const uint8_t *b, int n) {
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < n && t->n < t->max - 2; i++) { t->b[t->n++] = hx[b[i] >> 4]; t->b[t->n++] = hx[b[i] & 15]; }
    t->b[t->n] = 0;
}
/* Copies a header string (which may lack its ending 0), keeping only plain printable characters. */
static void clean(char *out, const char *in, size_t max) {
    size_t n = 0;
    for (size_t i = 0; i < max - 1 && in[i]; i++) out[n++] = (in[i] >= ' ' && in[i] <= '~' && in[i] != '\t') ? in[i] : ' ';
    out[n] = 0;
}

/* ---------- The list of installed programs (/system/programs/list) ----------
   One line each: name, trust, windowed, size, SHA-256, publisher, about,
   separated by tabs. */
static int unhex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

static bool save_list(void);
static void load_list(void) {
    if (loaded) return;
    loaded = true;
    count = 0;
    uint64_t size;
    if (fs_size(LIST, &size) != FS_OK || size == 0 || size > 256 * 1024) return;
    char *b = kmalloc((size_t)size + 1);
    if (!b) return;
    size_t got = 0;
    if (fs_read(LIST, 0, b, (size_t)size, &got) != FS_OK) { kfree(b); return; }
    b[got] = 0;
    /* (Ed9 V3.2) Is this the list Crimson OS itself wrote? */
    bool signed_ok = security_trust_ok(LIST, b, got);
    for (char *line = b; *line && count < MAX_INSTALLED; ) {
        char *end = line;
        while (*end && *end != '\n') end++;
        char save = *end;
        *end = 0;
        char *f[7];
        int nf = 0;
        f[nf++] = line;
        for (char *c = line; *c && nf < 7; c++) if (*c == '\t') { *c = 0; f[nf++] = c + 1; }
        if (nf == 7) {
            struct installed *e = &list[count];
            memset(e, 0, sizeof *e);
            clean(e->name, f[0], sizeof e->name);
            e->trust = TRUST_STRICT;
            for (int t = 0; t <= TRUST_STRICT; t++) if (!strcmp(f[1], trust_names[t])) e->trust = (uint8_t)t;
            e->windowed = f[2][0] == '1';
            for (char *c = f[3]; *c >= '0' && *c <= '9'; c++) e->size = e->size * 10 + (uint32_t)(*c - '0');
            for (int i = 0; i < 32 && f[4][2 * i] && f[4][2 * i + 1]; i++) e->sha[i] = (uint8_t)(unhex(f[4][2 * i]) << 4 | unhex(f[4][2 * i + 1]));
            clean(e->publisher, f[5], sizeof e->publisher);
            clean(e->about, f[6], sizeof e->about);
            if (e->name[0]) count++;
        }
        *end = save;
        line = *end ? end + 1 : end;
    }
    kfree(b);
    if (!signed_ok && count) {
        /* Changed from outside (or a new machine key): nothing in it gets
           more trust than a sandbox. Signed programs are checked by their
           own signature each start anyway. */
        int lowered = 0;
        for (int i = 0; i < count; i++) if (list[i].trust == TRUST_FULL) { list[i].trust = TRUST_MILD; lowered++; }
        if (security_key_new()) {
            if (lowered) {
                kprint("Crimson OS now signs its list of installed programs. ");
                kprint_dec((uint32_t)lowered);
                kprint(lowered == 1 ? " program you trusted fully is" : " programs you trusted fully are");
                kprint(" in the mild sandbox until you say 'trust <name> full' again.\n");
            }
            security_log("crimson", "the installed programs list was signed for the first time", true);
        } else {
            uint8_t c = console_get_color();
            console_set_color(0x0C);
            kprint("WARNING: the list of installed programs was changed outside Crimson OS. ");
            kprint("Nothing in it is trusted beyond a sandbox; check 'installed'.\n");
            console_set_color(c);
            security_alert("crimson", "the installed programs list was changed outside Crimson OS (trust lowered)");
        }
        save_list();                             /* signed again, as it now is */
    }
}

/* (Ed9 V3.2) At start: check the list now, so a warning is seen. */
void programs_boot_check(void) {
    mutex_lock(&lock);
    loaded = false;
    load_list();
    mutex_unlock(&lock);
}

static bool save_list(void) {
    size_t max = (size_t)count * 400 + 16;
    char *b = kmalloc(max);
    if (!b) return false;
    struct text t = { b, 0, max };
    b[0] = 0;
    for (int i = 0; i < count; i++) {
        struct installed *e = &list[i];
        put(&t, e->name); put(&t, "\t"); put(&t, trust_names[e->trust]); put(&t, "\t");
        put(&t, e->windowed ? "1" : "0"); put(&t, "\t"); put_num(&t, e->size); put(&t, "\t");
        put_hex(&t, e->sha, 32); put(&t, "\t"); put(&t, e->publisher); put(&t, "\t"); put(&t, e->about); put(&t, "\n");
    }
    struct fs_stat st;
    if (fs_stat("/system", &st) != FS_OK) fs_mkdir("/system");
    if (fs_stat(DIR, &st) != FS_OK) fs_mkdir(DIR);
    bool ok = fs_write(LIST, b, t.n) == FS_OK;
    if (ok) security_trust_sign(LIST, b, t.n);           /* (Ed9 V3.2) */
    kfree(b);
    fs_sync();
    return ok;
}

static int find(const char *name) {
    for (int i = 0; i < count; i++) if (!strcmp(list[i].name, name)) return i;
    return -1;
}

int programs_count(void) {
    mutex_lock(&lock);
    load_list();
    int n = count;
    mutex_unlock(&lock);
    return n;
}

bool programs_get(int i, struct installed *out) {
    mutex_lock(&lock);
    load_list();
    bool ok = i >= 0 && i < count;
    if (ok) *out = list[i];
    mutex_unlock(&lock);
    return ok;
}

bool programs_find(const char *name, struct installed *out) {
    mutex_lock(&lock);
    load_list();
    int i = find(name);
    if (i >= 0) *out = list[i];
    mutex_unlock(&lock);
    return i >= 0;
}

/* ---------- Reading and checking a package ---------- */
struct pkg { uint32_t pages, npages; uint8_t *data; uint32_t size; struct package h; };
enum { P_SIGNED, P_UNSIGNED, P_OTHER_KEY, P_BROKEN, P_BAD };

static void pkg_free(struct pkg *k) { if (k->pages) pmm_free_pages(k->pages, k->npages); k->pages = 0; }

static int pkg_read(const char *path, struct pkg *k) {
    memset(k, 0, sizeof *k);
    uint64_t size;
    if (fs_size(path, &size) != FS_OK) return PROG_NOT_FOUND;
    if (size < 64 || size > PACKAGE_MAX) return PROG_NOT_PACKAGE;     /* (a bare .exe may be small) */
    k->npages = (uint32_t)((size + PAGE_SIZE - 1) / PAGE_SIZE);
    k->pages = pmm_alloc_pages(k->npages);
    if (!k->pages) return PROG_NO_ROOM;
    k->data = (uint8_t *)(uintptr_t)k->pages;
    k->size = (uint32_t)size;
    for (uint32_t off = 0; off < k->size; ) {
        size_t got = 0;
        uint32_t want = k->size - off > 65536 ? 65536 : k->size - off;
        if (fs_read(path, off, k->data + off, want, &got) != FS_OK || got == 0) { pkg_free(k); return PROG_NOT_PACKAGE; }
        off += (uint32_t)got;
    }
    if (k->size >= sizeof k->h) memcpy(&k->h, k->data, sizeof k->h);   /* (else h stays zero: not a package) */
    return 0;
}

/* ---------- (Ed9 V3) A Windows program, as it came ----------
   A plain .exe has no package header: it gets one here, in memory, made
   by Crimson (so unsigned): its name from the file's name, and a note
   that nobody vouches for it. The installed copy keeps that header. */
static bool is_exe(const struct pkg *k) { return k->size >= 2 && k->data[0] == 'M' && k->data[1] == 'Z'; }

/* "My App+ 2.exe" -> "my-app--2" (a-z, 0-9, '-', '_'; at most 30). */
static void name_from_path(const char *path, char *out) {
    const char *base = path;
    for (const char *c = path; *c; c++) if (*c == '/') base = c + 1;
    size_t len = strlen(base);
    for (size_t i = len; i > 0; i--) if (base[i - 1] == '.') { len = i - 1; break; }   /* drop ".exe" */
    size_t n = 0;
    for (size_t i = 0; i < len && n < 26; i++) {
        char c = base[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        out[n++] = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ? c : '-';
    }
    out[n] = '\0';
    if (!n) memcpy(out, "windows-program", 16);
}

static int wrap_exe(struct pkg *k, const char *path) {
    const char *why = process_windows_check(k->data, k->size);
    if (why) {
        size_t i = 0;
        for (; why[i] && i < sizeof windows_reason - 1; i++) windows_reason[i] = why[i];
        windows_reason[i] = '\0';
        return PROG_WINDOWS_CANT;
    }
    if (k->size > PACKAGE_MAX - PACKAGE_HEADER) return PROG_NOT_PACKAGE;
    uint32_t size = k->size + PACKAGE_HEADER;
    uint32_t npages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    uint32_t pages = pmm_alloc_pages(npages);
    if (!pages) return PROG_NO_ROOM;
    uint8_t *data = (uint8_t *)(uintptr_t)pages;
    struct package h;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, PACKAGE_MAGIC, 8);
    h.header_size = PACKAGE_HEADER;
    h.program_size = k->size;
    name_from_path(path, h.name);
    /* Not one of Crimson's names: add "-win". */
    if (apps_builtin(h.name) || shell_is_command(h.name)) memcpy(h.name + strlen(h.name), "-win", 5);
    memcpy(h.publisher, "unknown", 8);
    struct text t = { h.about, 0, sizeof h.about };
    const char *base = path;
    for (const char *c = path; *c; c++) if (*c == '/') base = c + 1;
    put(&t, "A Windows program, from "); put(&t, base);
    h.format = PKG_WINDOWS;
    /* (Ed9 V6) A Windows program with windows (subsystem 2) is a windowed
       app: it's listed under apps in the sidebar. */
    if (k->size >= 0x40) {
        uint32_t nt = (uint32_t)k->data[0x3C] | (uint32_t)k->data[0x3D] << 8 | (uint32_t)k->data[0x3E] << 16 | (uint32_t)k->data[0x3F] << 24;
        if (nt < k->size && k->size - nt >= 24 + 70) h.windowed = k->data[nt + 24 + 68] == 2 && k->data[nt + 24 + 69] == 0;
    }
    memcpy(data, &h, sizeof h);
    memcpy(data + PACKAGE_HEADER, k->data, k->size);
    pkg_free(k);
    k->pages = pages; k->npages = npages; k->data = data; k->size = size; k->h = h;
    return 0;
}

static bool valid_name(const char *n) {
    size_t l = strlen(n);
    if (!l || l > 30) return false;
    for (const char *c = n; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '_')) return false;
    return true;
}

/* What the package is: P_SIGNED (by the Crimson OS key, and unchanged),
   P_UNSIGNED, P_OTHER_KEY (signed, but not by a key Crimson OS knows),
   P_BROKEN (signed, then changed), P_BAD (not a package). */
static int pkg_check(struct pkg *k) {
    struct package *h = &k->h;
    if (memcmp(h->magic, PACKAGE_MAGIC, 8) || h->header_size != PACKAGE_HEADER ||
        h->program_size != k->size - PACKAGE_HEADER) return P_BAD;
    const uint8_t *elf = k->data + PACKAGE_HEADER;
    if (h->format == PKG_WINDOWS) {                  /* (Ed9 V3) a Windows .exe inside */
        if (process_windows_check(elf, h->program_size)) return P_BAD;
    } else if (h->format != PKG_ELF || h->program_size < 4 ||
               elf[0] != 0x7F || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F') return P_BAD;
    char name[32];
    clean(name, h->name, sizeof name);
    if (!valid_name(name)) return P_BAD;
    static const uint8_t zero[32];
    if (!memcmp(h->key, zero, 32)) return P_UNSIGNED;
    struct package blank = *h;
    memset(blank.signature, 0, 64);
    struct ed25519_check c;
    ed25519_check_start(&c, h->signature, h->key);
    ed25519_check_add(&c, &blank, sizeof blank);
    ed25519_check_add(&c, elf, h->program_size);
    if (!ed25519_check_done(&c)) return P_BROKEN;
    return memcmp(h->key, crimson_key, 32) ? P_OTHER_KEY : P_SIGNED;
}

static void path_of(const char *name, char *out) {
    struct text t = { out, 0, FS_PATH_MAX };
    out[0] = 0;
    put(&t, DIR "/"); put(&t, name); put(&t, ".crimson");
}

/* ---------- Installing ---------- */
int programs_install(const char *path, const char *asked_by) {
    struct pkg k;
    int r = pkg_read(path, &k);
    if (r) return r;
    if (is_exe(&k) && (r = wrap_exe(&k, path)) != 0) {      /* (Ed9 V3) a bare .exe */
        pkg_free(&k);
        if (r == PROG_WINDOWS_CANT) {
            char what[140] = "install a Windows program Crimson can't run: ";
            struct text w = { what, strlen(what), sizeof what };
            put(&w, windows_reason);
            security_log(asked_by, what, false);
        }
        return r;
    }
    int kind = pkg_check(&k);
    if (kind == P_BAD) { pkg_free(&k); return PROG_NOT_PACKAGE; }
    if (kind == P_BROKEN) {
        pkg_free(&k);
        security_log(asked_by, "install a program whose signature doesn't match (refused)", false);
        return PROG_BROKEN_SIG;
    }
    char name[32], publisher[64], about[128];
    clean(name, k.h.name, sizeof name);
    clean(publisher, k.h.publisher, sizeof publisher);
    clean(about, k.h.about, sizeof about);
    if (apps_builtin(name) || shell_is_command(name)) { pkg_free(&k); return PROG_NAME_TAKEN; }
    bool signed_ok = kind == P_SIGNED;
    if (!signed_ok && security_safe_mode()) { pkg_free(&k); return PROG_SAFE_MODE; }

    mutex_lock(&lock);
    load_list();
    int at = find(name);
    bool replacing = at >= 0;
    if (!replacing && count == MAX_INSTALLED) { mutex_unlock(&lock); pkg_free(&k); return PROG_FULL; }
    mutex_unlock(&lock);

    /* Ask. */
    static char text[1000];
    struct text t = { text, 0, sizeof text };
    text[0] = 0;
    put(&t, name); put(&t, ": ");
    size_t room = 62 > strlen(name) ? 62 - strlen(name) : 10;     /* one line in the question */
    put_n(&t, about, room);
    if (strlen(about) > room) put(&t, "...");
    put(&t, "\n");
    put(&t, signed_ok ? "From: " : "It says it's from: "); put(&t, publisher[0] ? publisher : "(nobody named)");
    put(&t, "   Size: "); put_num(&t, (k.size + 1023) / 1024); put(&t, " KB\n");
    if (replacing) put(&t, "It replaces the one you have now.\n");
    bool windows = k.h.format == PKG_WINDOWS;
    if (windows) put(&t, "It's a Windows program: Crimson runs it with its own versions of\nthe Windows functions (winrun). Type its name to run it.\n");
    put(&t, "\n");
    int trust;
    if (signed_ok) {
        put(&t, "Signed with the Crimson OS key: this is exactly the program it\nvouched for, unchanged.");
        static const char *const b[] = { "Install", "Cancel" };
        int a = wm_ask("Install a program?", text, b, 2, 0);
        if (a != 0) { pkg_free(&k); return PROG_CANCELLED; }
        trust = TRUST_SIGNED;
    } else if (windows) {
        /* (Ed9 V3) Unsigned Windows programs get a sandbox: no "Trust it"
           (yet). Strict is the default. */
        put(&t, kind == P_OTHER_KEY ? "It's signed, but with a key Crimson OS doesn't know."
                                    : "Nobody has signed it, so nobody vouches for it.");
        put(&t, " Windows programs\nfrom elsewhere always run in a sandbox. Which one?\n\n"
                "  Mild sandbox:   its own folder; asks you before anything else,\n"
                "                  and before using the internet\n"
                "  Internet only:  its own folder and the internet, nothing more\n"
                "  Strict sandbox: its own folder and nothing else, ever\n"
                "  Don't install:  leave it as a file");
        static const char *const b[] = { "Mild sandbox", "Internet only", "Strict sandbox", "Don't install" };
        int a = wm_ask("Install a Windows program?", text, b, 4, 2);
        if (a < 0 || a >= 3) { pkg_free(&k); return PROG_CANCELLED; }
        trust = a == 0 ? TRUST_MILD : a == 1 ? TRUST_NET : TRUST_STRICT;
    } else {
        put(&t, kind == P_OTHER_KEY ? "It's signed, but with a key Crimson OS doesn't know, so nobody\nyou trust vouches for it."
                                    : "Nobody has signed it, so nobody vouches for it.");
        put(&t, " It could do anything\nit's allowed to. How far should Crimson OS trust it?\n\n"
                "  Trust it:       like Crimson OS's own programs\n"
                "  Mild sandbox:   its own folder; asks you before anything else,\n"
                "                  and before using the internet\n"
                "  Internet only:  its own folder and the internet, nothing more\n"
                "  Strict sandbox: its own folder and nothing else, ever\n"
                "  Don't install:  leave it as a file in your downloads");
        static const char *const b[] = { "Trust it", "Mild sandbox", "Internet only", "Strict sandbox", "Don't install" };
        int a = wm_ask("This program ISN'T signed", text, b, 5, 3);
        if (a < 0 || a >= 4) { pkg_free(&k); return PROG_CANCELLED; }
        trust = a == 0 ? TRUST_FULL : a == 1 ? TRUST_MILD : a == 2 ? TRUST_NET : TRUST_STRICT;
        if (trust == TRUST_FULL) {
            static char sure[300];
            struct text s = { sure, 0, sizeof sure };
            sure[0] = 0;
            put(&s, "Trust "); put(&s, name); put(&s, " like Crimson OS's own programs?\n\n"
                    "It could read and change your files, and (if you allow it)\nuse the internet. Nobody has checked it.");
            static const char *const c[] = { "Trust it", "Strict sandbox", "Don't install" };
            int y = wm_ask("Are you sure?", sure, c, 3, 1);
            if (y == 1) trust = TRUST_STRICT;
            else if (y != 0) { pkg_free(&k); return PROG_CANCELLED; }
        }
    }

    /* Keep it where only the kernel can reach. */
    char dest[FS_PATH_MAX];
    path_of(name, dest);
    struct fs_stat st;
    if (fs_stat("/system", &st) != FS_OK) fs_mkdir("/system");
    if (fs_stat(DIR, &st) != FS_OK) fs_mkdir(DIR);
    if (fs_write(dest, k.data, k.size) != FS_OK) { pkg_free(&k); return PROG_NO_ROOM; }
    struct installed e;
    memset(&e, 0, sizeof e);
    memcpy(e.name, name, sizeof e.name);
    memcpy(e.publisher, publisher, sizeof e.publisher);
    memcpy(e.about, about, sizeof e.about);
    e.windowed = k.h.windowed == 1;
    e.trust = (uint8_t)trust;
    e.size = k.size;
    sha256(k.data, k.size, e.sha);
    pkg_free(&k);

    /* (Ed9 V3.1) A new program under an old name starts afresh: none of
       the old one's "Always allow" answers. */
    if (replacing) security_forget(name);
    mutex_lock(&lock);
    at = find(name);
    if (at < 0) at = count++;
    list[at] = e;
    last_installed = e;
    bool ok = save_list();
    mutex_unlock(&lock);
    if (!ok) return PROG_NO_ROOM;
    char what[80] = "installed (";
    struct text w = { what, strlen(what), sizeof what };
    if (windows) put(&w, "Windows, ");
    put(&w, trust == TRUST_SIGNED ? "signed" : trust == TRUST_FULL ? "unsigned, trusted" : trust == TRUST_MILD ? "unsigned, mild sandbox" :
            trust == TRUST_NET ? "unsigned, internet only" : "unsigned, strict sandbox");
    put(&w, ")");
    security_log(name, what, true);
    return 0;
}

int programs_uninstall(const char *name, bool ask) {
    mutex_lock(&lock);
    load_list();
    int at = find(name);
    mutex_unlock(&lock);
    if (at < 0) return PROG_NOT_FOUND;
    if (ask) {
        static char text[200];
        struct text t = { text, 0, sizeof text };
        text[0] = 0;
        put(&t, "Remove "); put(&t, name); put(&t, " from Crimson OS?\n\nIts own folder, /sandbox/"); put(&t, name);
        put(&t, ", stays\n(if it has one).");
        static const char *const b[] = { "Remove", "Keep it" };
        if (wm_ask("Remove a program?", text, b, 2, 1) != 0) return PROG_CANCELLED;
    }
    char path[FS_PATH_MAX];
    path_of(name, path);
    fs_delete(path);
    mutex_lock(&lock);
    at = find(name);
    if (at >= 0) {
        for (int i = at; i < count - 1; i++) list[i] = list[i + 1];
        count--;
        save_list();
    }
    mutex_unlock(&lock);
    security_forget(name);                    /* (Ed9 V3) a later program by this name starts afresh */
    security_log(name, "removed", true);
    return 0;
}

/* ---------- Starting one ---------- */
const char *programs_load(const char *name, struct loaded_program *out) {
    struct installed e;
    if (!programs_find(name, &e)) return "not installed";
    char path[FS_PATH_MAX];
    path_of(name, path);
    struct pkg k;
    if (pkg_read(path, &k)) return "its file is missing";
    uint8_t sha[32];
    sha256(k.data, k.size, sha);
    int kind = pkg_check(&k);
    if (kind == P_BROKEN || kind == P_BAD) { pkg_free(&k); return "its signature no longer matches: it has been changed"; }
    if (kind != P_SIGNED && memcmp(sha, e.sha, 32)) { pkg_free(&k); return "it has changed since you installed it"; }
    /* (Ed9 V3.1) The package must be the one this name was installed as. */
    char inside[32];
    clean(inside, k.h.name, sizeof inside);
    if (strcmp(inside, name) != 0) { pkg_free(&k); return "its file belongs to a different program"; }
    out->pages = k.pages;
    out->npages = k.npages;
    out->elf = k.data + PACKAGE_HEADER;
    out->elf_size = k.h.program_size;
    out->trust = kind == P_SIGNED ? TRUST_SIGNED : (e.trust == TRUST_SIGNED ? TRUST_STRICT : e.trust);   /* (signed once, not now: careful) */
    /* (Ed9 V3.1) The rules are checked again here, where they count, not
       only when installing: an unsigned Windows program is never out of a
       sandbox, whatever the list says. */
    if (kind != P_SIGNED && k.h.format == PKG_WINDOWS && out->trust == TRUST_FULL) {
        out->trust = TRUST_MILD;
        security_log(name, "listed as fully trusted, but an unsigned Windows program: run in the mild sandbox", false);
    }
    return NULL;
}

void programs_release(struct loaded_program *l) { if (l->pages) pmm_free_pages(l->pages, l->npages); l->pages = 0; }

/* ---------- Shell commands ---------- */
static void say_result(const char *name, int r) {
    if (r == 0) return;
    kprint(name); kprint(": "); kprint(programs_error(r)); kprint(".\n");
}

void cmd_install(const char *args) {
    while (*args == ' ') args++;
    if (!security_shell_typed("install")) return;          /* (Ed9 V3.1) */
    if (!*args) { kprint("usage: install <file.crimson or file.exe>   (installs a downloaded program; you'll be asked)\n"); return; }
    char abs[FS_PATH_MAX];
    if (!security_absolute(args, abs, sizeof abs) || security_protection(abs) == 2) { kprint("Can't use that file.\n"); return; }
    int r = programs_install(abs, "shell");
    if (r) { say_result(args, r); return; }
    kprint("Installed. Type its name to run it (");
    kprint(last_installed.name);                  /* (Ed9 V3: a bare .exe has no header to read it from) */
    kprint(")");
    if (last_installed.windowed) kprint(", or find it under apps in the sidebar");
    kprint(".\n");
}

void cmd_uninstall(const char *args) {
    while (*args == ' ') args++;
    if (!security_shell_typed("uninstall")) return;        /* (Ed9 V3.1) */
    if (!*args) { kprint("usage: uninstall <name>   ('installed' lists them)\n"); return; }
    int r = programs_uninstall(args, true);
    if (r) say_result(args, r); else kprint("Removed.\n");
}

void cmd_installed(const char *args) {
    (void)args;
    int n = programs_count();
    if (!n) { kprint("No programs installed yet. (Download one with the Browser, then install it.)\n"); return; }
    kprint("Installed programs:\n");
    for (int i = 0; i < n; i++) {
        struct installed e;
        if (!programs_get(i, &e)) break;
        kprint("  "); kprint(e.name);
        for (size_t k = strlen(e.name); k < 14; k++) kputc(' ');
        kprint(e.trust == TRUST_SIGNED ? "signed          " : e.trust == TRUST_FULL ? "NOT signed, trusted " :
               e.trust == TRUST_MILD ? "NOT signed, mild sandbox " : e.trust == TRUST_NET ? "NOT signed, internet only " :
               "NOT signed, strict sandbox ");
        kprint(e.windowed ? "(window) " : "");
        kprint_dec((e.size + 1023) / 1024); kprint(" KB\n");
        kprint("      from "); kprint(e.publisher[0] ? e.publisher : "?"); kprint(": "); kprint(e.about); kputc('\n');
    }
    kprint("'trust <name> full|mild|net|strict' changes an unsigned one; 'uninstall <name>' removes one.\n");
}

void cmd_trust(const char *args) {
    while (*args == ' ') args++;
    if (!security_shell_typed("trust")) return;            /* (Ed9 V3.1) */
    char name[32];
    size_t n = 0;
    while (args[n] && args[n] != ' ' && n < sizeof name - 1) { name[n] = args[n]; n++; }
    name[n] = 0;
    const char *level = args + n;
    while (*level == ' ') level++;
    int t = -1;
    for (int i = TRUST_FULL; i <= TRUST_STRICT; i++) if (!strcmp(level, trust_names[i])) t = i;
    if (!name[0] || t < 0) { kprint("usage: trust <name> full|mild|net|strict   (for programs that aren't signed)\n"); return; }
    if (security_safe_mode()) { kprint("Not in safe mode.\n"); return; }
    mutex_lock(&lock);
    load_list();
    int at = find(name);
    if (at < 0) { mutex_unlock(&lock); kprint("No installed program has that name.\n"); return; }
    if (list[at].trust == TRUST_SIGNED) { mutex_unlock(&lock); kprint("It's signed by Crimson OS: it's already trusted.\n"); return; }
    if (t == TRUST_FULL) {                         /* (Ed9 V3) Windows programs: a sandbox only, for now */
        char path[FS_PATH_MAX];
        path_of(name, path);
        struct pkg k;
        bool windows = !pkg_read(path, &k) && k.h.format == PKG_WINDOWS;
        pkg_free(&k);
        if (windows) {
            mutex_unlock(&lock);
            kprint("It's a Windows program nobody vouches for: Crimson keeps those in a sandbox (mild, net or strict).\n");
            return;
        }
    }
    list[at].trust = (uint8_t)t;
    save_list();
    mutex_unlock(&lock);
    char what[48] = "trust set to ";
    struct text w = { what, strlen(what), sizeof what };
    put(&w, trust_names[t]);
    security_log(name, what, true);
    kprint("Done: it applies the next time it starts.\n");
}
