/* toolprompt.h — the whole prompt for one request, as cmd_do makes it.
   Shared by the training (tokens.c) and the score (tests/ai/toolscore.c). */
#ifndef TOOLPROMPT_H
#define TOOLPROMPT_H
#include <string.h>
#include "../../aiprompt.h"
#include "../../aitools.h"

static int tool_prompt(const struct llm *m, int *tok, int max, const char *request) {
    int n = ai_prompt_prefix(m, AI_PROMPT_TOOL, tok, max);
    n = ai_turn(m, tok, n, max, "user", request);
    return ai_turn(m, tok, n, max, "assistant", NULL);
}
#endif
