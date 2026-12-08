/* lineedit.c — the line editor behind the shell prompt.

   The line is kept in buf[0..len), with the cursor before buf[pos]. The
   screen always shows the prompt followed by the whole line, with the
   screen's cursor in the matching place. Every edit does two things: change
   buf, then fix up the screen. Changing the middle of the line means
   reprinting everything after the cursor and stepping back to it. */

#include <stdint.h>
#include <stdbool.h>
#include "lineedit.h"
#include "heap.h"
#include "console.h"
#include "keyboard.h"
#include "string.h"

/* ---------- History ---------- */
/* Each console (terminal window) keeps its own history, made the first
   time it's needed. If there's no memory for one, a shared one is used. */
struct history {
    char   lines[HISTORY_MAX][LINE_MAX];
    size_t total;                  /* commands ever stored; the newest has this number */
};
static struct history fallback;

static struct history *hist(void) {
    void **slot = console_history_slot();
    if (!*slot) *slot = kzalloc(sizeof(struct history));
    return *slot ? *slot : &fallback;
}
#define history       (hist()->lines)
#define history_total (hist()->total)

size_t history_newest(void) { return history_total; }

size_t history_oldest(void) {
    return history_total > HISTORY_MAX ? history_total - HISTORY_MAX + 1 : 1;
}

const char *history_get(size_t number) {
    if (number == 0 || number < history_oldest() || number > history_total) return NULL;
    return history[(number - 1) % HISTORY_MAX];
}

void history_add(const char *line) {
    if (line[0] == '\0') return;
    if (history_total > 0 && strcmp(history_get(history_total), line) == 0) return;
    size_t n = strlen(line);
    if (n >= LINE_MAX) n = LINE_MAX - 1;
    char *slot = history[history_total % HISTORY_MAX];
    memcpy(slot, line, n);
    slot[n] = '\0';
    history_total++;
}

/* ---------- The line being edited ---------- */
struct line {
    const char *prompt;
    char *buf;
    size_t len, pos, max;
};

static void cursor_back(size_t n) {
    while (n--) console_cursor_left();
}

/* Reprints from the cursor to the end of the line, then `erase` spaces (to
   wipe characters left over from a longer line), then steps back to the
   cursor. */
static void show_tail(struct line *l, size_t erase) {
    for (size_t i = l->pos; i < l->len; i++) kputc(l->buf[i]);
    for (size_t i = 0; i < erase; i++) kputc(' ');
    cursor_back(l->len - l->pos + erase);
}

static void move_to(struct line *l, size_t target) {
    if (target < l->pos) cursor_back(l->pos - target);
    else for (size_t i = l->pos; i < target; i++) kputc(l->buf[i]);
    l->pos = target;
}

static void insert(struct line *l, const char *s, size_t n) {
    if (n > l->max - 1 - l->len) n = l->max - 1 - l->len;   /* leave room for the '\0' */
    if (n == 0) return;
    memmove(l->buf + l->pos + n, l->buf + l->pos, l->len - l->pos);
    memcpy(l->buf + l->pos, s, n);
    l->len += n;
    for (size_t i = 0; i < n; i++) kputc(l->buf[l->pos + i]);
    l->pos += n;
    show_tail(l, 0);
}

/* Removes the character under the cursor. */
static void delete_here(struct line *l) {
    if (l->pos >= l->len) return;
    memmove(l->buf + l->pos, l->buf + l->pos + 1, l->len - l->pos - 1);
    l->len--;
    show_tail(l, 1);
}

static void backspace(struct line *l) {
    if (l->pos == 0) return;
    console_cursor_left();
    l->pos--;
    delete_here(l);
}

/* Replaces the whole line (for Up/Down). */
static void replace(struct line *l, const char *text) {
    move_to(l, l->len);
    while (l->len > 0) { kputc('\b'); l->len--; }
    l->pos = 0;
    insert(l, text, strlen(text));
}

/* After printing something below the line (like a list of choices): print
   the prompt and line again, with the cursor where it was. */
static void redraw(struct line *l) {
    kprint(l->prompt);
    for (size_t i = 0; i < l->len; i++) kputc(l->buf[i]);
    cursor_back(l->len - l->pos);
}

/* ---------- Tab completion ---------- */
#define MAX_CHOICES 64

static void complete(struct line *l, line_completer completer) {
    if (!completer) return;

    /* The word being completed runs from its start up to the cursor. */
    size_t start = l->pos;
    while (start > 0 && l->buf[start - 1] != ' ') start--;
    const char *typed = l->buf + start;
    size_t typed_len = l->pos - start;

    char before[LINE_MAX];
    memcpy(before, l->buf, start);
    before[start] = '\0';

    char word[LINE_MAX];
    memcpy(word, typed, typed_len);
    word[typed_len] = '\0';

    const char *all[MAX_CHOICES];
    size_t n_all = completer(before, word, all, MAX_CHOICES);

    /* Keep the ones that start with what's typed (and drop duplicates). */
    const char *choices[MAX_CHOICES];
    size_t n = 0;
    for (size_t i = 0; i < n_all; i++) {
        if (strlen(all[i]) < typed_len || strncmp(all[i], typed, typed_len) != 0) continue;
        bool dup = false;
        for (size_t j = 0; j < n; j++) if (strcmp(choices[j], all[i]) == 0) dup = true;
        if (!dup) choices[n++] = all[i];
    }
    if (n == 0) return;

    if (n == 1) {
        /* One choice: finish the word, and add a space unless one follows
           (or it's a folder, where you'll likely keep typing). */
        size_t clen = strlen(choices[0]);
        insert(l, choices[0] + typed_len, clen - typed_len);
        if (clen > 0 && choices[0][clen - 1] == '/') return;
        if (l->pos >= l->len || l->buf[l->pos] != ' ') insert(l, " ", 1);
        else move_to(l, l->pos + 1);
        return;
    }

    /* Several: fill in as much as they all have in common... */
    size_t common = strlen(choices[0]);
    for (size_t i = 1; i < n; i++) {
        size_t k = 0;
        while (k < common && choices[i][k] == choices[0][k]) k++;
        common = k;
    }
    if (common > typed_len) {
        insert(l, choices[0] + typed_len, common - typed_len);
        return;
    }

    /* ...and if that adds nothing, list them under the line. */
    size_t pos = l->pos;   /* to put the cursor back afterwards */
    move_to(l, l->len);
    kputc('\n');
    size_t column = 0;
    for (size_t i = 0; i < n; i++) {
        size_t w = strlen(choices[i]) + 2;
        if (column > 0 && column + w > console_cols() - 1) { kputc('\n'); column = 0; }
        kprint(choices[i]);
        kprint("  ");
        column += w;
    }
    kputc('\n');
    redraw(l);             /* leaves the cursor at the end, where l->pos is now */
    move_to(l, pos);
}

/* ---------- Reading a line ---------- */
void line_read(const char *prompt, char *buf, size_t max, line_completer completer) {
    struct line l = { prompt, buf, 0, 0, max };
    size_t browsing = 0;        /* 0 = the line being typed; n = n commands back */
    char draft[LINE_MAX];       /* what was typed before pressing Up, for coming back */
    size_t kept = history_newest() - history_oldest() + 1;
    if (history_newest() == 0) kept = 0;

    kprint(prompt);
    for (;;) {
        char c = kbd_getchar();
        switch (c) {
            case '\n':
                move_to(&l, l.len);
                kputc('\n');
                buf[l.len] = '\0';
                return;
            case '\b':       backspace(&l);          break;
            case KEY_DELETE: delete_here(&l);        break;
            case KEY_LEFT:   if (l.pos > 0) move_to(&l, l.pos - 1);     break;
            case KEY_RIGHT:  if (l.pos < l.len) move_to(&l, l.pos + 1); break;
            case KEY_HOME:
            case KEY_CTRL('a'): move_to(&l, 0);      break;
            case KEY_END:
            case KEY_CTRL('e'): move_to(&l, l.len);  break;
            case KEY_CLOSE:                          /* the window's close box: type "exit" */
                replace(&l, "exit");
                kputc('\n');
                buf[l.len] = '\0';                   /* end the line here, like Enter does */
                return;
            case KEY_CTRL('c'):                      /* give up on this line */
                move_to(&l, l.len);
                kprint("^C\n");
                buf[0] = '\0';
                return;
            case '\t':       complete(&l, completer); break;
            case KEY_UP:
                if (browsing < kept) {
                    if (browsing == 0) { memcpy(draft, buf, l.len); draft[l.len] = '\0'; }
                    browsing++;
                    replace(&l, history_get(history_newest() - browsing + 1));
                }
                break;
            case KEY_DOWN:
                if (browsing > 0) {
                    browsing--;
                    replace(&l, browsing ? history_get(history_newest() - browsing + 1) : draft);
                }
                break;
            default:
                if (c >= ' ' && c <= '~') insert(&l, &c, 1);
                break;
        }
    }
}
