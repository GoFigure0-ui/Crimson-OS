/* aifind.c — find_file: looks for words in the names of files and folders,
   and inside text files. See aitools.h. It only reads. */

#include <stdint.h>
#include "aitools.h"
#include "heap.h"
#include "string.h"

#define CHUNK      4096
#define FILE_LIMIT (1024 * 1024)      /* reads this much of a file */
#define DEPTH      16                 /* folders inside folders */

static char low(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

struct search {
    char word[AI_FIND_WORDS][32];
    int len[AI_FIND_WORDS], n;
    struct ai_found *out;
    bool (*stop)(void *ctx, const struct ai_found *so_far);
    void *ctx;
    char *buf;                        /* CHUNK + 32 bytes */
    char path[FS_PATH_MAX];           /* where the walk is */
};

/* Where word w is in s[0..n), or -1. */
static int64_t find_in(const char *s, size_t n, const char *w, size_t wl) {
    char a = w[0], b = a >= 'a' && a <= 'z' ? (char)(a - 32) : a;
    for (size_t i = 0; i + wl <= n; i++) {
        if (s[i] != a && s[i] != b) continue;         /* (most places end here: this is the slow part of a search) */
        size_t k = 1;
        while (k < wl && low(s[i + k]) == w[k]) k++;
        if (k == wl) return (int64_t)i;
    }
    return -1;
}

static bool texty(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) if (s[i] == 0) return false;
    return true;
}
bool ai_is_text(const char *path) {
    char b[256];
    size_t got = 0;
    return fs_read(path, 0, b, sizeof b, &got) == FS_OK && texty(b, got);
}

/* The line around `at`, tidied, for showing. */
static void show_line(const char *path, uint64_t at, char *out, size_t max) {
    char b[160];
    size_t got = 0, back = at < 24 ? (size_t)at : 24, n = 0;
    out[0] = '\0';
    if (fs_read(path, at - back, b, sizeof b, &got) != FS_OK || got <= back) return;
    size_t a = back;
    while (a > 0 && b[a - 1] != '\n') a--;
    while (a < got && b[a] == ' ') a++;
    for (; a < got && b[a] != '\n' && n < max - 1; a++) out[n++] = b[a] >= ' ' && b[a] <= '~' ? b[a] : '.';
    out[n] = '\0';
}

/* Are all the words inside? *at = where the first one is. */
static bool in_contents(struct search *s, const char *path, uint64_t size, uint64_t *at) {
    bool seen[AI_FIND_WORDS] = { false };
    int left = s->n;
    size_t keep = 0;                  /* the end of the last chunk, for a word across the edge */
    uint64_t off = 0;
    s->out->looked++;
    while (off < size && off < FILE_LIMIT) {
        size_t got = 0;
        if (fs_read(path, off, s->buf + keep, CHUNK, &got) != FS_OK || got == 0) return false;
        if (off == 0 && !texty(s->buf, got < 256 ? got : 256)) return false;       /* a picture, a program... */
        size_t have = keep + got;
        for (int w = 0; w < s->n; w++) {
            if (seen[w]) continue;
            int64_t i = find_in(s->buf, have, s->word[w], (size_t)s->len[w]);
            if (i < 0) continue;
            seen[w] = true;
            if (w == 0) *at = off - keep + (uint64_t)i;
            if (--left == 0) return true;
        }
        off += got;
        keep = have < 31 ? have : 31;
        memmove(s->buf, s->buf + have - keep, keep);
        if (s->stop && s->stop(s->ctx, s->out)) { s->out->stopped = true; return false; }
    }
    if (off < size) s->out->partly++;
    return false;
}

static void keep_hit(struct search *s, bool by_name, bool folder, uint64_t at) {
    struct ai_found *o = s->out;
    int *n = by_name ? &o->names : &o->texts;
    if (*n == AI_FIND_HITS) { o->more++; return; }
    struct ai_hit *h = &(by_name ? o->name : o->text)[(*n)++];
    memcpy(h->path, s->path, strlen(s->path) + 1);
    h->folder = folder;
    h->line[0] = '\0';
    if (!by_name) show_line(s->path, at, h->line, sizeof h->line);
}

/* Everything in s->path (len characters long; "" is the top folder). */
static void walk(struct search *s, size_t len, int depth) {
    size_t cursor = 0;
    struct fs_entry e;
    while (!s->out->stopped) {
        s->path[len] = '\0';
        if (!fs_list(len ? s->path : "/", &cursor, &e)) break;
        if (s->stop && s->stop(s->ctx, s->out)) { s->out->stopped = true; break; }
        size_t nl = strlen(e.name);
        if (len + 1 + nl >= FS_PATH_MAX) { s->out->skipped++; continue; }
        s->path[len] = '/';
        memcpy(s->path + len + 1, e.name, nl + 1);
        if (ai_within(s->path, "/system") || ai_within(s->path, "/private")) continue;
        int w = 0;
        while (w < s->n && find_in(e.name, nl, s->word[w], (size_t)s->len[w]) >= 0) w++;
        uint64_t at = 0;
        if (w == s->n) keep_hit(s, true, e.is_dir, 0);
        else if (!e.is_dir && in_contents(s, s->path, e.size, &at)) keep_hit(s, false, false, at);
        if (e.is_dir) {
            if (depth + 1 < DEPTH) walk(s, len + 1 + nl, depth + 1);
            else s->out->skipped++;
        }
    }
}

bool ai_find(const char *words, struct ai_found *out, bool (*stop)(void *, const struct ai_found *), void *ctx) {
    memset(out, 0, sizeof *out);
    struct search *s = kzalloc(sizeof *s);
    if (!s) return false;
    s->buf = kmalloc(CHUNK + 32);
    if (!s->buf) { kfree(s); return false; }
    s->out = out;
    s->stop = stop;
    s->ctx = ctx;
    const char *p = words;
    while (s->n < AI_FIND_WORDS && (p = ai_word(p, s->word[s->n], sizeof s->word[0]))) {
        char *w = s->word[s->n];
        for (; *w; w++) *w = low(*w);
        s->len[s->n] = (int)strlen(s->word[s->n]);
        s->n++;
    }
    if (s->n) walk(s, 0, 0);
    kfree(s->buf);
    kfree(s);
    return true;
}
