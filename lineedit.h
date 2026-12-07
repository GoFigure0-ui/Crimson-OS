/* lineedit.h — reading a line of input with editing keys, command history
   and Tab completion. */
#ifndef LINEEDIT_H
#define LINEEDIT_H

#include <stddef.h>

#define LINE_MAX 128

/* Tab completion. `before` is the text before the word being completed
   and `word` the part of it typed so far (e.g. "read " and "no" for
   "read no|"). The function puts every word that could go there into
   out[] (at most max) and returns how many; the line editor keeps only
   those that start with what's been typed. A choice ending in '/' (a
   folder) doesn't get a space after it, so you can keep going. */
typedef size_t (*line_completer)(const char *before, const char *word, const char **out, size_t max);

/* Prints the prompt, then reads a line until Enter. Keys:
     Left/Right, Home/End   move the cursor; typing inserts at it
     Backspace / Delete     remove the character before / under the cursor
     Up/Down                bring back earlier commands
     Tab                    complete the word, or list the choices
     Ctrl+A / Ctrl+E        start / end of the line
     Ctrl+C                 cancel the line */
void line_read(const char *prompt, char *buf, size_t max, line_completer complete);

/* ---------- History ----------
   Commands are numbered 1, 2, 3, ... from boot, and keep their number, so
   "command 12" always means the same thing. Only the newest HISTORY_MAX
   are kept. */
#define HISTORY_MAX 32

void        history_add(const char *line);   /* skips empty lines and repeats */
size_t      history_newest(void);            /* number of the newest, 0 if none */
size_t      history_oldest(void);            /* number of the oldest still kept */
const char *history_get(size_t number);      /* NULL if it was never there or is gone */

#endif
