/* aitoolrun.c — carries out the tools in aitools.c: asks, does, and logs.
   Also the `tool` command, which uses them by hand, with no model:

     tool                         the list
     tool find_file milk
     tool write_doc shop.txt milk\neggs

   A tool used by hand has the AI's limits, not yours: that's the point of
   trying it. */

#include <stdint.h>
#include "aitools.h"
#include "console.h"
#include "heap.h"
#include "keyboard.h"
#include "process.h"
#include "scripts.h"
#include "security.h"
#include "shell.h"
#include "string.h"
#include "thread.h"
#include "timer.h"

/* ---------- The log ---------- */
void ai_log(enum ai_origin origin, const char *what, const char *tail, bool allowed) {
    static const char *const who[] = { "ai tool (by hand)", "ai", "ai (online)" };
    char l[88];
    size_t n = 0, tl = strlen(tail);
    while (what[n] && n < sizeof l - 1 - tl) { l[n] = what[n]; n++; }
    if (what[n]) for (int i = 1; i <= 3; i++) l[n - i] = '.';      /* cut short */
    memcpy(l + n, tail, tl + 1);
    security_log(who[origin], l, allowed);
}

/* ---------- Keys ---------- */
/* Takes the waiting keys; true if one of them was Ctrl+C or Esc (or the
   window is closing, which the shell then hears about too). */
static bool stop_keys(void) {
    bool stop = false;
    while (kbd_key_waiting()) {
        char c = kbd_getkey();
        if (c == KEY_CTRL('c') || c == KEY_ESC) stop = true;
        if (c == KEY_CLOSE) { console_push_key(console_current(), KEY_CLOSE); return true; }
    }
    return stop;
}

/* The question may come up while you're still typing something else, and a
   word like "history" ends in a y. So the keyboard has to be quiet for half a
   second before the question is asked, and any other letter means no. */
bool ai_confirm(void) {
    uint32_t quiet = timer_ticks() + TIMER_HZ / 2;
    while ((int32_t)(timer_ticks() - quiet) < 0) {
        if (!kbd_key_waiting()) { thread_sleep_ticks(2); continue; }
        if (stop_keys()) { kprint("\n(stopped)\n"); return false; }
        quiet = timer_ticks() + TIMER_HZ / 2;
    }
    kprint("\nDo it? (y/n) ");
    char k;
    do k = kbd_getchar(); while (k != KEY_CTRL('c') && k != '\n' && k != KEY_ESC && k != KEY_CLOSE &&
                                 !(k >= ' ' && k <= '~'));        /* (arrows, a resized window) */
    bool yes = k == 'y' || k == 'Y';
    kprint(yes ? "yes\n" : "no\n");
    if (k == KEY_CLOSE) console_push_key(console_current(), KEY_CLOSE);
    return yes;
}

/* ---------- Doing it ---------- */
/* A text with a bar in front of every line, so none can pass for ours. */
static void show_text(const char *s) {
    uint8_t colour = console_get_color();
    kprint("\n  | ");
    console_set_color(0x0E);
    for (; *s; s++) {
        kputc(*s);
        if (*s != '\n') continue;
        console_set_color(colour);
        kprint("  | ");
        console_set_color(0x0E);
    }
    console_set_color(colour);
}

static bool report(enum fs_result r, const char *done) {
    if (r == FS_OK) { kprint(done); return true; }
    kprint("Error: "); kprint(fs_error_string(r)); kputc('\n');
    return false;
}

static bool do_write(struct ai_call *o) {
    if (!security_shell_may_change(o->path)) return false;        /* once more, by the shell's own rule */
    size_t n = strlen(o->text);
    o->text[n++] = '\n';
    o->text[n] = '\0';
    if (o->tool->how == HOW_WRITE) return report(fs_write(o->path, o->text, n), "Saved.\n");
    /* Start on a line of its own. */
    uint64_t size = 0;
    size_t got = 0;
    char last = '\n';
    if (fs_size(o->path, &size) == FS_OK && size) fs_read(o->path, size - 1, &last, 1, &got);
    if (last != '\n') {
        enum fs_result r = fs_append(o->path, "\n", 1);
        if (r != FS_OK) return report(r, "");
    }
    return report(fs_append(o->path, o->text, n), "Added.\n");
}

static bool do_script(struct ai_call *o) {
    struct fs_stat st;
    if (fs_stat(SCRIPTS_FOLDER, &st) != FS_OK) fs_mkdir(SCRIPTS_FOLDER);
    size_t n = strlen(o->text);
    o->text[n++] = '\n';
    if (!report(fs_write(o->path, o->text, n), "Saved. To run it: run ")) return false;
    kprint(o->path + strlen(SCRIPTS_FOLDER "/"));
    kputc('\n');
    return true;
}

static void print_hits(const char *title, const struct ai_hit *h, int n) {
    if (!n) return;
    kprint(title);
    for (int i = 0; i < n; i++) {
        kprint("  "); kprint(h[i].path);
        if (h[i].folder) kputc('/');
        kputc('\n');
        if (!h[i].line[0]) continue;
        uint8_t colour = console_get_color();
        console_set_color(0x08);
        kprint("    "); kprint(h[i].line); kputc('\n');
        console_set_color(colour);
    }
}
/* During a search: the keys, and every second how far it is. */
struct progress { uint32_t next; size_t shown; };
static void wipe(struct progress *p) { while (p->shown) { kprint("\b \b"); p->shown--; } }
static bool searching(void *ctx, const struct ai_found *f) {
    struct progress *p = ctx;
    if ((int32_t)(timer_ticks() - p->next) >= 0) {
        p->next = timer_ticks() + TIMER_HZ;
        wipe(p);
        kprint("(looked in "); kprint_dec((uint32_t)f->looked); kprint(" files; Ctrl+C stops it)");
        p->shown = strlen("(looked in  files; Ctrl+C stops it)");
        for (int n = f->looked; ; n /= 10) { p->shown++; if (n < 10) break; }
    }
    return stop_keys();
}
static bool do_find(struct ai_call *o) {
    struct ai_found *f = kmalloc(sizeof *f);
    struct progress p = { timer_ticks() + TIMER_HZ, 0 };
    if (!f || !ai_find(o->text, f, searching, &p)) { kfree(f); kprint("Out of memory.\n"); return false; }
    wipe(&p);
    print_hits("By name:\n", f->name, f->names);
    print_hits("Inside:\n", f->text, f->texts);
    if (f->more) { kprint("(and "); kprint_dec((uint32_t)f->more); kprint(" more; try more words)\n"); }
    if (!f->names && !f->texts) kprint(f->stopped ? "Nothing found so far.\n" : "Nothing found.\n");
    if (f->partly) { kprint("("); kprint_dec((uint32_t)f->partly); kprint(" big files: only the first 1 MB was looked at)\n"); }
    if (f->skipped) kprint("(some folders are too deep to look in)\n");
    if (f->stopped) kprint("(stopped)\n");
    bool finished = !f->stopped;
    kfree(f);
    return finished;
}

static bool act(struct ai_call *o) {
    switch (o->tool->how) {
        case HOW_SHELL:  shell_execute(o->c.line); return true;
        case HOW_FIND:   return do_find(o);
        case HOW_WRITE:
        case HOW_ADD:    return do_write(o);
        case HOW_SCRIPT: return do_script(o);
        case HOW_OPEN:
            if (!apps_spawn(o->program, o->path)) { kprint("It didn't start.\n"); return false; }
            kprint(o->program); kprint(" is open in its own window.\n");
            return true;
        case HOW_SAY:
            if (strcmp(o->tool->name, "cannot") == 0) kprint("The AI can't do that: ");
            kprint(o->text); kputc('\n');
            return true;
        case HOW_LATER:  break;
    }
    return false;
}

bool ai_tool_run(const char *line, enum ai_origin origin) {
    struct ai_call *o = kmalloc(sizeof *o), *again = NULL;
    bool done = false;
    if (!o) { kprint("Out of memory.\n"); return false; }
    enum ai_verdict v = ai_tool_check(line, o);
    if (v == AI_REFUSED) {
        kprint(o->c.say);
        kprint("\n(Not done.)\n");
        if (o->tool) ai_log(origin, o->c.log, o->c.closed ? " (refused: closed to the AI)" : " (refused)", false);
        goto out;
    }
    if (v == AI_ASK) {
        kprint(o->c.say);
        if (o->text[0]) show_text(o->text);
        if (!ai_confirm()) {
            kprint("(Not done.)\n");
            ai_log(origin, o->c.log, " (you said no)", false);
            goto out;
        }
        /* You may have taken a while, and other programs were running: is
           it still what the question said? */
        again = kmalloc(sizeof *again);
        if (!again || ai_tool_check(line, again) != AI_ASK || strcmp(again->c.say, o->c.say) != 0 ||
            strcmp(again->c.line, o->c.line) != 0) {
            kprint(again ? "Something changed on the disk since the question. (Not done.)\n" : "Out of memory.\n");
            ai_log(origin, o->c.log, " (not done: the disk changed)", false);
            goto out;
        }
    }
    /* Logged before doing it: switching off doesn't come back. */
    if (o->tool->how != HOW_SAY) ai_log(origin, o->c.log, "", true);
    /* Nobody typed this: the shell keeps the protected places shut. */
    bool was = thread_unattended();
    thread_set_unattended(true);
    done = act(o);
    thread_set_unattended(was);
out:
    kfree(again);
    kfree(o);
    return done;
}

/* ---------- tool ---------- */
void cmd_tool(const char *args) {
    if (*args) {
        if (shell_in_background()) { kprint("tool can't run in the background: it may have to ask you something.\n"); return; }
        ai_tool_run(args, AI_BY_HAND);
        return;
    }
    kprint("The tools an AI may use. Try one by hand: tool <name> ...\n"
           "(* asks you first; in a text, \\n starts a new line)\n");
    for (int i = 0; i < ai_n_tools; i++) {
        const struct ai_tool *t = &ai_tools[i];
        if (t->how == HOW_LATER) continue;
        kprint(t->asks ? " *" : "  ");
        kprint(t->name); kputc(' '); kprint(t->needs);
        for (size_t n = strlen(t->name) + strlen(t->needs); n < 42; n++) kputc(' ');
        kprint(t->about); kputc('\n');
    }
    kprint("Not built yet:");
    for (int i = 0; i < ai_n_tools; i++) if (ai_tools[i].how == HOW_LATER) { kputc(' '); kprint(ai_tools[i].name); }
    kputc('\n');
}
