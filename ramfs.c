/* ramfs.c — the storage side of the filesystem. It knows nothing about the
   shell or the screen; the shell commands in fscmds.c call these functions.
   Keeping them separate means the storage can later move to a real disk
   without changing the commands. */

#include "ramfs.h"
#include "string.h"

static struct fs_file files[FS_MAX_FILES];  /* in .bss, so it starts zeroed (all unused) */

static bool valid_name(const char *name) {
    size_t len = strlen(name);
    if (len == 0 || len >= FS_NAME_MAX) return false;
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        if (c <= ' ' || c > '~' || c == '/') return false;  /* printable, no spaces or '/' */
    }
    return true;
}

static struct fs_file *find(const char *name) {
    for (size_t i = 0; i < FS_MAX_FILES; i++)
        if (files[i].used && strcmp(files[i].name, name) == 0)
            return &files[i];
    return NULL;
}

static struct fs_file *free_slot(void) {
    for (size_t i = 0; i < FS_MAX_FILES; i++)
        if (!files[i].used) return &files[i];
    return NULL;
}

/* Finds the file, or claims an empty slot for it. */
static enum fs_result open_or_create(const char *name, struct fs_file **out) {
    if (!valid_name(name)) return FS_ERR_BAD_NAME;
    struct fs_file *f = find(name);
    if (!f) {
        f = free_slot();
        if (!f) return FS_ERR_NO_SLOTS;
        memset(f, 0, sizeof(*f));
        memcpy(f->name, name, strlen(name) + 1);
        f->used = true;
    }
    *out = f;
    return FS_OK;
}

enum fs_result fs_write(const char *name, const char *data, size_t len) {
    if (len > FS_FILE_MAX) return FS_ERR_TOO_BIG;
    struct fs_file *f;
    enum fs_result r = open_or_create(name, &f);
    if (r != FS_OK) return r;
    memcpy(f->data, data, len);
    f->size = len;
    return FS_OK;
}

enum fs_result fs_append(const char *name, const char *data, size_t len) {
    const struct fs_file *existing = find(name);
    if (existing && existing->size + len > FS_FILE_MAX) return FS_ERR_TOO_BIG;
    if (!existing && len > FS_FILE_MAX) return FS_ERR_TOO_BIG;
    struct fs_file *f;
    enum fs_result r = open_or_create(name, &f);
    if (r != FS_OK) return r;
    memcpy(f->data + f->size, data, len);
    f->size += len;
    return FS_OK;
}

enum fs_result fs_delete(const char *name) {
    struct fs_file *f = find(name);
    if (!f) return FS_ERR_NOT_FOUND;
    memset(f, 0, sizeof(*f));
    return FS_OK;
}

enum fs_result fs_rename(const char *old_name, const char *new_name) {
    struct fs_file *f = find(old_name);
    if (!f) return FS_ERR_NOT_FOUND;
    if (!valid_name(new_name)) return FS_ERR_BAD_NAME;
    if (find(new_name)) return FS_ERR_EXISTS;
    memset(f->name, 0, FS_NAME_MAX);
    memcpy(f->name, new_name, strlen(new_name) + 1);
    return FS_OK;
}

const struct fs_file *fs_find(const char *name) {
    return find(name);
}

const struct fs_file *fs_slot(size_t index) {
    if (index >= FS_MAX_FILES || !files[index].used) return NULL;
    return &files[index];
}

size_t fs_file_count(void) {
    size_t n = 0;
    for (size_t i = 0; i < FS_MAX_FILES; i++) if (files[i].used) n++;
    return n;
}

size_t fs_bytes_used(void) {
    size_t n = 0;
    for (size_t i = 0; i < FS_MAX_FILES; i++) if (files[i].used) n += files[i].size;
    return n;
}

const char *fs_error_string(enum fs_result r) {
    switch (r) {
        case FS_OK:            return "OK";
        case FS_ERR_BAD_NAME:  return "invalid name (1-31 characters, no spaces or '/')";
        case FS_ERR_NO_SLOTS:  return "no free file slots";
        case FS_ERR_TOO_BIG:   return "file would be larger than 1024 bytes";
        case FS_ERR_NOT_FOUND: return "no such file";
        case FS_ERR_EXISTS:    return "a file with that name already exists";
        default:               return "unknown error";
    }
}

void *fs_raw(void) {
    return files;
}

size_t fs_raw_size(void) {
    return sizeof(files);
}
