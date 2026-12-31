/* aicmds.c — the built-in AI: small language models (SmolLM2-135M, by
   Hugging Face) that run entirely inside Crimson OS, on the CPU, with no
   network. The bootloader loads their files from the CD next to the kernel
   (boot/loader.c's list, or grub.cfg's "module" lines): the two models, and
   ai.kv, their pre-read instructions (aiprompt.h). llm.c does the maths.

     ai <question>   ask it something; the answer appears word by word
     do <request>    it turns plain English into one tool call, e.g.
                     "do show me notes.txt" -> read_file notes.txt
                     Tools that only look run straight away; anything
                     that changes something is shown first and needs a 'y'
                     (aitools.c, aitoolrun.c).

   `do` has a model of its own, trained on Crimson's tools: right about 9
   times in 10 on our tests, so read its questions. `ai` has the general
   one: expect wrong answers.

   Speed: each token (a word or part of one) means about 135 million
   multiplications. What a model has read is remembered (the "KV
   cache"), so only new tokens cost anything. */

#include <stdint.h>
#include <stdbool.h>
#include "aicmds.h"
#include "aiprompt.h"
#include "aitools.h"
#include "llm.h"
#include "memmap.h"
#include "pmm.h"
#include "console.h"
#include "keyboard.h"
#include "timer.h"
#include "thread.h"
#include "string.h"
#include "shell.h"
#include "security.h"

/* Two models: a general one that answers questions, and the same one trained
   on Crimson's tools (tools/ai-train), which only picks tools. Each has its
   own memory. Everything below works on *b, the one in use; only one is used
   at a time (ai_lock). */
#define SEQ 1024              /* the longest conversation, in tokens */
#define DO_SEQ 384            /* ...for do: a request and one tool */
struct brain {
    const char *module;       /* what the bootloader calls it */
    const char *what;
    int seq;
    bool loaded;
    uint32_t mark;            /* ai_model_mark() */
    struct llm m;
    int cached[SEQ];          /* what's in its KV cache: the tokens at positions 0..cached_len-1 */
    int cached_len;
};
static struct brain asker = { .module = "ai-model", .what = "ai", .seq = SEQ };
static struct brain doer  = { .module = "ai-do",    .what = "do", .seq = DO_SEQ };
static struct brain *b = &asker;
static struct mutex ai_lock = MUTEX_INIT;   /* one question at a time */

/* The pre-read prompt starts from ai.kv (NULL if there isn't one). */
static const struct ai_kv_header *kv;

/* ---------- Loading ---------- */
static void find_kv(void) {
    uint32_t start, end;
    if (kv || !memmap_module_find("ai-kv", &start, &end)) return;
    const struct ai_kv_header *h = (const struct ai_kv_header *)(uintptr_t)start;
    if (end - start < sizeof *h || h->magic != AI_KV_MAGIC || h->version != AI_KV_VERSION) return;
    if (h->layers != (uint32_t)b->m.layers || h->kv_dim != (uint32_t)b->m.kv_dim || h->count != AI_PROMPTS) return;
    for (int i = 0; i < AI_PROMPTS; i++) {
        uint64_t kv_bytes = 2ull * h->layers * h->prompt[i].n_tokens * h->kv_dim * 4;
        if (h->prompt[i].n_tokens >= DO_SEQ || h->prompt[i].off_tokens + 4ull * h->prompt[i].n_tokens > end - start ||
            h->prompt[i].off_kv + kv_bytes > end - start) return;
    }
    kv = h;
}

static bool load(void) {
    if (b->loaded) return true;
    uint32_t start, end;
    if (!memmap_module_find(b->module, &start, &end)) {
        if (memmap_option("noai")) {           /* (Ed11 V2) */
            kprint("Crimson OS was started without the AI (N was pressed while it loaded). Restart to have it.\n");
            return false;
        }
        kprint("The AI model for '"); kprint(b->what);
        kprint("' isn't loaded: either this CD was built without it, or\n"
               "the computer has too little memory (both models need about 1 GB).\n");
        return false;
    }
    const void *file = (const void *)(uintptr_t)start;
    size_t need = llm_mem_needed(file, end - start, b->seq);
    if (!need) { kprint("The file the bootloader loaded isn't a Crimson OS AI model.\n"); return false; }
    uint32_t pages = (uint32_t)((need + PAGE_SIZE - 1) / PAGE_SIZE);
    uint32_t mem = pmm_alloc_pages(pages);
    if (!mem) {
        kprint("Not enough memory for the AI: it needs ");
        kprint_dec((uint32_t)(need >> 20));
        kprint(" MB in one piece.\n");
        return false;
    }
    memset((void *)(uintptr_t)mem, 0, (size_t)pages * PAGE_SIZE);
    if (!llm_open(&b->m, file, end - start, (void *)(uintptr_t)mem, b->seq)) {
        pmm_free_pages(mem, pages);
        kprint("The AI model file is damaged.\n");
        return false;
    }
    b->mark = ai_model_mark(&b->m);
    find_kv();
    b->loaded = true;
    return true;
}

/* ---------- Keys while it works ---------- */
/* Ctrl+C (or closing the window) stops it. Scrolling still works. */
static bool cancelled(void) {
    if (shell_in_background()) return false;      /* the keys are for the prompt */
    while (kbd_key_waiting()) {
        char c = kbd_getkey();
        switch (c) {
            case KEY_PAGE_UP:   console_scroll((int)console_rows() - 1);    break;
            case KEY_PAGE_DOWN: console_scroll(-((int)console_rows() - 1)); break;
            case KEY_LINE_UP:   console_scroll(1);  break;
            case KEY_LINE_DOWN: console_scroll(-1); break;
            case KEY_CTRL('c'): return true;
            case KEY_CLOSE:                       /* the shell closes the window afterwards */
                console_push_key(console_current(), KEY_CLOSE);
                return true;
            default: break;                       /* other keys are ignored meanwhile */
        }
    }
    return false;
}

/* ---------- Printing what it says ---------- */
/* Tokens are bytes of UTF-8 text; MyOS's font is plain ASCII. Common
   typographic characters become their ASCII look-alikes, others '?'. */
static uint32_t utf8_code;
static int utf8_left;

/* Word wrapping: a word is held back until it's complete, then goes on the
   next line if it wouldn't fit on this one. */
static char word[128];
static size_t word_len, column;

static void flush_word(void) {
    size_t width = console_cols();
    if (column > 0 && column + word_len > width) { kputc('\n'); column = 0; }
    for (size_t i = 0; i < word_len; i++) kputc(word[i]);
    column += word_len;
    if (column >= width) column = 0;              /* a full line: the console moved down itself */
    word_len = 0;
}

static void put_char(char c) {
    if (c == '\n') { flush_word(); kputc('\n'); column = 0; return; }
    if (c == ' ') {
        flush_word();
        if (column == 0) return;                  /* no space at the start of a line */
        if (column + 1 >= console_cols()) { kputc('\n'); column = 0; return; }
        kputc(' '); column++;
        return;
    }
    if (word_len == sizeof word) flush_word();
    word[word_len++] = c;
}

static void out_byte(uint8_t c) {
    if (c < 0x80) { utf8_left = 0; put_char((char)c); return; }
    if ((c & 0xC0) == 0x80) {                     /* continuation byte */
        if (!utf8_left) return;
        utf8_code = (utf8_code << 6) | (c & 0x3F);
        if (--utf8_left) return;
        switch (utf8_code) {
            case 0x2018: case 0x2019: put_char('\''); break;
            case 0x201C: case 0x201D: put_char('"'); break;
            case 0x2013: case 0x2014: put_char('-'); break;
            case 0x2026: put_char('.'); put_char('.'); put_char('.'); break;
            case 0x00A0: put_char(' '); break;
            case 0x00D7: put_char('x'); break;
            default: put_char('?'); break;
        }
        return;
    }
    if ((c & 0xE0) == 0xC0)      { utf8_code = c & 0x1F; utf8_left = 1; }
    else if ((c & 0xF0) == 0xE0) { utf8_code = c & 0x0F; utf8_left = 2; }
    else                         { utf8_code = c & 0x07; utf8_left = 3; }
}

static void print_token(int t) {
    int len;
    const char *s = llm_token(&b->m, t, &len);
    for (int i = 0; i < len; i++) out_byte((uint8_t)s[i]);
}

static void print_seconds(uint32_t ticks) {          /* e.g. "12.3 s" */
    kprint_dec(ticks / TIMER_HZ);
    kputc('.');
    kprint_dec((ticks % TIMER_HZ) / 10);
    kprint(" s");
}

/* ---------- Feeding in the prompt ---------- */
/* Copies a pre-read prompt start from ai.kv into the KV cache, if it
   matches the start of tok and is longer than what's there already. */
static int restore_prefix(const int *tok, int n, int have) {
    if (!kv) return have;
    for (int p = 0; p < AI_PROMPTS; p++) {
        int len = (int)kv->prompt[p].n_tokens;
        const uint32_t *t = (const uint32_t *)((const uint8_t *)kv + kv->prompt[p].off_tokens);
        if (len <= have || len >= n || kv->prompt[p].model != b->mark) continue;
        int i = 0;
        while (i < len && (int)t[i] == tok[i]) i++;
        if (i < len) continue;
        const float *keys = (const float *)((const uint8_t *)kv + kv->prompt[p].off_kv);
        const float *values = keys + (size_t)b->m.layers * len * b->m.kv_dim;
        size_t row = (size_t)len * b->m.kv_dim;
        for (int l = 0; l < b->m.layers; l++) {
            memcpy(b->m.key_cache   + (size_t)l * b->seq * b->m.kv_dim, keys   + l * row, row * 4);
            memcpy(b->m.value_cache + (size_t)l * b->seq * b->m.kv_dim, values + l * row, row * 4);
        }
        for (i = 0; i < len; i++) b->cached[i] = tok[i];
        b->cached_len = have = len;
    }
    return have;
}

/* Works the prompt's tokens into the KV cache, skipping the ones already
   there. Shows progress if that takes a while. Returns the scores for the
   next token, or NULL if cancelled. */
static const float *feed(const int *tok, int n) {
    int same = 0;
    while (same < b->cached_len && same < n && b->cached[same] == tok[same]) same++;
    same = restore_prefix(tok, n, same);
    if (same == n) same = n - 1;                  /* the last one again, for its scores */
    int todo = n - same;
    const float *logits = NULL;
    bool show = todo > 16;
    uint32_t t0 = timer_ticks();
    if (show) kprint("(reading ");
    int shown = -1;
    for (int i = same; i < n; i++) {
        if (show) {
            int pct = (i - same) * 100 / todo;
            if (pct != shown) {
                if (shown >= 0) for (int k = (shown >= 10) + 2; k > 0; k--) kputc('\b');
                kprint_dec((uint32_t)pct); kputc('%');
                shown = pct;
            }
        }
        if (cancelled()) { b->cached_len = i; if (show) kprint(")"); kprint(" ^C\n"); return NULL; }
        logits = llm_forward(&b->m, tok[i], i);
        b->cached[i] = tok[i];
        b->cached_len = i + 1;
    }
    if (show) {
        for (int k = 9 + (shown >= 10) + 2; k > 0; k--) kputc('\b');   /* "(reading NN%" */
        kprint("(read ");
        kprint_dec((uint32_t)todo);
        kprint(" tokens in ");
        print_seconds(timer_ticks() - t0);
        kprint(")\n");
    }
    return logits;
}

/* Adds one generated token to the conversation; returns the next scores. */
static const float *step(int t, int *pos) {
    const float *logits = llm_forward(&b->m, t, *pos);
    b->cached[*pos] = t;
    b->cached_len = ++*pos;
    return logits;
}

static bool begin(struct brain *which, const char *args, const char *usage) {
    if (!*args) { kprint(usage); return false; }
    if (ai_lock.owner && ai_lock.owner != thread_id()) {
        kprint("The AI is busy with another question (Ctrl+C there stops it).\n");
        return false;
    }
    mutex_lock(&ai_lock);
    b = which;
    if (!load()) { mutex_unlock(&ai_lock); return false; }
    return true;
}

static int build(int which, const char *request, int *tok) {
    int n = ai_prompt_prefix(&b->m, which, tok, b->seq);
    n = ai_turn(&b->m, tok, n, b->seq, "user", request);
    return ai_turn(&b->m, tok, n, b->seq, "assistant", NULL);
}

/* ---------- ai <question> ---------- */
#define ANSWER_MAX 400

void cmd_ai(const char *args) {
    if (!begin(&asker, args, "usage: ai <question>   e.g. ai what is an operating system?\n"
                     "Ctrl+C stops it. It's a small model running on this CPU: be patient, and don't trust everything it says.\n"))
        return;
    static int tok[SEQ];
    int n = build(AI_PROMPT_ASK, args, tok);
    const float *logits = feed(tok, n);
    if (logits) {
        int pos = n, made = 0;
        uint32_t t0 = timer_ticks();
        utf8_left = 0;
        word_len = column = 0;
        while (made < ANSWER_MAX && pos < SEQ) {
            int t = llm_argmax(&b->m, logits);
            if (t == (int)b->m.h->eos || t == 0) break;
            print_token(t);
            made++;
            if (cancelled()) { flush_word(); kprint(" ^C"); break; }
            logits = step(t, &pos);
        }
        flush_word();
        uint32_t ticks = timer_ticks() - t0;
        uint8_t colour = console_get_color();
        console_set_color(0x08);
        kprint("\n[");
        kprint_dec((uint32_t)made);
        kprint(" tokens in ");
        print_seconds(ticks);
        kprint("]\n");
        console_set_color(colour);
    }
    mutex_unlock(&ai_lock);
}

/* ---------- do <request> ---------- */
/* For ai_tool_decode: adds a token, unless the user pressed Ctrl+C. */
static const float *do_step(int t, void *ctx) {
    if (cancelled() || *(int *)ctx >= b->seq) return NULL;
    return step(t, (int *)ctx);
}

void cmd_do(const char *args) {
    if (shell_in_background()) { kprint("do can't run in the background: it may have to ask you something.\n"); return; }
    if (!begin(&doer, args, "usage: do <request>   e.g. do show me what files are here\n"
                            "The AI picks one tool ('tool' lists them). Anything that changes files,\n"
                            "or switches the computer off, asks you first.\n"))
        return;
    static int tok[DO_SEQ];
    int n = build(AI_PROMPT_TOOL, args, tok);
    const float *logits = n + AI_TOOL_TOKENS < DO_SEQ ? feed(tok, n) : NULL;
    if (n + AI_TOOL_TOKENS >= DO_SEQ) kprint("That's too long. Try saying it in fewer words.\n");
    if (!logits) { mutex_unlock(&ai_lock); return; }
    int pos = n;
    char line[512];
    enum ai_decoded got = ai_tool_decode(&b->m, logits, do_step, &pos, line, sizeof line);
    mutex_unlock(&ai_lock);
    if (got == AI_STOPPED) { kprint("^C\n"); return; }
    if (got == AI_TOO_LONG) { kprint("The AI's answer came out too long, so nothing was done. Try asking for less at once.\n"); return; }

    /* The model only suggests: aitools.c looks it over, and asks you. */
    if (strncmp(line, "say ", 4) != 0 && strncmp(line, "cannot ", 7) != 0) {
        uint8_t colour = console_get_color();
        console_set_color(0x0B);
        kprint("AI: ");
        kprint(line);
        kputc('\n');
        console_set_color(colour);
    }
    ai_tool_run(line, AI_LOCAL);
}
