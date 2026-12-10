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

#define SCRIPT_MAX  (16 * 1024)     /* biggest script, in bytes */
#define MAX_DEPTH   8
#define MAX_WORDS   9

static int depth = 0;     /* scripts running inside scripts (per system, not per window) */

/* ---------- Finding a script ---------- */
/* Fills `path` with where the script is: as given if that's a file (or
   has a '/' in it), else in /scripts. False if there's no such file. */
static bool find_script(const char *name, char *path, size_t max) {
    struct fs_stat st;
    bool has_slash = false;
    for (const char *p = name; *p; p++) if (*p == '/') has_slash = true;
    size_t len = strlen(name);
    if (len >= max) return false;
    memcpy(path, name, len + 1);
    if (fs_stat(path, &st) == FS_OK && !st.is_dir) return true;
    if (has_slash) return false;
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
    depth--;
    kfree(text);
}

void cmd_run(const char *args) {
    if (security_safe_mode()) { kprint("Safe mode: scripts don't run. (You can still read, edit or delete them.)\n"); return; }
    if (!*args) {
        kprint("usage: run <script> [words...]   runs a text file of commands, one per line\n"
               "Scripts are looked for here, then in " SCRIPTS_FOLDER ". Make one with e.g. 'edit /scripts/hello'.\n"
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
        kprint("' here or in " SCRIPTS_FOLDER ".\n");
        return;
    }
    run_script(path, &w);
}

void scripts_startup(void) {
    struct fs_stat st;
    if (fs_stat(STARTUP_SCRIPT, &st) != FS_OK || st.is_dir) return;
    if (security_safe_mode()) { kprint("Safe mode: " STARTUP_SCRIPT " wasn't run.\n"); return; }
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
