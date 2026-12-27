/* aiprompt.c — the AI's instructions. See aiprompt.h. Changing anything
   here means remaking ai.kv (tools/README-ai.md); until then CrimsonOS notices
   the difference and simply reads the new instructions itself, slowly. */

#include "aiprompt.h"

int ai_turn(const struct llm *m, int *tok, int n, int max, const char *role, const char *text) {
    int nl;
    llm_encode(m, "\n", &nl, 1);
    if (n + 8 >= max) return n;
    tok[n++] = (int)m->h->bos;
    n += llm_encode(m, role, tok + n, max - n - 4);
    tok[n++] = nl;
    if (!text) return n;
    n += llm_encode(m, text, tok + n, max - n - 2);
    tok[n++] = (int)m->h->eos;
    tok[n++] = nl;
    return n;
}

static const char ask_system[] =
    "You are the assistant built into Crimson OS, a small hobby operating system. "
    "Answer in a few sentences.";

/* Anything not in this list (format, secwrite, kill, panic...) the AI
   can't run at all. "help" is also its way of saying "I can't do that":
   it shows the commands there are. */
#define CHANGES "This changes your files."
const struct ai_command ai_commands[] = {
    { "list",     0, 0, 0 },
    { "read",     1, 0, 0 },
    { "pwd",      0, 0, 0 },
    { "cd",       1, 0, 0 },
    { "uptime",   0, 0, 0 },
    { "meminfo",  0, 0, 0 },
    { "threads",  0, 0, 0 },
    { "disks",    0, 0, 0 },
    { "help",     0, 0, 0 },
    { "author",   2, CHANGES, 0 },
    { "addon",    2, CHANGES, 0 },
    { "delete",   1, CHANGES, 0 },
    { "rename",   2, CHANGES, 0 },
    { "copy",     2, CHANGES, 0 },
    { "mkdir",    1, CHANGES, 0 },
    { "rmdir",    1, CHANGES, 0 },
    { "run",      1, "This runs a script, which can do anything its commands do.", 0 },
    { "shutdown", 0, "This saves your files and switches the computer off.", "shutdown now" },
    { "reboot",   0, "This saves your files and restarts the computer.", 0 },
};
const int ai_n_commands = sizeof ai_commands / sizeof ai_commands[0];

/* For `do`: a short one, since the model was trained on it (tools/ai-train).
   Another wording would need training again. */
static const char tool_system[] = "You are the assistant in Crimson OS. Answer with one tool.";

int ai_prompt_prefix(const struct llm *m, int which, int *tok, int max) {
    return ai_turn(m, tok, 0, max, "system", which == AI_PROMPT_ASK ? ask_system : tool_system);
}

uint32_t ai_model_mark(const struct llm *m) {
    const uint8_t *f = (const uint8_t *)m->h;
    uint32_t h = 2166136261u;                       /* FNV-1a, over a byte in every 997 */
    for (uint32_t i = 0; i < m->h->file_size; i += 997) { h ^= f[i]; h *= 16777619u; }
    return h;
}
