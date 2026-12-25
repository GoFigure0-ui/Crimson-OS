/* toolprompt.h — how the trained model is asked for a tool, and how its
   answer is read. Shared by the training (tokens.c) and the score
   (tests/ai/toolscore.c). It moves into aiprompt.c when the model is good
   enough for Crimson OS. */
#ifndef TOOLPROMPT_H
#define TOOLPROMPT_H
#include <string.h>
#include "../../aiprompt.h"
#include "../../aitools.h"

#define TOOL_SYSTEM "You are the assistant in Crimson OS. Answer with one tool."

static int tool_prompt(const struct llm *m, int *tok, int max, const char *request) {
    int n = ai_turn(m, tok, 0, max, "system", TOOL_SYSTEM);
    n = ai_turn(m, tok, n, max, "user", request);
    return ai_turn(m, tok, n, max, "assistant", NULL);
}

/* May the answer start with so[0..n)? It's a tool's name, or the start of
   one, or a name and then a space and its words. */
struct tool_state { const struct llm *m; char so[24]; int n; };
static bool tool_start_ok(const char *so, int n) {
    for (int i = 0; i < ai_n_tools; i++) {
        const struct ai_tool *t = &ai_tools[i];
        int l = (int)strlen(t->name);
        if (t->how == HOW_LATER && t->step > 5) continue;
        if (n <= l ? !strncmp(t->name, so, (size_t)n) : !strncmp(t->name, so, (size_t)l) && so[l] == ' ' && so[l + 1] != ' ') return true;
    }
    return false;
}
static bool tool_token_ok(int t, void *ctx) {
    struct tool_state *s = ctx;
    int l;
    const char *x = llm_token(s->m, t, &l);
    if (t == (int)s->m->h->eos) {                       /* only a tool that needs nothing may end here */
        const struct ai_tool *tool = ai_tool_find(s->so, (size_t)s->n);
        return tool && tool->needs[0] == '[';
    }
    char b[24 + 256];
    if (l == 0 || x[0] == '<') return false;
    memcpy(b, s->so, (size_t)s->n); memcpy(b + s->n, x, (size_t)l);
    return tool_start_ok(b, s->n + l);
}
/* Reads the answer into line; false if step() stopped it. */
static bool tool_decode(const struct llm *m, const float *logits, ai_step_fn step, void *ctx, char *line, int max) {
    struct tool_state s = { m, {0}, 0 };
    int len = 0;
    bool named = false;
    for (int k = 0; k < 160; k++) {
        int t = named ? llm_argmax(m, logits) : llm_argmax_if(m, logits, tool_token_ok, &s);
        if (t == (int)m->h->eos || t == 0) break;
        int l;
        const char *x = llm_token(m, t, &l);
        for (int i = 0; i < l; i++) {
            if (x[i] == '\n') { line[len] = 0; return true; }
            if (len < max - 1 && x[i] >= ' ' && x[i] <= '~') line[len++] = x[i];
        }
        if (!named) {
            for (int i = 0; i < l && s.n < 23; i++) s.so[s.n++] = x[i];
            named = memchr(s.so, ' ', (size_t)s.n) != NULL || s.n >= 23;
        }
        if (!(logits = step(t, ctx))) return false;
    }
    while (len && line[len - 1] == ' ') len--;
    line[len] = 0;
    return true;
}
#endif
