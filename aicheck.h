/* aicheck.h — looks over the command the AI picked for "do", before
   anyone is asked and before it runs. The model only suggests; this is
   ordinary code, and it decides. See plans/ai-plan.md, step 1. */
#ifndef AICHECK_H
#define AICHECK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "aiprompt.h"

enum ai_verdict {
    AI_REFUSED,       /* don't run it: `say` tells why */
    AI_RUN,           /* it only looks: run `line` */
    AI_ASK,           /* show `say`, and run `line` only after a 'y' */
};

struct ai_checked {
    char line[128];   /* what to run: exactly the parts that were checked */
    char say[900];    /* the question, or why not (one or more lines, no '\n' at the end) */
    char log[88];     /* for the security log: the command and places, never a text */
    bool closed;      /* refused because the place is closed to the AI */
};

/* `line` is what ai_do_decode() made for `cmd`. Looks at the disk (does
   the file exist?) but changes nothing. */
enum ai_verdict ai_check(const struct ai_command *cmd, const char *line, struct ai_checked *out);

/* ---------- Shared with the tools (aitools.c) ---------- */
struct fs_stat;
void ai_say(struct ai_checked *o, const char *s);                 /* adds to o->say */
void ai_say_size(struct ai_checked *o, uint64_t bytes);           /* " (1200 bytes)" */
bool ai_within(const char *abs, const char *top);                 /* top itself, or inside it (capitals ignored) */
/* Copies the next word of p into out; returns what follows it, or NULL
   if there's no word or it's too long. */
const char *ai_word(const char *p, char *out, size_t max);
/* " Did you mean ...?" with up to 3 names from the same folder. */
bool ai_similar(struct ai_checked *o, const char *path, bool folders);
/* The full path (FS_PATH_MAX), if the AI may use it (or change it). Says why if not. */
bool ai_place(struct ai_checked *o, const char *path, char *abs, bool changes);
/* It has to be there, as a file or a folder. Says why if not. */
bool ai_there(struct ai_checked *o, const char *path, bool folder, struct fs_stat *st);

#endif
