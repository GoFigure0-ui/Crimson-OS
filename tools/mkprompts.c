/* mkprompts.c — pre-reads the AI's fixed instructions (aiprompt.c) on the
   Mac and saves what the model remembers of them (its KV cache) as ai.kv,
   which goes on the CD next to the model. See aiprompt.h.
   Build: cc -O2 -o mkprompts tools/mkprompts.c aiprompt.c llm.c
   Usage: mkprompts <model.myai> <out.kv>
          mkprompts <model.myai> --do "request" ...   (try "do" on the Mac) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../llm.h"
#include "../aiprompt.h"

#define SEQ 1024
static struct llm m;
static int tok[SEQ];

static bool is_first(int t, void *ctx) {
    int *f = ctx;
    for (int i = 0; i < ai_n_commands; i++) if (f[i] == t) return true;
    return false;
}
static bool starts_word(int t, void *ctx) {
    (void)ctx; int l; const char *s = llm_token(&m, t, &l);
    return l >= 2 && s[0] == ' ' && s[1] != ' ' && s[1] != '\n';
}

/* The same steps as cmd_do in aicmds.c. */
static void try_do(const char *req) {
    int n = ai_prompt_prefix(&m, AI_PROMPT_DO, tok, SEQ);
    n = ai_turn(&m, tok, n, SEQ, "user", req);
    n = ai_turn(&m, tok, n, SEQ, "assistant", NULL);
    static int prefix = -1;                  /* the instructions stay in the KV cache */
    if (prefix < 0) {
        prefix = ai_prompt_prefix(&m, AI_PROMPT_DO, tok, SEQ);
        for (int i = 0; i < prefix; i++) llm_forward(&m, tok[i], i);
    }
    const float *lg = NULL;
    for (int i = prefix; i < n; i++) lg = llm_forward(&m, tok[i], i);
    int pos = n, f[32];
    for (int i = 0; i < ai_n_commands; i++) { int t[8]; f[i] = llm_encode(&m, ai_commands[i].name, t, 8) > 0 ? t[0] : -1; }
    int best = llm_argmax_if(&m, lg, is_first, f);
    const struct ai_command *cmd = &ai_commands[0];
    for (int i = 0; i < ai_n_commands; i++) if (f[i] == best) { cmd = &ai_commands[i]; break; }
    char line[200]; size_t len = 0;
    int nt[8], k = llm_encode(&m, cmd->name, nt, 8);
    for (int i = 0; i < k; i++) lg = llm_forward(&m, nt[i], pos++);
    len = (size_t)sprintf(line, "%s", cmd->name);
    if (cmd->takes_args)
        for (int j = 0; j < 40; j++) {
            int t = j == 0 ? llm_argmax_if(&m, lg, starts_word, NULL) : llm_argmax(&m, lg);
            if (t == (int)m.h->eos || t == 0) break;
            int l; const char *s = llm_token(&m, t, &l);
            int end = 0;
            for (int i = 0; i < l; i++) { if (s[i] == '\n') { end = 1; break; } if (len < 120 && s[i] >= ' ' && s[i] <= '~') line[len++] = s[i]; }
            if (end) break;
            lg = llm_forward(&m, t, pos++);
        }
    while (len && line[len - 1] == ' ') len--;
    line[len] = 0;
    printf("%-48s => %s%s\n", req, line, cmd->changes ? "   (asks first)" : "");
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: mkprompts model out.kv | model --do req...\n"); return 1; }
    FILE *fp = fopen(argv[1], "rb"); if (!fp) { perror(argv[1]); return 1; }
    fseek(fp, 0, SEEK_END); size_t size = ftell(fp); fseek(fp, 0, SEEK_SET);
    void *file = malloc(size);
    if (fread(file, 1, size, fp) != size) return 1;
    fclose(fp);
    size_t need = llm_mem_needed(file, size, SEQ);
    void *mem = aligned_alloc(64, (need + 63) & ~63UL);
    memset(mem, 0, need);
    if (!need || !llm_open(&m, file, size, mem, SEQ)) { fprintf(stderr, "bad model\n"); return 1; }

    if (!strcmp(argv[2], "--do")) { for (int i = 3; i < argc; i++) try_do(argv[i]); return 0; }

    struct ai_kv_header h = { AI_KV_MAGIC, AI_KV_VERSION, (uint32_t)size, (uint32_t)m.layers, (uint32_t)m.kv_dim, AI_PROMPTS, {{0}} };
    FILE *out = fopen(argv[2], "wb"); if (!out) { perror(argv[2]); return 1; }
    fwrite(&h, sizeof h, 1, out);
    uint32_t off = sizeof h;
    for (int p = 0; p < AI_PROMPTS; p++) {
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
    printf("wrote %s: %u bytes\n", argv[2], off);
    return 0;
}
