/* aitools.h — the tools an AI may use: one list, for the built-in model
   and (later) an online one. A model only picks a tool and fills in the
   blanks; ordinary code checks it, asks you, does it and logs it. See
   plans/ai-plan.md, step 2.

   A call is one line: the tool's name, then what it needs, e.g.
       read_file /docs/plan.txt
       write_doc list.txt milk\neggs        (\n starts a new line)

   aitools.c holds the list and the checks, aifind.c the search, aidecode.c
   reads a model's answer, and aitoolrun.c the questions, the doing and the log. */
#ifndef AITOOLS_H
#define AITOOLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "aicheck.h"
#include "fs.h"

/* How a tool is carried out. */
enum ai_how {
    HOW_SHELL,        /* a shell command, already checked: checked.line */
    HOW_FIND, HOW_WRITE, HOW_ADD, HOW_SCRIPT, HOW_OPEN, HOW_SAY,
    HOW_LATER,        /* on the list, but not built yet */
};

struct ai_tool {
    const char *name;
    const char *needs;        /* e.g. "<file> <text>" */
    const char *about;        /* one line */
    enum ai_how how;
    bool asks;                /* it changes something: never without a 'y' */
    int step;                 /* HOW_LATER: the step in the plan that builds it */
};
extern const struct ai_tool ai_tools[];
extern const int ai_n_tools;
const struct ai_tool *ai_tool_find(const char *name, size_t len);

#define AI_TEXT_MAX    1000   /* the longest text a tool may write... */
#define AI_TEXT_LINES  16     /* ...and lines: you have to be able to see all of it */

struct ai_call {
    const struct ai_tool *tool;
    struct ai_checked c;              /* the question or refusal, and the log's line */
    char path[FS_PATH_MAX];           /* the full path (open_program: its file, or "") */
    char program[32];                 /* open_program */
    char text[AI_TEXT_MAX + 2];       /* what's written, said or searched for */
};

/* The trained model's answer, as a call (aidecode.c). `logits` are the scores
   for its first token. An answer that's too long is never used in part: it
   could end inside a file's name, and mean another file. */
#define AI_TOOL_TOKENS 160            /* the longest answer */
enum ai_decoded { AI_DECODED, AI_STOPPED /* step() said so */, AI_TOO_LONG };
enum ai_decoded ai_tool_decode(const struct llm *m, const float *logits, ai_step_fn step, void *ctx, char *line, int max);

/* Looks a call over. Reads the disk, changes nothing. */
enum ai_verdict ai_tool_check(const char *line, struct ai_call *out);

/* ---------- find_file (aifind.c) ---------- */
#define AI_FIND_WORDS 6
#define AI_FIND_HITS  12
struct ai_hit { char path[FS_PATH_MAX]; char line[72]; bool folder; };
struct ai_found {
    struct ai_hit name[AI_FIND_HITS], text[AI_FIND_HITS];
    int names, texts;                 /* how many are kept above */
    int more;                         /* found, but not kept */
    int looked;                       /* files looked into */
    int partly;                       /* files too big to read to the end */
    int skipped;                      /* folders too deep to go into */
    bool stopped;                     /* stop() said so */
};
/* Every word has to be in the name, or else in the contents (capitals
   ignored). Never looks in /system or /private. Large: allocate `out`.
   stop() is called often, and ends the search by returning true. */
bool ai_find(const char *words, struct ai_found *out,
             bool (*stop)(void *ctx, const struct ai_found *so_far), void *ctx);
/* True if the file starts like text. */
bool ai_is_text(const char *path);

/* ---------- Doing it (aitoolrun.c) ---------- */
enum ai_origin { AI_BY_HAND, AI_LOCAL, AI_ONLINE };   /* who asked, for the log */
/* Checks, asks, does and logs one call. True if it was done. */
bool ai_tool_run(const char *line, enum ai_origin origin);

/* The y/n question. Keys pressed before it don't count. */
bool ai_confirm(void);
/* In the security log: the tool and the place, never a text. */
void ai_log(enum ai_origin origin, const char *what, const char *tail, bool allowed);

void cmd_tool(const char *args);      /* tool: the list; tool <name> ...: use one by hand */

#endif
