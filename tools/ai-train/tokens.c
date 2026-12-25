/* tokens.c — turns the examples (examples.py) into tokens with Crimson OS's
   own tokenizer (llm.c), so training sees exactly what the kernel will.
   Usage: tokens <model.myai> <examples.tsv> <out.bin>
   Out, per example: length, where the answer starts, the tokens (int32). */
#include <stdio.h>
#include <stdlib.h>
#include "toolprompt.h"
int main(int argc, char **argv) {
    if (argc != 4) { fprintf(stderr, "usage: tokens model examples.tsv out.bin\n"); return 1; }
    FILE *f = fopen(argv[1], "rb"), *in = fopen(argv[2], "r"), *out = fopen(argv[3], "wb");
    if (!f || !in || !out) { perror("open"); return 1; }
    fseek(f, 0, SEEK_END); size_t size = (size_t)ftell(f); rewind(f);
    void *file = malloc(size); if (fread(file, 1, size, f) != size) return 1;
    size_t need = llm_mem_needed(file, size, 1024); void *mem = calloc(1, need + 64);
    static struct llm m;
    if (!need || !llm_open(&m, file, size, mem, 1024)) { fprintf(stderr, "bad model\n"); return 1; }
    char l[1000]; int n = 0, most = 0; long all = 0;
    while (fgets(l, sizeof l, in)) {
        l[strcspn(l, "\n")] = 0;
        char *q = strchr(l, '\t'), *a = q ? strchr(q + 1, '\t') : NULL;
        if (!a) { fprintf(stderr, "bad line: %s\n", l); return 1; }
        *a++ = 0; q++;
        int tok[1024], p = tool_prompt(&m, tok, 1024, q), k = p;
        k += llm_encode(&m, a, tok + k, 1000 - k);
        tok[k++] = (int)m.h->eos;
        if (k > 400) { fprintf(stderr, "too long: %s\n", q); return 1; }
        fwrite(&k, 4, 1, out); fwrite(&p, 4, 1, out); fwrite(tok, 4, (size_t)k, out);
        n++; all += k; if (k > most) most = k;
    }
    fclose(out);
    printf("%s: %d examples, %ld tokens, longest %d\n", argv[2], n, all, most);
    return 0;
}
