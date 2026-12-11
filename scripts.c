/* scripts.c — scripts: text files of shell commands, run one line at a time.

     run backup             runs the script "backup" (from this folder,
                            or else from /scripts)
     run greet Sam          ...with words for it: $1 is "Sam"

   A script is an ordinary text file, e.g. made with 'edit /scripts/greet':

       # Say hello (lines starting with # are notes, and are skipped)
       echo Hello, $1!
       uptime

   In a script, $1 to $9 are the words after its name, $* is all of them,
   $0 is the script's name, and $$ is a plain '$'. Each line is shown
   before it runs. Ctrl+C stops the script before its next line, and a
   line saying just 'exit' ends it early. Scripts
   can run other scripts (up to 8 deep, so a script that runs itself
   can't go on forever).

   /scripts/startup, if it exists, runs by itself at boot, in the first
   terminal. */

#include "security.h"
#include <stdint.h>
#include <stdbool.h>
#include "scripts.h"
#include "fs.h"
#include "heap.h"
#include "console.h"
#include "keyboard.h"
#include "lineedit.h"
#include "shell.h"
#include "string.h"
#include "thread.h"
#include "wm.h"

#define SCRIPT_MAX  (16 * 1024)     /* biggest script, in bytes */
#define MAX_DEPTH   8
#define MAX_WORDS   9

static int depth = 0;     /* scripts running inside scripts (per system, not per window) */

/* ---------- Finding a script ---------- */
/* Fills `path` with where the script is: a plain name is looked for in
   /scripts only; a path (with a '/', like "./x" or "/a/x") is used as
   given. (Ed9 V3.1) Before, a plain name was looked for in the current
   folder first, so a program could put a file there with a script's
   name, and the sidebar or startup's "run x" would run it instead.
   False if there's no such file. */
static bool has_path(const char *name) { for (; *name; name++) if (*name == '/') return true; return false; }
static bool find_script(const char *name, char *path, size_t max) {
    struct fs_stat st;
    bool has_slash = false;
    for (const char *p = name; *p; p++) if (*p == '/') has_slash = true;
    size_t len = strlen(name);
    if (len >= max) return false;
    if (has_slash) {
        memcpy(path, name, len + 1);
        return fs_stat(path, &st) == FS_OK && !st.is_dir;
    }
    size_t fl = strlen(SCRIPTS_FOLDER);
    if (fl + 1 + len >= max) return false;
    memcpy(path, SCRIPTS_FOLDER, fl);
    path[fl] = '/';
    memcpy(path + fl + 1, name, len + 1);
    return fs_stat(path, &st) == FS_OK && !st.is_dir;
}

static void list_scripts(void) {
    size_t cursor = 0, n = 0;
    struct fs_entry e;
    while (fs_list(SCRIPTS_FOLDER, &cursor, &e)) {
        if (e.is_dir) continue;
        if (n == 0) kprint("Scripts in " SCRIPTS_FOLDER ":");
        kputc(' ');
        kprint(e.name);
        n++;
    }
    if (n) kputc('\n');
    else kprint("There are no scripts in " SCRIPTS_FOLDER " yet.\n");
}

/* ---------- Filling in $1, $*, ... ---------- */
struct words { const char *text[MAX_WORDS + 1]; size_t len[MAX_WORDS + 1]; int count; const char *all; };

static void add(char *out, size_t *n, const char *s, size_t len) {
    for (size_t i = 0; i < len && *n < LINE_MAX - 1; i++) out[(*n)++] = s[i];
}

static void expand(const char *line, size_t len, const struct words *w, char *out) {
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        char c = line[i];
        if (c == '$' && i + 1 < len) {
            char d = line[i + 1];
            if (d >= '0' && d <= '9') {
                int k = d - '0';
                if (k <= w->count) add(out, &n, w->text[k], w->len[k]);
                i++;
                continue;
            }
            if (d == '*') { add(out, &n, w->all, strlen(w->all)); i++; continue; }
            if (d == '$') { add(out, &n, "$", 1); i++; continue; }
        }
        add(out, &n, &c, 1);
    }
    out[n] = '\0';
}

/* Ctrl+C waiting? Other keys are put back for whatever reads them next. */
static bool stop_requested(void) {
    if (!kbd_key_waiting()) return false;
    char c = kbd_getkey();
    if (c == KEY_CTRL('c')) return true;
    console_push_key(console_current(), c);
    return false;
}

/* ---------- Running one ---------- */
static void run_script(const char *path, const struct words *w) {
    uint64_t size;
    if (fs_size(path, &size) != FS_OK) { kprint("Can't read the script.\n"); return; }
    if (size > SCRIPT_MAX) { kprint("That script is too big (the limit is 16 KB).\n"); return; }
    char *text = kmalloc((size_t)size + 1);
    if (!text) { kprint("Out of memory.\n"); return; }
    size_t got = 0;
    if (fs_read(path, 0, text, (size_t)size, &got) != FS_OK) { kfree(text); kprint("Can't read the script.\n"); return; }
    text[got] = '\0';

    depth++;
    /* (Ed9 V3.1) Nobody is typing these lines: the shell is "unattended"
       and may not change /scripts, /presets, /system, trust or sandboxes. */
    bool was_unattended = thread_unattended();
    thread_set_unattended(true);
    char line[LINE_MAX];
    size_t i = 0, number = 0;
    while (i < got) {
        size_t end = i;
        while (end < got && text[end] != '\n') end++;
        number++;
        size_t a = i, b = end;
        while (a < b && (text[a] == ' ' || text[a] == '\t')) a++;
        while (b > a && (text[b - 1] == ' ' || text[b - 1] == '\r' || text[b - 1] == '\t')) b--;
        i = end + 1;
        if (a == b || text[a] == '#') continue;            /* blank line or a note */

        if (stop_requested()) { kprint("^C  (script stopped)\n"); break; }
        expand(text + a, b - a, w, line);
        if (strncmp(line, "exit", 4) == 0 && (line[4] == '\0' || line[4] == ' ')) break;   /* ends the script */

        uint8_t colour = console_get_color();
        console_set_color(0x08);
        kprint("> ");
        kprint(line);
        kputc('\n');
        console_set_color(colour);
        shell_execute(line);
    }
    (void)number;
    thread_set_unattended(was_unattended);
    depth--;
    kfree(text);
}

void cmd_run(const char *args) {
    if (security_safe_mode()) { kprint("Safe mode: scripts don't run. (You can still read, edit or delete them.)\n"); return; }
    if (!*args) {
        kprint("usage: run <script> [words...]   runs a text file of commands, one per line\n"
               "A name is looked for in " SCRIPTS_FOLDER "; for a script elsewhere give its path ('run ./x').\n"
               "Make one with e.g. 'edit /scripts/hello'.\n"
               "Inside, $1..$9 are the words after the name, $* all of them; lines starting with # are notes.\n");
        list_scripts();
        return;
    }
    if (depth >= MAX_DEPTH) { kprint("Scripts are running scripts too deep (8 levels); stopping.\n"); return; }

    /* Split the arguments into words; word 0 is the script's name. */
    struct words w = { .count = -1 };
    const char *p = args;
    while (*p && w.count < MAX_WORDS) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != ' ') p++;
        w.count++;
        w.text[w.count] = s;
        w.len[w.count] = (size_t)(p - s);
        if (w.count == 0) { while (*p == ' ') p++; w.all = p; p = w.all; }
    }

    char name[FS_PATH_MAX], path[FS_PATH_MAX];
    size_t nl = w.len[0] < FS_PATH_MAX - 1 ? w.len[0] : FS_PATH_MAX - 1;
    memcpy(name, w.text[0], nl);
    name[nl] = '\0';
    if (!find_script(name, path, sizeof path)) {
        kprint("No script called '");
        kprint(name);
        kprint(has_path(name) ? "' there.\n" : "' in " SCRIPTS_FOLDER " (for one elsewhere, give its path: 'run ./x').\n");
        return;
    }
    run_script(path, &w);
}

/* (Ed9 V3.1) The startup script runs as you, with no checks, at every
   start, so it's the prize for anything that wants to stay. If it isn't
   the version you last approved (or changed yourself, typing), you see
   it first and decide. */
static bool startup_review(void) {
    if (security_startup_approved()) return true;
    static char text[900];
    size_t n = 0;
    const char *head = STARTUP_SCRIPT " has changed since you last approved it\n"
                       "(or this is the first start since Crimson OS began checking).\n"
                       "It runs as you, with no checks, at every start. It says:\n\n  ";
    for (const char *c = head; *c; c++) text[n++] = *c;
    char buf[600];
    size_t got = 0;
    fs_read(STARTUP_SCRIPT, 0, buf, sizeof buf - 1, &got);
    int lines = 0;
    size_t used = 0;                               /* how much of the script was shown */
    for (; used < got && lines < 12 && n < sizeof text - 80; used++) {
        char c = buf[used];
        if (c == '\r') continue;
        if (c == '\n') { lines++; if (used + 1 < got) { text[n++] = '\n'; text[n++] = ' '; text[n++] = ' '; } continue; }
        text[n++] = (unsigned char)c >= 0x20 && (unsigned char)c <= 0x7E ? c : '?';
    }
    if (n >= 2 && text[n - 1] == ' ' && text[n - 2] == ' ') n -= 2;
    uint64_t whole = 0;
    fs_size(STARTUP_SCRIPT, &whole);
    bool cut = used < whole;                       /* more of it than was shown */
    const char *more = cut ? "\n  ...\n\nRun it now, and at later starts?" : "\n\nRun it now, and at later starts?";
    for (const char *c = more; *c && n < sizeof text - 1; c++) text[n++] = *c;
    text[n] = '\0';
    static const char *const b[] = { "Run it", "Don't run it" };
    int a = wm_ask("THE STARTUP SCRIPT CHANGED", text, b, 2, 1);
    if (a < 0) {                                   /* no desktop: ask in text */
        kprint(text);
        kprint(" [y/N] ");
        char k = kbd_getkey();
        kputc(k); kputc('\n');
        a = k == 'y' || k == 'Y' ? 0 : 1;
    }
    if (a == 0) {
        security_startup_approve();
        security_log("startup", "the changed startup script was approved (by you)", true);
        return true;
    }
    security_log("startup", "the changed startup script was NOT run (your choice)", false);
    security_alert("startup", "a changed /scripts/startup was held back; look at it (in safe mode if unsure)");
    kprint(STARTUP_SCRIPT " wasn't run: it changed, and you didn't approve it. Look at it with 'read " STARTUP_SCRIPT "'.\n");
    return false;
}

void scripts_startup(void) {
    struct fs_stat st;
    if (fs_stat(STARTUP_SCRIPT, &st) != FS_OK || st.is_dir) return;
    if (security_safe_mode()) { kprint("Safe mode: " STARTUP_SCRIPT " wasn't run.\n"); return; }
    if (!startup_review()) return;
    kprint("Running " STARTUP_SCRIPT "...\n");
    struct words w = { .count = 0, .text = { "startup" }, .len = { 7 }, .all = "" };
    run_script(STARTUP_SCRIPT, &w);
}

size_t scripts_complete(const char **out, size_t max) {
    static char names[32][FS_NAME_MAX];
    size_t cursor = 0, n = 0;
    struct fs_entry e;
    while (n < max && n < 32 && fs_list(SCRIPTS_FOLDER, &cursor, &e)) {
        if (e.is_dir) continue;
        memcpy(names[n], e.name, FS_NAME_MAX);
        out[n] = names[n];
        n++;
    }
    return n;
}
