/* aicheck.c — the checks between the AI and the shell. See aicheck.h.

   - A file it wants to read, change or delete has to exist. If it
     doesn't, similar names are offered and nothing runs.
   - The question shows the real place ("/notes/plan.txt"), and says when
     something would be lost (author replaces a whole file).
   - /system and /private are closed to the AI, even for looking, and it
     can't change /scripts or /presets: those hold commands that run
     later. (aicmds.c also runs its commands "unattended", so the shell's
     own check refuses the last two again.)
   - The line that runs is put together again from the checked parts, so
     nothing the question didn't show can come along.

   tests/ai/checktest.c tries all this on the Mac. */

#include <stdint.h>
#include "aicheck.h"
#include "fs.h"
#include "scripts.h"
#include "security.h"
#include "string.h"

/* ---------- Putting text together ---------- */
static void put(char *out, size_t max, const char *s) {
    size_t n = strlen(out);
    while (*s && n < max - 1) out[n++] = *s++;
    out[n] = '\0';
}
void ai_say(struct ai_checked *o, const char *s) { put(o->say, sizeof o->say, s); }
void ai_say_size(struct ai_checked *o, uint64_t bytes) {
    char d[24];
    int k = 23;
    const char *unit = bytes == 1 ? " byte" : " bytes";
    if (bytes >= 10240) { bytes /= 1024; unit = " KB"; }
    d[k] = '\0';
    do { d[--k] = (char)('0' + bytes % 10); bytes /= 10; } while (bytes);
    ai_say(o, " ("); ai_say(o, d + k); ai_say(o, unit); ai_say(o, ")");
}

static char low(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static bool same_word(const char *a, const char *b) {
    while (*a && low(*a) == low(*b)) { a++; b++; }
    return *a == *b;
}
bool ai_within(const char *abs, const char *top) {        /* top itself, or inside it (capitals ignored) */
    size_t i = 0;
    for (; top[i]; i++) if (low(abs[i]) != low(top[i])) return false;
    return abs[i] == '\0' || abs[i] == '/';
}

/* Copies the next word of p into out; returns what follows, or NULL if
   there's no word or it's too long. */
const char *ai_word(const char *p, char *out, size_t max) {
    size_t n = 0;
    while (*p == ' ') p++;
    while (p[n] && p[n] != ' ') n++;
    if (n == 0 || n >= max) return NULL;
    memcpy(out, p, n);
    out[n] = '\0';
    p += n;
    while (*p == ' ') p++;
    return p;
}

/* ---------- Similar names ---------- */
/* How many letters have to be added, dropped or changed to turn a into b. */
static int distance(const char *a, const char *b) {
    int row[FS_NAME_MAX + 1];
    int la = (int)strlen(a), lb = (int)strlen(b);
    if (la >= FS_NAME_MAX || lb >= FS_NAME_MAX) return 99;
    for (int j = 0; j <= lb; j++) row[j] = j;
    for (int i = 1; i <= la; i++) {
        int corner = row[0];
        row[0] = i;
        for (int j = 1; j <= lb; j++) {
            int best = corner + (low(a[i - 1]) != low(b[j - 1]));
            if (row[j] + 1 < best) best = row[j] + 1;
            if (row[j - 1] + 1 < best) best = row[j - 1] + 1;
            corner = row[j];
            row[j] = best;
        }
    }
    return row[lb];
}
/* One inside the other: "shop.txt" in "toshop.txt", "notes" in "notes.txt". */
static bool contains(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    if (lb < 3) return false;
    for (size_t i = 0; i + lb <= la; i++) {
        size_t k = 0;
        while (k < lb && low(a[i + k]) == low(b[k])) k++;
        if (k == lb) return true;
    }
    return false;
}

/* Adds " Did you mean ...?" with up to 3 names from the same folder. */
bool ai_similar(struct ai_checked *o, const char *path, bool folders) {
    char dir[FS_PATH_MAX];
    size_t cut = 0, len = strlen(path);
    if (len >= sizeof dir) return false;
    memcpy(dir, path, len + 1);
    for (size_t i = 0; i < len; i++) if (path[i] == '/') cut = i + 1;
    const char *name = path + cut;
    dir[cut] = '\0';                                          /* "" is the current folder */
    size_t cursor = 0;
    struct fs_entry e;
    int found = 0;
    while (found < 3 && fs_list(dir, &cursor, &e)) {
        if (e.is_dir != folders) continue;
        int allowed = strlen(name) >= 6 ? 2 : 1;
        if (distance(name, e.name) > allowed && !contains(name, e.name) && !contains(e.name, name)) continue;
        ai_say(o, found ? ", " : " Did you mean ");
        ai_say(o, dir); ai_say(o, e.name);
        found++;
    }
    if (found) ai_say(o, "?");
    return found > 0;
}

/* ---------- Places ---------- */
/* The full path, if the AI may use it. Says why if not. */
bool ai_place(struct ai_checked *o, const char *path, char *abs, bool changes) {
    if (!security_absolute(path, abs, FS_PATH_MAX)) { ai_say(o, "Can't tell where "); ai_say(o, path); ai_say(o, " is."); return false; }
    bool shut = ai_within(abs, "/system") || ai_within(abs, "/private");
    if (shut || (changes && security_protection(abs) != 0)) {
        ai_say(o, abs);
        ai_say(o, shut ? " is closed to the AI." : " can hold commands that run later, so the AI can't change it.\nYou can, by typing the command yourself.");
        o->closed = true;
        return false;
    }
    return true;
}

/* It has to be there, as a file or a folder. */
bool ai_there(struct ai_checked *o, const char *path, bool folder, struct fs_stat *st) {
    if (fs_stat(path, st) != FS_OK) {
        ai_say(o, folder ? "There's no folder called " : "There's no file called ");
        ai_say(o, path); ai_say(o, " here.");
        ai_similar(o, path, folder);
        return false;
    }
    if (st->is_dir != folder) {
        ai_say(o, path);
        ai_say(o, folder ? " is a file, not a folder." : " is a folder, not a file.");
        return false;
    }
    return true;
}

/* Where `to` really is: something put into a folder keeps its own name. */
static bool landing(const char *from, const char *to, char *out) {
    struct fs_stat st;
    size_t n = strlen(to);
    if (n >= FS_PATH_MAX) return false;
    memcpy(out, to, n + 1);
    if (fs_stat(to, &st) != FS_OK || !st.is_dir) return true;
    const char *base = from;
    for (const char *p = from; *p; p++) if (*p == '/' && p[1]) base = p + 1;
    size_t bl = strlen(base);
    if (n + 1 + bl >= FS_PATH_MAX) return false;
    out[n] = '/';
    memcpy(out + n + 1, base, bl + 1);
    return true;
}

/* ---------- The check ---------- */
static enum ai_verdict check(const struct ai_command *cmd, const char *args, struct ai_checked *o) {
    char a[FS_PATH_MAX], b[FS_PATH_MAX], full[FS_PATH_MAX], full2[FS_PATH_MAX];
    struct fs_stat st;
    #define IS(n) (strcmp(cmd->name, n) == 0)
    #define LINE(s) put(o->line, sizeof o->line, s)
    #define LOG(s) put(o->log, sizeof o->log, s)

    if (!cmd->takes_args) {                                   /* always the same line */
        LINE(cmd->run ? cmd->run : cmd->name);
        LOG(o->line);
        if (!cmd->ask) return AI_RUN;
        ai_say(o, cmd->ask);
        return AI_ASK;
    }

    const char *rest = ai_word(args, a, sizeof a);
    if (!rest || (cmd->takes_args == 2 && !*rest)) {
        ai_say(o, "It left out part of the command. Try saying it another way.");
        return AI_REFUSED;
    }
    LINE(cmd->name); LINE(" "); LINE(a);
    LOG(cmd->name); LOG(" "); LOG(a);

    if (IS("run")) {                                          /* a plain name is a script in /scripts */
        bool path = false;
        for (const char *p = a; *p; p++) if (*p == '/') path = true;
        b[0] = '\0';
        if (!path) put(b, sizeof b, SCRIPTS_FOLDER "/");
        put(b, sizeof b, a);
        if (!ai_place(o, b, full, false) || !ai_there(o, b, false, &st)) return AI_REFUSED;
        if (*rest) { LINE(" "); LINE(rest); }                 /* words for the script */
        ai_say(o, "This runs the script "); ai_say(o, full); ai_say_size(o, st.size);
        if (*rest) { ai_say(o, " with: "); ai_say(o, rest); }
        ai_say(o, ".\nIt can do anything its commands do. To see them first: read "); ai_say(o, full);
        return AI_ASK;
    }

    if (IS("author") || IS("addon")) {                        /* a file, and a text to the end of the line */
        bool add = IS("addon");
        if (!ai_place(o, a, full, true)) return AI_REFUSED;
        bool exists = fs_stat(a, &st) == FS_OK;
        if (exists && st.is_dir) { ai_say(o, a); ai_say(o, " is a folder, not a file."); return AI_REFUSED; }
        if (add && !exists) {
            ai_say(o, "There's no file called "); ai_say(o, a); ai_say(o, " here.");
            if (ai_similar(o, a, false)) return AI_REFUSED;     /* probably meant that one */
            ai_say(o, "\n");
        }
        LINE(" "); LINE(rest);
        if (exists && !add) { ai_say(o, "This REPLACES everything in "); ai_say(o, full); ai_say_size(o, st.size); }
        else if (exists)    { ai_say(o, "This adds a line to "); ai_say(o, full); }
        else                { ai_say(o, "This makes a new file, "); ai_say(o, full); }
        ai_say(o, ".\nThe text: "); ai_say(o, rest);
        return AI_ASK;
    }

    /* The rest are one or two names, and nothing more. */
    const char *after = rest;
    if (cmd->takes_args == 2) {
        after = ai_word(rest, b, sizeof b);
        if (!after) { ai_say(o, "The second name is too long."); return AI_REFUSED; }
        LINE(" "); LINE(b);
        LOG(" "); LOG(b);
    }
    if (*after) {
        ai_say(o, "It gave more names than '"); ai_say(o, cmd->name); ai_say(o, "' takes (names can't have spaces). Try saying it another way.");
        return AI_REFUSED;
    }

    if (IS("read") || IS("cd")) {
        if (!ai_place(o, a, full, false) || !ai_there(o, a, IS("cd"), &st)) return AI_REFUSED;
        return AI_RUN;
    }
    if (IS("mkdir")) {
        if (!ai_place(o, a, full, true)) return AI_REFUSED;
        if (fs_stat(a, &st) == FS_OK) { ai_say(o, full); ai_say(o, " is already there."); return AI_REFUSED; }
        ai_say(o, "This makes a new folder, "); ai_say(o, full); ai_say(o, ".");
        return AI_ASK;
    }
    if (IS("rmdir")) {
        if (!ai_place(o, a, full, true) || !ai_there(o, a, true, &st)) return AI_REFUSED;
        ai_say(o, "This deletes the folder "); ai_say(o, full); ai_say(o, " (only if it's empty).");
        return AI_ASK;
    }
    if (IS("delete")) {
        if (!ai_place(o, a, full, true)) return AI_REFUSED;
        if (!ai_there(o, a, false, &st)) {
            if (fs_stat(a, &st) == FS_OK) { ai_say(o, " An empty folder can be deleted with: rmdir "); ai_say(o, a); }
            return AI_REFUSED;
        }
        ai_say(o, "This DELETES "); ai_say(o, full); ai_say_size(o, st.size); ai_say(o, " for good. There's no undo.");
        return AI_ASK;
    }
    if (IS("rename") || IS("copy")) {
        bool copy = IS("copy");
        char to[FS_PATH_MAX];
        if (!ai_place(o, a, full, !copy)) return AI_REFUSED;
        if (fs_stat(a, &st) != FS_OK || (copy && st.is_dir)) { ai_there(o, a, false, &st); return AI_REFUSED; }
        if (!landing(a, b, to)) { ai_say(o, "The new name is too long."); return AI_REFUSED; }
        if (!ai_place(o, b, full2, true) || !ai_place(o, to, full2, true)) return AI_REFUSED;
        if (fs_stat(to, &st) == FS_OK) { ai_say(o, full2); ai_say(o, " is already there."); return AI_REFUSED; }
        ai_say(o, copy ? "This copies " : "This renames (or moves) "); ai_say(o, full); ai_say(o, "\nto "); ai_say(o, full2); ai_say(o, ".");
        return AI_ASK;
    }

    /* A command added to aiprompt.c but not here: never without a check. */
    ai_say(o, "Crimson OS has no check for that command, so the AI can't use it.");
    return AI_REFUSED;
    #undef IS
    #undef LINE
    #undef LOG
}

enum ai_verdict ai_check(const struct ai_command *cmd, const char *line, struct ai_checked *out) {
    memset(out, 0, sizeof *out);
    /* The line starts with the command's name (or is cmd->run). */
    char name[16];
    const char *args = ai_word(line, name, sizeof name);
    if (!args || (!cmd->run && !same_word(name, cmd->name))) { ai_say(out, "That isn't a command."); return AI_REFUSED; }
    enum ai_verdict v = check(cmd, args, out);
    if (v != AI_REFUSED && strlen(out->line) >= sizeof out->line - 1) {      /* it may have been cut */
        out->say[0] = '\0';
        ai_say(out, "The command came out too long.");
        return AI_REFUSED;
    }
    return v;
}
