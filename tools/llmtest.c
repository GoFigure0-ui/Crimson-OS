/* llmtest.c — runs llm.c on the Mac, to check it before it goes into MyOS.
   Build: cc -O2 -o llmtest tools/llmtest.c llm.c
   Usage: llmtest <model.myai> "question" [system prompt]
          llmtest <model.myai> --tokens "text"   (just show the tokens) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../llm.h"

#define SEQ 1024

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: llmtest model \"question\" [system]\n"); return 1; }
    FILE *f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END); size_t size = ftell(f); fseek(f, 0, SEEK_SET);
    void *file = malloc(size);
    if (fread(file, 1, size, f) != size) return 1;
    size_t need = llm_mem_needed(file, size, SEQ);
    if (!need) { fprintf(stderr, "not a model file\n"); return 1; }
    void *mem = aligned_alloc(64, (need + 63) & ~63UL); memset(mem, 0, need);
    static struct llm m;
    if (!llm_open(&m, file, size, mem, SEQ)) { fprintf(stderr, "llm_open failed\n"); return 1; }
    fprintf(stderr, "working memory: %.1f MB\n", need / 1e6);

    int toks[SEQ];
    if (!strcmp(argv[2], "--tokens")) {
        int n = llm_encode(&m, argv[3], toks, SEQ);
        for (int i = 0; i < n; i++) { int len; const char *s = llm_token(&m, toks[i], &len); printf("%d[%.*s] ", toks[i], len, s); }
        printf("\n"); return 0;
    }
    const char *system = argc > 3 ? argv[3] : "You are a helpful AI assistant named SmolLM, trained by Hugging Face";
    int n = 0, nl = llm_encode(&m, "\n", toks + SEQ - 1, 1);  (void)nl;
    int newline = toks[SEQ - 1];
    toks[n++] = m.h->bos; n += llm_encode(&m, "system\n", toks + n, SEQ - n);
    n += llm_encode(&m, system, toks + n, SEQ - n);
    toks[n++] = m.h->eos; toks[n++] = newline;
    /* Optional worked examples: argv[4], argv[5], ... alternate user / assistant. */
    for (int a = 4; a + 1 < argc; a += 2) {
        toks[n++] = m.h->bos; n += llm_encode(&m, "user\n", toks + n, SEQ - n);
        n += llm_encode(&m, argv[a], toks + n, SEQ - n);
        toks[n++] = m.h->eos; toks[n++] = newline;
        toks[n++] = m.h->bos; n += llm_encode(&m, "assistant\n", toks + n, SEQ - n);
        n += llm_encode(&m, argv[a + 1], toks + n, SEQ - n);
        toks[n++] = m.h->eos; toks[n++] = newline;
    }
    toks[n++] = m.h->bos; n += llm_encode(&m, "user\n", toks + n, SEQ - n);
    n += llm_encode(&m, argv[2], toks + n, SEQ - n);
    toks[n++] = m.h->eos; toks[n++] = newline;
    toks[n++] = m.h->bos; n += llm_encode(&m, "assistant\n", toks + n, SEQ - n);

    double t0 = now();
    float *logits = NULL;
    for (int i = 0; i < n; i++) logits = llm_forward(&m, toks[i], i);
    double t1 = now();
    int pos = n, made = 0;
    for (; pos < SEQ; pos++) {
        int next = llm_argmax(&m, logits);
        const char *cmds = getenv("CMDS");     /* first token must start one of these words */
        if (made == 0 && cmds) {
            char buf[1024]; snprintf(buf, sizeof buf, "%s", cmds);
            int best = -1;
            for (char *w = strtok(buf, " "); w; w = strtok(NULL, " ")) {
                int t[16]; if (llm_encode(&m, w, t, 16) < 1) continue;
                if (best < 0 || logits[t[0]] > logits[best]) best = t[0];
            }
            next = best;
        }
        if (next == (int)m.h->eos || next == 0) break;
        int len; const char *s = llm_token(&m, next, &len);
        fwrite(s, 1, len, stdout); fflush(stdout);
        made++;
        if (made >= 200) break;
        logits = llm_forward(&m, next, pos);
    }
    double t2 = now();
    fprintf(stderr, "\n[prompt %d tokens in %.2fs, answer %d tokens in %.2fs = %.1f tok/s]\n",
            n, t1 - t0, made, t2 - t1, made / (t2 - t1));
    return 0;
}
