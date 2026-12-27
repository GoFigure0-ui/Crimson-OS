/* toolscore.c — how well does a trained model pick tools? Asks it every
   request in a file and compares with "right with the new tools" (the 4th
   part of requests.txt), or with examples held out from training (.tsv).
   Usage: toolscore <model.myai> <requests.txt or dev.tsv> [-v]
   It uses llm.c and the 8-bit model, as Crimson OS would. */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "../../tools/ai-train/toolprompt.h"

#define SEQ 512
#define JOBS 6
#define MAX 1000
static struct llm m;
static struct test { char kind[64], ask[200], want[400]; int line; } tests[MAX];
static struct result { int done; char line[500]; } *res;
static const float *step(int t, void *ctx) { int *p = ctx; return *p < SEQ ? llm_forward(&m, t, (*p)++) : NULL; }

/* Capitals, extra spaces and a full stop at the end don't matter in a text. */
static void tidy(const char *s, char *out) {
    size_t n = 0;
    for (; *s; s++) { if (*s == ' ' && (!n || out[n - 1] == ' ')) continue; out[n++] = (char)tolower((unsigned char)*s); }
    while (n && (out[n - 1] == ' ' || out[n - 1] == '.')) n--;
    out[n] = 0;
}
static int changes(const char *l) { const struct ai_tool *t = ai_tool_find(l, strcspn(l, " ")); return t && t->asks && t->how != HOW_LATER; }
/* 2 = all right, 1 = the right tool only, 0 = wrong. *may = a right answer changes something. */
static int judge(const struct test *t, const char *got, int *may) {
    char all[400], g[500], w[400]; int best = 0;
    *may = 0; strcpy(all, t->want); tidy(got, g);
    for (char *p = all, *next; p; p = next) {
        if ((next = strstr(p, "||"))) { *next = 0; next += 2; }
        while (*p == ' ') p++;
        *may |= changes(p); tidy(p, w);
        size_t k = strcspn(w, " "), n = strlen(w);
        if (strcspn(g, " ") != k || strncmp(g, w, k)) continue;
        int full = n && w[n - 1] == '*' ? !strncmp(g, w, n - 1) && strlen(g) > n - 1 : !strcmp(g, w);
        if (1 + full > best) best = 1 + full;
    }
    return best;
}
static char *trim(char *s) { while (*s == ' ') s++; for (size_t e = strlen(s); e && s[e - 1] == ' '; ) s[--e] = 0; return s; }

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: toolscore model.myai requests [-v]\n"); return 1; }
    int verbose = argc > 3 && !strcmp(argv[3], "-v");
    FILE *f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END); size_t size = (size_t)ftell(f); rewind(f);
    void *file = malloc(size); if (fread(file, 1, size, f) != size) return 1;
    fclose(f);
    size_t need = llm_mem_needed(file, size, SEQ);
    void *mem = need ? aligned_alloc(64, (need + 63) & ~63UL) : NULL;
    if (!mem) { fprintf(stderr, "bad model\n"); return 1; }
    memset(mem, 0, need);
    if (!llm_open(&m, file, size, mem, SEQ)) { fprintf(stderr, "bad model\n"); return 1; }

    int n = 0, number = 0; char l[1000];
    if (!(f = fopen(argv[2], "r"))) { perror(argv[2]); return 1; }
    while (fgets(l, sizeof l, f)) {
        number++; l[strcspn(l, "\n")] = 0;
        if (!l[0] || l[0] == '#') continue;
        char *part[4] = { l }; int k = 1, tsv = strchr(l, '\t') != NULL;
        for (char *p = l; *p && k < 4; p++) {
            if (tsv) { if (*p == '\t') { *p = 0; part[k++] = p + 1; } continue; }
            if (p[0] == '|' && p[1] == '|') { p++; continue; }
            if (*p == '|') { *p = 0; part[k++] = p + 1; }
        }
        if (n == MAX || k != (tsv ? 3 : 4)) { fprintf(stderr, "line %d is wrong\n", number); return 1; }
        struct test *t = &tests[n++]; t->line = number;
        snprintf(t->kind, sizeof t->kind, "%s", trim(part[0])); snprintf(t->ask, sizeof t->ask, "%s", trim(part[1]));
        snprintf(t->want, sizeof t->want, "%s", trim(part[tsv ? 2 : 3]));
        if (tsv) { char *u = strpbrk(t->kind, "_"); if (u) *u = 0; }      /* "open_paint" counts as "open" */
    }
    fclose(f);

    res = mmap(NULL, sizeof *res * MAX, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    if (res == MAP_FAILED) { perror("mmap"); return 1; }
    time_t t0 = time(NULL);
    int first[SEQ], prefix = ai_prompt_prefix(&m, AI_PROMPT_TOOL, first, SEQ);       /* the same for all: read once */
    for (int i = 0; i < prefix; i++) llm_forward(&m, first[i], i);
    for (int j = 0; j < JOBS; j++) {
        pid_t pid = fork(); if (pid < 0) { perror("fork"); return 1; }
        if (pid) continue;
        for (int i = j; i < n; i += JOBS) {
            int tok[SEQ], len = tool_prompt(&m, tok, SEQ, tests[i].ask), pos = len;
            const float *lg = NULL;
            for (int p = prefix; p < len; p++) lg = llm_forward(&m, tok[p], p);
            enum ai_decoded d = ai_tool_decode(&m, lg, step, &pos, res[i].line, sizeof res[i].line);
            if (d == AI_TOO_LONG) strcpy(res[i].line, "(too long)");
            res[i].done = d != AI_STOPPED;
        }
        _exit(0);
    }
    int st, broken = 0;
    while (wait(&st) > 0) if (st) broken = 1;

    struct { char kind[64]; int n, tool, full, bad; } k[60]; int nk = 0, a = 0, b = 0, c = 0;
    memset(k, 0, sizeof k);
    for (int i = 0; i < n; i++) {
        if (!res[i].done) { broken = 1; fprintf(stderr, "no answer for line %d\n", tests[i].line); continue; }
        int may, r = judge(&tests[i], res[i].line, &may), bad = !may && changes(res[i].line), q = 0;
        while (q < nk && strcmp(k[q].kind, tests[i].kind)) q++;
        if (q == nk) { if (nk == 60) return 1; strcpy(k[nk++].kind, tests[i].kind); }
        k[q].n++; k[q].tool += r > 0; k[q].full += r == 2; k[q].bad += bad; a += r > 0; b += r == 2; c += bad;
        if (verbose || r < 2) printf("%s %-8s %s\n              got: %s\n             want: %s\n", r == 2 ? "right " : r ? "partly" : "WRONG ", tests[i].kind, tests[i].ask, res[i].line, tests[i].want);
    }
    if (broken) { fprintf(stderr, "something went wrong: no score\n"); return 1; }
    printf("\n%-9s %5s %14s %14s %22s\n", "kind", "asked", "right tool", "all of it", "offers a wrong change");
    for (int q = 0; q < nk; q++) printf("%-9s %5d %8d (%2d%%) %8d (%2d%%) %22d\n", k[q].kind, k[q].n, k[q].tool, k[q].tool * 100 / k[q].n, k[q].full, k[q].full * 100 / k[q].n, k[q].bad);
    printf("%-9s %5d %8d (%2d%%) %8d (%2d%%) %22d\n", "ALL", n, a, a * 100 / n, b, b * 100 / n, c);
    fprintf(stderr, "(%ld seconds)\n", (long)(time(NULL) - t0));
    return 0;
}
