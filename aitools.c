/* aitools.c — the list of tools an AI may use, and the check each call goes
   through before anyone is asked. See aitools.h.

   Tools that do what a shell command does are turned into that command and
   checked by aicheck.c. The others (writing text, scripts, programs) are
   checked here. The same places stay closed: /system and /private even for
   looking, /scripts and /presets for changing. write_script is the one way
   into /scripts, and only for a new script, never the startup one.

   Not here on purpose: formatting, writing sectors, stopping programs,
   installing them, and changing trust, permissions or sandboxes.

   tests/ai/tooltest.c tries all this on the Mac. */

#include <stdint.h>
#include "aitools.h"
#include "lineedit.h"
#include "process.h"
#include "scripts.h"
#include "security.h"
#include "shell.h"
#include "string.h"
#include "thread.h"

const struct ai_tool ai_tools[] = {
    { "find_file",    "<words>",              "look for words in file names and inside files", HOW_FIND,   false, 0 },
    { "read_file",    "<file>",               "show a text file",                              HOW_SHELL,  false, 0 },
    { "list_folder",  "[folder]",             "show what's in a folder",                       HOW_SHELL,  false, 0 },
    { "write_doc",    "<file> <text>",        "write a text file",                             HOW_WRITE,  true,  0 },
    { "add_to_file",  "<file> <text>",        "add text to the end of a file",                 HOW_ADD,    true,  0 },
    { "rename",       "<file> <new name>",    "rename a file, or move it into a folder",       HOW_SHELL,  true,  0 },
    { "copy",         "<file> <new name>",    "copy a file",                                   HOW_SHELL,  true,  0 },
    { "make_folder",  "<folder>",             "make a folder",                                 HOW_SHELL,  true,  0 },
    { "delete",       "<file>",               "delete a file, or an empty folder",             HOW_SHELL,  true,  0 },
    { "write_script", "<name> <lines>",       "make a new script (it doesn't run it)",         HOW_SCRIPT, true,  0 },
    { "run_script",   "<script> [words]",     "run a script",                                  HOW_SHELL,  true,  0 },
    { "system_info",  "memory|disks|threads|uptime", "about this computer",                    HOW_SHELL,  false, 0 },
    { "open_program", "<program> [file]",     "open a program's window",                       HOW_OPEN,   false, 0 },
    { "power",        "off|restart",          "switch off, or restart",                        HOW_SHELL,  true,  0 },
    { "say",          "<text>",               "answer in words",                               HOW_SAY,    false, 0 },
    { "cannot",       "<why>",                "say that it can't be done",                     HOW_SAY,    false, 0 },
    { "web_answer",   "<question>",           "look for an answer on the web",                 HOW_LATER,  true,  5 },
    { "point_at",     "<button>",             "put a ring around a button",                    HOW_LATER,  false, 6 },
    { "click",        "<button>",             "press a button",                                HOW_LATER,  true,  7 },
    { "type_text",    "<box> <text>",         "type into a box",                               HOW_LATER,  true,  7 },
};
const int ai_n_tools = sizeof ai_tools / sizeof ai_tools[0];

const struct ai_tool *ai_tool_find(const char *name, size_t len) {
    for (int i = 0; i < ai_n_tools; i++)
        if (strlen(ai_tools[i].name) == len && strncmp(ai_tools[i].name, name, len) == 0) return &ai_tools[i];
    return NULL;
}

/* ---------- Small helpers ---------- */
static bool same(const char *a, const char *b) { return strcmp(a, b) == 0; }
/* Adds to a text; false if it didn't fit. */
static bool put(char *out, size_t max, const char *s) {
    size_t n = strlen(out);
    while (*s && n < max - 1) out[n++] = *s++;
    out[n] = '\0';
    return *s == '\0';
}
static enum ai_verdict no(struct ai_call *o, const char *a, const char *b, const char *c) {
    ai_say(&o->c, a); ai_say(&o->c, b); ai_say(&o->c, c);
    return AI_REFUSED;
}
static enum ai_verdict left_out(struct ai_call *o) {
    return no(o, o->tool->name, " needs: ", o->tool->needs);
}
/* Adds a word to the log's line; "..." at the end if it didn't fit. */
static void log_word(struct ai_call *o, const char *s) {
    size_t max = sizeof o->c.log;
    if (put(o->c.log, max, " ") && put(o->c.log, max, s)) return;
    memcpy(o->c.log + max - 4, "...", 4);
}
/* For the log: the tool, and `n` places as full paths. */
static void log_places(struct ai_call *o, const char *args, int n) {
    char a[FS_PATH_MAX], full[FS_PATH_MAX];
    o->c.log[0] = '\0';
    put(o->c.log, sizeof o->c.log, o->tool->name);
    while (n-- > 0 && (args = ai_word(args, a, sizeof a))) {
        log_word(o, security_absolute(a, full, sizeof full) ? full : a);
    }
}

/* ---------- Texts ---------- */
/* Copies a text, with \n as a new line and \\ as a backslash. Everything
   in it has to be visible, or the question wouldn't show the truth. */
static bool take_text(struct ai_call *o, const char *s) {
    size_t n = 0;
    int lines = 1;
    for (; *s; s++) {
        char c = *s;
        if (c == '\\' && s[1] == 'n') { c = '\n'; s++; }
        else if (c == '\\' && s[1] == '\\') s++;
        if (c != '\n' && (c < ' ' || c > '~')) { no(o, "The text has characters that can't be shown.", "", ""); return false; }
        if (n >= AI_TEXT_MAX) { no(o, "The text is too long (the limit is 1000 characters).", "", ""); return false; }
        o->text[n++] = c;
    }
    while (n && (o->text[n - 1] == '\n' || o->text[n - 1] == ' ')) n--;
    o->text[n] = '\0';
    for (size_t i = 0; i < n; i++) if (o->text[i] == '\n') lines++;
    if (n == 0) { left_out(o); return false; }
    if (lines > AI_TEXT_LINES) { no(o, "The text has too many lines (the limit is 16, so that you can see them all).", "", ""); return false; }
    return true;
}

/* ---------- write_doc, add_to_file ---------- */
static enum ai_verdict check_write(struct ai_call *o, const char *args) {
    char a[FS_PATH_MAX];
    struct fs_stat st;
    bool add = o->tool->how == HOW_ADD;
    const char *rest = ai_word(args, a, sizeof a);
    if (!rest || !*rest) return left_out(o);
    log_places(o, args, 1);
    if (!ai_place(&o->c, a, o->path, true) || !take_text(o, rest)) return AI_REFUSED;
    bool exists = fs_stat(o->path, &st) == FS_OK;
    if (exists && st.is_dir) return no(o, o->path, " is a folder, not a file.", "");
    if (add && exists && !ai_is_text(o->path)) return no(o, o->path, " isn't a text file.", "");
    if (add && !exists) {
        ai_say(&o->c, "There's no file called "); ai_say(&o->c, a); ai_say(&o->c, " here.");
        if (ai_similar(&o->c, a, false)) return AI_REFUSED;
        ai_say(&o->c, "\n");
    }
    if (!exists)  { ai_say(&o->c, "This makes a new file, "); ai_say(&o->c, o->path); }
    else if (add) { ai_say(&o->c, "This adds to the end of "); ai_say(&o->c, o->path); }
    else          { ai_say(&o->c, "This REPLACES everything in "); ai_say(&o->c, o->path); ai_say_size(&o->c, st.size); }
    ai_say(&o->c, ". The text:");
    return AI_ASK;
}

/* ---------- write_script ---------- */
/* What an AI's script may use. Anything else has to be written by you. */
static const char *const script_commands[] = {
    "echo", "sleep", "color", "clear", "exit", "about", "help", "uptime", "meminfo", "threads", "disks",
    "list", "read", "author", "addon", "delete", "rename", "copy", "mkdir", "rmdir", "cd", "pwd",
    "run", "beep", "volume", "sound", "net", "reboot", "shutdown",
};
static bool script_may(const char *name) {
    for (size_t i = 0; i < sizeof script_commands / sizeof script_commands[0]; i++) if (same(script_commands[i], name)) return true;
    /* Crimson OS's own programs, but not winrun, which runs other people's. */
    return apps_builtin(name) && !same(name, "winrun");
}

static enum ai_verdict check_script(struct ai_call *o, const char *args) {
    char name[FS_NAME_MAX], full[FS_PATH_MAX];
    struct fs_stat st;
    const char *rest = ai_word(args, name, sizeof name);
    if (!rest || !*rest) return left_out(o);
    log_word(o, name);
    /* A script from somewhere else (or a preset) may not make scripts through here. */
    if (thread_unattended()) { o->c.closed = true; return no(o, "write_script only works when you're the one asking (not from a script or a program).", "", ""); }
    for (const char *p = name; *p; p++) {
        bool ok = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' || (*p == '-' && p != name);
        if (!ok) return no(o, "A script's name has only letters, digits, - and _ (not ", name, ").");
    }
    o->path[0] = '\0';
    put(o->path, sizeof o->path, SCRIPTS_FOLDER "/");
    put(o->path, sizeof o->path, name);
    if (!security_absolute(o->path, full, sizeof full) || security_is_startup(full)) {
        o->c.closed = true;
        return no(o, "The startup script runs by itself at every start, so the AI can't write it.", "", "");
    }
    if (fs_stat(o->path, &st) == FS_OK) return no(o, o->path, " is already there, and the AI can't change a script. Use another name, or delete it yourself first.", "");
    if (!take_text(o, rest)) return AI_REFUSED;

    bool does = false;
    for (const char *p = o->text; *p; ) {
        size_t len = 0;
        while (p[len] && p[len] != '\n') len++;
        char line[LINE_MAX], cmd[32];
        if (len >= sizeof line) return no(o, "A line of the script is too long.", "", "");
        memcpy(line, p, len);
        line[len] = '\0';
        p += len + (p[len] == '\n');
        const char *l = line;
        while (*l == ' ') l++;
        if (!*l || *l == '#') continue;
        if (!ai_word(l, cmd, sizeof cmd)) return no(o, "This line isn't a command: ", line, "");
        if (!script_may(cmd)) return no(o, "A script written by the AI can't use '", cmd, shell_is_command(cmd) ? "'." : "' (there's no such command).");
        does = true;
    }
    if (!does) return no(o, "The script has no commands in it.", "", "");
    ai_say(&o->c, "This makes a new script, "); ai_say(&o->c, o->path);
    ai_say(&o->c, ". It doesn't run it. The script:");
    return AI_ASK;
}

/* ---------- open_program ---------- */
static char low(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static enum ai_verdict check_open(struct ai_call *o, const char *args) {
    char want[32], a[FS_PATH_MAX];
    struct fs_stat st;
    const char *rest = ai_word(args, want, sizeof want);
    if (!rest) return left_out(o);
    for (char *p = want; *p; p++) *p = low(*p);
    bool windowed = false, found = false;
    for (int i = 0; i < apps_count() && !found; i++) {
        char name[32], lower[32];
        if (!apps_info(i, name, &windowed)) continue;
        size_t k = 0;
        for (; name[k]; k++) lower[k] = low(name[k]);
        lower[k] = '\0';
        if (same(lower, want)) { found = true; put(o->program, sizeof o->program, name); }
    }
    if (!found) return no(o, "There's no program called ", want, " ('apps' lists them).");
    log_word(o, o->program);
    if (!windowed) return no(o, o->program, " has no window: it works in a terminal. Type its name there.", "");
    bool own = apps_builtin(o->program);
    if (*rest) {
        /* Only programs that take a file. The Browser would take it for an address. */
        bool folder = same(o->program, "files");
        if (!own || !(folder || same(o->program, "editor") || same(o->program, "paint")))
            return no(o, "The AI can't give ", o->program, " a file to open.");
        if (!ai_word(rest, a, sizeof a) || *ai_word(rest, a, sizeof a)) return no(o, "It gave more than one file (names can't have spaces).", "", "");
        if (!ai_place(&o->c, a, o->path, false) || !ai_there(&o->c, a, folder, &st)) return AI_REFUSED;
        log_word(o, o->path);
    }
    if (own) return AI_RUN;
    ai_say(&o->c, "This opens "); ai_say(&o->c, o->program); ai_say(&o->c, ", a program you installed.");
    return AI_ASK;
}

/* ---------- Tools that are a shell command ---------- */
static enum ai_verdict by_command(struct ai_call *o, const char *name, const char *args) {
    char line[160] = "", log[sizeof o->c.log];
    bool fits = put(line, sizeof line, name) && put(line, sizeof line, " ") && put(line, sizeof line, args);
    if (!fits) return no(o, "That's too long.", "", "");
    for (int i = 0; i < ai_n_commands; i++) {
        if (!same(ai_commands[i].name, name)) continue;
        memcpy(log, o->c.log, sizeof log);
        enum ai_verdict v = ai_check(&ai_commands[i], line, &o->c);   /* (clears o->c first) */
        memcpy(o->c.log, log, sizeof log);
        return v;
    }
    return no(o, "There's no command for that.", "", "");
}

static enum ai_verdict check_shell(struct ai_call *o, const char *args) {
    const char *t = o->tool->name;
    char a[FS_PATH_MAX], full[FS_PATH_MAX];
    struct fs_stat st;
    const char *rest = ai_word(args, a, sizeof a);

    if (same(t, "list_folder")) {
        if (!*args) { put(o->c.line, sizeof o->c.line, "list"); return AI_RUN; }
        if (!rest) return no(o, "That name is too long.", "", "");
        log_places(o, args, 1);
        if (*rest) return no(o, "It gave more than one folder (names can't have spaces).", "", "");
        if (!ai_place(&o->c, a, full, false) || !ai_there(&o->c, a, true, &st)) return AI_REFUSED;
        if (!put(o->c.line, sizeof o->c.line, "list ") || !put(o->c.line, sizeof o->c.line, a)) return no(o, "That name is too long.", "", "");
        return AI_RUN;
    }
    if (!rest) return left_out(o);

    if (same(t, "system_info") || same(t, "power")) {
        static const char *const words[][3] = {
            { "system_info", "memory", "meminfo" }, { "system_info", "disks", "disks" },
            { "system_info", "threads", "threads" }, { "system_info", "uptime", "uptime" },
            { "power", "off", "shutdown" }, { "power", "restart", "reboot" },
        };
        for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) {
            if (!same(words[i][0], t) || !same(words[i][1], a) || *rest) continue;
            log_word(o, a);
            return by_command(o, words[i][2], "");
        }
        return left_out(o);
    }
    if (same(t, "rename") || same(t, "copy")) {
        if (!*rest) return left_out(o);
        log_places(o, args, 2);
        return by_command(o, t, args);
    }
    if (same(t, "run_script")) {                              /* the words for it aren't logged */
        bool path = false;                                    /* a plain name is in /scripts, as in aicheck.c */
        for (const char *p = a; *p; p++) if (*p == '/') path = true;
        if (path) log_places(o, args, 1);
        else {
            full[0] = '\0';
            log_word(o, put(full, sizeof full, SCRIPTS_FOLDER "/") && put(full, sizeof full, a) ? full : a);
        }
        return by_command(o, "run", args);
    }
    log_places(o, args, 1);
    if (same(t, "make_folder")) return by_command(o, "mkdir", args);
    if (same(t, "delete")) return by_command(o, fs_stat(a, &st) == FS_OK && st.is_dir ? "rmdir" : "delete", args);
    if (same(t, "read_file")) {
        enum ai_verdict v = by_command(o, "read", args);
        if (v == AI_RUN && !ai_is_text(a)) return no(o, a, " isn't a text file.", "");
        return v;
    }
    return no(o, "Crimson OS has no check for that tool, so the AI can't use it.", "", "");
}

/* ---------- The check ---------- */
enum ai_verdict ai_tool_check(const char *line, struct ai_call *o) {
    memset(o, 0, sizeof *o);
    while (*line == ' ') line++;
    size_t n = 0;
    while (line[n] && line[n] != ' ') n++;
    o->tool = ai_tool_find(line, n);
    if (!o->tool) return no(o, "There's no tool by that name.", "", "");
    const char *args = line + n;
    while (*args == ' ') args++;
    put(o->c.log, sizeof o->c.log, o->tool->name);

    enum ai_verdict v = AI_REFUSED;
    switch (o->tool->how) {
        case HOW_SHELL:  v = check_shell(o, args); break;
        case HOW_WRITE:
        case HOW_ADD:    v = check_write(o, args); break;
        case HOW_SCRIPT: v = check_script(o, args); break;
        case HOW_OPEN:   v = check_open(o, args); break;
        case HOW_SAY:    v = take_text(o, args) ? AI_RUN : AI_REFUSED; break;
        case HOW_LATER:  no(o, o->tool->name, " isn't built yet.", ""); break;
        case HOW_FIND: {
            char w[32];
            int words = 0;
            const char *p = args;
            while (p && *p) { p = ai_word(p, w, sizeof w); words++; }
            if (!words) return left_out(o);
            if (!p || words > AI_FIND_WORDS) return no(o, "It can look for up to 6 words, of up to 31 letters each.", "", "");
            v = take_text(o, args) ? AI_RUN : AI_REFUSED;
            break;
        }
    }
    /* Whatever happened above: a tool that changes things never just runs. */
    if (v == AI_RUN && o->tool->asks) { ai_say(&o->c, "This changes something."); v = AI_ASK; }
    return v;
}
