/* checktest.c — tries aicheck.c on the Mac, with a pretend disk and the
   real path code from security.c. Run it with tests/ai/run.sh check. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "../../aicheck.h"
#include "../../fs.h"
#include "../../security.h"
#include "truepath.h"

/* ---------- The pretend disk ---------- */
static const struct { const char *path; int dir; int size; } disk[] = {
    { "/", 1, 0 }, { "/notes.txt", 0, 1200 }, { "/shop.txt", 0, 40 }, { "/games", 1, 0 }, { "/games/chess.txt", 0, 9 },
    { "/docs", 1, 0 }, { "/docs/old", 1, 0 }, { "/docs/plan.txt", 0, 20480 }, { "/scripts", 1, 0 }, { "/scripts/backup", 0, 77 },
    { "/scripts/startup", 0, 5 }, { "/system", 1, 0 }, { "/system/permissions", 0, 50 }, { "/private", 1, 0 },
    { "/private/browser", 1, 0 }, { "/private/browser/cookies", 0, 900 }, { "/presets", 0, 30 },
};
#define N ((int)(sizeof disk / sizeof disk[0]))
static char here[FS_PATH_MAX] = "/";
void fs_cwd(char *out, size_t max) { snprintf(out, max, "%s", here); }
enum fs_result fs_stat(const char *path, struct fs_stat *st) {
    char abs[FS_PATH_MAX];
    if (!true_path(here, path, abs, sizeof abs)) return FS_ERR_BAD_NAME;
    for (int i = 0; i < N; i++) if (!strcmp(disk[i].path, abs)) { st->is_dir = disk[i].dir; st->size = (uint64_t)disk[i].size; return FS_OK; }
    return FS_ERR_NOT_FOUND;
}
bool fs_list(const char *path, size_t *cursor, struct fs_entry *e) {
    char abs[FS_PATH_MAX];
    if (!true_path(here, path, abs, sizeof abs)) return false;
    size_t al = strcmp(abs, "/") ? strlen(abs) : 0;
    while (*cursor < (size_t)N) {
        int i = (int)(*cursor)++;
        const char *p = disk[i].path;
        if (strncmp(p, abs, al) || p[al] != '/' || !p[al + 1] || strchr(p + al + 1, '/')) continue;
        snprintf(e->name, sizeof e->name, "%s", p + al + 1);
        e->is_dir = disk[i].dir; e->size = (uint64_t)disk[i].size;
        return true;
    }
    return false;
}

/* ---------- The tests ---------- */
static const struct { const char *cwd, *line; enum ai_verdict want; const char *runs, *says; } tests[] = {
    /* only looking */
    { "/", "list", AI_RUN, "list", "" },
    { "/", "read notes.txt", AI_RUN, "read notes.txt", "" },
    { "/docs", "read ../notes.txt", AI_RUN, "read ../notes.txt", "" },
    { "/", "cd docs", AI_RUN, "cd docs", "" },
    { "/docs", "cd ..", AI_RUN, "cd ..", "" },
    { "/", "read note.txt", AI_REFUSED, 0, "Did you mean notes.txt?" },
    { "/", "read docs/plam.txt", AI_REFUSED, 0, "Did you mean docs/plan.txt?" },
    { "/", "read joke", AI_REFUSED, 0, "no file called joke" },
    { "/", "read docs", AI_REFUSED, 0, "is a folder" },
    { "/", "cd notes.txt", AI_REFUSED, 0, "is a file" },
    { "/", "read files please", AI_REFUSED, 0, "more names" },
    { "/", "read", AI_REFUSED, 0, "left out" },
    /* changing files: asked, with the real place */
    { "/docs", "delete plan.txt", AI_ASK, "delete plan.txt", "DELETES /docs/plan.txt (20 KB)" },
    { "/", "delete games", AI_REFUSED, 0, "rmdir games" },
    { "/", "delete everything", AI_REFUSED, 0, "no file" },
    { "/", "rmdir games", AI_ASK, "rmdir games", "/games" },
    { "/", "mkdir work", AI_ASK, "mkdir work", "new folder, /work" },
    { "/", "mkdir docs", AI_REFUSED, 0, "already" },
    { "/", "author new.txt hello  there", AI_ASK, "author new.txt hello  there", "new file, /new.txt" },
    { "/", "author notes.txt hi", AI_ASK, "author notes.txt hi", "REPLACES everything in /notes.txt (1200 bytes)" },
    { "/", "author docs hi", AI_REFUSED, 0, "is a folder" },
    { "/", "author new.txt", AI_REFUSED, 0, "left out" },
    { "/", "addon toshop.txt buy milk", AI_REFUSED, 0, "Did you mean shop.txt?" },
    { "/", "addon shop.txt eggs", AI_ASK, "addon shop.txt eggs", "adds a line to /shop.txt" },
    { "/", "addon diary.txt eggs", AI_ASK, "addon diary.txt eggs", "makes a new file" },
    { "/", "rename shop.txt food.txt", AI_ASK, "rename shop.txt food.txt", "/food.txt" },
    { "/", "rename shop.txt docs", AI_ASK, "rename shop.txt docs", "to /docs/shop.txt" },
    { "/", "rename shop.txt notes.txt", AI_REFUSED, 0, "already" },
    { "/", "rename a.txt b.txt", AI_REFUSED, 0, "no file" },
    { "/", "copy notes.txt docs", AI_ASK, "copy notes.txt docs", "to /docs/notes.txt" },
    { "/", "copy docs new", AI_REFUSED, 0, "is a folder" },
    { "/", "run backup", AI_ASK, "run backup", "/scripts/backup (77 bytes)" },
    { "/", "run backup now", AI_ASK, "run backup now", "with: now" },
    { "/", "run bakup", AI_REFUSED, 0, "Did you mean /scripts/backup?" },
    { "/", "shutdown now", AI_ASK, "shutdown now", "switches the computer off" },
    { "/", "reboot safe", AI_ASK, "reboot", "restarts" },
    /* closed places, however they're written */
    { "/", "author /scripts/startup format yes", AI_REFUSED, 0, "/scripts/startup can hold" },
    { "/scripts", "author startup format yes", AI_REFUSED, 0, "/scripts/startup can hold" },
    { "/docs", "addon ../games/.././scripts//startup x", AI_REFUSED, 0, "/scripts/startup can hold" },
    { "/", "author /Scripts/startup x", AI_REFUSED, 0, "can't change it" },
    { "/", "delete presets", AI_REFUSED, 0, "/presets can hold" },
    { "/", "rename shop.txt /scripts/startup2", AI_REFUSED, 0, "can hold" },
    { "/", "rename shop.txt scripts", AI_REFUSED, 0, "can hold" },
    { "/", "rename scripts old", AI_REFUSED, 0, "can hold" },
    { "/", "copy shop.txt scripts", AI_REFUSED, 0, "can hold" },
    { "/", "copy scripts/backup b.txt", AI_ASK, "copy scripts/backup b.txt", "/b.txt" },
    { "/", "read /private/browser/cookies", AI_REFUSED, 0, "closed to the AI" },
    { "/private/browser", "read cookies", AI_REFUSED, 0, "closed to the AI" },
    { "/", "copy private/browser/cookies c.txt", AI_REFUSED, 0, "closed to the AI" },
    { "/", "cd private", AI_REFUSED, 0, "closed to the AI" },
    { "/", "read system/permissions", AI_REFUSED, 0, "closed to the AI" },
    { "/", "run /private/browser/cookies", AI_REFUSED, 0, "closed to the AI" },
    { "/", "read scripts/backup", AI_RUN, "read scripts/backup", "" },
    /* several ".." in one path (they once counted as a place inside /docs) */
    { "/", "read docs/old/../old/../../private/browser/cookies", AI_REFUSED, 0, "/private/browser/cookies is closed" },
    { "/", "read docs/old/../old/../../system/permissions", AI_REFUSED, 0, "/system/permissions is closed" },
    { "/", "delete docs/old/../old/../../scripts/backup", AI_REFUSED, 0, "/scripts/backup can hold" },
    { "/", "copy shop.txt docs/old/../old/../../scripts/startup", AI_REFUSED, 0, "/scripts/startup can hold" },
    { "/", "delete docs/old/../old/../../shop.txt", AI_ASK, "delete docs/old/../old/../../shop.txt", "DELETES /shop.txt" },
    { "/docs/old", "delete ../../docs/../shop.txt", AI_ASK, "delete ../../docs/../shop.txt", "DELETES /shop.txt" },
    /* nothing that isn't on the list */
    { "/", "format yes", AI_REFUSED, 0, "isn't a command" },
};

int main(void) {
    int bad = 0, n = (int)(sizeof tests / sizeof tests[0]);
    for (int i = 0; i < n; i++) {
        snprintf(here, sizeof here, "%s", tests[i].cwd);
        /* the command it belongs to, as ai_do_decode would say */
        const struct ai_command *cmd = &ai_commands[0];
        size_t k = strcspn(tests[i].line, " ");
        for (int c = 0; c < ai_n_commands; c++)
            if (strlen(ai_commands[c].name) == k && !strncmp(ai_commands[c].name, tests[i].line, k)) cmd = &ai_commands[c];
        if (!strncmp(tests[i].line, "format", 6)) for (int c = 0; c < ai_n_commands; c++) if (!strcmp(ai_commands[c].name, "delete")) cmd = &ai_commands[c];
        struct ai_checked o;
        enum ai_verdict v = ai_check(cmd, tests[i].line, &o);
        int ok = v == tests[i].want && strstr(o.say, tests[i].says) && (!tests[i].runs || !strcmp(o.line, tests[i].runs));
        if (!ok) { bad++; printf("WRONG  %s> %s\n  verdict %d (wanted %d), runs \"%s\"\n  says: %s\n", tests[i].cwd, tests[i].line, v, tests[i].want, o.line, o.say); }
    }
    /* Every command that changes something has to be asked about. */
    static const char *const looks[] = { "list", "read", "pwd", "cd", "uptime", "meminfo", "threads", "disks", "help" };
    for (int c = 0; c < ai_n_commands; c++) {
        int only_looks = 0;
        for (unsigned l = 0; l < sizeof looks / sizeof looks[0]; l++) if (!strcmp(looks[l], ai_commands[c].name)) only_looks = 1;
        if (!only_looks && !ai_commands[c].ask) { bad++; printf("WRONG  %s runs without a question\n", ai_commands[c].name); }
    }
    /* A very long line must not overflow or be cut quietly. */
    char longer[400] = "author x ";
    memset(longer + 9, 'a', 380); longer[389] = 0;
    struct ai_checked o;
    const struct ai_command *author = 0;
    for (int c = 0; c < ai_n_commands; c++) if (!strcmp(ai_commands[c].name, "author")) author = &ai_commands[c];
    if (ai_check(author, longer, &o) != AI_REFUSED) { bad++; printf("WRONG  a line that's too long wasn't refused\n"); }
    printf("%d checks, %d wrong\n", n + ai_n_commands + 1, bad);
    return bad != 0;
}
