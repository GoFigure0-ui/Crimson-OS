/* aiprompt.h — the fixed start of each AI prompt (instructions and worked
   examples), shared by MyOS (aicmds.c) and the Mac tool that pre-computes
   them (tools/mkprompts.c).

   Working through those instructions is the slow part of every question
   (a few hundred tokens, at about 2 tokens a second under emulation). But
   they never change, so tools/mkprompts.c runs them once on the Mac and
   saves what the model remembers of them (its KV cache) in a second file
   on the CD, ai.kv. MyOS copies that in and only has to read your words. */
#ifndef AIPROMPT_H
#define AIPROMPT_H

#include "llm.h"

enum { AI_PROMPT_ASK, AI_PROMPT_DO, AI_PROMPTS };

/* Appends "<|im_start|>role\ntext<|im_end|>\n" to tok[0..n) and returns the
   new length (text NULL: just "<|im_start|>role\n", for the model to go on). */
int ai_turn(const struct llm *m, int *tok, int n, int max, const char *role, const char *text);

/* Writes prompt `which`'s fixed start into tok; returns its length. */
int ai_prompt_prefix(const struct llm *m, int which, int *tok, int max);

/* The commands "do" may use. */
struct ai_command {
    const char *name;
    int takes_args;         /* how many things it needs: 0, 1 (a file) or 2 (file and text, old and new) */
    const char *ask;        /* NULL: runs straight away; else asked first, e.g. "This changes your files." */
    const char *run;        /* what actually runs, if not the name plus arguments (e.g. "shutdown now") */
};
extern const struct ai_command ai_commands[];
extern const int ai_n_commands;

/* Works out the command for a "do" request, once the prompt has been fed
   in and `logits` are the scores for the answer's first token. step(t)
   adds token t to the conversation and returns the next scores (NULL if
   the user cancelled). Writes the command line to `line` (at most max-1
   characters) and returns which command it is, or NULL if cancelled. */
typedef const float *(*ai_step_fn)(int token, void *ctx);
const struct ai_command *ai_do_decode(const struct llm *m, const float *logits,
                                      ai_step_fn step, void *ctx, char *line, int max);

/* ---------- ai.kv: the pre-computed prompt starts ---------- */
#define AI_KV_MAGIC   0x564B594Du      /* "MYKV" */
#define AI_KV_VERSION 1
struct ai_kv_header {
    uint32_t magic, version;
    uint32_t model_size;               /* the model file it was made with */
    uint32_t layers, kv_dim, count;
    struct { uint32_t n_tokens, off_tokens, off_kv; } prompt[AI_PROMPTS];
    /* off_tokens: n_tokens uint32. off_kv: keys then values, each
       [layers][n_tokens][kv_dim] floats. Offsets from the file's start. */
};

#endif
