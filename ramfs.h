/* ramfs.h — a simple filesystem that keeps files in memory.
   Files live in a fixed number of fixed-size slots, so no memory allocator
   is needed. Everything is lost when the machine restarts. */
#ifndef RAMFS_H
#define RAMFS_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define FS_MAX_FILES 32     /* number of slots */
#define FS_NAME_MAX  32     /* longest name is 31 characters (plus the '\0') */
#define FS_FILE_MAX  1024   /* bytes of data per file */

struct fs_file {
    bool     used;
    char     name[FS_NAME_MAX];
    uint32_t size;              /* bytes of data actually stored. A fixed
                                   32 bits, so the layout saved to disk is the
                                   same in 32- and 64-bit builds. */
    char     data[FS_FILE_MAX]; /* not '\0'-terminated: use size */
};

enum fs_result {
    FS_OK = 0,
    FS_ERR_BAD_NAME,    /* empty, too long, or contains a space, '/' or odd character */
    FS_ERR_NO_SLOTS,    /* all FS_MAX_FILES slots are in use */
    FS_ERR_TOO_BIG,     /* would exceed FS_FILE_MAX bytes */
    FS_ERR_NOT_FOUND,
    FS_ERR_EXISTS,      /* the target name is already taken */
};

/* Creates the file, or replaces its contents if it already exists. */
enum fs_result fs_write(const char *name, const char *data, size_t len);
/* Adds to the end of the file, creating it if needed. */
enum fs_result fs_append(const char *name, const char *data, size_t len);
enum fs_result fs_delete(const char *name);
enum fs_result fs_rename(const char *old_name, const char *new_name);

const struct fs_file *fs_find(const char *name);   /* NULL if not found */
const struct fs_file *fs_slot(size_t index);       /* NULL if empty or out of range */
size_t fs_file_count(void);
size_t fs_bytes_used(void);

const char *fs_error_string(enum fs_result r);

/* For saving and loading (fspersist.c) only: the raw bytes of all file slots. */
void  *fs_raw(void);
size_t fs_raw_size(void);

#endif
