/* fs.h — MyFS 2, the filesystem. Files live on the disk; a small cache in
   memory holds the parts in use. Changes collect in the cache until
   fs_sync() writes them out (the shell does that after every command). */
#ifndef FS_H
#define FS_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define FS_NAME_MAX 60      /* longest name is 59 characters (plus the '\0') */
#define FS_PATH_MAX 256     /* longest path, like /projects/2026/notes */

enum fs_result {
    FS_OK = 0,
    FS_ERR_BAD_NAME,    /* empty, too long, or contains a space, '/' or odd character */
    FS_ERR_NO_SPACE,    /* the disk is full */
    FS_ERR_NO_FILES,    /* the file table is full */
    FS_ERR_TOO_BIG,     /* past the largest file size MyFS can describe */
    FS_ERR_NOT_FOUND,
    FS_ERR_EXISTS,      /* the target name is already taken */
    FS_ERR_IO,          /* the disk failed: see fs_io_error() */
    FS_ERR_NOT_READY,   /* no filesystem (no disk, and no memory for a RAM disk) */
    FS_ERR_NOT_DIR,     /* a folder was needed */
    FS_ERR_IS_DIR,      /* a file was needed */
    FS_ERR_NOT_EMPTY,   /* rmdir of a folder with something in it */
    FS_ERR_BUSY,        /* rmdir of the current folder */
    FS_ERR_LOOP,        /* moving a folder into itself */
};

/* Every name below may be a path: "notes", "projects/notes", "/notes",
   "../notes". Without a leading '/', paths start at the current folder. */

/* At boot: finds the disk and mounts it. Converts a disk saved by older
   MyOS versions, sets up a blank disk, and checks the disk if MyOS wasn't
   shut down properly. Prints what it did. */
void fs_init(void);

enum fs_result fs_write(const char *name, const void *data, size_t len);   /* create or replace */
enum fs_result fs_append(const char *name, const void *data, size_t len);  /* create or add to the end */
/* (Ed9 V4) Writes at a position inside a file (made if missing); a gap
   past the old end reads as zeros. */
enum fs_result fs_write_at(const char *name, uint64_t offset, const void *data, size_t len);
/* (Ed9 V4) Makes a file exactly `size` bytes: cut short, or grown with zeros. */
enum fs_result fs_truncate(const char *name, uint64_t size);
enum fs_result fs_read(const char *name, uint64_t offset, void *buf, size_t len, size_t *got);
enum fs_result fs_size(const char *name, uint64_t *size);
enum fs_result fs_delete(const char *name);
enum fs_result fs_rename(const char *old_name, const char *new_name);   /* also moves */

struct fs_stat { bool is_dir; uint64_t size; };
enum fs_result fs_stat(const char *path, struct fs_stat *st);

/* Folders */
enum fs_result fs_mkdir(const char *path);
enum fs_result fs_rmdir(const char *path);       /* only if empty */
enum fs_result fs_chdir(const char *path);
void           fs_cwd(char *out, size_t max);    /* e.g. "/projects" */

/* Lists a folder ("" or NULL = the current one): start with *cursor = 0
   and call until it returns false. */
struct fs_entry { char name[FS_NAME_MAX]; uint64_t size; bool is_dir; };
bool fs_list(const char *path, size_t *cursor, struct fs_entry *entry);

enum fs_result fs_sync(void);       /* write every change to the disk now */
bool           fs_has_changes(void);
enum fs_result fs_format(void);     /* erase everything and start empty */

/* Looks for damage and repairs it. *fixed = how many problems were fixed. */
enum fs_result fs_check(uint32_t *fixed);

struct fs_info {
    bool        ready;
    bool        persistent;   /* false for the RAM disk */
    const char *device;
    uint64_t    total_bytes, free_bytes;
    uint32_t    files, max_files;   /* files and folders */
    uint64_t    max_file_size;
};
void fs_get_info(struct fs_info *info);

const char *fs_error_string(enum fs_result r);
const char *fs_io_error(void);

#endif
