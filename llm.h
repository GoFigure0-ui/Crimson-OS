/* llm.h — runs a small language model (a "Llama"-style transformer such as
   SmolLM2-135M) one token at a time.

   This file and llm.c use nothing from the kernel: the same code is built
   into MyOS and, for testing, into a program on the Mac (tools/llmtest.c).
   The caller loads the model file into memory (in MyOS, the bootloader does
   that, as a boot module), hands over a block of zeroed working memory, and then
   feeds in tokens one by one, getting back the model's guess for the next.

   The model file ("MYAI" format) is made by tools/mkmodel.c. Its weights
   are 8-bit: each group of 64 numbers is stored as 64 small integers
   (-127..127) plus one scale. That makes it 4 times smaller than ordinary
   32-bit numbers, and the multiplications become integer ones. */
#ifndef LLM_H
#define LLM_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define LLM_MAGIC   0x4941594Du       /* the bytes "MYAI", read as a little-endian number */
#define LLM_VERSION 1
#define LLM_GROUP   64                /* numbers per scale */

/* The file starts with this. Offsets are from the start of the file. */
struct llm_header {
    uint32_t magic, version;
    uint32_t dim;            /* size of the vector each token becomes (576) */
    uint32_t hidden;         /* size inside the feed-forward part (1536) */
    uint32_t layers;         /* 30 */
    uint32_t heads;          /* attention heads (9) */
    uint32_t kv_heads;       /* key/value heads, shared between query heads (3) */
    uint32_t vocab;          /* tokens it knows (49152) */
    uint32_t max_seq;        /* positions the rotation table covers */
    uint32_t n_merges;       /* tokenizer merge rules */
    float    norm_eps;
    uint32_t bos, eos;       /* <|im_start|>, <|im_end|> */
    uint32_t off_vocab;      /* token texts: per token, 1 length byte + the bytes */
    uint32_t off_merges;     /* merge rules, best first: (left, right, result) as uint32 */
    uint32_t off_rope;       /* cos/sin table: [max_seq][head_dim/2] pairs of floats */
    uint32_t off_weights;    /* the weights, in the order llm.c reads them */
    uint32_t file_size;
};

/* One group of 64 8-bit numbers and their scale: value = q[i] * scale. */
struct q8 { float scale; int8_t q[LLM_GROUP]; };

struct llm_layer {
    const float     *rms_att, *rms_ffn;          /* [dim] */
    const struct q8 *wq, *wk, *wv, *wo;          /* attention */
    const struct q8 *w_gate, *w_up, *w_down;     /* feed-forward */
};

#define LLM_MAX_LAYERS 64
#define LLM_HASH_BITS  17                        /* merge lookup table: 131072 slots */

struct llm {
    const struct llm_header *h;
    int dim, hidden, layers, heads, kv_heads, head_dim, kv_dim, vocab, seq;
    /* weights (inside the file) */
    const struct q8 *embed;                      /* [vocab][dim]; also turns the result into scores */
    struct llm_layer layer[LLM_MAX_LAYERS];
    const float *rms_final;
    const float *rope;                           /* [max_seq][head_dim/2][2] */
    /* tokenizer */
    const uint8_t  *vocab_text;
    const uint32_t *tok_off;                     /* where each token's text starts (in work memory) */
    const uint32_t *merges;
    uint32_t *merge_table;                       /* hash: (left,right) -> merge index + 1 */
    int byte_token[256];                         /* the token for each single byte */
    /* working memory */
    float *x, *xb, *xb2, *hb, *hb2, *q, *att, *logits;
    struct q8 *xq, *hq;
    float *key_cache, *value_cache;              /* [layers][seq][kv_dim] */
};

/* Checks the file. Returns 0 if it isn't a model, else the bytes of
   working memory llm_open needs for `seq` positions (the longest
   conversation, in tokens). */
size_t llm_mem_needed(const void *file, size_t size, int seq);

/* `mem` must be llm_mem_needed() zeroed bytes, 64-byte aligned. */
bool llm_open(struct llm *m, const void *file, size_t size, void *mem, int seq);

/* Feeds in the token at position pos (0, 1, 2, ...) and returns the
   scores for what comes next: one per token in the vocabulary. */
float *llm_forward(struct llm *m, int token, int pos);

/* The token with the highest score. */
int llm_argmax(const struct llm *m, const float *logits);

/* The highest-scoring token that ok(token, ctx) accepts; -1 if none.
   (For code built without floating point, which can't compare scores.) */
int llm_argmax_if(const struct llm *m, const float *logits, bool (*ok)(int token, void *ctx), void *ctx);

/* Turns plain text into tokens. Returns how many were written to out
   (it stops at max). Special tokens like <|im_start|> aren't recognised
   in text: add them by number. */
int llm_encode(const struct llm *m, const char *text, int *out, int max);

/* A token's text (not 0-terminated); sets *len. */
const char *llm_token(const struct llm *m, int token, int *len);

#endif
