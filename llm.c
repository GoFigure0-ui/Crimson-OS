/* llm.c — the language model itself. See llm.h.

   For each token, the model:
     1. looks up the token's vector (576 numbers) in the embedding table;
     2. passes it through 30 layers. Each layer
          - "attention": compares this position with every earlier one
            (through the keys and values it remembers for them, the KV cache)
            and mixes in what it finds relevant;
          - "feed-forward": two big multiplications with a squashing
            function between them;
     3. compares the result with every token's vector to score how likely
        each one is to come next.
   Nearly all the time goes into multiplying vectors by weight matrices
   (matmul below): about 135 million multiply-adds per token.

   This is a C version of the Llama architecture, following the layout of
   Andrej Karpathy's llama2.c (MIT licence), written from scratch for MyOS. */

#include "llm.h"

/* ---------- Small maths helpers (there's no maths library in MyOS) ---------- */
static float fsqrt(float x) { return __builtin_sqrtf(x); }

/* e^x: split into 2^n (put straight into the float's exponent bits) times
   e^y with y small, where a short series is accurate. */
static float fexp(float x) {
    if (x < -87.0f) return 0.0f;
    if (x > 88.0f) x = 88.0f;
    float t = x * 1.44269504f;                       /* x / ln 2 */
    int n = (int)(t < 0 ? t - 0.5f : t + 0.5f);
    float y = (t - (float)n) * 0.69314718f;          /* |y| <= 0.35 */
    float p = 1.0f + y * (1.0f + y * (0.5f + y * (1.0f / 6 + y * (1.0f / 24 + y * (1.0f / 120 + y * (1.0f / 720))))));
    union { float f; int32_t i; } u;
    u.i = (n + 127) << 23;
    return p * u.f;
}

/* ---------- Setting up ---------- */
#define ALIGN64(n) (((n) + 63) & ~(size_t)63)

static size_t q8_count(size_t rows, size_t cols) { return rows * cols / LLM_GROUP; }

/* Sizes of everything llm_open() carves out of the working memory. */
static size_t work_size(const struct llm_header *h, int seq) {
    size_t dim = h->dim, hid = h->hidden, kv = h->kv_heads * (h->dim / h->heads);
    size_t n = 0;
    n += ALIGN64(h->vocab * 4);                       /* tok_off */
    n += ALIGN64((sizeof(uint32_t)) << LLM_HASH_BITS); /* merge_table */
    n += 3 * ALIGN64(dim * 4) + 2 * ALIGN64(hid * 4) + ALIGN64(dim * 4);   /* x xb xb2 hb hb2 q */
    n += ALIGN64((size_t)seq * 4) + ALIGN64(h->vocab * 4);                 /* att logits */
    n += ALIGN64(q8_count(1, dim) * sizeof(struct q8)) + ALIGN64(q8_count(1, hid) * sizeof(struct q8));
    n += 2 * ALIGN64((size_t)h->layers * seq * kv * 4);                     /* KV cache */
    return n;
}

size_t llm_mem_needed(const void *file, size_t size, int seq) {
    const struct llm_header *h = file;
    if (size < sizeof *h || h->magic != LLM_MAGIC || h->version != LLM_VERSION) return 0;
    if (h->file_size != size || h->layers == 0 || h->layers > LLM_MAX_LAYERS) return 0;
    if (h->dim % LLM_GROUP || h->hidden % LLM_GROUP || h->heads == 0 || h->kv_heads == 0) return 0;
    if (seq <= 0 || (uint32_t)seq > h->max_seq) return 0;
    return work_size(h, seq);
}

static uint32_t pair_hash(uint32_t left, uint32_t right, uint32_t vocab) {
    return ((left * vocab + right) * 2654435761u) >> (32 - LLM_HASH_BITS);
}

bool llm_open(struct llm *m, const void *file, size_t size, void *mem, int seq) {
    if (!llm_mem_needed(file, size, seq)) return false;
    const struct llm_header *h = file;
    const uint8_t *base = file;
    m->h = h;
    m->dim = h->dim; m->hidden = h->hidden; m->layers = h->layers;
    m->heads = h->heads; m->kv_heads = h->kv_heads;
    m->head_dim = h->dim / h->heads;
    m->kv_dim = h->kv_heads * m->head_dim;
    m->vocab = h->vocab; m->seq = seq;

    /* The weights, in file order. */
    const uint8_t *p = base + h->off_weights;
    #define TAKE_Q8(rows, cols) ((const struct q8 *)(p += q8_count(rows, cols) * sizeof(struct q8)) - q8_count(rows, cols))
    #define TAKE_F32(n)         ((const float *)(p += (n) * 4) - (n))
    m->embed = TAKE_Q8(m->vocab, m->dim);
    for (int l = 0; l < m->layers; l++) {
        struct llm_layer *L = &m->layer[l];
        L->rms_att = TAKE_F32(m->dim);
        L->rms_ffn = TAKE_F32(m->dim);
        L->wq      = TAKE_Q8(m->dim, m->dim);
        L->wk      = TAKE_Q8(m->kv_dim, m->dim);
        L->wv      = TAKE_Q8(m->kv_dim, m->dim);
        L->wo      = TAKE_Q8(m->dim, m->dim);
        L->w_gate  = TAKE_Q8(m->hidden, m->dim);
        L->w_up    = TAKE_Q8(m->hidden, m->dim);
        L->w_down  = TAKE_Q8(m->dim, m->hidden);
    }
    m->rms_final = TAKE_F32(m->dim);
    #undef TAKE_Q8
    #undef TAKE_F32
    if ((size_t)(p - base) != size) return false;
    m->rope = (const float *)(base + h->off_rope);

    /* Working memory. */
    uint8_t *w = mem;
    #define CARVE(type, bytes) ((type *)((w += ALIGN64(bytes)) - ALIGN64(bytes)))
    uint32_t *tok_off   = CARVE(uint32_t, h->vocab * 4);
    m->merge_table      = CARVE(uint32_t, sizeof(uint32_t) << LLM_HASH_BITS);
    m->x      = CARVE(float, m->dim * 4);
    m->xb     = CARVE(float, m->dim * 4);
    m->xb2    = CARVE(float, m->dim * 4);
    m->hb     = CARVE(float, m->hidden * 4);
    m->hb2    = CARVE(float, m->hidden * 4);
    m->q      = CARVE(float, m->dim * 4);
    m->att    = CARVE(float, (size_t)seq * 4);
    m->logits = CARVE(float, m->vocab * 4);
    m->xq     = CARVE(struct q8, q8_count(1, m->dim) * sizeof(struct q8));
    m->hq     = CARVE(struct q8, q8_count(1, m->hidden) * sizeof(struct q8));
    m->key_cache   = CARVE(float, (size_t)m->layers * seq * m->kv_dim * 4);
    m->value_cache = CARVE(float, (size_t)m->layers * seq * m->kv_dim * 4);
    #undef CARVE

    /* Tokenizer: where each token's text is, and a lookup table for the
       merge rules ("t" + "he" -> "the"). */
    m->vocab_text = base + h->off_vocab;
    uint32_t off = 0;
    for (int i = 0; i < 256; i++) m->byte_token[i] = -1;
    for (int t = 0; t < m->vocab; t++) {
        tok_off[t] = off;
        uint8_t len = m->vocab_text[off];
        if (len == 1 && m->byte_token[m->vocab_text[off + 1]] < 0) m->byte_token[m->vocab_text[off + 1]] = t;
        off += 1 + len;
    }
    m->tok_off = tok_off;
    m->merges = (const uint32_t *)(base + h->off_merges);
    uint32_t mask = (1u << LLM_HASH_BITS) - 1;
    for (uint32_t i = 0; i < h->n_merges; i++) {
        uint32_t s = pair_hash(m->merges[3 * i], m->merges[3 * i + 1], h->vocab);
        while (m->merge_table[s]) s = (s + 1) & mask;
        m->merge_table[s] = i + 1;
    }
    return true;
}

/* ---------- Tokens ---------- */
const char *llm_token(const struct llm *m, int t, int *len) {
    if (t < 0 || t >= m->vocab) { *len = 0; return ""; }
    const uint8_t *s = m->vocab_text + m->tok_off[t];
    *len = s[0];
    return (const char *)s + 1;
}

/* The merge rule for (left, right): its rank (lower = applied first), or -1. */
static int merge_rank(const struct llm *m, int left, int right) {
    uint32_t mask = (1u << LLM_HASH_BITS) - 1;
    for (uint32_t s = pair_hash(left, right, m->vocab); m->merge_table[s]; s = (s + 1) & mask) {
        uint32_t i = m->merge_table[s] - 1;
        if ((int)m->merges[3 * i] == left && (int)m->merges[3 * i + 1] == right) return (int)i;
    }
    return -1;
}

/* One word-ish piece: start from single bytes, then keep applying the
   best-ranked merge rule until none applies. */
static int encode_piece(const struct llm *m, const uint8_t *s, int n, int *out, int max) {
    int tok[256];
    int k = 0;
    for (int i = 0; i < n && k < 256; i++) if (m->byte_token[s[i]] >= 0) tok[k++] = m->byte_token[s[i]];
    for (;;) {
        int best = -1, at = -1;
        for (int i = 0; i + 1 < k; i++) {
            int r = merge_rank(m, tok[i], tok[i + 1]);
            if (r >= 0 && (best < 0 || r < best)) { best = r; at = i; }
        }
        if (best < 0) break;
        tok[at] = (int)m->merges[3 * best + 2];
        for (int i = at + 1; i + 1 < k; i++) tok[i] = tok[i + 1];
        k--;
    }
    int w = 0;
    for (int i = 0; i < k && w < max; i++) out[w++] = tok[i];
    return w;
}

static bool is_space(uint8_t c)  { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f' || c == '\v'; }
static bool is_digit(uint8_t c)  { return c >= '0' && c <= '9'; }
static bool is_letter(uint8_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0x80; }

/* Splits text the way the model's tokenizer was trained to (GPT-2's rules,
   with every digit on its own): words with the space before them,
   numbers digit by digit, runs of punctuation, runs of spaces. */
int llm_encode(const struct llm *m, const char *text, int *out, int max) {
    const uint8_t *s = (const uint8_t *)text;
    int n = 0, w = 0;
    while (s[n]) n++;
    int i = 0;
    while (i < n && w < max) {
        /* The end of this stretch without digits (digits stand alone). */
        int end = i;
        if (is_digit(s[i])) { w += encode_piece(m, s + i, 1, out + w, max - w); i++; continue; }
        while (end < n && !is_digit(s[end])) end++;
        while (i < end && w < max) {
            int j = i, k;
            uint8_t c = s[i];
            if (c == '\'' && i + 1 < end) {
                uint8_t d = s[i + 1], e = i + 2 < end ? s[i + 2] : 0;
                int len = 0;
                if (d == 's' || d == 't' || d == 'm' || d == 'd') len = 2;
                else if ((d == 'r' && e == 'e') || (d == 'v' && e == 'e') || (d == 'l' && e == 'l')) len = 3;
                if (len) { w += encode_piece(m, s + i, len, out + w, max - w); i += len; continue; }
            }
            if (c == ' ' && i + 1 < end && !is_space(s[i + 1])) j = i + 1;   /* a word's leading space */
            if (!is_space(s[j])) {
                bool letters = is_letter(s[j]);
                k = j;
                while (k < end && !is_space(s[k]) && is_letter(s[k]) == letters) k++;
            } else {
                k = i;
                while (k < end && is_space(s[k])) k++;
                if (k < end && k - i > 1) k--;   /* leave the last space for the word after */
            }
            while (k - i > 200) {                /* absurdly long runs: in parts */
                w += encode_piece(m, s + i, 200, out + w, max - w);
                i += 200;
            }
            w += encode_piece(m, s + i, k - i, out + w, max - w);
            i = k;
        }
    }
    return w;
}

/* ---------- The maths ---------- */
static void rmsnorm(float *o, const float *x, const float *weight, int n, float eps) {
    float ss = 0.0f;
    for (int i = 0; i < n; i++) ss += x[i] * x[i];
    float s = 1.0f / fsqrt(ss / n + eps);
    for (int i = 0; i < n; i++) o[i] = weight[i] * (s * x[i]);
}

/* Turns n floats into 8-bit groups, so they can be multiplied with integers. */
static void quantize(struct q8 *out, const float *x, int n) {
    for (int g = 0; g < n / LLM_GROUP; g++) {
        const float *v = x + g * LLM_GROUP;
        float maxabs = 0.0f;
        for (int i = 0; i < LLM_GROUP; i++) {
            float a = v[i] < 0 ? -v[i] : v[i];
            if (a > maxabs) maxabs = a;
        }
        float scale = maxabs / 127.0f;
        float inv = scale > 0 ? 1.0f / scale : 0.0f;
        out[g].scale = scale;
        for (int i = 0; i < LLM_GROUP; i++) {
            float q = v[i] * inv;
            out[g].q[i] = (int8_t)(q < 0 ? q - 0.5f : q + 0.5f);
        }
    }
}

/* out = W x, for a W of rows x cols. The heart of it all.
   The numbers are read 8 at a time (one 64-bit load) and taken apart with
   shifts: under emulation (UTM on a Mac with Apple silicon) every memory
   access is costly, while shifting a register is cheap. */
static inline int8_t byte_of(uint64_t v, int k) { return (int8_t)(v >> (8 * k)); }

static void matmul(float *out, const struct q8 *w, const struct q8 *x, int rows, int cols) {
    int groups = cols / LLM_GROUP;
    for (int r = 0; r < rows; r++) {
        const struct q8 *row = w + (size_t)r * groups;
        float sum = 0.0f;
        for (int g = 0; g < groups; g++) {
            int32_t isum = 0;
            for (int j = 0; j < LLM_GROUP / 8; j++) {
                uint64_t a, b;
                __builtin_memcpy(&a, row[g].q + 8 * j, 8);
                __builtin_memcpy(&b, x[g].q + 8 * j, 8);
                for (int k = 0; k < 8; k++) isum += byte_of(a, k) * byte_of(b, k);
            }
            sum += (float)isum * row[g].scale * x[g].scale;
        }
        out[r] = sum;
    }
}

/* Rotates pairs of numbers by an angle that depends on the position, so
   attention can tell how far apart two tokens are ("RoPE"). */
static void rope(float *v, int n_heads, int hd, const float *table) {
    int half = hd / 2;
    for (int h = 0; h < n_heads; h++) {
        float *x = v + h * hd;
        for (int i = 0; i < half; i++) {
            float c = table[2 * i], s = table[2 * i + 1];
            float a = x[i], b = x[i + half];
            x[i]        = a * c - b * s;
            x[i + half] = a * s + b * c;
        }
    }
}

static void softmax(float *x, int n) {
    float max = x[0];
    for (int i = 1; i < n; i++) if (x[i] > max) max = x[i];
    float sum = 0.0f;
    for (int i = 0; i < n; i++) { x[i] = fexp(x[i] - max); sum += x[i]; }
    for (int i = 0; i < n; i++) x[i] /= sum;
}

float *llm_forward(struct llm *m, int token, int pos) {
    int dim = m->dim, hd = m->head_dim, kv_dim = m->kv_dim;
    int per_kv = m->heads / m->kv_heads;
    float eps = m->h->norm_eps;
    float *x = m->x;

    /* 1. The token's vector. */
    const struct q8 *row = m->embed + (size_t)token * (dim / LLM_GROUP);
    for (int g = 0; g < dim / LLM_GROUP; g++)
        for (int i = 0; i < LLM_GROUP; i++) x[g * LLM_GROUP + i] = row[g].q[i] * row[g].scale;

    const float *rope_row = m->rope + (size_t)pos * hd;     /* hd/2 pairs */
    float inv_sqrt_hd = 1.0f / fsqrt((float)hd);

    /* 2. The layers. */
    for (int l = 0; l < m->layers; l++) {
        const struct llm_layer *L = &m->layer[l];
        float *kc = m->key_cache   + ((size_t)l * m->seq) * kv_dim;
        float *vc = m->value_cache + ((size_t)l * m->seq) * kv_dim;

        /* Attention */
        rmsnorm(m->xb, x, L->rms_att, dim, eps);
        quantize(m->xq, m->xb, dim);
        matmul(m->q, L->wq, m->xq, dim, dim);
        matmul(kc + (size_t)pos * kv_dim, L->wk, m->xq, kv_dim, dim);   /* straight into the cache */
        matmul(vc + (size_t)pos * kv_dim, L->wv, m->xq, kv_dim, dim);
        rope(m->q, m->heads, hd, rope_row);
        rope(kc + (size_t)pos * kv_dim, m->kv_heads, hd, rope_row);

        for (int h = 0; h < m->heads; h++) {
            const float *qh = m->q + h * hd;
            int kvh = h / per_kv;
            for (int t = 0; t <= pos; t++) {
                const float *k = kc + (size_t)t * kv_dim + kvh * hd;
                float score = 0.0f;
                for (int i = 0; i < hd; i++) score += qh[i] * k[i];
                m->att[t] = score * inv_sqrt_hd;
            }
            softmax(m->att, pos + 1);
            float *o = m->xb + h * hd;
            for (int i = 0; i < hd; i++) o[i] = 0.0f;
            for (int t = 0; t <= pos; t++) {
                const float *v = vc + (size_t)t * kv_dim + kvh * hd;
                float a = m->att[t];
                for (int i = 0; i < hd; i++) o[i] += a * v[i];
            }
        }
        quantize(m->xq, m->xb, dim);
        matmul(m->xb2, L->wo, m->xq, dim, dim);
        for (int i = 0; i < dim; i++) x[i] += m->xb2[i];

        /* Feed-forward: down( silu(gate(x)) * up(x) ) */
        rmsnorm(m->xb, x, L->rms_ffn, dim, eps);
        quantize(m->xq, m->xb, dim);
        matmul(m->hb,  L->w_gate, m->xq, m->hidden, dim);
        matmul(m->hb2, L->w_up,   m->xq, m->hidden, dim);
        for (int i = 0; i < m->hidden; i++) {
            float g = m->hb[i];
            m->hb[i] = g / (1.0f + fexp(-g)) * m->hb2[i];
        }
        quantize(m->hq, m->hb, m->hidden);
        matmul(m->xb, L->w_down, m->hq, dim, m->hidden);
        for (int i = 0; i < dim; i++) x[i] += m->xb[i];
    }

    /* 3. Scores for every token. */
    rmsnorm(x, x, m->rms_final, dim, eps);
    quantize(m->xq, x, dim);
    matmul(m->logits, m->embed, m->xq, m->vocab, dim);
    return m->logits;
}

int llm_argmax_if(const struct llm *m, const float *logits, bool (*ok)(int, void *), void *ctx) {
    int best = -1;
    for (int i = 0; i < m->vocab; i++)
        if ((best < 0 || logits[i] > logits[best]) && ok(i, ctx)) best = i;
    return best;
}

int llm_argmax(const struct llm *m, const float *logits) {
    int best = 0;
    for (int i = 1; i < m->vocab; i++) if (logits[i] > logits[best]) best = i;
    return best;
}
