/* mkmodel.c — second half of making MyOS's model file (runs on the Mac).
   Reads what tools/export.py wrote plus the model's safetensors file, and
   writes one "MYAI" file (layout: llm.h): header, token texts, merge
   rules, the rotation (RoPE) table, then all weights turned into 8-bit
   groups of 64.
   Build: cc -O2 -o mkmodel tools/mkmodel.c -lm
   Usage: mkmodel <export folder> <model.safetensors> <output file> */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../llm.h"

#define MAX_SEQ 2048

static void die(const char *msg) { fprintf(stderr, "mkmodel: %s\n", msg); exit(1); }

static unsigned char *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END); *size = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *p = malloc(*size);
    if (!p || fread(p, 1, *size, f) != *size) die("read failed");
    fclose(f);
    return p;
}

static unsigned char *st; static size_t st_size;
static char dir[1024];
struct tensor { char name[128]; size_t off; int rows, cols; };
static struct tensor tensors[1024]; static int n_tensors;

static const struct tensor *find(const char *name) {
    for (int i = 0; i < n_tensors; i++) if (!strcmp(tensors[i].name, name)) return &tensors[i];
    fprintf(stderr, "mkmodel: no tensor %s\n", name); exit(1);
}

/* A tensor's values as 32-bit floats (bf16 is the top half of a float). */
static float *values(const struct tensor *t) {
    size_t n = (size_t)t->rows * t->cols;
    float *v = malloc(n * 4);
    const unsigned short *b = (const unsigned short *)(st + t->off);
    if (t->off + n * 2 > st_size) die("tensor past end of file");
    for (size_t i = 0; i < n; i++) { unsigned u = (unsigned)b[i] << 16; memcpy(&v[i], &u, 4); }
    return v;
}

static FILE *out; static size_t pos;
static void put(const void *p, size_t n) { if (fwrite(p, 1, n, out) != n) die("write failed"); pos += n; }
static void pad64(void) { static const char z[64]; put(z, (64 - pos % 64) % 64); }

static void put_f32(const char *name, int n) {
    const struct tensor *t = find(name);
    if (t->rows * t->cols != n) die("wrong size");
    float *v = values(t); put(v, (size_t)n * 4); free(v);
}

static double max_err = 0;
static void put_q8(const char *name, int rows, int cols) {
    const struct tensor *t = find(name);
    if (t->rows != rows || t->cols != cols || cols % LLM_GROUP) die("wrong shape");
    float *v = values(t);
    for (size_t g = 0; g < (size_t)rows * cols / LLM_GROUP; g++) {
        struct q8 q; float *x = v + g * LLM_GROUP, m = 0;
        for (int i = 0; i < LLM_GROUP; i++) if (fabsf(x[i]) > m) m = fabsf(x[i]);
        q.scale = m / 127.0f;
        for (int i = 0; i < LLM_GROUP; i++) {
            q.q[i] = (signed char)lrintf(q.scale ? x[i] / q.scale : 0);
            double e = fabs(q.q[i] * q.scale - x[i]); if (e > max_err) max_err = e;
        }
        put(&q, sizeof q);
    }
    free(v);
}

int main(int argc, char **argv) {
    if (argc != 4) die("usage: mkmodel <export folder> <model.safetensors> <output>");
    snprintf(dir, sizeof dir, "%s", argv[1]);
    char path[1200];

    struct llm_header h = { .magic = LLM_MAGIC, .version = LLM_VERSION, .max_seq = MAX_SEQ };
    double theta;
    snprintf(path, sizeof path, "%s/config.txt", dir);
    FILE *f = fopen(path, "r"); if (!f) die("no config.txt");
    if (fscanf(f, "%u %u %u %u %u %u %f %lf %u %u", &h.dim, &h.hidden, &h.layers, &h.heads,
               &h.kv_heads, &h.vocab, &h.norm_eps, &theta, &h.bos, &h.eos) != 10) die("bad config.txt");
    fclose(f);

    snprintf(path, sizeof path, "%s/tensors.txt", dir);
    f = fopen(path, "r"); if (!f) die("no tensors.txt");
    char dtype[16];
    while (n_tensors < 1024 && fscanf(f, "%127s %zu %15s %d %d", tensors[n_tensors].name, &tensors[n_tensors].off,
                                      dtype, &tensors[n_tensors].rows, &tensors[n_tensors].cols) == 5) {
        if (strcmp(dtype, "BF16")) die("only BF16 models are supported");
        n_tensors++;
    }
    fclose(f);

    size_t tok_size;
    snprintf(path, sizeof path, "%s/tokenizer.bin", dir);
    unsigned char *tok = read_file(path, &tok_size);
    unsigned vocab, n_merges;
    memcpy(&vocab, tok, 4); memcpy(&n_merges, tok + 4, 4);
    if (vocab != h.vocab) die("tokenizer and config disagree");
    h.n_merges = n_merges;
    size_t texts = tok_size - 8 - (size_t)n_merges * 12;

    st = read_file(argv[2], &st_size);
    out = fopen(argv[3], "wb"); if (!out) die("can't write output");

    put(&h, sizeof h);                       /* filled in properly at the end */
    h.off_vocab = (unsigned)pos;  put(tok + 8, texts);
    pad64(); h.off_merges = (unsigned)pos; put(tok + 8 + texts, (size_t)n_merges * 12);
    pad64(); h.off_rope = (unsigned)pos;
    int hd = h.dim / h.heads;
    for (int p = 0; p < MAX_SEQ; p++)
        for (int i = 0; i < hd / 2; i++) {
            double a = p * pow(theta, -2.0 * i / hd);
            float cs[2] = { (float)cos(a), (float)sin(a) };
            put(cs, 8);
        }
    pad64(); h.off_weights = (unsigned)pos;
    int kv_dim = h.kv_heads * hd;
    put_q8("model.embed_tokens.weight", h.vocab, h.dim);
    for (unsigned l = 0; l < h.layers; l++) {
        char n[128];
        #define NAME(s) (snprintf(n, sizeof n, "model.layers.%u.%s", l, s), n)
        put_f32(NAME("input_layernorm.weight"), h.dim);
        put_f32(NAME("post_attention_layernorm.weight"), h.dim);
        put_q8(NAME("self_attn.q_proj.weight"), h.dim, h.dim);
        put_q8(NAME("self_attn.k_proj.weight"), kv_dim, h.dim);
        put_q8(NAME("self_attn.v_proj.weight"), kv_dim, h.dim);
        put_q8(NAME("self_attn.o_proj.weight"), h.dim, h.dim);
        put_q8(NAME("mlp.gate_proj.weight"), h.hidden, h.dim);
        put_q8(NAME("mlp.up_proj.weight"), h.hidden, h.dim);
        put_q8(NAME("mlp.down_proj.weight"), h.dim, h.hidden);
    }
    put_f32("model.norm.weight", h.dim);
    h.file_size = (unsigned)pos;
    fseek(out, 0, SEEK_SET);
    if (fwrite(&h, sizeof h, 1, out) != 1) die("write failed");
    fclose(out);
    printf("wrote %s: %zu bytes, largest rounding error %.5f\n", argv[3], pos, max_err);
    return 0;
}
