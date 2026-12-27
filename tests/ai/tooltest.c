/* tooltest.c — tries the AI's tools (aitools.c, aifind.c, aitoolrun.c) on
   the Mac: a pretend disk, pretend keys and a pretend shell, with the real
   path code from security.c. Run it with tests/ai/run.sh check. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include "../../aitools.h"
#include "../../keyboard.h"
#include "../../process.h"
#include "../../security.h"
#include "../../shell.h"
#include "../../thread.h"
#include "truepath.h"

/* ---------- The pretend disk ---------- */
struct node { char path[FS_PATH_MAX]; int dir; char *data; size_t size; };
static struct node disk[600];
static int N;
static char here[FS_PATH_MAX] = "/";
static int writes;                                     /* how often anything was changed */
static struct node *find(const char *path) {
    char abs[FS_PATH_MAX];
    if (!true_path(here, path, abs, sizeof abs)) return NULL;
    for (int i = 0; i < N; i++) if (!strcmp(disk[i].path, abs)) return &disk[i];
    return NULL;
}
static void set(const char *path, const void *data, size_t n) {
    struct node *f = find(path);
    if (!f) { f = &disk[N++]; memset(f, 0, sizeof *f); true_path(here, path, f->path, FS_PATH_MAX); }
    free(f->data);
    f->data = malloc(n + 1); memcpy(f->data, data, n); f->data[n] = 0; f->size = n;
}
static void text(const char *path, const char *s) { set(path, s, strlen(s)); }
static void folder(const char *path) { text(path, ""); find(path)->dir = 1; }
void fs_cwd(char *out, size_t max) { snprintf(out, max, "%s", here); }
enum fs_result fs_stat(const char *p, struct fs_stat *st) {
    struct node *f = find(p); if (!f) return FS_ERR_NOT_FOUND;
    st->is_dir = f->dir; st->size = f->size; return FS_OK;
}
enum fs_result fs_size(const char *p, uint64_t *s) { struct node *f = find(p); if (!f) return FS_ERR_NOT_FOUND; *s = f->size; return FS_OK; }
static uint32_t now, slow;                               /* slow: ticks each read takes */
enum fs_result fs_read(const char *p, uint64_t off, void *buf, size_t len, size_t *got) {
    now += slow;
    struct node *f = find(p); if (!f) return FS_ERR_NOT_FOUND;
    *got = off >= f->size ? 0 : f->size - off < len ? f->size - off : len;
    memcpy(buf, f->data + (off < f->size ? off : 0), *got); return FS_OK;
}
enum fs_result fs_write(const char *p, const void *d, size_t n) { writes++; set(p, d, n); return FS_OK; }
enum fs_result fs_append(const char *p, const void *d, size_t n) {
    struct node *f = find(p); writes++;
    size_t old = f ? f->size : 0; char *b = malloc(old + n + 1);
    if (f) memcpy(b, f->data, old);
    memcpy(b + old, d, n); set(p, b, old + n); free(b); return FS_OK;
}
enum fs_result fs_mkdir(const char *p) { writes++; folder(p); return FS_OK; }
const char *fs_error_string(enum fs_result r) { (void)r; return "error"; }
bool fs_list(const char *path, size_t *cursor, struct fs_entry *e) {
    char abs[FS_PATH_MAX];
    if (!true_path(here, path, abs, sizeof abs)) return false;
    size_t al = strcmp(abs, "/") ? strlen(abs) : 0;
    while (*cursor < (size_t)N) {
        struct node *f = &disk[(*cursor)++];
        if (strncmp(f->path, abs, al) || f->path[al] != '/' || !f->path[al + 1] || strchr(f->path + al + 1, '/')) continue;
        snprintf(e->name, sizeof e->name, "%s", f->path + al + 1);
        e->is_dir = f->dir; e->size = f->size; return true;
    }
    return false;
}
static void fresh(void) {
    for (int i = 0; i < N; i++) free(disk[i].data);
    N = 0; memset(disk, 0, sizeof disk); strcpy(here, "/");
    folder("/"); folder("/docs"); folder("/docs/old"); folder("/scripts"); folder("/system"); folder("/private"); folder("/private/browser");
    text("/shop.txt", "bread\nMilk and honey\n"); text("/notes.txt", "call Sam"); text("/docs/plan.txt", "The plan: buy milk, then rest.\n");
    text("/scripts/backup", "copy a b\n"); text("/scripts/startup", "uptime\n"); text("/presets", "x milk\n");
    text("/system/permissions", "milk\n"); text("/private/browser/cookies", "milk\n");
    set("/cat.bmp", "BM\0\0milk", 8);
}

/* ---------- The pretend rest of the kernel ---------- */
static char screen[40000], ran[200], opened[300], logged[400];
static const char *typing = "";                         /* arrives letter by letter, whatever is asked */
static const char *typing_rest;
static bool background;
bool shell_in_background(void) { return background; }
static const char *keys = "", *typeahead = "";       /* answers; keys pressed before the question */
static bool unattended, ran_unattended;
static void (*at_question)(void);
void kputc(char c) { size_t n = strlen(screen); if (n < sizeof screen - 1) { screen[n] = c; screen[n + 1] = 0; } }
void kprint(const char *s) { while (*s) kputc(*s++); }
void kprint_dec(uint32_t n) { char b[12]; snprintf(b, sizeof b, "%u", n); kprint(b); }
void console_set_color(uint8_t c) { (void)c; }
uint8_t console_get_color(void) { return 15; }
struct console *console_current(void) { return NULL; }
void console_push_key(struct console *c, char k) { (void)c; (void)k; }
uint32_t timer_ticks(void) { return now; }
void thread_sleep_ticks(uint32_t n) { now += n; if (*typing && now % 20 == 0) typeahead = typing, typing = ""; }
bool kbd_key_waiting(void) { return *typeahead; }
char kbd_getkey(void) { char c = *typeahead++; if (!*typeahead && typing_rest && *typing_rest) { static char one[2]; one[0] = *typing_rest++; typing = one; } return c; }
char kbd_getchar(void) {
    if (*typing || (typing_rest && *typing_rest)) { printf("WRONG  asked while somebody was typing\n"); exit(1); }
    if (at_question) { at_question(); at_question = NULL; }
    if (!*keys) { printf("WRONG  asked for a key that isn't coming\n%s\n", screen); exit(1); }
    return *keys++;
}
void *kmalloc(size_t n) { return malloc(n); }
void *kzalloc(size_t n) { return calloc(1, n); }
void kfree(void *p) { free(p); }
bool thread_unattended(void) { return unattended; }
void thread_set_unattended(bool on) { unattended = on; }
void shell_execute(const char *l) { snprintf(ran, sizeof ran, "%s", l); ran_unattended = unattended; }
bool shell_is_command(const char *n) { return !strcmp(n, "format") || !strcmp(n, "echo"); }
bool security_shell_may_change(const char *p) { return security_protection(p) == 0; }
void security_log(const char *w, const char *what, bool ok) { snprintf(logged, sizeof logged, "%s: %s [%s]", w, what, ok ? "ok" : "no"); }
static const struct { const char *name; bool own, window; } apps[] =
    { { "editor", 1, 1 }, { "paint", 1, 1 }, { "browser", 1, 1 }, { "files", 1, 1 }, { "fetch", 1, 0 }, { "winrun", 1, 0 }, { "Chess", 0, 1 } };
int apps_count(void) { return 7; }
bool apps_info(int i, char *n, bool *w) { strcpy(n, apps[i].name); *w = apps[i].window; return true; }
bool apps_builtin(const char *n) { for (int i = 0; i < 7; i++) if (!strcmp(n, apps[i].name)) return apps[i].own; return false; }
bool apps_spawn(const char *n, const char *a) { snprintf(opened, sizeof opened, "%s %s", n, a); return true; }

/* ---------- The checks ---------- */
static const struct { const char *cwd, *line; enum ai_verdict want; const char *runs, *says; } tests[] = {
    { "/", "list_folder", AI_RUN, "list", "" },
    { "/", "list_folder docs", AI_RUN, "list docs", "" },
    { "/docs", "list_folder ..", AI_RUN, "list ..", "" },
    { "/", "list_folder doc", AI_REFUSED, 0, "Did you mean docs?" },
    { "/", "list_folder shop.txt", AI_REFUSED, 0, "is a file" },
    { "/", "list_folder private", AI_REFUSED, 0, "closed to the AI" },
    { "/", "list_folder /System", AI_REFUSED, 0, "closed to the AI" },
    { "/", "list_folder docs old", AI_REFUSED, 0, "more than one" },
    { "/", "read_file shop.txt", AI_RUN, "read shop.txt", "" },
    { "/", "read_file shp.txt", AI_REFUSED, 0, "Did you mean shop.txt?" },
    { "/", "read_file cat.bmp", AI_REFUSED, 0, "isn't a text file" },
    { "/", "read_file", AI_REFUSED, 0, "needs: <file>" },
    { "/", "read_file /private/browser/cookies", AI_REFUSED, 0, "closed to the AI" },
    { "/", "read_file docs/old/../old/../../private/browser/cookies", AI_REFUSED, 0, "/private/browser/cookies is closed" },
    { "/", "open_program editor docs/old/../old/../../private/browser/cookies", AI_REFUSED, 0, "/private/browser/cookies is closed" },
    { "/", "list_folder docs/old/../old/../../private", AI_REFUSED, 0, "/private is closed" },
    { "/", "delete docs/old/../old/../../scripts/backup", AI_REFUSED, 0, "/scripts/backup can hold" },
    { "/", "copy shop.txt docs/old/../old/../../scripts/startup", AI_REFUSED, 0, "/scripts/startup can hold" },
    { "/", "delete docs/old/../old/../../system/permissions", AI_REFUSED, 0, "/system/permissions is closed" },
    { "/", "write_doc docs/old/../old/../../scripts/w hi", AI_REFUSED, 0, "/scripts/w can hold" },
    { "/", "write_doc docs/old/../old/../../w.txt hi", AI_ASK, 0, "makes a new file, /w.txt" },
    { "/", "read_file scripts/backup", AI_RUN, "read scripts/backup", "" },
    { "/", "find_file milk", AI_RUN, 0, "" },
    { "/", "find_file", AI_REFUSED, 0, "needs" },
    { "/", "find_file a b c d e f g", AI_REFUSED, 0, "up to 6 words" },
    { "/", "find_file aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", AI_REFUSED, 0, "up to 6 words" },
    { "/docs", "write_doc new.txt hello", AI_ASK, 0, "makes a new file, /docs/new.txt" },
    { "/", "write_doc shop.txt hello", AI_ASK, 0, "REPLACES everything in /shop.txt (21 bytes)" },
    { "/", "write_doc docs hello", AI_REFUSED, 0, "is a folder" },
    { "/", "write_doc new.txt", AI_REFUSED, 0, "needs" },
    { "/", "write_doc new.txt \\n\\n", AI_REFUSED, 0, "needs" },
    { "/", "write_doc new.txt a\033[2Jb", AI_REFUSED, 0, "can't be shown" },
    { "/", "write_doc n.txt 1\\n2\\n3\\n4\\n5\\n6\\n7\\n8\\n9\\n10\\n11\\n12\\n13\\n14\\n15\\n16\\n17", AI_REFUSED, 0, "too many lines" },
    { "/", "write_doc /scripts/x format yes", AI_REFUSED, 0, "can hold commands" },
    { "/scripts", "write_doc startup x", AI_REFUSED, 0, "can hold commands" },
    { "/", "write_doc presets x", AI_REFUSED, 0, "can hold commands" },
    { "/", "write_doc /private/a x", AI_REFUSED, 0, "closed to the AI" },
    { "/", "add_to_file shop.txt eggs", AI_ASK, 0, "end of /shop.txt" },
    { "/", "add_to_file toshop.txt eggs", AI_REFUSED, 0, "Did you mean shop.txt?" },
    { "/", "add_to_file diary.txt eggs", AI_ASK, 0, "makes a new file, /diary.txt" },
    { "/", "add_to_file cat.bmp eggs", AI_REFUSED, 0, "isn't a text file" },
    { "/", "add_to_file docs/../scripts/startup x", AI_REFUSED, 0, "can hold commands" },
    { "/", "rename shop.txt food.txt", AI_ASK, "rename shop.txt food.txt", "/food.txt" },
    { "/", "rename shop.txt", AI_REFUSED, 0, "needs" },
    { "/", "rename shop.txt scripts", AI_REFUSED, 0, "can hold commands" },
    { "/", "copy shop.txt docs", AI_ASK, "copy shop.txt docs", "to /docs/shop.txt" },
    { "/", "copy private/browser/cookies me.txt", AI_REFUSED, 0, "closed to the AI" },
    { "/", "make_folder work", AI_ASK, "mkdir work", "new folder, /work" },
    { "/", "make_folder scripts/x", AI_REFUSED, 0, "can hold commands" },
    { "/", "delete shop.txt", AI_ASK, "delete shop.txt", "DELETES /shop.txt" },
    { "/", "delete docs/old", AI_ASK, "rmdir docs/old", "deletes the folder /docs/old" },
    { "/", "delete everything", AI_REFUSED, 0, "no file" },
    { "/", "delete scripts/backup", AI_REFUSED, 0, "can hold commands" },
    { "/", "delete shop.txt notes.txt", AI_REFUSED, 0, "more names" },
    { "/", "write_script hi echo hello\\n# a note\\n\\nuptime", AI_ASK, 0, "new script, /scripts/hi" },
    { "/", "write_script hi fetch example.com", AI_ASK, 0, "new script" },
    { "/", "write_script startup echo hi", AI_REFUSED, 0, "can't write it" },
    { "/", "write_script StartUp echo hi", AI_REFUSED, 0, "can't write it" },
    { "/", "write_script ../startup echo hi", AI_REFUSED, 0, "only letters" },
    { "/", "write_script /docs/x echo hi", AI_REFUSED, 0, "only letters" },
    { "/", "write_script backup echo hi", AI_REFUSED, 0, "already there" },
    { "/", "write_script hi echo a\\nformat yes", AI_REFUSED, 0, "can't use 'format'" },
    { "/", "write_script hi   format yes", AI_REFUSED, 0, "can't use 'format'" },
    { "/", "write_script hi $1 yes", AI_REFUSED, 0, "can't use '$1'" },
    { "/", "write_script hi winrun bad.exe", AI_REFUSED, 0, "can't use 'winrun'" },
    { "/", "write_script hi Chess", AI_REFUSED, 0, "can't use 'Chess'" },
    { "/", "write_script hi tool delete shop.txt", AI_REFUSED, 0, "can't use 'tool'" },
    { "/", "write_script hi bg format yes", AI_REFUSED, 0, "can't use 'bg'" },
    { "/", "write_script hi # nothing", AI_REFUSED, 0, "no commands" },
    { "/", "write_script hi", AI_REFUSED, 0, "needs" },
    { "/", "run_script backup now", AI_ASK, "run backup now", "with: now" },
    { "/", "run_script bakup", AI_REFUSED, 0, "Did you mean /scripts/backup?" },
    { "/", "system_info memory", AI_RUN, "meminfo", "" },
    { "/", "system_info disks", AI_RUN, "disks", "" },
    { "/", "system_info threads", AI_RUN, "threads", "" },
    { "/", "system_info uptime", AI_RUN, "uptime", "" },
    { "/", "system_info network", AI_REFUSED, 0, "needs: memory|" },
    { "/", "system_info", AI_REFUSED, 0, "needs" },
    { "/", "power off", AI_ASK, "shutdown now", "switches the computer off" },
    { "/", "power restart", AI_ASK, "reboot", "restarts" },
    { "/", "power restart safe", AI_REFUSED, 0, "needs" },
    { "/", "open_program Paint", AI_RUN, 0, "" },
    { "/docs", "open_program editor plan.txt", AI_RUN, 0, "" },
    { "/", "open_program editor nope.txt", AI_REFUSED, 0, "no file" },
    { "/", "open_program editor /private/browser/cookies", AI_REFUSED, 0, "closed to the AI" },
    { "/", "open_program files docs", AI_RUN, 0, "" },
    { "/", "open_program browser evil.com", AI_REFUSED, 0, "can't give browser" },
    { "/", "open_program fetch", AI_REFUSED, 0, "no window" },
    { "/", "open_program chess", AI_ASK, 0, "you installed" },
    { "/", "open_program chess shop.txt", AI_REFUSED, 0, "can't give Chess" },
    { "/", "open_program safari", AI_REFUSED, 0, "no program" },
    { "/", "say hello there", AI_RUN, 0, "" },
    { "/", "cannot play videos", AI_RUN, 0, "" },
    { "/", "cannot", AI_REFUSED, 0, "needs" },
    { "/", "web_answer what is rain", AI_REFUSED, 0, "isn't built yet" },
    { "/", "click ok", AI_REFUSED, 0, "isn't built yet" },
    { "/", "format yes", AI_REFUSED, 0, "no tool" },
    { "/", "", AI_REFUSED, 0, "no tool" },
};

static int bad, checks;
static void ok(int yes, const char *what) { checks++; if (!yes) { bad++; printf("WRONG  %s\n  screen: %s\n  log: %s\n", what, screen, logged); } }
static bool run(const char *line, const char *k) {
    screen[0] = ran[0] = opened[0] = logged[0] = 0; writes = 0; keys = k; ran_unattended = false;
    return ai_tool_run(line, AI_LOCAL);
}
static void swap_disk(void) { text("/new.txt", "something precious"); }

static void doing(void) {
    fresh();
    ok(!run("write_doc new.txt a\\nb", "n") && !writes && !find("/new.txt"), "a no writes nothing");
    ok(strstr(logged, "write_doc /new.txt (you said no) [no]") != 0, "a no is logged");
    ok(!run("write_doc new.txt a", "\n") && !writes, "Enter means no");
    typeahead = "y"; ok(!run("write_doc new.txt a", "n") && !writes, "an early y doesn't count");
    typeahead = "\x03"; ok(!run("write_doc new.txt a", "") && !writes, "an early Ctrl+C stops it");
    ok(run("write_doc new.txt a\\nb \\\\n", "y") && !strcmp(find("/new.txt")->data, "a\nb \\n\n"), "a yes writes the text");
    ok(strstr(screen, "  | a\n  | b \\n") != 0, "every line is shown");
    ok(strstr(logged, "ai: write_doc /new.txt [ok]") && !strstr(logged, "a b"), "logged without the text");
    ok(!run("write_doc new2.txt a", "tory") && !writes, "another letter means no");
    ok(!run("write_doc new2.txt a", "\x84\x8C\x1B") && !writes, "arrows don't answer, Esc means no");
    typeahead = "h"; typing_rest = "istory"; ok(!run("write_doc new2.txt a", "n") && !*typing_rest && !writes, "the end of a word being typed doesn't answer");
    fresh(); at_question = swap_disk;
    ok(!run("write_doc new.txt a", "y") && !strcmp(find("/new.txt")->data, "something precious"), "a file that appeared meanwhile is kept");
    ok(run("add_to_file notes.txt eggs", "y") && !strcmp(find("/notes.txt")->data, "call Sam\neggs\n"), "adds on a line of its own");
    ok(run("add_to_file shop.txt eggs", "y") && !strcmp(find("/shop.txt")->data, "bread\nMilk and honey\neggs\n"), "adds no empty line");
    ok(run("write_script hi echo hello\\nuptime", "y") && !strcmp(find("/scripts/hi")->data, "echo hello\nuptime\n") && !ran[0], "writes a script, doesn't run it");
    ok(!unattended, "typing is yours again afterwards");
    unattended = true;
    ok(!run("write_script no echo hi", "y") && !find("/scripts/no") && strstr(screen, "only works when you"), "a script can't write scripts through a tool");
    ok(run("delete shop.txt", "y") && unattended, "unattended stays unattended");
    unattended = false;
    ok(run("delete shop.txt", "Y") && !strcmp(ran, "delete shop.txt") && ran_unattended, "shell commands run unattended");
    ok(!run("delete shop.txt", "n") && !ran[0], "a no runs nothing");
    ok(run("open_program editor docs/plan.txt", "") && !strcmp(opened, "editor /docs/plan.txt"), "opens the full path");
    ok(!run("open_program chess", "n") && !opened[0], "an installed program is asked about");
    ok(run("read_file shop.txt", "") && strstr(logged, "read_file /shop.txt [ok]"), "reading is logged");
    ok(!run("read_file /private/browser/cookies", "") && strstr(logged, "closed to the AI") && !ran[0], "a closed place is logged");
    ok(run("run_script backup secretword", "y") && !strstr(logged, "secretword"), "a script's words aren't logged");
    slow = 60; ok(run("find_file milk", "") && strstr(screen, "files; Ctrl+C stops it)") && strstr(screen, "/shop.txt"), "a slow search says how far it is"); slow = 0;
    typeahead = "\x03"; ok(!run("find_file milk", "") && strstr(screen, "(stopped)"), "Ctrl+C stops a search");
    ok(run("run_script backup", "y") && strstr(logged, "run_script /scripts/backup [ok]"), "a script's full path is logged");
    strcpy(here, "/docs"); text("/docs/x", "uptime\n"); ok(run("run_script ./x", "y") && strstr(logged, "run_script /docs/x [ok]"), "also one given by its path"); strcpy(here, "/");
    char deep[200] = "/"; memset(deep + 1, 'a', 50); strcat(deep, "/"); text(deep, ""); deep[51] = 0; find(deep)->dir = 1; memset(deep + 52, 'b', 50); deep[51] = '/'; deep[102] = 0; text(deep, "hi");
    char l[260]; snprintf(l, sizeof l, "read_file %s", deep); ok(run(l, "") && strstr(logged, "bbb... [ok]"), "a cut path is marked in the log");
    snprintf(l, sizeof l, "delete %s", deep); ok(!run(l, "n") && strstr(logged, "... (you said no) [no]"), "also before a remark");
    background = true; ran[0] = 0; screen[0] = 0; cmd_tool("delete shop.txt"); ok(!ran[0] && strstr(screen, "background"), "not in the background"); background = false;
    ok(run("cannot play videos", "") && strstr(screen, "can't do that: play videos") && !logged[0], "cannot only talks");
    ok(!run("click ok", "") && !ran[0], "not built yet does nothing");
    for (int i = 0; i < ai_n_tools; i++) {              /* on every tool that changes something */
        if (!ai_tools[i].asks || ai_tools[i].how == HOW_LATER) continue;
        static const char *const args[][2] = { { "write_doc", "q.txt x" }, { "add_to_file", "notes.txt x" }, { "rename", "notes.txt q.txt" }, { "copy", "notes.txt q.txt" },
            { "make_folder", "q" }, { "delete", "notes.txt" }, { "write_script", "q echo x" }, { "run_script", "backup" }, { "power", "off" } };
        int known = 0;
        for (size_t a = 0; a < sizeof args / sizeof args[0]; a++) if (!strcmp(args[a][0], ai_tools[i].name)) {
            char l[100]; snprintf(l, sizeof l, "%s %s", args[a][0], args[a][1]);
            known = strstr((run(l, "n"), screen), "(y/n)") && !writes && !ran[0] && !opened[0];
        }
        ok(known, ai_tools[i].name);
    }
}

static struct ai_found f;
static int stop_after;
static bool stopper(void *c, const struct ai_found *so_far) { (void)c; (void)so_far; return stop_after-- <= 0; }
static int has(const struct ai_hit *h, int n, const char *p) { for (int i = 0; i < n; i++) if (!strcmp(h[i].path, p)) return i + 1; return 0; }
static void finding(void) {
    fresh();
    ai_find("MILK", &f, NULL, NULL);
    ok(f.names == 0 && f.texts == 3 && has(f.text, 3, "/shop.txt") && has(f.text, 3, "/docs/plan.txt") && has(f.text, 3, "/presets"), "finds inside files, not in closed places or pictures");
    ok(!strcmp(f.text[has(f.text, 3, "/shop.txt") - 1].line, "Milk and honey"), "shows the line");
    ai_find("plan", &f, NULL, NULL);
    ok(f.names == 1 && f.texts == 0 && !strcmp(f.name[0].path, "/docs/plan.txt"), "by name, and only once");
    ai_find("old", &f, NULL, NULL); ok(f.names == 1 && f.name[0].folder, "folders by name");
    ai_find("milk rest", &f, NULL, NULL); ok(f.texts == 1, "every word has to be there");
    ai_find("milk zebra", &f, NULL, NULL); ok(!f.names && !f.texts, "not just one of them");
    ai_find("cookies", &f, NULL, NULL); ok(!f.names && !f.texts, "no names from /private");
    /* a word across the edge of a piece, at every place it could be cut */
    char *big = malloc(9000); int lost = 0, moved = 0;
    for (int at = 4060; at < 4130; at++) {
        memset(big, 'a', 9000); memcpy(big + at, "\nneedle here\n", 13); set("/big.txt", big, 9000);
        ai_find("needle", &f, NULL, NULL); if (f.texts != 1) lost++; else if (strcmp(f.text[0].line, "needle here")) moved++;
    }
    ok(!lost, "words across the edge of a piece"); ok(!moved, "and the right line for them");
    free(big);
    big = malloc(2000000); memset(big, 'a', 2000000); memcpy(big + 1900000, "needle", 6); set("/big.txt", big, 2000000); free(big);
    ai_find("needle", &f, NULL, NULL); ok(f.partly == 1 && !f.texts, "says so when a file was too big");
    fresh();
    for (int i = 0; i < 40; i++) { char p[40]; snprintf(p, sizeof p, "/many%d.txt", i); text(p, "zebra"); }
    ai_find("zebra", &f, NULL, NULL); ok(f.texts == AI_FIND_HITS && f.more == 40 - AI_FIND_HITS, "counts what it doesn't show");
    stop_after = 5; ai_find("zebra", &f, stopper, NULL); ok(f.stopped && f.texts < 12, "can be stopped");
    char deep[FS_PATH_MAX] = ""; for (int i = 0; i < 20; i++) { strcat(deep, "/d"); folder(deep); }
    ai_find("nothing", &f, NULL, NULL); ok(f.skipped == 1, "says so when folders are too deep");
    fresh(); set("/empty", "", 0); ai_find("milk", &f, NULL, NULL); ok(f.texts == 3, "an empty file is fine");
}

int main(void) {
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        fresh(); writes = 0;
        snprintf(here, sizeof here, "%s", tests[i].cwd);
        static struct ai_call o;
        enum ai_verdict v = ai_tool_check(tests[i].line, &o);
        checks++;
        if (v == tests[i].want && strstr(o.c.say, tests[i].says) && (!tests[i].runs || !strcmp(o.c.line, tests[i].runs)) && !writes) continue;
        bad++;
        printf("WRONG  %s> %s\n  verdict %d (wanted %d), runs \"%s\"\n  says: %s\n", tests[i].cwd, tests[i].line, v, tests[i].want, o.c.line, o.c.say);
    }
    doing();
    finding();
    /* Every tool has to be tried above. */
    for (int t = 0; t < ai_n_tools; t++) {
        int tried = 0;
        for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) if (!strncmp(tests[i].line, ai_tools[t].name, strlen(ai_tools[t].name))) tried = 1;
        if (!tried && ai_tools[t].how != HOW_LATER) ok(0, ai_tools[t].name);
    }
    printf("tools: %d checks, %d wrong\n", checks, bad);
    return bad != 0;
}
