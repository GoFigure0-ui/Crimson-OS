/* mkprompts.c — pre-reads the AI's fixed instructions (aiprompt.c) on the
   Mac and saves what the model remembers of them (its KV cache) as ai.kv,
   which goes on the CD next to the model. See aiprompt.h.
   Build: cc -O2 -o mkprompts tools/mkprompts.c aiprompt.c llm.c
   Usage: mkprompts <ai model.myai> <do model.myai> <out.kv> */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../llm.h"
#include "../aiprompt.h"

#define SEQ 1024
static struct llm m;
static int tok[SEQ];

static void open_model(const char *path) {
    FILE *fp = fopen(path, "rb"); if (!fp) { perror(path); exit(1); }
    fseek(fp, 0, SEEK_END); size_t size = (size_t)ftell(fp); rewind(fp);
    void *file = malloc(size);
    if (fread(file, 1, size, fp) != size) exit(1);
    fclose(fp);
    size_t need = llm_mem_needed(file, size, SEQ);
    void *mem = need ? aligned_alloc(64, (need + 63) & ~63UL) : NULL;
    if (mem) memset(mem, 0, need);
    if (!mem || !llm_open(&m, file, size, mem, SEQ)) { fprintf(stderr, "%s: bad model\n", path); exit(1); }
}

int main(int argc, char **argv) {
    if (argc != 4) { fprintf(stderr, "usage: mkprompts ai-model do-model out.kv\n"); return 1; }
    struct ai_kv_header h = { AI_KV_MAGIC, AI_KV_VERSION, 0, 0, AI_PROMPTS, {{0}} };
    FILE *out = fopen(argv[3], "wb"); if (!out) { perror(argv[3]); return 1; }
    fwrite(&h, sizeof h, 1, out);
    uint32_t off = sizeof h;
    for (int p = 0; p < AI_PROMPTS; p++) {
        open_model(argv[1 + p]);                     /* AI_PROMPT_ASK, then AI_PROMPT_TOOL */
        if (p && (h.layers != (uint32_t)m.layers || h.kv_dim != (uint32_t)m.kv_dim)) { fprintf(stderr, "the models have different shapes\n"); return 1; }
        h.layers = (uint32_t)m.layers; h.kv_dim = (uint32_t)m.kv_dim;
        h.prompt[p].model = ai_model_mark(&m);
        int n = ai_prompt_prefix(&m, p, tok, SEQ);
        for (int i = 0; i < n; i++) llm_forward(&m, tok[i], i);
        h.prompt[p].n_tokens = (uint32_t)n;
        h.prompt[p].off_tokens = off;
        for (int i = 0; i < n; i++) { uint32_t t = (uint32_t)tok[i]; fwrite(&t, 4, 1, out); }
        off += 4u * n;
        h.prompt[p].off_kv = off;
        for (int which = 0; which < 2; which++)
            for (int l = 0; l < m.layers; l++) {
                const float *c = (which ? m.value_cache : m.key_cache) + (size_t)l * SEQ * m.kv_dim;
                fwrite(c, 4, (size_t)n * m.kv_dim, out);
                off += 4u * n * m.kv_dim;
            }
        printf("prompt %d: %d tokens\n", p, n);
    }
    fseek(out, 0, SEEK_SET);
    fwrite(&h, sizeof h, 1, out);
    fclose(out);
    printf("wrote %s: %u bytes\n", argv[3], off);
    return 0;
}
