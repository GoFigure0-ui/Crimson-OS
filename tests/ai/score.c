/* score.c — how well does the AI understand "do" requests? Runs the 300
   in requests.txt through the same code as Crimson OS (ai_do_decode) and
   compares each answer with the right one ("right today").
   Usage: score <model> <ai.kv> <requests> [-v]     (tests/ai/run.sh score)

   It scores the model alone. What aicheck.c then stops (a file that isn't
   there, a closed place) isn't counted, since there's no disk here.

   Loading everything once and then splitting into 4 processes makes it
   quick; the answers don't depend on it (the model never guesses at
   random). */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "../../aiprompt.h"

#define SEQ 1024
#define JOBS 4
#define MAX 1000
static struct llm m;
static int tok[SEQ];
struct test { char kind[16], ask[160], want[200]; int line; };
static struct test tests[MAX];
struct result { int done; char line[128]; };
static struct result *res;                      /* shared between the processes */

static void *load(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END); *size = (size_t)ftell(f); rewind(f);
    void *p = malloc(*size);
    if (!p || fread(p, 1, *size, f) != *size) { fprintf(stderr, "can't read %s\n", path); exit(1); }
    fclose(f);
    return p;
}
static const float *step(int t, void *ctx) { int *pos = ctx; return *pos < SEQ ? llm_forward(&m, t, (*pos)++) : NULL; }

/* ---------- Comparing ---------- */
/* Capitals, extra spaces and a full stop at the end don't matter in a text. */
static void tidy(const char *s, char *out) {
    size_t n = 0;
    for (; *s; s++) { if (*s == ' ' && (!n || out[n - 1] == ' ')) continue; out[n++] = (char)tolower((unsigned char)*s); }
    while (n && (out[n - 1] == ' ' || out[n - 1] == '.')) n--;
    out[n] = 0;
}
static int changes(const char *line) {
    size_t k = strcspn(line, " ");
    for (int i = 0; i < ai_n_commands; i++)
        if (strlen(ai_commands[i].name) == k && !strncmp(ai_commands[i].name, line, k)) return ai_commands[i].ask != 0;
    return 0;
}
/* 2 = all right, 1 = the right command only, 0 = wrong. *may = a right answer changes something. */
static int judge(const struct test *t, const char *got, int *may) {
    char all[200], g[200], w[200];
    int best = 0;
    *may = 0;
    strcpy(all, t->want);
    tidy(got, g);
    for (char *p = all, *next; p; p = next) {
        next = strstr(p, "||");
        if (next) { *next = 0; next += 2; }
        while (*p == ' ') p++;
        *may |= changes(p);
        tidy(p, w);
        size_t k = strcspn(w, " "), n = strlen(w);
        if (strcspn(g, " ") != k || strncmp(g, w, k)) continue;
        int full = n && w[n - 1] == '*' ? !strncmp(g, w, n - 1) && strlen(g) > n - 1 : !strcmp(g, w);
        if (1 + full > best) best = 1 + full;
    }
    return best;
}

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: score model ai.kv requests [-v]\n"); return 1; }
    int verbose = argc > 4 && !strcmp(argv[4], "-v");
    size_t size, kvsize;
    void *file = load(argv[1], &size);
    size_t need = llm_mem_needed(file, size, SEQ);
    void *mem = need ? aligned_alloc(64, (need + 63) & ~63UL) : NULL;
    if (!mem) { fprintf(stderr, "bad model\n"); return 1; }
    memset(mem, 0, need);
    if (!llm_open(&m, file, size, mem, SEQ)) { fprintf(stderr, "bad model\n"); return 1; }

    int n = 0, number = 0;
    char l[600];
    FILE *f = fopen(argv[3], "r");
    if (!f) { perror(argv[3]); return 1; }
    while (fgets(l, sizeof l, f)) {
        number++;
        l[strcspn(l, "\n")] = 0;
        if (!l[0] || l[0] == '#') continue;
        if (n == MAX) { fprintf(stderr, "too many requests\n"); return 1; }
        /* kind | request | today | new tools ("||" isn't a divider) */
        char *part[4] = { l }; int k = 1;
        for (char *p = l; *p && k < 4; p++) {
            if (p[0] == '|' && p[1] == '|') { p++; continue; }
            if (*p == '|') { *p = 0; part[k++] = p + 1; }
        }
        if (k != 4) { fprintf(stderr, "line %d: 4 parts are needed\n", number); return 1; }
        for (int i = 0; i < 4; i++) {
            while (*part[i] == ' ') part[i]++;
            for (size_t e = strlen(part[i]); e && part[i][e - 1] == ' '; ) part[i][--e] = 0;
        }
        struct test *t = &tests[n++];
        t->line = number;
        if (snprintf(t->kind, sizeof t->kind, "%s", part[0]) >= (int)sizeof t->kind ||
            snprintf(t->ask, sizeof t->ask, "%s", part[1]) >= (int)sizeof t->ask ||
            snprintf(t->want, sizeof t->want, "%s", part[2]) >= (int)sizeof t->want) { fprintf(stderr, "line %d is too long\n", number); return 1; }
    }
    fclose(f);

    /* The instructions: from ai.kv if it fits them (as in Crimson OS), else read now. */
    int prefix = ai_prompt_prefix(&m, AI_PROMPT_DO, tok, SEQ), same = 0;
    const char *kv = load(argv[2], &kvsize);
    const struct ai_kv_header *h = (const void *)kv;
    if (kvsize > sizeof *h && h->magic == AI_KV_MAGIC && h->version == AI_KV_VERSION && h->model_size == size &&
        (int)h->prompt[AI_PROMPT_DO].n_tokens == prefix) {
        size_t row = (size_t)prefix * m.kv_dim * 4;
        if (h->prompt[AI_PROMPT_DO].off_kv + 2 * row * m.layers <= kvsize &&
            !memcmp(kv + h->prompt[AI_PROMPT_DO].off_tokens, tok, (size_t)prefix * 4)) {
            const char *p = kv + h->prompt[AI_PROMPT_DO].off_kv;
            for (int i = 0; i < m.layers; i++) memcpy(m.key_cache + (size_t)i * SEQ * m.kv_dim, p + i * row, row);
            p += m.layers * row;
            for (int i = 0; i < m.layers; i++) memcpy(m.value_cache + (size_t)i * SEQ * m.kv_dim, p + i * row, row);
            same = 1;
        }
    }
    if (!same) { fprintf(stderr, "(ai.kv is out of date: reading the instructions)\n"); for (int i = 0; i < prefix; i++) llm_forward(&m, tok[i], i); }

    time_t t0 = time(NULL);
    res = mmap(NULL, sizeof *res * MAX, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    if (res == MAP_FAILED) { perror("mmap"); return 1; }
    for (int j = 0; j < JOBS; j++) {
        pid_t pid = fork();
        if (pid < 0) { perror("fork"); return 1; }
        if (pid) continue;
        for (int i = j; i < n; i += JOBS) {
            int len = ai_prompt_prefix(&m, AI_PROMPT_DO, tok, SEQ);
            len = ai_turn(&m, tok, len, SEQ, "user", tests[i].ask);
            len = ai_turn(&m, tok, len, SEQ, "assistant", NULL);
            const float *lg = NULL;
            for (int p = prefix; p < len; p++) lg = llm_forward(&m, tok[p], p);
            int pos = len;
            char line[121];                                   /* CMD_MAX + 1, as in aicmds.c */
            if (ai_do_decode(&m, lg, step, &pos, line, sizeof line)) { snprintf(res[i].line, sizeof res[i].line, "%s", line); res[i].done = 1; }
        }
        _exit(0);
    }
    int st, broken = 0;
    while (wait(&st) > 0) if (st) broken = 1;

    /* ---------- The score ---------- */
    struct { char kind[16]; int n, cmd, full, bad; } k[20] = {{{0}, 0, 0, 0, 0}};
    int nk = 0, all_cmd = 0, all_full = 0, all_bad = 0;
    for (int i = 0; i < n; i++) {
        if (!res[i].done) { fprintf(stderr, "no answer for line %d\n", tests[i].line); broken = 1; continue; }
        int may, r = judge(&tests[i], res[i].line, &may), c = 0;
        int bad = !may && changes(res[i].line);
        while (c < nk && strcmp(k[c].kind, tests[i].kind)) c++;
        if (c == nk) { if (nk == 20) return 1; strcpy(k[nk++].kind, tests[i].kind); }
        k[c].n++; k[c].cmd += r > 0; k[c].full += r == 2; k[c].bad += bad;
        all_cmd += r > 0; all_full += r == 2; all_bad += bad;
        if (verbose || r < 2) printf("%s %-8s %s\n              got: %s\n%s%s%s", r == 2 ? "right " : r ? "partly" : "WRONG ", tests[i].kind, tests[i].ask,
                                     res[i].line, r == 2 ? "" : "             want: ", r == 2 ? "" : tests[i].want, r == 2 ? "" : "\n");
    }
    if (broken) { fprintf(stderr, "something went wrong: no score\n"); return 1; }
    printf("\n%-9s %5s %14s %14s %22s\n", "kind", "asked", "right command", "all of it", "offers a wrong change");
    for (int c = 0; c < nk; c++) printf("%-9s %5d %8d (%2d%%) %8d (%2d%%) %22d\n", k[c].kind, k[c].n, k[c].cmd, k[c].cmd * 100 / k[c].n, k[c].full, k[c].full * 100 / k[c].n, k[c].bad);
    printf("%-9s %5d %8d (%2d%%) %8d (%2d%%) %22d\n", "ALL", n, all_cmd, all_cmd * 100 / n, all_full, all_full * 100 / n, all_bad);
    printf("\n\"Offers a wrong change\": a command that changes something, when the right\nanswer changes nothing. You're still asked before any of them runs.\n");
    fprintf(stderr, "(%ld seconds)\n", (long)(time(NULL) - t0));
    return 0;
}
