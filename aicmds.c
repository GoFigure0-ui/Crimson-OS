/* aicmds.c — the built-in AI: a small language model (SmolLM2-135M, by
   Hugging Face) that runs entirely inside MyOS, on the CPU, with no
   network. GRUB loads two files from the CD next to the kernel
   (grub.cfg's "module" lines): the model, and ai.kv, its pre-read
   instructions (aiprompt.h). llm.c does the maths.

     ai <question>   ask it something; the answer appears word by word
     do <request>    it turns plain English into one MyOS command, e.g.
                     "do show me notes.txt" -> read notes.txt
                     Commands that only look run straight away; anything
                     that changes files is shown first and needs a 'y'.

   It's a very small model, so expect wrong answers. Everything it does
   goes through the same shell commands you type yourself, and it can only
   use the ones listed in aiprompt.c.

   Speed: each token (a word or part of one) means about 135 million
   multiplications. What the model has read is remembered (the "KV
   cache"), so only new tokens cost anything. */

#include <stdint.h>
#include <stdbool.h>
#include "aicmds.h"
#include "aiprompt.h"
#include "llm.h"
#include "memmap.h"
#include "pmm.h"
#include "console.h"
#include "keyboard.h"
#include "timer.h"
#include "thread.h"
#include "string.h"
#include "shell.h"

#define SEQ 1024              /* the longest conversation, in tokens */

static struct llm model;
static bool loaded = false;
static struct mutex ai_lock = MUTEX_INIT;   /* one question at a time */

/* What's in the KV cache: the tokens at positions 0..cached_len-1. */
static int cached[SEQ];
static int cached_len = 0;

/* The pre-read prompt starts from ai.kv (NULL if there isn't one). */
static const struct ai_kv_header *kv;

/* ---------- Loading ---------- */
static void find_kv(void) {
    uint32_t start, end;
    if (!memmap_module(1, &start, &end)) return;
    const struct ai_kv_header *h = (const struct ai_kv_header *)(uintptr_t)start;
    if (end - start < sizeof *h || h->magic != AI_KV_MAGIC || h->version != AI_KV_VERSION) return;
    if (h->model_size != model.h->file_size || h->layers != (uint32_t)model.layers ||
        h->kv_dim != (uint32_t)model.kv_dim || h->count != AI_PROMPTS) return;
    for (int i = 0; i < AI_PROMPTS; i++) {
        uint64_t kv_bytes = 2ull * h->layers * h->prompt[i].n_tokens * h->kv_dim * 4;
        if (h->prompt[i].n_tokens >= SEQ || h->prompt[i].off_tokens + 4ull * h->prompt[i].n_tokens > end - start ||
            h->prompt[i].off_kv + kv_bytes > end - start) return;
    }
    kv = h;
}

static bool load(void) {
    if (loaded) return true;
    uint32_t start, end;
    if (!memmap_module(0, &start, &end)) {
        kprint("There's no AI model on this CD (MyOS was built without one).\n");
        return false;
    }
    const void *file = (const void *)(uintptr_t)start;
    size_t need = llm_mem_needed(file, end - start, SEQ);
    if (!need) { kprint("The file GRUB loaded isn't a MyOS AI model.\n"); return false; }
    uint32_t pages = (uint32_t)((need + PAGE_SIZE - 1) / PAGE_SIZE);
    uint32_t mem = pmm_alloc_pages(pages);
    if (!mem) {
        kprint("Not enough memory for the AI: it needs ");
        kprint_dec((uint32_t)(need >> 20));
        kprint(" MB in one piece.\n");
        return false;
    }
    memset((void *)(uintptr_t)mem, 0, (size_t)pages * PAGE_SIZE);
    if (!llm_open(&model, file, end - start, (void *)(uintptr_t)mem, SEQ)) {
        pmm_free_pages(mem, pages);
        kprint("The AI model file is damaged.\n");
        return false;
    }
    find_kv();
    loaded = true;
    return true;
}

/* ---------- Keys while it works ---------- */
/* Ctrl+C (or closing the window) stops it. Scrolling still works. */
static bool cancelled(void) {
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

static void out_byte(uint8_t b) {
    if (b < 0x80) { utf8_left = 0; put_char((char)b); return; }
    if ((b & 0xC0) == 0x80) {                     /* continuation byte */
        if (!utf8_left) return;
        utf8_code = (utf8_code << 6) | (b & 0x3F);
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
    if ((b & 0xE0) == 0xC0)      { utf8_code = b & 0x1F; utf8_left = 1; }
    else if ((b & 0xF0) == 0xE0) { utf8_code = b & 0x0F; utf8_left = 2; }
    else                         { utf8_code = b & 0x07; utf8_left = 3; }
}

static void print_token(int t) {
    int len;
    const char *s = llm_token(&model, t, &len);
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
        if (len <= have || len >= n) continue;
        int i = 0;
        while (i < len && (int)t[i] == tok[i]) i++;
        if (i < len) continue;
        const float *keys = (const float *)((const uint8_t *)kv + kv->prompt[p].off_kv);
        const float *values = keys + (size_t)model.layers * len * model.kv_dim;
        size_t row = (size_t)len * model.kv_dim;
        for (int l = 0; l < model.layers; l++) {
            memcpy(model.key_cache   + (size_t)l * SEQ * model.kv_dim, keys   + l * row, row * 4);
            memcpy(model.value_cache + (size_t)l * SEQ * model.kv_dim, values + l * row, row * 4);
        }
        for (i = 0; i < len; i++) cached[i] = tok[i];
        cached_len = have = len;
    }
    return have;
}

/* Works the prompt's tokens into the KV cache, skipping the ones already
   there. Shows progress if that takes a while. Returns the scores for the
   next token, or NULL if cancelled. */
static const float *feed(const int *tok, int n) {
    int same = 0;
    while (same < cached_len && same < n && cached[same] == tok[same]) same++;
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
        if (cancelled()) { cached_len = i; if (show) kprint(")"); kprint(" ^C\n"); return NULL; }
        logits = llm_forward(&model, tok[i], i);
        cached[i] = tok[i];
        cached_len = i + 1;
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
    const float *logits = llm_forward(&model, t, *pos);
    cached[*pos] = t;
    cached_len = ++*pos;
    return logits;
}

static bool begin(const char *args, const char *usage) {
    if (!*args) { kprint(usage); return false; }
    if (ai_lock.owner && ai_lock.owner != thread_id()) {
        kprint("The AI is busy with another question (Ctrl+C there stops it).\n");
        return false;
    }
    mutex_lock(&ai_lock);
    if (!load()) { mutex_unlock(&ai_lock); return false; }
    return true;
}

static int build(int which, const char *request, int *tok) {
    int n = ai_prompt_prefix(&model, which, tok, SEQ);
    n = ai_turn(&model, tok, n, SEQ, "user", request);
    return ai_turn(&model, tok, n, SEQ, "assistant", NULL);
}

/* ---------- ai <question> ---------- */
#define ANSWER_MAX 400

void cmd_ai(const char *args) {
    if (!begin(args, "usage: ai <question>   e.g. ai what is an operating system?\n"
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
            int t = llm_argmax(&model, logits);
            if (t == (int)model.h->eos || t == 0) break;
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
#define CMD_MAX 120

/* For llm_argmax_if: the first tokens of the command names... */
struct firsts { int tok[32]; int n; };
static bool is_first(int t, void *ctx) {
    struct firsts *f = ctx;
    for (int i = 0; i < f->n; i++) if (f->tok[i] == t) return true;
    return false;
}
/* ...and tokens that are a space followed by the start of a word. */
static bool starts_word(int t, void *ctx) {
    (void)ctx;
    int l;
    const char *s = llm_token(&model, t, &l);
    return l >= 2 && s[0] == ' ' && s[1] != ' ' && s[1] != '\n';
}

void cmd_do(const char *args) {
    if (!begin(args, "usage: do <request>   e.g. do show me what files are here\n"
                     "The AI picks one command. Anything that changes files asks you first.\n"))
        return;
    static int tok[SEQ];
    int n = build(AI_PROMPT_DO, args, tok);
    const float *logits = feed(tok, n);
    if (!logits) { mutex_unlock(&ai_lock); return; }
    int pos = n;

    /* 1. The command: the answer may only start with one of ours. Pick the
          one whose first token the model likes best, then put in the rest
          of the name for it. */
    struct firsts f = { .n = ai_n_commands };
    for (int i = 0; i < ai_n_commands; i++) {
        int t[8];
        f.tok[i] = llm_encode(&model, ai_commands[i].name, t, 8) > 0 ? t[0] : -1;
    }
    int best = llm_argmax_if(&model, logits, is_first, &f);
    const struct ai_command *cmd = &ai_commands[0];
    for (int i = 0; i < ai_n_commands; i++) if (f.tok[i] == best) { cmd = &ai_commands[i]; break; }

    char line[CMD_MAX + 1];
    size_t len = 0;
    int name_tok[8];
    int nt = llm_encode(&model, cmd->name, name_tok, 8);
    for (int i = 0; i < nt; i++) logits = step(name_tok[i], &pos);
    for (const char *s = cmd->name; *s; s++) line[len++] = *s;

    /* 2. Its arguments: the model's own words, except that they must start
          with a space; they end with the line. */
    if (cmd->takes_args) {
        for (int k = 0; k < 40 && pos < SEQ; k++) {
            int t = k == 0 ? llm_argmax_if(&model, logits, starts_word, NULL) : llm_argmax(&model, logits);
            if (t == (int)model.h->eos || t == 0) break;
            int l;
            const char *s = llm_token(&model, t, &l);
            bool end_line = false;
            for (int i = 0; i < l; i++) {
                if (s[i] == '\n') { end_line = true; break; }
                if (len < CMD_MAX && s[i] >= ' ' && s[i] <= '~') line[len++] = s[i];
            }
            if (end_line) break;
            if (cancelled()) { kprint("^C\n"); mutex_unlock(&ai_lock); return; }
            logits = step(t, &pos);
        }
    }
    while (len > 0 && line[len - 1] == ' ') len--;
    line[len] = '\0';
    mutex_unlock(&ai_lock);

    /* 3. Show it, and run it: straight away if it only looks at things,
          after a 'y' if it changes anything. */
    uint8_t colour = console_get_color();
    console_set_color(0x0B);
    kprint("AI: ");
    kprint(line);
    console_set_color(colour);
    if (cmd->takes_args && len == strlen(cmd->name)) {
        kprint("\n(It left out what to use it on; not run.)\n");
        return;
    }
    if (cmd->changes) {
        kprint("\nThis changes your files. Run it? (y/n) ");
        char c;
        do c = kbd_getchar(); while (c != 'y' && c != 'Y' && c != 'n' && c != 'N' &&
                                     c != KEY_CTRL('c') && c != '\n' && c != KEY_CLOSE);
        if (c != 'y' && c != 'Y') {
            kprint("no - not run.\n");
            if (c == KEY_CLOSE) console_push_key(console_current(), KEY_CLOSE);
            return;
        }
        kprint("yes\n");
    } else {
        kputc('\n');
    }
    shell_execute(line);
}
