/* fscmds.c — shell commands for the RAM filesystem. Each one receives the
   text typed after the command name, e.g. for "write notes hello there"
   args is "notes hello there". */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "fscmds.h"
#include "ramfs.h"
#include "console.h"
#include "string.h"

/* Copies the first word of args into out and points *rest at what follows.
   Returns false if there is no word or it's too long to be a file name. */
static bool first_word(const char *args, char *out, size_t max, const char **rest) {
    size_t n = 0;
    while (args[n] && args[n] != ' ') n++;
    if (n == 0 || n >= max) return false;
    memcpy(out, args, n);
    out[n] = '\0';
    const char *r = args + n;
    while (*r == ' ') r++;
    if (rest) *rest = r;
    return true;
}

static void report(enum fs_result r) {
    if (r == FS_OK) return;
    kprint("Error: ");
    kprint(fs_error_string(r));
    kputc('\n');
}

static void print_padded(const char *s, size_t width) {
    kprint(s);
    for (size_t n = strlen(s); n < width; n++) kputc(' ');
}

void cmd_fs_list(const char *args) {
    (void)args;
    if (fs_file_count() == 0) {
        kprint("(no files)\n");
        return;
    }
    for (size_t i = 0; i < FS_MAX_FILES; i++) {
        const struct fs_file *f = fs_slot(i);
        if (!f) continue;
        kprint("  ");
        print_padded(f->name, FS_NAME_MAX + 1);
        kprint_dec((uint32_t)f->size);
        kprint(" bytes\n");
    }
    kprint_dec((uint32_t)fs_file_count()); kprint(" of ");
    kprint_dec(FS_MAX_FILES);              kprint(" files, ");
    kprint_dec((uint32_t)fs_bytes_used()); kprint(" bytes used\n");
}

void cmd_fs_show(const char *args) {
    char name[FS_NAME_MAX];
    if (!first_word(args, name, sizeof(name), NULL)) {
        kprint("usage: show <file>\n");
        return;
    }
    const struct fs_file *f = fs_find(name);
    if (!f) { report(FS_ERR_NOT_FOUND); return; }
    for (size_t i = 0; i < f->size; i++) kputc(f->data[i]);
    if (f->size > 0 && f->data[f->size - 1] != '\n') kputc('\n');
}

/* Shared by write and append: each adds the text plus a newline, so
   repeated appends build up a file line by line. */
static void write_or_append(const char *args, bool append, const char *usage) {
    char name[FS_NAME_MAX];
    const char *text;
    if (!first_word(args, name, sizeof(name), &text)) {
        kprint(usage);
        return;
    }
    char line[FS_FILE_MAX];
    size_t len = strlen(text);
    if (len + 1 > sizeof(line)) { report(FS_ERR_TOO_BIG); return; }
    memcpy(line, text, len);
    line[len++] = '\n';

    enum fs_result r = append ? fs_append(name, line, len) : fs_write(name, line, len);
    if (r == FS_OK) kprint(append ? "Appended.\n" : "Saved.\n");
    else report(r);
}

void cmd_fs_write(const char *args) {
    write_or_append(args, false, "usage: write <file> <text>   (replaces the file)\n");
}

void cmd_fs_append(const char *args) {
    write_or_append(args, true, "usage: append <file> <text>   (adds a line)\n");
}

void cmd_fs_delete(const char *args) {
    char name[FS_NAME_MAX];
    if (!first_word(args, name, sizeof(name), NULL)) {
        kprint("usage: delete <file>\n");
        return;
    }
    enum fs_result r = fs_delete(name);
    if (r == FS_OK) kprint("Deleted.\n");
    else report(r);
}

void cmd_fs_rename(const char *args) {
    char old_name[FS_NAME_MAX], new_name[FS_NAME_MAX];
    const char *rest;
    if (!first_word(args, old_name, sizeof(old_name), &rest) ||
        !first_word(rest, new_name, sizeof(new_name), NULL)) {
        kprint("usage: rename <old name> <new name>\n");
        return;
    }
    enum fs_result r = fs_rename(old_name, new_name);
    if (r == FS_OK) kprint("Renamed.\n");
    else report(r);
}
