/* security.c — what programs may do (Edition 7 V8); see security.h. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "security.h"
#include "console.h"
#include "string.h"
#include "fs.h"
#include "thread.h"
#include "timer.h"
#include "wm.h"
#include "rtc.h"
#include "heap.h"
#include "signing.h"
#include "blockdev.h"
#include "hardening.h"

#define NAME_LEN 32

/* ---------- Paths ---------- */
bool security_absolute(const char *path, char *out, size_t max) {
    char whole[FS_PATH_MAX * 2];
    size_t n = 0;
    if (path[0] != '/') {                          /* relative: start from the thread's folder */
        fs_cwd(whole, FS_PATH_MAX);
        /* (Ed9 V3.1) A folder too deep is cut to "/...": the path would
           be checked against the wrong place, so don't guess. */
        if (whole[0] == '/' && whole[1] == '.' && whole[2] == '.' && whole[3] == '.' && (whole[4] == '/' || !whole[4])) return false;
        n = strlen(whole);
        whole[n++] = '/';
    }
    size_t pl = strlen(path);
    if (n + pl + 1 > sizeof whole) return false;
    memcpy(whole + n, path, pl + 1);

    /* Tidy it: no empty parts, no ".", and ".." takes away the part before. */
    size_t o = 0;
    out[o++] = '/';
    const char *p = whole;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/') p++;
        size_t len = (size_t)(p - s);
        if (len == 1 && s[0] == '.') continue;
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            /* (Ed10 V10) The '/' before it goes too: left there, two ".." in a row took one part away, not two,
               and "docs/old/../old/../../private" counted as a place inside /docs. */
            while (o > 1 && out[o - 1] != '/') o--;
            if (o > 1) o--;
            continue;
        }
        if (o > 1) { if (o + 1 >= max) return false; out[o++] = '/'; }
        if (o + len >= max) return false;
        memcpy(out + o, s, len);
        o += len;
    }
    if (o > 1 && out[o - 1] == '/') o--;
    out[o] = '\0';
    return true;
}

static char low(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

/* Is abs_path `top` itself, or inside it? (Capitals ignored, to be safe.) */
static bool within(const char *abs_path, const char *top) {
    size_t i = 0;
    for (; top[i]; i++) if (low(abs_path[i]) != low(top[i])) return false;
    return abs_path[i] == '\0' || abs_path[i] == '/';
}

int security_protection(const char *abs_path) {
    if (within(abs_path, "/system")) return 2;
    if (within(abs_path, "/scripts") || within(abs_path, "/presets")) return 1;
    return 0;
}

/* (Ed9 V3.1) For programs: the startup script runs as you at every start,
   so no program may change it, even with your OK (only you, at the shell). */
bool security_is_startup(const char *abs_path) { return within(abs_path, STARTUP_PATH); }
int security_protection_program(const char *abs_path) {
    if (security_is_startup(abs_path)) return 2;
    return security_protection(abs_path);
}

/* ---------- The shell's own limits (Ed9 V3.1) ----------
   The shell is you, so it may do almost anything. Two limits:
   - /system belongs to Crimson OS: the shell never changes it, typed or
     not (installed programs, permissions, the log live there);
   - a shell running commands nobody typed (a script, the startup
     script, a preset, a command a program asked for) can't change
     /scripts or /presets either. */
bool security_shell_may_change(const char *path) {
    char abs[FS_PATH_MAX];
    if (!security_absolute(path, abs, sizeof abs)) { kprint("Can't tell where that is.\n"); return false; }
    int level = security_protection(abs);
    if (level == 2) {
        kprint("/system belongs to Crimson OS: the shell can't change it.\n");
        security_log("shell", thread_unattended() ? "change /system (refused; from a script)" : "change /system (refused)", false);
        return false;
    }
    if (level == 1 && thread_unattended()) {
        kprint("Only you, typing, can change "); kprint(abs); kprint(" (not a script or a program's command).\n");
        char what[FS_PATH_MAX + 40] = "change ";
        size_t n = strlen(what);
        for (size_t i = 0; abs[i] && n < sizeof what - 30; i++) what[n++] = abs[i];
        const char *tail = " (refused: not typed)";
        for (size_t i = 0; tail[i]; i++) what[n++] = tail[i];
        what[n] = '\0';
        security_log("shell", what, false);
        security_alert("shell", "a script or a program's command tried to change a protected place");
        return false;
    }
    return true;
}

/* Commands that change trust or safety (trust, sandbox off, install, ...):
   only when typed. */
bool security_shell_typed(const char *command) {
    if (!thread_unattended()) return true;
    kprint("'"); kprint(command); kprint("' only works when you type it (not from a script or a program).\n");
    char what[80] = "";
    size_t n = 0;
    for (const char *c = command; *c && n < 40; c++) what[n++] = *c;
    const char *tail = " (refused: not typed)";
    for (size_t i = 0; tail[i]; i++) what[n++] = tail[i];
    what[n] = '\0';
    security_log("shell", what, false);
    return false;
}

/* ---------- The machine key (Ed9 V3.2) ----------
   Crimson OS's own trust files (the installed programs list, the
   "Always allow" answers, the approved startup script) each carry a
   signature (HMAC-SHA256) made with a key only this machine has. Programs
   and the shell can't write those files anyway; the signature catches
   changes made from outside: the disk edited on another computer, or by
   an older Crimson OS.

   The key lives in sector 10 of the disk, before the file system starts
   (sector 2048): no file command or program can reach it, and
   readsec/writesec refuse it. A PC like this has no secure chip, so
   someone reading the raw disk elsewhere could still find it; that's the
   limit of what this can do.

   A key that's new this start (the first start with V3.2, or one wiped)
   trusts nothing that was there before, so wiping it gains nothing. */
#define KEY_SECTOR 10
#define KEY_MAGIC  "CRIMKEY1"
static uint8_t machine_key[32];
static bool key_loaded, key_new;

static bool load_key(void) {
    if (key_loaded) return true;
    uint8_t sec[512];
    if (bdev_is_open() && bdev_read(KEY_SECTOR, 1, sec)) {
        uint8_t check[32];
        sha256(sec + 8, 32, check);
        if (!memcmp(sec, KEY_MAGIC, 8) && !memcmp(sec + 40, check, 32)) {
            memcpy(machine_key, sec + 8, 32);
            key_loaded = true;
            return true;
        }
    }
    /* A new one: from the CPU's random generator if it has one, else as
       unpredictable as Crimson OS can make it. */
    if (!random_strong(machine_key, sizeof machine_key))
        for (int i = 0; i < 4; i++) {
            uint64_t r = random64() ^ ((uint64_t)timer_ticks() << 32);
            memcpy(machine_key + 8 * i, &r, 8);
        }
    memset(sec, 0, sizeof sec);
    memcpy(sec, KEY_MAGIC, 8);
    memcpy(sec + 8, machine_key, 32);
    sha256(sec + 8, 32, sec + 40);
    if (bdev_is_open()) { bdev_write(KEY_SECTOR, 1, sec); bdev_flush(); }
    memset(sec, 0, sizeof sec);
    key_loaded = true;
    key_new = true;
    if (bdev_persistent()) security_log("crimson", "a new machine key was made (trusted files are checked from now on)", true);
    return true;
}

bool security_key_new(void) { load_key(); return key_new; }

/* At start, once the trusted files have been checked (and anything a new
   key can't vouch for has been reset and signed again): from now on the
   key is just the key. */
void security_key_settle(void) { load_key(); key_new = false; }

/* HMAC-SHA256(key, label 0 data). */
static void trust_mac(const char *label, const void *data, size_t len, uint8_t out[32]) {
    load_key();
    size_t ll = strlen(label) + 1;
    uint8_t pad[64];
    uint8_t *inner = kmalloc(64 + ll + len);
    if (!inner) { memset(out, 0, 32); return; }
    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)((i < 32 ? machine_key[i] : 0) ^ 0x36);
    memcpy(inner, pad, 64);
    memcpy(inner + 64, label, ll);
    if (len) memcpy(inner + 64 + ll, data, len);
    uint8_t ih[32];
    sha256(inner, 64 + ll + len, ih);
    kfree(inner);
    uint8_t outer[96];
    for (int i = 0; i < 64; i++) outer[i] = (uint8_t)((i < 32 ? machine_key[i] : 0) ^ 0x5c);
    memcpy(outer + 64, ih, 32);
    sha256(outer, 96, out);
}

static void mac_path(const char *path, char *out) {
    size_t n = strlen(path);
    memcpy(out, path, n);
    memcpy(out + n, ".mac", 5);
}

void security_trust_sign(const char *path, const void *data, size_t len) {
    uint8_t mac[32];
    char mp[FS_PATH_MAX];
    trust_mac(path, data, len, mac);
    mac_path(path, mp);
    fs_write(mp, mac, 32);
}

bool security_trust_ok(const char *path, const void *data, size_t len) {
    uint8_t mac[32], want[32];
    char mp[FS_PATH_MAX];
    size_t got = 0;
    if (key_new || !load_key() || key_new) return false;      /* a new key vouches for nothing old */
    mac_path(path, mp);
    if (fs_read(mp, 0, want, 32, &got) != FS_OK || got != 32) return false;
    trust_mac(path, data, len, mac);
    uint8_t diff = 0;
    for (int i = 0; i < 32; i++) diff |= (uint8_t)(mac[i] ^ want[i]);
    return diff == 0;
}

/* ---------- The startup script's fingerprint (Ed9 V3.1) ----------
   /system/startup.approved holds the SHA-256 of the startup script you
   last approved (or changed yourself, typing). Anything else that
   changed it (another system, an old version of Crimson OS, a disk
   edited elsewhere) gets it shown to you at the next start first. */
#define STARTUP_APPROVED "/system/startup.approved"
static bool startup_sha(uint8_t out[32]) {
    uint64_t size;
    if (fs_size(STARTUP_PATH, &size) != FS_OK || size > (1u << 20)) return false;
    char *text = kmalloc((size_t)size + 1);
    if (!text) return false;
    size_t got = 0;
    bool ok = fs_read(STARTUP_PATH, 0, text, (size_t)size, &got) == FS_OK;
    if (ok) sha256(text, got, out);
    kfree(text);
    return ok;
}

void security_startup_approve(void) {
    uint8_t sha[32];
    if (!startup_sha(sha)) { fs_delete(STARTUP_APPROVED); return; }
    struct fs_stat st;
    if (fs_stat("/system", &st) != FS_OK) fs_mkdir("/system");
    fs_write(STARTUP_APPROVED, sha, 32);
    security_trust_sign(STARTUP_APPROVED, sha, 32);          /* (Ed9 V3.2) */
    if (fs_has_changes()) fs_sync();
}

bool security_startup_approved(void) {
    uint8_t sha[32], want[32];
    size_t got = 0;
    if (!startup_sha(sha)) return false;
    if (fs_read(STARTUP_APPROVED, 0, want, 32, &got) != FS_OK || got != 32) return false;
    if (!security_trust_ok(STARTUP_APPROVED, want, 32)) return false;   /* (Ed9 V3.2) not changed from outside */
    return memcmp(sha, want, 32) == 0;
}

/* After the typed shell changed something: if it was (or may have
   held) the startup script, that's the version you approved. */
void security_shell_changed(const char *path) {
    char abs[FS_PATH_MAX];
    if (thread_unattended() || !security_absolute(path, abs, sizeof abs)) return;
    if (security_is_startup(abs) || within(STARTUP_PATH, abs)) security_startup_approve();
}

/* ---------- The log ---------- */
#define LOG_MAX 200
static struct security_entry log_[LOG_MAX];
static int log_next, log_count;
static uint32_t log_total;
static struct mutex log_lock = MUTEX_INIT;

/* Kept on the disk too (not plain starts): when, what, who. */
#define LOG_FILE "/system/security.log"
#define LOG_FILE_MAX (64 * 1024)
static void two(char *o, int v) { o[0] = (char)('0' + v / 10 % 10); o[1] = (char)('0' + v % 10); }
static void save_entry(const struct security_entry *e) {
    struct fs_stat st;
    if (fs_stat("/system", &st) != FS_OK) fs_mkdir("/system");
    uint64_t size;
    if (fs_size(LOG_FILE, &size) == FS_OK && size > LOG_FILE_MAX)        /* full: start again */
        fs_write(LOG_FILE, "(older entries were removed)\n", 29);
    char line[200];
    size_t n = 0;
    struct rtc_date d; struct rtc_time t;
    if (rtc_read_date(&d) && rtc_read(&t)) {
        two(line, d.year / 100); two(line + 2, d.year % 100); line[4] = '-'; two(line + 5, d.month); line[7] = '-';
        two(line + 8, d.day); line[10] = ' '; two(line + 11, t.hour); line[13] = ':'; two(line + 14, t.minute);
        n = 16;
    }
    const char *kind = e->kind == LOG_ALERT ? "  ALERT    " : e->kind == LOG_REFUSED ? "  REFUSED  " : "  ok       ";
    for (const char *p = kind; *p; p++) line[n++] = *p;
    for (const char *p = e->name; *p && n < 60; p++) line[n++] = *p;
    line[n++] = ':'; line[n++] = ' ';
    for (const char *p = e->what; *p && n < sizeof line - 2; p++) line[n++] = *p;
    line[n++] = '\n';
    fs_append(LOG_FILE, line, n);
    if (fs_has_changes()) fs_sync();
}

static void add_entry(const char *name, const char *what, int kind) {
    struct security_entry e;
    e.tick = timer_ticks();
    e.kind = kind;
    size_t n = strlen(name); if (n > sizeof e.name - 1) n = sizeof e.name - 1;
    memcpy(e.name, name, n); e.name[n] = '\0';
    n = strlen(what); if (n > sizeof e.what - 1) n = sizeof e.what - 1;
    memcpy(e.what, what, n); e.what[n] = '\0';
    mutex_lock(&log_lock);
    log_[log_next] = e;
    log_next = (log_next + 1) % LOG_MAX;
    if (log_count < LOG_MAX) log_count++;
    log_total++;
    mutex_unlock(&log_lock);
    bool routine = kind == LOG_OK && strncmp(what, "start", 5) == 0;
    /* At most 20 saved in 10 seconds, so a program can't wear the disk out
       by being refused over and over (alerts are always saved). */
    static uint32_t window_at, saved;
    static bool said_more;
    if (timer_ticks() - window_at >= 10 * TIMER_HZ) { window_at = timer_ticks(); saved = 0; said_more = false; }
    if (!routine && (kind == LOG_ALERT || saved < 20)) { saved++; save_entry(&e); }
    else if (!routine && !said_more) {
        said_more = true;
        struct security_entry more = e;
        memcpy(more.what, "(more like this; not all saved)", 32);
        save_entry(&more);
    }
}

void security_alert(const char *name, const char *what) { add_entry(name, what, LOG_ALERT); }

bool security_entry(int k, struct security_entry *out) {
    mutex_lock(&log_lock);
    bool ok = k >= 0 && k < log_count;
    if (ok) *out = log_[(log_next - 1 - k + LOG_MAX) % LOG_MAX];
    mutex_unlock(&log_lock);
    return ok;
}

uint32_t security_log_count(void) { return log_total; }

static void copy_cut(char *dst, size_t max, const char *src) {
    size_t n = strlen(src);
    if (n > max - 1) n = max - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

void security_log(const char *name, const char *what, bool allowed) {
    add_entry(name, what, allowed ? LOG_OK : LOG_REFUSED);
}

void cmd_security(const char *args) {
    (void)args;
    mutex_lock(&log_lock);
    if (!log_count) kprint("Nothing yet: programs starting, and what they were allowed or refused, show here.\n");
    for (int k = 0; k < log_count; k++) {
        int i = (log_next - log_count + k + LOG_MAX) % LOG_MAX;
        uint32_t s = log_[i].tick / TIMER_HZ;
        kprint_dec(s / 60); kputc(':');
        if (s % 60 < 10) kputc('0');
        kprint_dec(s % 60);
        kprint(log_[i].kind == LOG_ALERT ? "  ALERT   " : log_[i].kind == LOG_REFUSED ? "  REFUSED " : "  ok      ");
        kprint(log_[i].name); kprint(": "); kprint(log_[i].what); kputc('\n');
    }
    mutex_unlock(&log_lock);
    if (log_count) kprint("(times are minutes:seconds since Crimson OS started; refusals, alerts and your\n"
                          " decisions are also kept in /system/security.log)\n");
}

/* ---------- Remembered decisions: /system/permissions ----------
   One line per program: its name and the PERM_ bits it may always use. */
#define PERM_FILE "/system/permissions"
#define MAX_REMEMBERED 32
static struct { char name[NAME_LEN]; uint32_t perms; } remembered[MAX_REMEMBERED];
static int nremembered;
static bool loaded;
static struct mutex perm_lock = MUTEX_INIT;

static void save_remembered(void);
static void load_remembered(void) {
    if (loaded) return;
    loaded = true;
    char text[MAX_REMEMBERED * (NAME_LEN + 8)];
    size_t got = 0;
    if (fs_read(PERM_FILE, 0, text, sizeof text - 1, &got) != FS_OK) return;
    text[got] = '\0';
    /* (Ed9 V3.2) Only answers Crimson OS itself wrote down count. */
    if (got && !security_trust_ok(PERM_FILE, text, got)) {
        if (!key_new) {
            security_alert("crimson", "the 'Always allow' answers were changed outside Crimson OS: all forgotten");
            kprint("Crimson OS: the 'Always allow' answers were changed outside Crimson OS, so they're all forgotten.\n");
        }
        save_remembered();                     /* (empty, and signed) */
        return;
    }
    for (char *p = text; *p && nremembered < MAX_REMEMBERED; ) {
        char *s = p;
        while (*p && *p != ' ' && *p != '\n') p++;
        size_t nl = (size_t)(p - s);
        uint32_t bits = 0;
        if (*p == ' ') { p++; while (*p >= '0' && *p <= '9') bits = bits * 10 + (uint32_t)(*p++ - '0'); }
        while (*p && *p != '\n') p++;
        if (*p) p++;
        if (!nl || nl >= NAME_LEN || !bits) continue;
        memcpy(remembered[nremembered].name, s, nl);
        remembered[nremembered].name[nl] = '\0';
        remembered[nremembered++].perms = bits;
    }
}

static void save_remembered(void) {
    char text[MAX_REMEMBERED * (NAME_LEN + 8)];
    size_t n = 0;
    for (int i = 0; i < nremembered; i++) {
        if (!remembered[i].perms) continue;
        size_t nl = strlen(remembered[i].name);
        memcpy(text + n, remembered[i].name, nl); n += nl;
        text[n++] = ' ';
        char d[12]; int k = 0;
        uint32_t v = remembered[i].perms;
        do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (k) text[n++] = d[--k];
        text[n++] = '\n';
    }
    struct fs_stat st;
    if (fs_stat("/system", &st) != FS_OK) fs_mkdir("/system");
    fs_write(PERM_FILE, text, n);
    security_trust_sign(PERM_FILE, text, n);                 /* (Ed9 V3.2) */
    if (fs_has_changes()) fs_sync();
}

static uint32_t *remembered_for(const char *name, bool make) {
    for (int i = 0; i < nremembered; i++) if (strcmp(remembered[i].name, name) == 0) return &remembered[i].perms;
    if (!make || nremembered == MAX_REMEMBERED) return NULL;
    copy_cut(remembered[nremembered].name, NAME_LEN, name);
    remembered[nremembered].perms = 0;
    return &remembered[nremembered++].perms;
}

static bool safe_mode;
bool security_safe_mode(void) { return safe_mode; }
void security_set_safe_mode(bool on) { safe_mode = on; }

#define SAFE_FILE "/system/safe-next"
bool security_safe_requested(void) {
    struct fs_stat st;
    if (fs_stat(SAFE_FILE, &st) != FS_OK) return false;
    fs_delete(SAFE_FILE);                       /* just once */
    if (fs_has_changes()) fs_sync();
    return true;
}
void security_request_safe(void) {
    struct fs_stat st;
    if (fs_stat("/system", &st) != FS_OK) fs_mkdir("/system");
    fs_write(SAFE_FILE, "1\n", 2);
    if (fs_has_changes()) fs_sync();
}

bool security_ask(const char *name, uint32_t perm, const char *what, const char *why) {
    mutex_lock(&perm_lock);
    load_remembered();
    /* (Ed9 V3.1) Changing scripts and typing commands into a terminal are
       too powerful to allow forever: those are asked every time. */
    bool rememberable = !(perm & (PERM_PROTECTED | PERM_TERMINAL));
    uint32_t *r = remembered_for(name, false);
    bool always = rememberable && r && (*r & perm) && !safe_mode;      /* (safe mode: always ask) */
    mutex_unlock(&perm_lock);
    if (always) { security_log(name, what, true); return true; }

    /* "Paint wants to change /scripts/hi." + why. (Ed9 V3.1) The program's
       name and its text are shown as plain characters only: no line
       breaks or control codes that could push the real question away. */
    char text[400];
    size_t n = 0;
    const char *parts[] = { name, " wants to ", what, ".", why && *why ? "\n" : "", why ? why : "" };
    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++)
        for (const char *p = parts[i]; *p && n < sizeof text - 1; p++) {
            char ch = *p;
            if (i < 4 && ((unsigned char)ch < 0x20 || (unsigned char)ch > 0x7E)) ch = '?';   /* (why: Crimson's own text) */
            text[n++] = ch;
        }
    text[n] = '\0';
    static const char *const buttons[3] = { "Allow once", "Always allow", "Deny" };
    static const char *const once[2] = { "Allow once", "Deny" };
    int c = rememberable ? wm_ask("CRIMSON OS SECURITY", text, buttons, 3, 2)
                         : wm_ask("CRIMSON OS SECURITY", text, once, 2, 1);
    if (!rememberable && c == 1) c = 2;           /* (Deny is the second button there) */
    if (c < 0) {                                   /* no desktop to ask on */
        kprint("[Crimson OS refused: "); kprint(name); kprint(" wanted to "); kprint(what); kprint("]\n");
    }
    bool ok = c == 0 || c == 1;
    if (c == 1) {
        mutex_lock(&perm_lock);
        uint32_t *m = remembered_for(name, true);
        if (m) { *m |= perm; save_remembered(); }
        mutex_unlock(&perm_lock);
    }
    security_log(name, what, ok);
    return ok;
}

bool security_ask_once(const char *name, const char *what, const char *why) {
    char text[400];
    size_t n = 0;
    const char *parts[] = { name, " wants to ", what, ".", why && *why ? "\n" : "", why ? why : "" };
    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++)
        for (const char *p = parts[i]; *p && n < sizeof text - 1; p++) {
            char ch = *p;                         /* (Ed9 V3.1) plain characters only */
            if (i < 4 && ((unsigned char)ch < 0x20 || (unsigned char)ch > 0x7E)) ch = '?';
            text[n++] = ch;
        }
    text[n] = '\0';
    static const char *const buttons[2] = { "Allow once", "Deny" };
    int c = wm_ask("CRIMSON OS SECURITY", text, buttons, 2, 1);
    if (c < 0) { kprint("[Crimson OS refused: "); kprint(name); kprint(" wanted to "); kprint(what); kprint("]\n"); }
    security_log(name, what, c == 0);
    return c == 0;
}

static const char *perm_name(uint32_t bit) {
    switch (bit) {
        case PERM_PROTECTED: return "change /scripts and /presets";
        case PERM_TERMINAL:  return "run commands in a terminal";
        case PERM_MEMORY:    return "use more memory than usual";
        case PERM_DISK:      return "write a lot to the disk";
        case PERM_NETWORK:   return "use the internet";
    }
    return "?";
}

/* (Ed9 V3) Forgets every "Always allow" for a program (when it's
   uninstalled, so a different program installed later under the same
   name doesn't inherit them). */
void security_forget(const char *name) {
    mutex_lock(&perm_lock);
    load_remembered();
    bool changed = false;
    for (int i = 0; i < nremembered; i++)
        if (strcmp(remembered[i].name, name) == 0 && remembered[i].perms) { remembered[i].perms = 0; changed = true; }
    if (changed) save_remembered();
    mutex_unlock(&perm_lock);
}

void cmd_permissions(const char *args) {
    while (*args == ' ') args++;
    if (strncmp(args, "forget", 6) == 0 && !security_shell_typed("permissions forget")) return;   /* (Ed9 V3.1) */
    mutex_lock(&perm_lock);
    load_remembered();
    if (strncmp(args, "forget", 6) == 0) {
        const char *who = args + 6;
        while (*who == ' ') who++;
        if (!*who) { mutex_unlock(&perm_lock); kprint("usage: permissions forget <program>   or   permissions forget all\n"); return; }
        int gone = 0;
        for (int i = 0; i < nremembered; i++)
            if (strcmp(who, "all") == 0 || strcmp(remembered[i].name, who) == 0) { if (remembered[i].perms) gone++; remembered[i].perms = 0; }
        save_remembered();
        mutex_unlock(&perm_lock);
        kprint(gone ? "Forgotten: it will be asked again.\n" : "Nothing remembered for that.\n");
        return;
    }
    int shown = 0;
    for (int i = 0; i < nremembered; i++) {
        if (!remembered[i].perms) continue;
        for (uint32_t bit = 1; bit <= PERM_NETWORK; bit <<= 1) {
            if (!(remembered[i].perms & bit)) continue;
            if (bit & (PERM_PROTECTED | PERM_TERMINAL)) continue;   /* (Ed9 V3.1) asked every time now */
            kprint("  "); kprint(remembered[i].name); kprint(" may always "); kprint(perm_name(bit)); kputc('\n');
            shown++;
        }
    }
    mutex_unlock(&perm_lock);
    if (safe_mode) kprint("(Safe mode: these aren't used right now; Crimson OS asks every time.)\n");
    if (!shown) kprint("No program has \"Always allow\" for anything. (Crimson OS asks first.)\n");
    else kprint("'permissions forget <program>' (or 'all') takes that back.\n");
}

/* (Ed9 V3.2) At start: are the "Always allow" answers the ones Crimson OS signed? */
void security_boot_check(void) {
    mutex_lock(&perm_lock);
    load_remembered();
    mutex_unlock(&perm_lock);
}
