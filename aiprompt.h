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

enum { AI_PROMPT_ASK, AI_PROMPT_TOOL, AI_PROMPTS };   /* `ai` (the old model), `do` (the trained one) */

/* Appends "<|im_start|>role\ntext<|im_end|>\n" to tok[0..n) and returns the
   new length (text NULL: just "<|im_start|>role\n", for the model to go on). */
int ai_turn(const struct llm *m, int *tok, int n, int max, const char *role, const char *text);

/* Writes prompt `which`'s fixed start into tok; returns its length. */
int ai_prompt_prefix(const struct llm *m, int which, int *tok, int max);

/* The shell commands the tools turn into (aitools.c), checked by aicheck.c. */
struct ai_command {
    const char *name;
    int takes_args;         /* how many things it needs: 0, 1 (a file) or 2 (file and text, old and new) */
    const char *ask;        /* NULL: runs straight away; else asked first, e.g. "This changes your files." */
    const char *run;        /* what actually runs, if not the name plus arguments (e.g. "shutdown now") */
};
extern const struct ai_command ai_commands[];
extern const int ai_n_commands;

/* step(t) adds token t to the conversation and returns the scores for the
   next one (NULL if the user cancelled). */
typedef const float *(*ai_step_fn)(int token, void *ctx);

/* ---------- ai.kv: the pre-computed prompt starts ---------- */
/* Tells the two models apart (their files have the same size). */
uint32_t ai_model_mark(const struct llm *m);

#define AI_KV_MAGIC   0x564B594Du      /* "MYKV" */
#define AI_KV_VERSION 2
struct ai_kv_header {
    uint32_t magic, version;
    uint32_t layers, kv_dim, count;
    struct { uint32_t model, n_tokens, off_tokens, off_kv; } prompt[AI_PROMPTS];
    /* model: ai_model_mark() of the model it was made with. */
    /* off_tokens: n_tokens uint32. off_kv: keys then values, each
       [layers][n_tokens][kv_dim] floats. Offsets from the file's start. */
};

#endif
