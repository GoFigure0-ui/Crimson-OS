/* olddo.h — how "do" worked before the trained model: long instructions with
   worked examples, one shell command as the answer. Kept only so that
   score.c can still measure it (tests/ai/score-2026-12-24.txt). */
#ifndef OLDDO_H
#define OLDDO_H
#include "../../aiprompt.h"

static const char do_system[] =
    "You turn requests into Crimson OS commands. Reply with one command only.\n"
    "Commands: list, read <file>, author <file> <text>, addon <file> <text>, "
    "delete <file>, rename <old> <new>, copy <file> <new>, mkdir <folder>, "
    "rmdir <folder>, cd <folder>, pwd, uptime, meminfo, threads, disks, "
    "run <script>, shutdown, reboot, help. If nothing fits, reply help.";

/* Worked examples, given as earlier turns of the conversation: small
   models copy a pattern far better than they follow a description. */
static const char *const do_examples[][2] = {
    { "what files are there?",          "list" },
    { "open safari",                    "help" },
    { "show me notes.txt",              "read notes.txt" },
    { "write hello to greet.txt",       "author greet.txt hello" },
    { "play a video",                   "help" },
    { "make a folder called games",     "mkdir games" },
    { "how long has it been running?",  "uptime" },
    { "turn off the computer",          "shutdown" },
    { "remove junk.txt",                "delete junk.txt" },
    { "run my backup script",           "run backup" },
    { "what can you do?",               "help" },
    { "rename draft.txt to final.txt",  "rename draft.txt final.txt" },
    { "add call mum to todo.txt",       "addon todo.txt call mum" },
    { "restart the machine",            "reboot" },
    { "how much memory is free?",       "meminfo" },
    { "what's inside plan.txt?",        "read plan.txt" },
    { "where am I?",                    "pwd" },
    { "list the drives",                "disks" },
    { "make a file a.txt saying hi",    "author a.txt hi" },
    { "open the music folder",          "cd music" },
    { "open letter.txt",                "read letter.txt" },
};

static int old_do_prefix(const struct llm *m, int *tok, int max) {
    int n = ai_turn(m, tok, 0, max, "system", do_system);
    for (unsigned i = 0; i < sizeof do_examples / sizeof do_examples[0]; i++) {
        n = ai_turn(m, tok, n, max, "user", do_examples[i][0]);
        n = ai_turn(m, tok, n, max, "assistant", do_examples[i][1]);
    }
    return n;
}

/* ---------- Working out the command ---------- */
struct decode { const struct llm *m; int first[32]; int n; };

/* The first tokens of the command names... */
static bool is_first(int t, void *ctx) {
    struct decode *d = ctx;
    for (int i = 0; i < d->n; i++) if (d->first[i] == t) return true;
    return false;
}
/* ...and tokens that are a space followed by the start of a word. */
static bool starts_word(int t, void *ctx) {
    struct decode *d = ctx;
    int l;
    const char *s = llm_token(d->m, t, &l);
    return l >= 2 && s[0] == ' ' && s[1] != ' ' && s[1] != '\n';
}

static const struct ai_command *ai_do_decode(const struct llm *m, const float *logits,
                                      ai_step_fn step, void *ctx, char *line, int max) {
    /* 1. The answer may only start with one of our commands: pick the one
          whose first token the model likes best, then put in the rest of
          its name. */
    struct decode d = { .m = m, .n = ai_n_commands };
    for (int i = 0; i < ai_n_commands; i++) {
        int t[8];
        d.first[i] = llm_encode(m, ai_commands[i].name, t, 8) > 0 ? t[0] : -1;
    }
    int best = llm_argmax_if(m, logits, is_first, &d);
    const struct ai_command *cmd = &ai_commands[0];
    for (int i = 0; i < ai_n_commands; i++) if (d.first[i] == best) { cmd = &ai_commands[i]; break; }

    int len = 0;
    for (const char *s = cmd->name; *s && len < max - 1; s++) line[len++] = *s;
    line[len] = '\0';
    int name_tok[8];
    int nt = llm_encode(m, cmd->name, name_tok, 8);
    for (int i = 0; i < nt; i++) if (!(logits = step(name_tok[i], ctx))) return 0;

    /* 2. Its arguments: the model's own words, except that they must start
          with a space; they end with the line. */
    if (cmd->takes_args) {
        for (int k = 0; k < 40; k++) {
            int t = k == 0 ? llm_argmax_if(m, logits, starts_word, &d) : llm_argmax(m, logits);
            if (t == (int)m->h->eos || t == 0) break;
            int l;
            const char *s = llm_token(m, t, &l);
            int end_line = 0;
            for (int i = 0; i < l; i++) {
                if (s[i] == '\n') { end_line = 1; break; }
                if (len < max - 1 && s[i] >= ' ' && s[i] <= '~') line[len++] = s[i];
            }
            if (end_line) break;
            if (!(logits = step(t, ctx))) return 0;
        }
    }
    while (len > 0 && line[len - 1] == ' ') len--;
    line[len] = '\0';

    /* 3. Some commands always run the same way (e.g. "shutdown now"). */
    if (cmd->run) {
        len = 0;
        for (const char *s = cmd->run; *s && len < max - 1; s++) line[len++] = *s;
        line[len] = '\0';
    }
    return cmd;
}
#endif
