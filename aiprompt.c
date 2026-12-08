/* aiprompt.c — the AI's instructions. See aiprompt.h. Changing anything
   here means remaking ai.kv (tools/README-ai.md); until then MyOS notices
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
    "You are the assistant built into MyOS, a small hobby operating system. "
    "Answer in a few sentences.";

/* Anything not in this list (format, secwrite, reboot, shutdown, kill...)
   the AI can't run at all. */
const struct ai_command ai_commands[] = {
    { "list",    0, 0 },
    { "read",    1, 0 },
    { "pwd",     0, 0 },
    { "cd",      1, 0 },
    { "uptime",  0, 0 },
    { "meminfo", 0, 0 },
    { "threads", 0, 0 },
    { "disks",   0, 0 },
    { "author",  1, 1 },
    { "addon",   1, 1 },
    { "delete",  1, 1 },
    { "rename",  1, 1 },
    { "copy",    1, 1 },
    { "mkdir",   1, 1 },
    { "rmdir",   1, 1 },
};
const int ai_n_commands = sizeof ai_commands / sizeof ai_commands[0];

static const char do_system[] =
    "You turn requests into MyOS commands. Reply with one command only.\n"
    "Commands: list, read <file>, author <file> <text>, addon <file> <text>, "
    "delete <file>, rename <old> <new>, copy <file> <new>, mkdir <folder>, "
    "rmdir <folder>, cd <folder>, pwd, uptime, meminfo, threads, disks.";

/* Worked examples, given as earlier turns of the conversation: small
   models copy a pattern far better than they follow a description. */
static const char *const do_examples[][2] = {
    { "what files are there?",          "list" },
    { "show me notes.txt",              "read notes.txt" },
    { "write hello to greet.txt",       "author greet.txt hello" },
    { "make a folder called games",     "mkdir games" },
    { "how long has it been running?",  "uptime" },
    { "remove junk.txt",                "delete junk.txt" },
    { "rename draft.txt to final.txt",  "rename draft.txt final.txt" },
    { "add call mum to todo.txt",       "addon todo.txt call mum" },
    { "how much memory is free?",       "meminfo" },
    { "what's inside plan.txt?",        "read plan.txt" },
    { "where am I?",                    "pwd" },
    { "list the drives",                "disks" },
    { "make a file a.txt saying hi",    "author a.txt hi" },
    { "open the music folder",          "cd music" },
};

int ai_prompt_prefix(const struct llm *m, int which, int *tok, int max) {
    if (which == AI_PROMPT_ASK) return ai_turn(m, tok, 0, max, "system", ask_system);
    int n = ai_turn(m, tok, 0, max, "system", do_system);
    for (unsigned i = 0; i < sizeof do_examples / sizeof do_examples[0]; i++) {
        n = ai_turn(m, tok, n, max, "user", do_examples[i][0]);
        n = ai_turn(m, tok, n, max, "assistant", do_examples[i][1]);
    }
    return n;
}
