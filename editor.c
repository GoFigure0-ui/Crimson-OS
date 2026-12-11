/* editor.c — a full-screen text editor, "edit <file>", in the style of nano.

   The text is kept in a "gap buffer": one block of memory holding the
   text, with an unused gap at the cursor.

       "Hello, w|___________|orld"      (| marks the gap's edges)

   Typing fills the gap from the left; Backspace widens it; moving the
   cursor slides text across it. Edits near the cursor are therefore
   cheap however big the file is, and saving is one write once the gap
   is moved to the end. When the gap runs out, the block is doubled.

   The screen shows a title bar, the lines of text, a message line and a
   line of key help. Long lines scroll sideways rather than wrap. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "editor.h"
#include "console.h"
#include "keyboard.h"
#include "fs.h"
#include "pmm.h"
#include "string.h"
#include "ui.h"
#include "thread.h"
#include "security.h"

/* The screen's size depends on the mode (80x25 in text mode). */
#define TEXT_ROWS   ((int)console_rows() - 3)   /* screen rows 1 .. rows-3 */
#define MSG_ROW     (console_rows() - 2)
#define HELP_ROW    (console_rows() - 1)
#define COLS        console_cols()
#define TAB_WIDTH   4
#define MAX_FILE    (32u * 1024 * 1024) /* largest file it will open */
#define CUT_MAX     65536

#define ATTR_TEXT   0x07                /* light gray on black */
#define ATTR_BAR    0x70                /* black on light gray */
#define ATTR_DIM    0x08                /* dark gray: '~' past the end, odd characters */
#define ATTR_MSG    0x0E                /* yellow */
#define ATTR_MORE   0x0B                /* cyan: '<' '>' where a line runs off screen */

/* ---------- The gap buffer ---------- */
static char    *buf;
static size_t   cap, gap_start, gap_end;   /* the gap is buf[gap_start .. gap_end) */
static uint32_t buf_pages;

static size_t length(void) { return cap - (gap_end - gap_start); }
static char at(size_t i) { return i < gap_start ? buf[i] : buf[i + (gap_end - gap_start)]; }

/* Moves the gap so it starts at `pos`. */
static void move_gap(size_t pos) {
    if (pos < gap_start) {
        size_t n = gap_start - pos;
        memmove(buf + gap_end - n, buf + pos, n);
        gap_start -= n; gap_end -= n;
    } else if (pos > gap_start) {
        size_t n = pos - gap_start;
        memmove(buf + gap_start, buf + gap_end, n);
        gap_start += n; gap_end += n;
    }
}

static bool alloc_buffer(size_t bytes) {
    uint32_t pages = (uint32_t)((bytes + PAGE_SIZE - 1) / PAGE_SIZE);
    uint32_t addr = pmm_alloc_pages(pages);
    if (!addr) return false;
    buf = (char *)(uintptr_t)addr;
    buf_pages = pages;
    cap = (size_t)pages * PAGE_SIZE;
    return true;
}

/* Makes sure the gap holds at least `need` more characters. */
static bool make_room(size_t need) {
    if (gap_end - gap_start >= need) return true;
    if (length() + need > MAX_FILE) return false;
    size_t new_cap = cap * 2;
    while (new_cap - length() < need) new_cap *= 2;
    char *old = buf;
    uint32_t old_pages = buf_pages;
    size_t old_cap = cap, after = cap - gap_end;
    if (!alloc_buffer(new_cap)) { buf = old; buf_pages = old_pages; cap = old_cap; return false; }
    memcpy(buf, old, gap_start);                                   /* text before the gap */
    memcpy(buf + cap - after, old + old_cap - after, after);       /* text after it */
    gap_end = cap - after;
    pmm_free_pages((uint32_t)(uintptr_t)old, old_pages);
    return true;
}

/* ---------- Editor state ---------- */
static size_t cursor;           /* position in the text (0 .. length()) */
static size_t cur_line;         /* line number of the cursor, from 1 */
static size_t total_lines;
static size_t top, top_line;    /* first line on screen: where it starts, its number */
static size_t left;             /* first column on screen (for long lines) */
static size_t goal_col;         /* the column Up/Down try to keep */
static bool   goal_valid;
static bool   modified;
static bool   last_was_cut;
static char   path[FS_PATH_MAX];
static char   message[CONSOLE_MAX_COLS + 1];
static char   find_text[64];
static char   cut_buf[CUT_MAX];
static size_t cut_len;

static void set_message(const char *a, const char *b) {
    size_t n = 0;
    for (const char *p = a; p && *p && n < COLS; p++) message[n++] = *p;
    for (const char *p = b; p && *p && n < COLS; p++) message[n++] = *p;
    message[n] = '\0';
}

static size_t count_newlines(size_t from, size_t to) {
    size_t n = 0;
    for (size_t i = from; i < to; i++) if (at(i) == '\n') n++;
    return n;
}

static size_t line_start(size_t pos) {
    while (pos > 0 && at(pos - 1) != '\n') pos--;
    return pos;
}

static size_t line_end(size_t pos) {
    size_t len = length();
    while (pos < len && at(pos) != '\n') pos++;
    return pos;
}

static size_t next_col(size_t col, char c) {
    return c == '\t' ? (col / TAB_WIDTH + 1) * TAB_WIDTH : col + 1;
}

/* The screen column of `pos` within its line (tabs count as up to 4). */
static size_t col_of(size_t pos) {
    size_t col = 0;
    for (size_t i = line_start(pos); i < pos; i++) col = next_col(col, at(i));
    return col;
}

/* The position on the line starting at `start` closest to column `goal`. */
static size_t pos_at_col(size_t start, size_t goal) {
    size_t i = start, col = 0, len = length();
    while (i < len && at(i) != '\n') {
        size_t w = next_col(col, at(i));
        if (w > goal) break;
        col = w;
        i++;
    }
    return i;
}

/* Jumps the cursor anywhere, keeping the line number right. */
static void set_cursor(size_t pos) {
    if (pos > cursor) cur_line += count_newlines(cursor, pos);
    else cur_line -= count_newlines(pos, cursor);
    cursor = pos;
}

/* Puts the cursor's line in the middle of the screen (after a jump). */
static void center_view(void) {
    top = line_start(cursor);
    top_line = cur_line;
    for (int i = 0; i < TEXT_ROWS / 2 && top > 0; i++) {
        top = line_start(top - 1);
        top_line--;
    }
}

/* Scrolls so the cursor is on screen. */
static void keep_cursor_visible(void) {
    if (top > cursor) top = line_start(cursor);
    if (top > 0 && at(top - 1) != '\n') top = line_start(top);   /* a line above was joined to it */
    top_line = cur_line - count_newlines(top, cursor);
    while (cur_line - top_line >= (size_t)TEXT_ROWS) {
        top = line_end(top) + 1;
        top_line++;
    }
    size_t col = col_of(cursor);
    if (col < left) left = col > 20 ? col - 20 : 0;
    if (col >= left + COLS) left = col - COLS + 20;
}

/* ---------- Editing ---------- */
static bool insert_text(const char *s, size_t n) {
    if (!make_room(n)) { set_message("The file is too big to grow any more.", NULL); return false; }
    move_gap(cursor);
    memcpy(buf + gap_start, s, n);
    gap_start += n;
    size_t lines = 0;
    for (size_t i = 0; i < n; i++) if (s[i] == '\n') lines++;
    cursor += n;
    cur_line += lines;
    total_lines += lines;
    modified = true;
    return true;
}

/* Removes n characters starting at the cursor. */
static void delete_forward(size_t n) {
    if (n > length() - cursor) n = length() - cursor;
    total_lines -= count_newlines(cursor, cursor + n);
    move_gap(cursor);
    gap_end += n;
    if (n) modified = true;
}

static void backspace(void) {
    if (cursor == 0) return;
    set_cursor(cursor - 1);
    delete_forward(1);
}

static void new_line(void) {
    /* Keep the indentation of the line above. */
    char text[1 + 64];
    size_t n = 0;
    text[n++] = '\n';
    for (size_t i = line_start(cursor); i < cursor && n < sizeof(text); i++) {
        char c = at(i);
        if (c != ' ' && c != '\t') break;
        text[n++] = c;
    }
    insert_text(text, n);
}

static void tab(void) {
    size_t col = col_of(cursor);
    size_t n = TAB_WIDTH - col % TAB_WIDTH;
    insert_text("    ", n);
}

static void cut_line(void) {
    size_t s = line_start(cursor), e = line_end(cursor);
    if (e < length()) e++;                          /* take its line break too */
    if (s == e) { set_message("Nothing to cut.", NULL); return; }
    if (!last_was_cut) cut_len = 0;                 /* cutting again adds to what's cut */
    if (cut_len + (e - s) > CUT_MAX) { set_message("That's too much to cut at once (64 KB).", NULL); return; }
    for (size_t i = s; i < e; i++) cut_buf[cut_len++] = at(i);
    set_cursor(s);
    delete_forward(e - s);
    last_was_cut = true;
}

static void paste(void) {
    if (cut_len == 0) { set_message("Nothing to paste: cut lines with Ctrl+K first.", NULL); return; }
    insert_text(cut_buf, cut_len);
}

/* ---------- Moving ---------- */
static void move_up(void) {
    size_t s = line_start(cursor);
    if (s == 0) return;
    if (!goal_valid) { goal_col = col_of(cursor); goal_valid = true; }
    cursor = pos_at_col(line_start(s - 1), goal_col);
    cur_line--;
}

static void move_down(void) {
    size_t e = line_end(cursor);
    if (e == length()) return;
    if (!goal_valid) { goal_col = col_of(cursor); goal_valid = true; }
    cursor = pos_at_col(e + 1, goal_col);
    cur_line++;
}

/* A page at a time: the cursor and the view move together. */
static void page(bool down) {
    for (int i = 0; i < TEXT_ROWS - 1; i++) {
        size_t before = cur_line;
        if (down) move_down(); else move_up();
        if (cur_line == before) break;
        if (down) { top = line_end(top) + 1; top_line++; }
        else if (top > 0) { top = line_start(top - 1); top_line--; }
    }
}

/* ---------- Drawing ---------- */
static void put_text(size_t col, size_t row, const char *s, uint8_t attr) {
    for (; *s && col < COLS; s++, col++) console_cell(col, row, *s, attr);
}

static void put_number(char *out, size_t *n, size_t v) {
    char d[20];
    int k = 0;
    do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k--) out[(*n)++] = d[k];
}

static void draw(const char *prompt_text, size_t prompt_cursor) {
    /* Title bar: the file, whether it's changed, and where the cursor is. */
    for (size_t x = 0; x < COLS; x++) console_cell(x, 0, ' ', ATTR_BAR);
    put_text(1, 0, "Crimson OS edit: ", ATTR_BAR);
    put_text(12, 0, path, ATTR_BAR);
    size_t after = 12 + strlen(path);
    if (modified) put_text(after + 1, 0, "[modified]", ATTR_BAR);
    char pos[48];
    size_t n = 0;
    const char *l = "line ";
    while (*l) pos[n++] = *l++;
    put_number(pos, &n, cur_line);
    pos[n++] = '/';
    put_number(pos, &n, total_lines);
    l = ", col ";
    while (*l) pos[n++] = *l++;
    put_number(pos, &n, col_of(cursor) + 1);
    pos[n] = '\0';
    put_text(COLS - 1 - n, 0, pos, ATTR_BAR);

    /* The text. */
    size_t p = top, len = length();
    for (size_t r = 0; r < (size_t)TEXT_ROWS; r++) {
        size_t row = 1 + r;
        for (size_t x = 0; x < COLS; x++) console_cell(x, row, ' ', ATTR_TEXT);
        if (top_line + r > total_lines) { console_cell(0, row, '~', ATTR_DIM); continue; }
        size_t col = 0;
        bool more_right = false;
        while (p < len && at(p) != '\n') {
            char c = at(p++);
            size_t w = next_col(col, c);
            for (size_t x = col; x < w; x++) {
                if (x < left) continue;
                if (x >= left + COLS) { more_right = true; break; }
                if (c == '\t') console_cell(x - left, row, ' ', ATTR_TEXT);
                else if (c >= ' ' && c <= '~') console_cell(x - left, row, c, ATTR_TEXT);
                else console_cell(x - left, row, '?', ATTR_DIM);   /* not plain text */
            }
            col = w;
        }
        if (left > 0 && col > left) console_cell(0, row, '<', ATTR_MORE);
        if (more_right) console_cell(COLS - 1, row, '>', ATTR_MORE);
        if (p < len) p++;                           /* past the '\n' */
    }

    /* Message line, or the question being asked. */
    for (size_t x = 0; x < COLS; x++) console_cell(x, MSG_ROW, ' ', ATTR_TEXT);
    if (prompt_text) put_text(0, MSG_ROW, prompt_text, ATTR_MSG);
    else put_text(0, MSG_ROW, message, ATTR_MSG);

    /* Key help. */
    for (size_t x = 0; x < COLS; x++) console_cell(x, HELP_ROW, ' ', ATTR_BAR);
    put_text(1, HELP_ROW, "^S Save  ^Q Quit  ^F Find  ^G Go to line  ^K Cut line  ^U Paste", ATTR_BAR);

    if (prompt_text) console_present(prompt_cursor < COLS ? prompt_cursor : COLS - 1, MSG_ROW);
    else console_present(col_of(cursor) - left, 1 + cur_line - top_line);
}

/* Asks a question on the message line. `answer` may hold a suggested
   answer. Enter accepts; Esc or Ctrl+C cancels (returns false). */
static bool ask(const char *question, char *answer, size_t max) {
    size_t qlen = strlen(question), n = strlen(answer);
    char line[CONSOLE_MAX_COLS + 1];
    for (;;) {
        size_t k = 0;
        for (size_t i = 0; i < qlen && k < COLS; i++) line[k++] = question[i];
        for (size_t i = 0; i < n && k < COLS; i++) line[k++] = answer[i];
        line[k] = '\0';
        draw(line, k);
        char c = kbd_getkey();
        if (c == '\n') return true;
        if (c == KEY_ESC || c == KEY_CTRL('c')) return false;
        if (c == '\b') { if (n > 0) answer[--n] = '\0'; }
        else if (c >= ' ' && c <= '~' && n + 1 < max) { answer[n++] = c; answer[n] = '\0'; }
    }
}

/* ---------- Commands ---------- */
static bool save(void) {
    move_gap(length());                     /* make the text one piece */
    /* (Ed9 V3.1) The editor is you typing, but /system is Crimson's. */
    char abs[FS_PATH_MAX];
    if (!security_absolute(path, abs, sizeof abs) || security_protection(abs) == 2 ||
        (security_protection(abs) == 1 && thread_unattended())) {
        set_message("Couldn't save: ", "that place is Crimson OS's own (or this isn't you typing)");
        return false;
    }
    enum fs_result r = fs_write(path, buf, length());
    if (r == FS_OK) r = fs_sync();
    if (r != FS_OK) { set_message("Couldn't save: ", fs_error_string(r)); return false; }
    modified = false;
    security_shell_changed(path);           /* (Ed9 V3.1) you saved the startup script: approved */
    char m[64];
    size_t n = 0;
    const char *a = "Saved ";
    while (*a) m[n++] = *a++;
    put_number(m, &n, total_lines);
    a = total_lines == 1 ? " line (" : " lines (";
    while (*a) m[n++] = *a++;
    put_number(m, &n, length());
    a = " bytes).";
    while (*a) m[n++] = *a++;
    m[n] = '\0';
    set_message(m, NULL);
    return true;
}

/* Returns true if it's OK to leave. */
static bool confirm_quit(void) {
    if (!modified) return true;
    for (;;) {
        draw("Save changes? Y = save and quit, N = quit without saving, Esc = keep editing", 77);
        char c = kbd_getkey();
        if (c == 'y' || c == 'Y') return save();
        if (c == 'n' || c == 'N') return true;
        if (c == KEY_ESC || c == KEY_CTRL('c')) { set_message(NULL, NULL); return false; }
    }
}

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static bool matches(size_t pos, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) if (lower(at(pos + i)) != lower(s[i])) return false;
    return true;
}

/* Finds text (ignoring upper/lower case), from just after the cursor,
   going round to the top if needed. */
static void find(void) {
    if (!ask("Find: ", find_text, sizeof(find_text)) || find_text[0] == '\0') { set_message(NULL, NULL); return; }
    size_t n = strlen(find_text), len = length();
    if (n > len) { set_message("Not found: ", find_text); return; }
    size_t last = len - n;
    for (size_t k = 1; k <= last + 1; k++) {
        size_t pos = (cursor + k) % (last + 1);
        if (!matches(pos, find_text, n)) continue;
        bool wrapped = pos <= cursor;
        set_cursor(pos);
        if (cur_line < top_line || cur_line >= top_line + TEXT_ROWS) center_view();
        set_message(wrapped ? "Found (went round to the top)." : "Found.", NULL);
        return;
    }
    set_message("Not found: ", find_text);
}

static void go_to_line(void) {
    char answer[16] = "";
    if (!ask("Go to line: ", answer, sizeof(answer))) { set_message(NULL, NULL); return; }
    size_t target = 0;
    for (char *p = answer; *p; p++) {
        if (*p < '0' || *p > '9') { set_message("That isn't a line number.", NULL); return; }
        if (target < 100000000) target = target * 10 + (size_t)(*p - '0');
    }
    if (target < 1) target = 1;
    if (target > total_lines) target = total_lines;
    size_t pos = 0, line = 1, len = length();
    while (line < target && pos < len) { if (at(pos) == '\n') line++; pos++; }
    cursor = pos;
    cur_line = line;
    center_view();
    set_message(NULL, NULL);
}

/* ---------- Opening and the main loop ---------- */
static void print_error(const char *a, const char *b) {
    kprint(a); if (b) kprint(b); kputc('\n');
}

static void edit_file(const char *args) {
    size_t n = 0;
    while (args[n] && args[n] != ' ') n++;
    if (n == 0) { kprint("usage: edit <file>   (a new name makes a new file)\n"); return; }
    if (n >= sizeof(path)) { print_error("Error: ", fs_error_string(FS_ERR_BAD_NAME)); return; }
    memcpy(path, args, n);
    path[n] = '\0';

    struct fs_stat st = { false, 0 };
    enum fs_result r = fs_stat(path, &st);
    bool is_new = r == FS_ERR_NOT_FOUND;
    if (r != FS_OK && !is_new) { print_error("Error: ", fs_error_string(r)); return; }
    if (!is_new && st.is_dir) { print_error("Error: ", fs_error_string(FS_ERR_IS_DIR)); return; }
    if (!is_new && st.size > MAX_FILE) { kprint("That file is too big to edit (the limit is 32 MB).\n"); return; }

    size_t size = is_new ? 0 : (size_t)st.size;
    if (!alloc_buffer(size + 65536)) { kprint("Not enough memory to edit that file.\n"); return; }
    size_t got = 0;
    if (size > 0 && ((r = fs_read(path, 0, buf, size, &got)) != FS_OK || got != size)) {
        pmm_free_pages((uint32_t)(uintptr_t)buf, buf_pages);
        print_error("Couldn't read the file: ", r != FS_OK ? fs_error_string(r) : "it changed size");
        return;
    }
    gap_start = size;
    gap_end = cap;
    cursor = 0;
    cur_line = 1;
    total_lines = 1 + count_newlines(0, size);
    top = 0; top_line = 1; left = 0;
    goal_valid = false;
    modified = false;
    last_was_cut = false;
    cut_len = 0;
    set_message(is_new ? "New file: it's created when you save (Ctrl+S)." : "Ctrl+S saves, Ctrl+Q quits.", NULL);

    /* Graphics mode: the window's title shows the file's name. */
    char win_title[FS_NAME_MAX + 9] = "EDITOR: ";
    const char *base = path;
    for (const char *p = path; *p; p++) if (*p == '/' && p[1]) base = p + 1;
    size_t tn = 8;
    for (const char *p = base; *p && tn < sizeof win_title - 1; p++) win_title[tn++] = *p;
    win_title[tn] = '\0';
    ui_set_window(win_title, "Editor");

    console_fullscreen_begin();
    for (;;) {
        keep_cursor_visible();
        if (!kbd_key_waiting()) draw(NULL, 0);     /* skip drawing while keys are queued up */
        char c = kbd_getkey();
        bool was_cut = false;
        bool keep_goal = false;
        if (c != KEY_CTRL('s')) set_message(NULL, NULL);

        switch (c) {
            case KEY_LEFT:      if (cursor > 0) set_cursor(cursor - 1); break;
            case KEY_RIGHT:     if (cursor < length()) set_cursor(cursor + 1); break;
            case KEY_UP:
            case KEY_LINE_UP:   move_up(); keep_goal = true; break;
            case KEY_DOWN:
            case KEY_LINE_DOWN: move_down(); keep_goal = true; break;
            case KEY_PAGE_UP:   page(false); keep_goal = true; break;
            case KEY_PAGE_DOWN: page(true); keep_goal = true; break;
            case KEY_HOME:      cursor = line_start(cursor); break;
            case KEY_END:       cursor = line_end(cursor); break;
            case '\n':          new_line(); break;
            case '\b':          backspace(); break;
            case KEY_DELETE:    delete_forward(1); break;
            case '\t':          tab(); break;
            case KEY_CTRL('s'): save(); break;
            case KEY_CTRL('f'): find(); break;
            case KEY_CTRL('g'): go_to_line(); break;
            case KEY_CTRL('k'): cut_line(); was_cut = true; break;
            case KEY_CTRL('u'): paste(); break;
            case KEY_CTRL('q'):
            case KEY_CTRL('x'):
            case KEY_CLOSE:                   /* the window's close box */
                if (confirm_quit()) {
                    console_fullscreen_end();
                    ui_set_window(NULL, NULL);
                    pmm_free_pages((uint32_t)(uintptr_t)buf, buf_pages);
                    /* Closing the window: the shell closes it once we're out. */
                    if (c == KEY_CLOSE) console_push_key(console_current(), KEY_CLOSE);
                    return;
                }
                break;
            default:
                if (c >= ' ' && c <= '~') insert_text(&c, 1);
                break;
        }
        if (!was_cut) last_was_cut = false;
        if (!keep_goal) goal_valid = false;
    }
}

/* The editor keeps its state in this file, so one can be open at a time
   (in any window). */
static volatile bool in_use = false;

void cmd_edit(const char *args) {
    uint64_t f = irq_save();
    bool busy = in_use;
    in_use = true;
    irq_restore(f);
    if (busy) { kprint("The editor is already open in another window (one at a time for now).\n"); return; }
    edit_file(args);
    in_use = false;
}
