/* aidecode.c — reads the trained model's answer: one tool call (aitools.h).
   The model can only name a tool that's on the list; what follows is its
   own words, which aitools.c then checks. */

#include "aitools.h"
#include "string.h"

/* May the answer start with so[0..n)? It's a tool's name, or the start of
   one, or a name and then a space and its words. */
struct tool_state { const struct llm *m; char so[24]; int n; };
static bool tool_start_ok(const char *so, int n) {
    for (int i = 0; i < ai_n_tools; i++) {
        const struct ai_tool *t = &ai_tools[i];
        int l = (int)strlen(t->name);
        if (t->how == HOW_LATER && t->step > 5) continue;
        if (n <= l ? !strncmp(t->name, so, (size_t)n) : !strncmp(t->name, so, (size_t)l) && so[l] == ' ' && (n == l + 1 || so[l + 1] != ' ')) return true;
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
enum ai_decoded ai_tool_decode(const struct llm *m, const float *logits, ai_step_fn step, void *ctx, char *line, int max) {
    struct tool_state s = { m, {0}, 0 };
    int len = 0;
    bool named = false, ended = false;
    for (int k = 0; k < AI_TOOL_TOKENS; k++) {
        int t = named ? llm_argmax(m, logits) : llm_argmax_if(m, logits, tool_token_ok, &s);
        if (t == (int)m->h->eos || t == 0) { ended = true; break; }
        int l;
        const char *x = llm_token(m, t, &l);
        for (int i = 0; i < l; i++) {
            if (x[i] == '\n') { ended = true; break; }
            if (len >= max - 1) return AI_TOO_LONG;
            line[len++] = x[i] >= ' ' && x[i] <= '~' ? x[i] : '?';      /* left out, it could turn one name into another */
        }
        if (ended) break;
        if (!named) {
            for (int i = 0; i < l && s.n < 23; i++) s.so[s.n++] = x[i];
            named = s.n >= 23;
            for (int i = 0; i < s.n; i++) if (s.so[i] == ' ') named = true;
        }
        if (!(logits = step(t, ctx))) return AI_STOPPED;
    }
    if (!ended) return AI_TOO_LONG;
    while (len && line[len - 1] == ' ') len--;
    line[len] = 0;
    return AI_DECODED;
}
