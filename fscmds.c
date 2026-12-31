/* fscmds.c — shell commands for files. Each one receives the text typed
   after the command name, e.g. for "author notes hello there" args is
   "notes hello there". */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "fscmds.h"
#include "fs.h"
#include "console.h"
#include "string.h"
#include "memmap.h"
#include "timer.h"
#include "heap.h"
#include "security.h"
#include "thread.h"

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

/* Sizes as "512 bytes", "12.5 KB", "3.2 MB" or "1.5 GB". */
static void print_size(uint64_t bytes) {
    if (bytes < 1024) { kprint_dec((uint32_t)bytes); kprint(bytes == 1 ? " byte" : " bytes"); return; }
    const char *unit = " KB";
    uint64_t div = 1024;
    if (bytes >= 1024ull * 1024 * 1024) { unit = " GB"; div = 1024ull * 1024 * 1024; }
    else if (bytes >= 1024 * 1024)      { unit = " MB"; div = 1024 * 1024; }
    uint64_t tenths = bytes * 10 / div;
    kprint_dec((uint32_t)(tenths / 10));
    kputc('.');
    kprint_dec((uint32_t)(tenths % 10));
    kprint(unit);
}

void cmd_fs_list(const char *args) {
    struct fs_info info;
    fs_get_info(&info);
    if (!info.ready) { report(FS_ERR_NOT_READY); return; }

    char path[FS_PATH_MAX] = "";
    if (*args && !first_word(args, path, sizeof(path), NULL)) { kprint("usage: list [folder]\n"); return; }
    struct fs_stat st = { false, 0 };
    enum fs_result r = fs_stat(*path ? path : ".", &st);
    if (r != FS_OK) { report(r); return; }
    if (!st.is_dir) { report(FS_ERR_NOT_DIR); return; }

    /* Folders first, then files. */
    uint32_t folders = 0, files = 0;
    uint64_t total = 0;
    struct fs_entry e;
    for (int pass = 0; pass < 2; pass++) {
        size_t cursor = 0;
        while (fs_list(path, &cursor, &e)) {
            if (e.is_dir != (pass == 0)) continue;
            kprint("  ");
            if (e.is_dir) {
                console_set_color(0x0B);       /* light cyan */
                kprint(e.name); kputc('/');
                console_set_color(0x0F);
                for (size_t n = strlen(e.name) + 1; n < 34; n++) kputc(' ');
                kprint("folder\n");
                folders++;
            } else {
                print_padded(e.name, 34);
                print_size(e.size);
                kputc('\n');
                total += e.size;
                files++;
            }
        }
    }
    if (folders + files == 0) kprint("(empty)\n");
    if (folders) { kprint_dec(folders); kprint(folders == 1 ? " folder, " : " folders, "); }
    kprint_dec(files); kprint(files == 1 ? " file, " : " files, ");
    print_size(total); kprint(" here. ");
    print_size(info.free_bytes); kprint(" free of ");
    print_size(info.total_bytes);
    kprint(info.persistent ? ".\n" : " (RAM disk: lost at power off).\n");
}

void cmd_fs_show(const char *args) {
    char name[FS_PATH_MAX];
    if (!first_word(args, name, sizeof(name), NULL)) {
        kprint("usage: read <file>\n");
        return;
    }
    static char buf[512];
    uint64_t offset = 0;
    char last = '\n';
    for (;;) {
        size_t got;
        enum fs_result r = fs_read(name, offset, buf, sizeof(buf), &got);
        if (r != FS_OK) { report(r); return; }
        if (got == 0) break;
        for (size_t i = 0; i < got; i++) kputc(buf[i]);
        last = buf[got - 1];
        offset += got;
    }
    if (last != '\n') kputc('\n');
}

/* Shared by author and addon: each adds the text plus a newline, so
   repeated addons build up a file line by line. */
static void write_or_append(const char *args, bool append, const char *usage) {
    char name[FS_PATH_MAX];
    const char *text;
    if (!first_word(args, name, sizeof(name), &text)) {
        kprint(usage);
        return;
    }
    char line[256];
    size_t len = strlen(text);
    if (len + 1 > sizeof(line)) len = sizeof(line) - 1;   /* can't happen: lines are shorter */
    memcpy(line, text, len);
    line[len++] = '\n';

    if (!security_shell_may_change(name)) return;          /* (Ed9 V3.1) */
    enum fs_result r = append ? fs_append(name, line, len) : fs_write(name, line, len);
    if (r == FS_OK) { kprint(append ? "Appended.\n" : "Saved.\n"); security_shell_changed(name); }
    else report(r);
}

void cmd_fs_write(const char *args) {
    write_or_append(args, false, "usage: author <file> <text>   (replaces the file)\n");
}

void cmd_fs_append(const char *args) {
    write_or_append(args, true, "usage: addon <file> <text>   (adds a line)\n");
}

void cmd_fs_delete(const char *args) {
    char name[FS_PATH_MAX];
    if (!first_word(args, name, sizeof(name), NULL)) {
        kprint("usage: delete <file>\n");
        return;
    }
    if (!security_shell_may_change(name)) return;          /* (Ed9 V3.1) */
    enum fs_result r = fs_delete(name);
    if (r == FS_OK) { kprint("Deleted.\n"); security_shell_changed(name); }
    else report(r);
}

void cmd_fs_rename(const char *args) {
    char old_name[FS_PATH_MAX], new_name[FS_PATH_MAX];
    const char *rest;
    if (!first_word(args, old_name, sizeof(old_name), &rest) ||
        !first_word(rest, new_name, sizeof(new_name), NULL)) {
        kprint("usage: rename <old name> <new name or folder>\n");
        return;
    }
    /* (Ed9 V3.1) Both ends, and where it really ends up: moving into a
       folder puts it inside, under its own name. */
    char final[FS_PATH_MAX];
    struct fs_stat st;
    size_t nl = strlen(new_name);
    memcpy(final, new_name, nl + 1);
    if (fs_stat(new_name, &st) == FS_OK && st.is_dir) {
        const char *base = old_name;
        for (const char *p = old_name; *p; p++) if (*p == '/' && p[1]) base = p + 1;
        size_t bl = strlen(base);
        if (nl + 1 + bl < sizeof final) { final[nl] = '/'; memcpy(final + nl + 1, base, bl + 1); }
    }
    if (!security_shell_may_change(old_name) || !security_shell_may_change(new_name) ||
        !security_shell_may_change(final)) return;
    enum fs_result r = fs_rename(old_name, new_name);
    if (r == FS_OK) { kprint("Renamed.\n"); security_shell_changed(old_name); security_shell_changed(final); }
    else report(r);
}

#define COPY_BUF 16384               /* each command gets its own (threads may overlap) */

static void copy_file(const char *args, uint8_t *copy_buf) {
    char from[FS_PATH_MAX], to[FS_PATH_MAX];
    const char *rest;
    if (!first_word(args, from, sizeof(from), &rest) ||
        !first_word(rest, to, sizeof(to), NULL)) {
        kprint("usage: copy <file> <new file>\n");
        return;
    }
    uint64_t size;
    enum fs_result r = fs_size(from, &size);
    if (r != FS_OK) { report(r); return; }
    /* Copying into a folder keeps the name: "copy notes backups" makes
       backups/notes. */
    struct fs_stat st = { false, 0 };
    if (fs_stat(to, &st) == FS_OK) {
        if (!st.is_dir) { report(FS_ERR_EXISTS); return; }
        const char *base = from;
        for (const char *p = from; *p; p++) if (*p == '/' && p[1]) base = p + 1;
        size_t tl = strlen(to), bl = strlen(base);
        if (tl + 1 + bl >= sizeof(to)) { report(FS_ERR_BAD_NAME); return; }
        if (tl == 0 || to[tl - 1] != '/') to[tl++] = '/';
        memcpy(to + tl, base, bl + 1);
        if (fs_stat(to, &st) == FS_OK) { report(FS_ERR_EXISTS); return; }
    }

    if (!security_shell_may_change(to)) return;            /* (Ed9 V3.1) where it really goes */
    struct fs_info info;
    fs_get_info(&info);
    if (size > info.free_bytes) { report(FS_ERR_NO_SPACE); return; }

    if ((r = fs_write(to, "", 0)) != FS_OK) { report(r); return; }
    for (uint64_t off = 0; off < size; ) {
        size_t got;
        if ((r = fs_read(from, off, copy_buf, COPY_BUF, &got)) != FS_OK) break;
        if (got == 0) break;
        if ((r = fs_append(to, copy_buf, got)) != FS_OK) break;
        off += got;
    }
    if (r != FS_OK) { report(r); fs_delete(to); return; }
    kprint("Copied ("); print_size(size); kprint(").\n");
    security_shell_changed(to);
}

void cmd_fs_save(const char *args) {
    (void)args;
    struct fs_info info;
    fs_get_info(&info);
    enum fs_result r = fs_sync();
    if (r != FS_OK) { report(r); return; }
    if (info.persistent) kprint("Everything is saved on the disk. (Crimson OS also does this after every command.)\n");
    else kprint("Files are on a RAM disk: there's no hard disk to save them to.\n");
}

void cmd_fs_format(const char *args) {
    if (!security_shell_typed("format")) return;          /* (Ed9 V3.1) never from a script */
    if (strcmp(args, "yes") != 0) {
        if (memmap_from_usb()) kprint("This erases your files in memory, never this PC's own disks. Type 'format yes' to go ahead.\n");
        else kprint("This erases every file on the disk. Type 'format yes' to go ahead.\n");
        return;
    }
    enum fs_result r = fs_format();
    if (r != FS_OK) { report(r); return; }
    struct fs_info info;
    fs_get_info(&info);
    kprint("Formatted: "); print_size(info.total_bytes);
    kprint(" for up to "); kprint_dec(info.max_files); kprint(" files.\n");
}

void cmd_fs_check(const char *args) {
    (void)args;
    kprint("Checking the disk... ");
    uint32_t fixed;
    enum fs_result r = fs_check(&fixed);
    if (r != FS_OK) { kputc('\n'); report(r); return; }
    if (fixed == 0) kprint("no problems found.\n");
    else { kprint("fixed "); kprint_dec(fixed); kprint(fixed == 1 ? " problem.\n" : " problems.\n"); }
}

/* Writes a big file in pieces, reads it back, and checks every byte.
   The pattern depends on the position, so misplaced blocks are caught. */
static uint8_t pattern_byte(uint64_t pos) {
    return (uint8_t)((pos * 2654435761u) >> 13);
}

static void self_test(uint8_t *copy_buf) {
    const char *name = "fstest.tmp";
    if (!security_shell_may_change(name)) return;          /* (Ed9 V3.1: it writes in the current folder) */
    struct fs_info info;
    fs_get_info(&info);
    if (!info.ready) { report(FS_ERR_NOT_READY); return; }
    uint64_t size = 6 * 1024 * 1024;             /* past 4 MiB: uses double indirect blocks */
    if (size > info.free_bytes / 2) size = info.free_bytes / 2 / 4096 * 4096;
    if (size == 0) { report(FS_ERR_NO_SPACE); return; }

    kprint("Writing "); print_size(size); kprint("... ");
    uint32_t t0 = timer_ticks();
    enum fs_result r = fs_write(name, "", 0);
    /* Measure free space with the (empty) file already there: creating it
       can give its folder a block, which the folder keeps afterwards. */
    if (r == FS_OK) fs_get_info(&info);
    for (uint64_t off = 0; off < size && r == FS_OK; off += COPY_BUF) {
        size_t n = size - off < COPY_BUF ? (size_t)(size - off) : COPY_BUF;
        for (size_t i = 0; i < n; i++) copy_buf[i] = pattern_byte(off + i);
        r = fs_append(name, copy_buf, n);
    }
    if (r == FS_OK) r = fs_sync();
    if (r != FS_OK) { kputc('\n'); report(r); fs_delete(name); return; }
    kprint("done in "); kprint_dec((timer_ticks() - t0) * 10); kprint(" ms.\n");

    kprint("Reading it back... ");
    uint64_t got_size = 0;
    fs_size(name, &got_size);
    bool ok = got_size == size;
    for (uint64_t off = 0; ok && off < size; ) {
        size_t got;
        if (fs_read(name, off, copy_buf, COPY_BUF, &got) != FS_OK || got == 0) { ok = false; break; }
        for (size_t i = 0; i < got; i++)
            if (copy_buf[i] != pattern_byte(off + i)) { ok = false; break; }
        off += got;
    }
    fs_delete(name);
    fs_sync();
    struct fs_info after;
    fs_get_info(&after);
    if (after.free_bytes != info.free_bytes) ok = false;   /* every block given back? */
    kprint(ok ? "all correct, and the space was freed again.\n" : "MISMATCH: the filesystem has a bug!\n");
}

void cmd_fs_mkdir(const char *args) {
    char path[FS_PATH_MAX];
    if (!first_word(args, path, sizeof(path), NULL)) { kprint("usage: mkdir <folder>\n"); return; }
    if (!security_shell_may_change(path)) return;          /* (Ed9 V3.1) */
    report(fs_mkdir(path));
}

void cmd_fs_rmdir(const char *args) {
    char path[FS_PATH_MAX];
    if (!first_word(args, path, sizeof(path), NULL)) { kprint("usage: rmdir <folder>   (it must be empty)\n"); return; }
    if (!security_shell_may_change(path)) return;          /* (Ed9 V3.1) */
    report(fs_rmdir(path));
}

void cmd_fs_cd(const char *args) {
    char path[FS_PATH_MAX] = "/";                 /* plain 'cd' goes back to the top */
    if (*args && !first_word(args, path, sizeof(path), NULL)) { kprint("usage: cd <folder>\n"); return; }
    report(fs_chdir(path));
}

void cmd_fs_pwd(const char *args) {
    (void)args;
    char path[FS_PATH_MAX];
    fs_cwd(path, sizeof(path));
    kprint(path);
    kputc('\n');
}

/* These two need a 16 KiB buffer; each run gets its own, since a command
   running in the background ('bg') may overlap with one in front. */
void cmd_fs_copy(const char *args) {
    uint8_t *buf = kmalloc(COPY_BUF);
    if (!buf) { kprint("Out of memory.\n"); return; }
    copy_file(args, buf);
    kfree(buf);
}

void cmd_fs_test(const char *args) {
    (void)args;
    uint8_t *buf = kmalloc(COPY_BUF);
    if (!buf) { kprint("Out of memory.\n"); return; }
    self_test(buf);
    kfree(buf);
}
