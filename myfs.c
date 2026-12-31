/* myfs.c — MyFS 2: a filesystem that lives on the disk.

   The disk is divided into 4 KiB blocks, starting 1 MiB in (sector 2048),
   which leaves the first megabyte alone, as most disk tools do:

     sector 1        superblock: what this is, where each area starts,
                     free counts, and whether MyOS was shut down cleanly
     sector 2        a backup copy of the superblock
     inode bitmap    one bit per file-table entry: 1 = in use
     block bitmap    one bit per block: 1 = in use
     inode table     the file table: 128 bytes per file ("inode"), with
                     its type, size, and which blocks hold its data
     data blocks     file contents, plus directories and pointer blocks

   A file's blocks are found through its inode: 24 "direct" block numbers
   (the first 96 KiB), then one "indirect" block holding 1024 more block
   numbers (the next 4 MiB), then a "double indirect" block holding 1024
   indirect blocks (the next 4 GiB). Small files stay small on the disk;
   big ones only add pointer blocks as they grow.

   A directory (folder) is a file of 64-byte entries: an inode number and
   a name. The root folder is inode 1; each folder's inode also records
   the folder it's in, for "..". Paths like /projects/notes are followed
   one name at a time from the root, or from the current folder.

   Blocks go through a cache in memory. Changes stay in the cache (marked
   "dirty") until fs_sync() writes them, in a safe order: file contents and
   directories first, then the file table, then the bitmaps, with the
   superblock marked "dirty" before anything is written and "clean" after.
   If the power goes in between, the next boot sees "dirty" and runs
   fs_check(), which rebuilds the bitmaps from the file table and removes
   anything half-made. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "fs.h"
#include "blockdev.h"
#include "memmap.h"
#include "console.h"
#include "string.h"
#include "heap.h"
#include "pmm.h"
#include "thread.h"
static struct mutex fs_lock = MUTEX_INIT;     /* one thread in the filesystem at a time */

#define BLOCK_SIZE        4096
#define SECTORS_PER_BLOCK (BLOCK_SIZE / 512)
#define BITS_PER_BLOCK    (BLOCK_SIZE * 8)
#define SUPER_SECTOR      1
#define BACKUP_SECTOR     2             /* a second copy, in case sector 1 is damaged */
#define DISK_START        2048          /* where the blocks start on a hard disk (1 MiB) */
#define RAM_START         8             /* ...and on the RAM disk, which has no room to spare */
#define MAGIC             "MYOSFS02"
#define VERSION           1
#define STATE_CLEAN       0
#define STATE_DIRTY       1

#define NDIRECT           24
#define PTRS              (BLOCK_SIZE / 4)    /* block numbers per pointer block */
#define MAX_FILE_BLOCKS   ((uint64_t)NDIRECT + PTRS + (uint64_t)PTRS * PTRS)

#define INODE_SIZE        128
#define INODES_PER_BLOCK  (BLOCK_SIZE / INODE_SIZE)
#define DIRENT_SIZE       64
#define ROOT_INODE        1
#define T_FREE            0
#define T_FILE            1
#define T_DIR             2

#define CACHE_BLOCKS      64                  /* 256 KiB of cache */

struct superblock {
    char     magic[8];
    uint32_t version;
    uint32_t block_size;
    uint32_t start_sector;      /* where block 0 is on the disk */
    uint32_t total_blocks;
    uint32_t inode_count;
    uint32_t inode_bitmap;      /* first block of each area */
    uint32_t block_bitmap;
    uint32_t inode_table;
    uint32_t data_start;
    uint32_t free_blocks;
    uint32_t free_inodes;
    uint32_t state;             /* STATE_CLEAN or STATE_DIRTY */
    uint32_t checksum;          /* of everything above */
} __attribute__((packed));

struct inode {
    uint16_t type;              /* T_FREE, T_FILE or T_DIR */
    uint16_t reserved;
    uint32_t parent;            /* folders: the folder they're in (0 for the root) */
    uint64_t size;              /* in bytes */
    uint32_t direct[NDIRECT];   /* block numbers; 0 = none */
    uint32_t indirect;
    uint32_t dindirect;
    uint32_t pad[2];
} __attribute__((packed));
_Static_assert(sizeof(struct inode) == INODE_SIZE, "an inode must be 128 bytes");

struct dirent {
    uint32_t inode;             /* 0 = unused entry */
    char     name[FS_NAME_MAX];
} __attribute__((packed));
_Static_assert(sizeof(struct dirent) == DIRENT_SIZE, "a directory entry must be 64 bytes");

/* ---------- State ---------- */
struct cblock {
    uint32_t block;
    bool     valid, dirty;
    uint32_t last_use;
    uint8_t *data;
};

static struct cblock cache[CACHE_BLOCKS];
static uint32_t use_clock = 0;
static struct superblock sb;

/* The current folder is kept per thread (each terminal window has its
   own); 0 or anything out of range means the top folder. */
static uint32_t cur_dir(void) {
    uint32_t c = thread_cwd();
    return (c && c < sb.inode_count) ? c : ROOT_INODE;
}
static bool mounted = false;
static bool super_changed = false;      /* free counts changed since the last sync */
static bool unclean_on_disk = false;    /* the superblock on the disk says "dirty" */
static uint32_t block_hint = 0, inode_hint = 0;   /* where to start looking for free ones */
static enum fs_result err = FS_OK;      /* why the last helper failed */
static const char *io_error = "no error";

static uint32_t checksum(const void *p, size_t n) {
    const uint8_t *b = p;
    uint32_t h = 2166136261u;                       /* FNV-1a */
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; }
    return h;
}

static bool io_fail(void) {
    io_error = bdev_error();
    err = FS_ERR_IO;
    return false;
}

/* ---------- Raw block and superblock I/O ---------- */
static uint32_t lba_of(uint32_t block) { return sb.start_sector + block * SECTORS_PER_BLOCK; }

/* Writes the superblock to sector 1, and with `backup` to sector 2 too
   (only done in a clean state, so the backup always describes a
   consistent filesystem). */
static bool write_super_to(bool backup) {
    uint8_t sector[512];
    sb.checksum = 0;
    sb.checksum = checksum(&sb, sizeof(sb));
    memset(sector, 0, sizeof(sector));
    memcpy(sector, &sb, sizeof(sb));
    if (!bdev_write(SUPER_SECTOR, 1, sector)) return io_fail();
    if (backup && !bdev_write(BACKUP_SECTOR, 1, sector)) return io_fail();
    return true;
}
static bool write_super(void) { return write_super_to(false); }

/* Before the first block is written after a clean state, record on the
   disk that it's no longer clean. */
static bool mark_unclean(void) {
    if (unclean_on_disk) return true;
    sb.state = STATE_DIRTY;
    if (!write_super() || !(bdev_flush() || io_fail())) return false;
    unclean_on_disk = true;
    return true;
}

static bool write_block(uint32_t b, const void *data) {
    if (!mark_unclean()) return false;
    return bdev_write(lba_of(b), SECTORS_PER_BLOCK, data) || io_fail();
}

/* ---------- The block cache ----------
   get() returns a block's cached copy, reading it if needed. The pointer
   stays valid only until the next get(): any later get() may reuse that
   memory for another block. So copy what you need, or get() it again. */
static void cache_drop_all(void) {
    for (size_t i = 0; i < CACHE_BLOCKS; i++) cache[i].valid = cache[i].dirty = false;
}

static struct cblock *claim(uint32_t b) {
    struct cblock *victim = NULL;
    for (size_t i = 0; i < CACHE_BLOCKS; i++) {
        struct cblock *c = &cache[i];
        if (c->valid && c->block == b) { c->last_use = ++use_clock; return c; }
        if (!victim || (!c->valid && victim->valid) ||
            (c->valid == victim->valid && c->last_use < victim->last_use))
            victim = c;
    }
    if (victim->valid && victim->dirty && !write_block(victim->block, victim->data)) return NULL;
    victim->valid = false;
    victim->dirty = false;
    victim->block = b;
    victim->last_use = ++use_clock;
    return victim;
}

static struct cblock *get(uint32_t b) {
    if (b >= sb.total_blocks) { io_error = "a block number is out of range"; err = FS_ERR_IO; return NULL; }
    struct cblock *c = claim(b);
    if (!c) return NULL;
    if (!c->valid) {
        if (!bdev_read(lba_of(b), SECTORS_PER_BLOCK, c->data)) { io_fail(); return NULL; }
        c->valid = true;
    }
    return c;
}

/* A freshly allocated block: no need to read what was there before. */
static struct cblock *get_zeroed(uint32_t b) {
    struct cblock *c = claim(b);
    if (!c) return NULL;
    memset(c->data, 0, BLOCK_SIZE);
    c->valid = c->dirty = true;
    return c;
}

/* A freed block's contents don't matter any more: forget them unwritten. */
static void cache_forget(uint32_t b) {
    for (size_t i = 0; i < CACHE_BLOCKS; i++)
        if (cache[i].valid && cache[i].block == b) cache[i].valid = cache[i].dirty = false;
}

/* ---------- Bitmaps ---------- */
static bool test_bit(const uint8_t *map, uint32_t i) { return map[i / 8] & (1u << (i % 8)); }
static void set_bit(uint8_t *map, uint32_t i)        { map[i / 8] |= (uint8_t)(1u << (i % 8)); }

/* Finds a 0 bit, sets it and returns its number; 0 if there's none (bit 0
   is always taken: block 0 holds metadata and inode 0 means "none"). */
static uint32_t bitmap_alloc(uint32_t first, uint32_t nbits, uint32_t *hint) {
    uint32_t blocks = (nbits + BITS_PER_BLOCK - 1) / BITS_PER_BLOCK;
    uint32_t start = (*hint / BITS_PER_BLOCK) % blocks;
    for (uint32_t k = 0; k < blocks; k++) {
        uint32_t mb = (start + k) % blocks;
        struct cblock *c = get(first + mb);
        if (!c) return 0;
        for (uint32_t i = 0; i < BLOCK_SIZE; i++) {
            if (c->data[i] == 0xFF) continue;
            for (uint32_t bit = 0; bit < 8; bit++) {
                if (c->data[i] & (1u << bit)) continue;
                uint32_t idx = mb * BITS_PER_BLOCK + i * 8 + bit;
                if (idx >= nbits) break;        /* can't happen: format sets the spare bits */
                c->data[i] |= (uint8_t)(1u << bit);
                c->dirty = true;
                *hint = idx;
                return idx;
            }
        }
    }
    return 0;
}

static bool bitmap_clear(uint32_t first, uint32_t idx) {
    struct cblock *c = get(first + idx / BITS_PER_BLOCK);
    if (!c) return false;
    uint32_t bit = idx % BITS_PER_BLOCK;
    c->data[bit / 8] &= (uint8_t)~(1u << (bit % 8));
    c->dirty = true;
    return true;
}

/* A new block, filled with zeros. 0 if the disk is full (err says why). */
static uint32_t alloc_block(void) {
    if (sb.free_blocks == 0) { err = FS_ERR_NO_SPACE; return 0; }
    uint32_t b = bitmap_alloc(sb.block_bitmap, sb.total_blocks, &block_hint);
    if (!b) { if (err != FS_ERR_IO) err = FS_ERR_NO_SPACE; return 0; }
    sb.free_blocks--;
    super_changed = true;
    if (!get_zeroed(b)) return 0;
    return b;
}

static void free_block(uint32_t b) {
    if (b < sb.data_start || b >= sb.total_blocks) return;
    cache_forget(b);
    if (bitmap_clear(sb.block_bitmap, b)) { sb.free_blocks++; super_changed = true; }
}

/* ---------- Inodes ---------- */
static bool iget(uint32_t ino, struct inode *out) {
    if (ino == 0 || ino >= sb.inode_count) { io_error = "bad file number"; err = FS_ERR_IO; return false; }
    struct cblock *c = get(sb.inode_table + ino / INODES_PER_BLOCK);
    if (!c) return false;
    memcpy(out, c->data + (ino % INODES_PER_BLOCK) * INODE_SIZE, INODE_SIZE);
    return true;
}

static bool iput(uint32_t ino, const struct inode *in) {
    struct cblock *c = get(sb.inode_table + ino / INODES_PER_BLOCK);
    if (!c) return false;
    memcpy(c->data + (ino % INODES_PER_BLOCK) * INODE_SIZE, in, INODE_SIZE);
    c->dirty = true;
    return true;
}

static uint32_t alloc_inode(uint16_t type) {
    if (sb.free_inodes == 0) { err = FS_ERR_NO_FILES; return 0; }
    uint32_t ino = bitmap_alloc(sb.inode_bitmap, sb.inode_count, &inode_hint);
    if (!ino) { if (err != FS_ERR_IO) err = FS_ERR_NO_FILES; return 0; }
    sb.free_inodes--;
    super_changed = true;
    struct inode in;
    memset(&in, 0, sizeof(in));
    in.type = type;
    return iput(ino, &in) ? ino : 0;
}

static void free_inode(uint32_t ino) {
    struct inode in;
    memset(&in, 0, sizeof(in));
    iput(ino, &in);
    if (bitmap_clear(sb.inode_bitmap, ino)) { sb.free_inodes++; super_changed = true; }
}

/* ---------- From file positions to disk blocks ---------- */

/* Entry i of pointer block `table`. With alloc, fills in a missing one. */
static bool table_entry(uint32_t table, uint32_t i, bool alloc, uint32_t *out) {
    struct cblock *c = get(table);
    if (!c) return false;
    uint32_t v = ((uint32_t *)c->data)[i];
    if (!v && alloc) {
        v = alloc_block();
        if (!v) return false;
        c = get(table);                   /* allocating may have reused c's memory */
        if (!c) return false;
        ((uint32_t *)c->data)[i] = v;
        c->dirty = true;
    }
    *out = v;
    return true;
}

/* Which disk block holds block n of the file? *out = 0 means none yet.
   With alloc, missing blocks (and pointer blocks on the way) are made;
   the caller must then save the inode. */
static bool bmap(struct inode *ip, uint64_t n, bool alloc, uint32_t *out) {
    *out = 0;
    if (n < NDIRECT) {
        if (!ip->direct[n] && alloc && !(ip->direct[n] = alloc_block())) return false;
        *out = ip->direct[n];
        return true;
    }
    n -= NDIRECT;
    if (n < PTRS) {
        if (!ip->indirect) {
            if (!alloc) return true;
            if (!(ip->indirect = alloc_block())) return false;
        }
        return table_entry(ip->indirect, (uint32_t)n, alloc, out);
    }
    n -= PTRS;
    if (n >= (uint64_t)PTRS * PTRS) { err = FS_ERR_TOO_BIG; return false; }
    if (!ip->dindirect) {
        if (!alloc) return true;
        if (!(ip->dindirect = alloc_block())) return false;
    }
    uint32_t mid;
    if (!table_entry(ip->dindirect, (uint32_t)(n / PTRS), alloc, &mid)) return false;
    if (!mid) return true;
    return table_entry(mid, (uint32_t)(n % PTRS), alloc, out);
}

/* Frees a pointer block and everything it points to. depth 1: its
   entries are data blocks; depth 2: they're pointer blocks. The entries
   are copied out first, since freeing uses the cache. */
static uint32_t ptr_copy[2][PTRS];

static void free_table(uint32_t table, int depth) {
    struct cblock *c = get(table);
    if (c) {
        uint32_t *copy = ptr_copy[depth - 1];
        memcpy(copy, c->data, BLOCK_SIZE);
        for (uint32_t i = 0; i < PTRS; i++) {
            if (!copy[i]) continue;
            if (depth == 2) free_table(copy[i], 1);
            else free_block(copy[i]);
        }
    }
    free_block(table);
}

static void truncate(struct inode *ip) {
    for (int i = 0; i < NDIRECT; i++) { free_block(ip->direct[i]); ip->direct[i] = 0; }
    if (ip->indirect)  { free_table(ip->indirect, 1);  ip->indirect = 0; }
    if (ip->dindirect) { free_table(ip->dindirect, 2); ip->dindirect = 0; }
    ip->size = 0;
}

static uint64_t blocks_for(uint64_t bytes) { return (bytes + BLOCK_SIZE - 1) / BLOCK_SIZE; }

/* Blocks needed to grow a file from `from` to `to` bytes, counting a
   generous allowance for pointer blocks. */
static uint64_t blocks_to_grow(uint64_t from, uint64_t to) {
    uint64_t have = blocks_for(from), want = blocks_for(to);
    if (want <= have) return 0;
    uint64_t extra = want - have;
    return extra + extra / PTRS + 3;
}

/* ---------- Reading and writing file contents ---------- */
static enum fs_result inode_read(const struct inode *ip, uint64_t off, void *buf, size_t len, size_t *got) {
    *got = 0;
    if (off >= ip->size) return FS_OK;
    if (len > ip->size - off) len = (size_t)(ip->size - off);
    struct inode copy = *ip;
    uint8_t *dst = buf;
    while (len > 0) {
        uint32_t o = (uint32_t)(off % BLOCK_SIZE);
        size_t chunk = BLOCK_SIZE - o < len ? BLOCK_SIZE - o : len;
        uint32_t b;
        if (!bmap(&copy, off / BLOCK_SIZE, false, &b)) return err;
        if (b == 0) memset(dst, 0, chunk);           /* a hole: reads as zeros */
        else {
            struct cblock *c = get(b);
            if (!c) return err;
            memcpy(dst, c->data + o, chunk);
        }
        dst += chunk; off += chunk; len -= chunk; *got += chunk;
    }
    return FS_OK;
}

/* Writes and saves the inode. If the disk fills up halfway, what was
   written stays (and the size says so). */
static enum fs_result inode_write(uint32_t ino, struct inode *ip, uint64_t off, const void *buf, size_t len) {
    uint64_t end = off + len;
    if (blocks_for(end) > MAX_FILE_BLOCKS) return FS_ERR_TOO_BIG;
    if (blocks_to_grow(ip->size, end) > sb.free_blocks) return FS_ERR_NO_SPACE;

    const uint8_t *src = buf;
    enum fs_result r = FS_OK;
    while (len > 0) {
        uint32_t o = (uint32_t)(off % BLOCK_SIZE);
        size_t chunk = BLOCK_SIZE - o < len ? BLOCK_SIZE - o : len;
        uint32_t b;
        if (!bmap(ip, off / BLOCK_SIZE, true, &b)) { r = err; break; }
        struct cblock *c = get(b);
        if (!c) { r = err; break; }
        memcpy(c->data + o, src, chunk);
        c->dirty = true;
        src += chunk; off += chunk; len -= chunk;
        if (off > ip->size) ip->size = off;
    }
    if (!iput(ino, ip) && r == FS_OK) r = err;
    return r;
}

/* ---------- Directories ---------- */
static bool valid_name(const char *name) {
    size_t len = strlen(name);
    if (len == 0 || len >= FS_NAME_MAX) return false;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return false;
    if (strcmp(name, "...") == 0) return false;   /* (Ed9 V3.1) "/..." means "too deep to show" */
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        if (c <= ' ' || c > '~' || c == '/') return false;  /* printable, no spaces or '/' */
    }
    return true;
}

static bool dir_entry(const struct inode *dir, uint64_t slot, struct dirent *e) {
    size_t got;
    if (inode_read(dir, slot * DIRENT_SIZE, e, DIRENT_SIZE, &got) != FS_OK) return false;
    if (got != DIRENT_SIZE) { e->inode = 0; return true; }
    e->name[FS_NAME_MAX - 1] = '\0';
    return true;
}

/* Finds `name` in the folder. *ino = 0 if it isn't there. */
static bool dir_find(uint32_t dir_ino, const char *name, uint32_t *ino, uint64_t *slot) {
    struct inode dir;
    if (!iget(dir_ino, &dir)) return false;
    *ino = 0;
    uint64_t entries = dir.size / DIRENT_SIZE;
    for (uint64_t s = 0; s < entries; s++) {
        struct dirent e;
        if (!dir_entry(&dir, s, &e)) return false;
        if (e.inode && strcmp(e.name, name) == 0) { *ino = e.inode; if (slot) *slot = s; return true; }
    }
    return true;
}

/* The name a folder entry gives to `ino` (for showing the current path). */
static bool dir_name_of(uint32_t dir_ino, uint32_t ino, char name[FS_NAME_MAX]) {
    struct inode dir;
    if (!iget(dir_ino, &dir)) return false;
    uint64_t entries = dir.size / DIRENT_SIZE;
    for (uint64_t s = 0; s < entries; s++) {
        struct dirent e;
        if (!dir_entry(&dir, s, &e)) return false;
        if (e.inode == ino) { memcpy(name, e.name, FS_NAME_MAX); return true; }
    }
    return false;
}

static bool dir_is_empty(uint32_t dir_ino, bool *empty) {
    struct inode dir;
    if (!iget(dir_ino, &dir)) return false;
    *empty = true;
    for (uint64_t s = 0; s < dir.size / DIRENT_SIZE; s++) {
        struct dirent e;
        if (!dir_entry(&dir, s, &e)) return false;
        if (e.inode) { *empty = false; break; }
    }
    return true;
}

static enum fs_result dir_put(uint32_t dir_ino, uint64_t slot, uint32_t ino, const char *name) {
    struct inode dir;
    if (!iget(dir_ino, &dir)) return err;
    struct dirent e;
    memset(&e, 0, sizeof(e));
    e.inode = ino;
    if (name) memcpy(e.name, name, strlen(name) + 1);
    return inode_write(dir_ino, &dir, slot * DIRENT_SIZE, &e, DIRENT_SIZE);
}

/* Adds an entry, reusing a free slot if there is one. */
static enum fs_result dir_add(uint32_t dir_ino, const char *name, uint32_t ino) {
    struct inode dir;
    if (!iget(dir_ino, &dir)) return err;
    uint64_t entries = dir.size / DIRENT_SIZE, slot = entries;
    for (uint64_t s = 0; s < entries; s++) {
        struct dirent e;
        if (!dir_entry(&dir, s, &e)) return err;
        if (!e.inode) { slot = s; break; }
    }
    return dir_put(dir_ino, slot, ino, name);
}

static uint32_t parent_of(uint32_t dir_ino, const struct inode *dir) {
    if (dir_ino == ROOT_INODE || dir->parent == 0 || dir->parent >= sb.inode_count) return ROOT_INODE;
    return dir->parent;
}

/* ---------- Paths ----------
   Follows `path` one name at a time, from the root if it starts with '/',
   otherwise from the current folder. "." is the folder itself and ".." its
   parent. With want_parent, it stops before the last name, returning the
   folder that should hold it and copying the name into `last`. */
static enum fs_result walk(const char *path, bool want_parent, uint32_t *out, char last[FS_NAME_MAX]) {
    if (!mounted) return FS_ERR_NOT_READY;
    if (strlen(path) >= FS_PATH_MAX) return FS_ERR_BAD_NAME;
    uint32_t cur = path[0] == '/' ? ROOT_INODE : cur_dir();
    const char *p = path;
    char part[FS_NAME_MAX];
    for (;;) {
        while (*p == '/') p++;
        if (*p == '\0') break;
        size_t n = 0;
        while (p[n] && p[n] != '/') n++;
        if (n >= FS_NAME_MAX) return FS_ERR_BAD_NAME;
        memcpy(part, p, n);
        part[n] = '\0';
        p += n;
        const char *q = p;
        while (*q == '/') q++;

        struct inode dir;
        if (!iget(cur, &dir)) return err;
        if (dir.type != T_DIR) return FS_ERR_NOT_DIR;

        if (*q == '\0' && want_parent) {          /* the last name */
            if (!valid_name(part)) return FS_ERR_BAD_NAME;
            memcpy(last, part, n + 1);
            *out = cur;
            return FS_OK;
        }
        if (strcmp(part, ".") == 0) continue;
        if (strcmp(part, "..") == 0) { cur = parent_of(cur, &dir); continue; }
        uint32_t next;
        if (!dir_find(cur, part, &next, NULL)) return err;
        if (!next) return FS_ERR_NOT_FOUND;
        cur = next;
    }
    if (want_parent) return FS_ERR_BAD_NAME;      /* no last name, like "/" or ".." */
    *out = cur;
    return FS_OK;
}

/* Finds the last name of `path` in its folder. *ino = 0 if it's not there. */
static enum fs_result locate(const char *path, uint32_t *dir, char last[FS_NAME_MAX],
                             uint32_t *ino, uint64_t *slot) {
    enum fs_result r = walk(path, true, dir, last);
    if (r != FS_OK) return r;
    return dir_find(*dir, last, ino, slot) ? FS_OK : err;
}

/* Follows the whole path, which must lead to something of `type`. */
static enum fs_result open_path(const char *path, uint16_t type, uint32_t *ino, struct inode *in) {
    enum fs_result r = walk(path, false, ino, NULL);
    if (r != FS_OK) return r;
    if (!iget(*ino, in)) return err;
    if (in->type != type) return type == T_DIR ? FS_ERR_NOT_DIR : FS_ERR_IS_DIR;
    return FS_OK;
}

/* ---------- Public: files ---------- */

/* Makes something new and empty in folder `dir`. */
static enum fs_result create(uint32_t dir, const char *name, uint16_t type, uint32_t *ino_out) {
    uint32_t ino = alloc_inode(type);
    if (!ino) return err;
    if (type == T_DIR) {
        struct inode in;
        if (!iget(ino, &in)) return err;
        in.parent = dir;
        if (!iput(ino, &in)) return err;
    }
    enum fs_result r = dir_add(dir, name, ino);
    if (r != FS_OK) { free_inode(ino); return r; }
    *ino_out = ino;
    return FS_OK;
}

static enum fs_result fs_write_unlocked(const char *path, const void *data, size_t len) {
    uint32_t dir, ino;
    char name[FS_NAME_MAX];
    enum fs_result r = locate(path, &dir, name, &ino, NULL);
    if (r != FS_OK) return r;
    struct inode in;
    if (ino) {
        if (!iget(ino, &in)) return err;
        if (in.type != T_FILE) return FS_ERR_IS_DIR;
        /* Check for room first, counting the space the old contents free up,
           so a failed write doesn't destroy the old file. */
        if (blocks_to_grow(0, len) > sb.free_blocks + blocks_for(in.size)) return FS_ERR_NO_SPACE;
        truncate(&in);
    } else {
        if (blocks_to_grow(0, len) > sb.free_blocks) return FS_ERR_NO_SPACE;
        if ((r = create(dir, name, T_FILE, &ino)) != FS_OK) return r;
        if (!iget(ino, &in)) return err;
    }
    return inode_write(ino, &in, 0, data, len);
}

static enum fs_result fs_append_unlocked(const char *path, const void *data, size_t len) {
    uint32_t ino;
    struct inode in;
    enum fs_result r = open_path(path, T_FILE, &ino, &in);
    if (r == FS_ERR_NOT_FOUND) return fs_write(path, data, len);
    if (r != FS_OK) return r;
    return inode_write(ino, &in, in.size, data, len);
}

/* (Ed9 V4) Writing in the middle of a file, for programs that seek. */
static enum fs_result fs_write_at_unlocked(const char *path, uint64_t offset, const void *data, size_t len) {
    uint32_t ino;
    struct inode in;
    enum fs_result r = open_path(path, T_FILE, &ino, &in);
    if (r == FS_ERR_NOT_FOUND) {
        uint32_t dir;
        char name[FS_NAME_MAX];
        if ((r = locate(path, &dir, name, &ino, NULL)) != FS_OK) return r;
        if ((r = create(dir, name, T_FILE, &ino)) != FS_OK) return r;
        if (!iget(ino, &in)) return err;
    } else if (r != FS_OK) return r;
    if (offset > MAX_FILE_BLOCKS * BLOCK_SIZE) return FS_ERR_TOO_BIG;
    if (len == 0) {                                  /* (nothing to write: just make sure it's there) */
        if (offset > in.size) { in.size = offset; if (!iput(ino, &in)) return err; }
        return FS_OK;
    }
    return inode_write(ino, &in, offset, data, len);
}

/* Entry i of pointer block `table`, taken out of it (0 if none). */
static uint32_t table_take(uint32_t table, uint32_t i) {
    struct cblock *c = get(table);
    if (!c) return 0;
    uint32_t v = ((uint32_t *)c->data)[i];
    if (v) { ((uint32_t *)c->data)[i] = 0; c->dirty = true; }
    return v;
}

/* (Ed9 V4) Cuts a file to `size` bytes, or grows it (the new part reads
   as zeros). Blocks past the end are freed; the rest of the last kept
   block is cleared, so growing it again later shows zeros, never what
   was cut off. */
static enum fs_result fs_truncate_unlocked(const char *path, uint64_t size) {
    uint32_t ino;
    struct inode in;
    enum fs_result r = open_path(path, T_FILE, &ino, &in);
    if (r != FS_OK) return r;
    if (blocks_for(size) > MAX_FILE_BLOCKS) return FS_ERR_TOO_BIG;
    if (size >= in.size) { in.size = size; return iput(ino, &in) ? FS_OK : err; }
    if (size == 0) { truncate(&in); return iput(ino, &in) ? FS_OK : err; }

    uint64_t keep = blocks_for(size), had = blocks_for(in.size);
    if (size % BLOCK_SIZE) {                         /* clear the tail of the last kept block */
        uint32_t b;
        if (!bmap(&in, keep - 1, false, &b)) return err;
        if (b) {
            struct cblock *c = get(b);
            if (!c) return err;
            uint32_t o = (uint32_t)(size % BLOCK_SIZE);
            memset(c->data + o, 0, BLOCK_SIZE - o);
            c->dirty = true;
        }
    }
    for (uint64_t n = keep; n < had; n++) {          /* free the blocks past the end */
        uint32_t v = 0;
        if (n < NDIRECT) { v = in.direct[n]; in.direct[n] = 0; }
        else if (n < NDIRECT + PTRS) { if (in.indirect) v = table_take(in.indirect, (uint32_t)(n - NDIRECT)); }
        else if (in.dindirect) {
            uint64_t m = n - NDIRECT - PTRS;
            struct cblock *c = get(in.dindirect);
            if (!c) return err;
            uint32_t mid = ((uint32_t *)c->data)[m / PTRS];
            if (mid) v = table_take(mid, (uint32_t)(m % PTRS));
        }
        if (v) free_block(v);
    }
    /* Pointer blocks with nothing left in them go too. */
    if (keep <= NDIRECT && in.indirect) { free_table(in.indirect, 1); in.indirect = 0; }
    if (in.dindirect) {
        if (keep <= NDIRECT + PTRS) { free_table(in.dindirect, 2); in.dindirect = 0; }
        else {
            uint64_t first_free = (keep - NDIRECT - PTRS + PTRS - 1) / PTRS;   /* mid tables wholly past the end */
            for (uint64_t t = first_free; t < PTRS; t++) {
                uint32_t mid = table_take(in.dindirect, (uint32_t)t);
                if (mid) free_table(mid, 1);
            }
        }
    }
    in.size = size;
    return iput(ino, &in) ? FS_OK : err;
}

static enum fs_result fs_read_unlocked(const char *path, uint64_t offset, void *buf, size_t len, size_t *got) {
    uint32_t ino;
    struct inode in;
    *got = 0;
    enum fs_result r = open_path(path, T_FILE, &ino, &in);
    if (r != FS_OK) return r;
    return inode_read(&in, offset, buf, len, got);
}

static enum fs_result fs_stat_unlocked(const char *path, struct fs_stat *st) {
    uint32_t ino;
    enum fs_result r = walk(path, false, &ino, NULL);
    if (r != FS_OK) return r;
    struct inode in;
    if (!iget(ino, &in)) return err;
    st->is_dir = in.type == T_DIR;
    st->size = in.size;
    return FS_OK;
}

static enum fs_result fs_size_unlocked(const char *path, uint64_t *size) {
    struct fs_stat st = { false, 0 };
    enum fs_result r = fs_stat(path, &st);
    if (r != FS_OK) return r;
    if (st.is_dir) return FS_ERR_IS_DIR;
    *size = st.size;
    return FS_OK;
}

static enum fs_result fs_delete_unlocked(const char *path) {
    uint32_t dir, ino;
    uint64_t slot;
    char name[FS_NAME_MAX];
    enum fs_result r = locate(path, &dir, name, &ino, &slot);
    if (r != FS_OK) return r;
    if (!ino) return FS_ERR_NOT_FOUND;
    struct inode in;
    if (!iget(ino, &in)) return err;
    if (in.type != T_FILE) return FS_ERR_IS_DIR;
    /* Remove the name first, then the file: after a crash in between, the
       check finds a file with no name and frees it. */
    if ((r = dir_put(dir, slot, 0, NULL)) != FS_OK) return r;
    truncate(&in);
    free_inode(ino);
    return FS_OK;
}

static enum fs_result fs_mkdir_unlocked(const char *path) {
    uint32_t dir, ino;
    char name[FS_NAME_MAX];
    enum fs_result r = locate(path, &dir, name, &ino, NULL);
    if (r != FS_OK) return r;
    if (ino) return FS_ERR_EXISTS;
    if (sb.free_blocks < 2) return FS_ERR_NO_SPACE;
    return create(dir, name, T_DIR, &ino);
}

static enum fs_result fs_rmdir_unlocked(const char *path) {
    uint32_t dir, ino;
    uint64_t slot;
    char name[FS_NAME_MAX];
    enum fs_result r = locate(path, &dir, name, &ino, &slot);
    if (r != FS_OK) return r;
    if (!ino) return FS_ERR_NOT_FOUND;
    struct inode in;
    if (!iget(ino, &in)) return err;
    if (in.type != T_DIR) return FS_ERR_NOT_DIR;
    if (ino == cur_dir() || thread_cwd_in_use(ino)) return FS_ERR_BUSY;   /* someone is in it */
    bool empty;
    if (!dir_is_empty(ino, &empty)) return err;
    if (!empty) return FS_ERR_NOT_EMPTY;
    if ((r = dir_put(dir, slot, 0, NULL)) != FS_OK) return r;
    truncate(&in);
    free_inode(ino);
    return FS_OK;
}

/* Renames and/or moves. If `new_path` is an existing folder, the item
   goes inside it under its current name (like "move into"). */
static enum fs_result fs_rename_unlocked(const char *old_path, const char *new_path) {
    uint32_t from_dir, ino;
    uint64_t from_slot;
    char name[FS_NAME_MAX];
    enum fs_result r = locate(old_path, &from_dir, name, &ino, &from_slot);
    if (r != FS_OK) return r;
    if (!ino) return FS_ERR_NOT_FOUND;
    struct inode moving;
    if (!iget(ino, &moving)) return err;

    uint32_t to_dir, target;
    char new_name[FS_NAME_MAX];
    struct fs_stat st = { false, 0 };
    if (fs_stat(new_path, &st) == FS_OK && st.is_dir) {
        if ((r = walk(new_path, false, &to_dir, NULL)) != FS_OK) return r;
        memcpy(new_name, name, FS_NAME_MAX);
    } else {
        if ((r = walk(new_path, true, &to_dir, new_name)) != FS_OK) return r;
    }
    if (!dir_find(to_dir, new_name, &target, NULL)) return err;
    if (target == ino) return FS_OK;                  /* already there */
    if (target) return FS_ERR_EXISTS;

    if (moving.type == T_DIR) {
        /* A folder can't go inside itself: walk up from the destination. */
        uint32_t d = to_dir;
        for (int depth = 0; depth < 1000; depth++) {
            if (d == ino) return FS_ERR_LOOP;
            if (d == ROOT_INODE) break;
            struct inode di;
            if (!iget(d, &di)) return err;
            d = parent_of(d, &di);
        }
    }

    if (to_dir == from_dir) return dir_put(from_dir, from_slot, ino, new_name);

    /* Add the new name before removing the old one: a crash in between
       leaves two names, which the check fixes, rather than none. */
    if ((r = dir_add(to_dir, new_name, ino)) != FS_OK) return r;
    if ((r = dir_put(from_dir, from_slot, 0, NULL)) != FS_OK) return r;
    if (moving.type == T_DIR) {
        if (!iget(ino, &moving)) return err;
        moving.parent = to_dir;
        if (!iput(ino, &moving)) return err;
    }
    return FS_OK;
}

static enum fs_result fs_chdir_unlocked(const char *path) {
    uint32_t ino;
    struct inode in;
    enum fs_result r = open_path(path, T_DIR, &ino, &in);
    if (r == FS_OK) thread_set_cwd(ino);
    return r;
}

/* Builds the current folder's path by walking up through the parents. */
static void fs_cwd_unlocked(char *out, size_t max) {
    char names[16][FS_NAME_MAX];
    int depth = 0;
    uint32_t d = cur_dir();
    bool truncated = false;
    while (mounted && d != ROOT_INODE) {
        struct inode in;
        if (!iget(d, &in)) break;
        uint32_t parent = parent_of(d, &in);
        if (depth == 16) { truncated = true; break; }
        if (!dir_name_of(parent, d, names[depth])) break;
        depth++;
        d = parent;
    }
    size_t n = 0, all = 2;                         /* (Ed10 V10) too long to fit counts as too deep: "/..." at the start says so */
    for (int i = 0; i < depth; i++) all += 1 + strlen(names[i]);
    if (all > max) truncated = true;
    if (truncated && max > 4) { memcpy(out, "/...", 4); n = 4; }
    if (depth == 0 && !truncated && max > 1) out[n++] = '/';
    for (int i = depth - 1; i >= 0; i--) {
        size_t len = strlen(names[i]);
        if (n + 1 + len + 1 > max) break;
        out[n++] = '/';
        memcpy(out + n, names[i], len);
        n += len;
    }
    out[n < max ? n : max - 1] = '\0';
}

static bool fs_list_unlocked(const char *path, size_t *cursor, struct fs_entry *entry) {
    uint32_t ino;
    struct inode dir;
    if (open_path(path && *path ? path : ".", T_DIR, &ino, &dir) != FS_OK) return false;
    uint64_t entries = dir.size / DIRENT_SIZE;
    while (*cursor < entries) {
        struct dirent e;
        if (!dir_entry(&dir, (*cursor)++, &e)) return false;
        if (!e.inode) continue;
        struct inode in;
        if (!iget(e.inode, &in)) return false;
        memcpy(entry->name, e.name, FS_NAME_MAX);
        entry->size = in.size;
        entry->is_dir = in.type == T_DIR;
        return true;
    }
    return false;
}

/* ---------- Public: syncing ---------- */
static bool fs_has_changes_unlocked(void) {
    if (!mounted) return false;
    if (super_changed) return true;
    for (size_t i = 0; i < CACHE_BLOCKS; i++) if (cache[i].valid && cache[i].dirty) return true;
    return false;
}

static enum fs_result fs_sync_unlocked(void) {
    if (!mounted) return FS_ERR_NOT_READY;
    if (!fs_has_changes()) return FS_OK;
    /* Pass 0: contents and directories. 1: the file table. 2: the bitmaps.
       Each pass is flushed to the disk before the next starts. */
    for (int pass = 0; pass < 3; pass++) {
        for (size_t i = 0; i < CACHE_BLOCKS; i++) {
            struct cblock *c = &cache[i];
            if (!c->valid || !c->dirty) continue;
            int group = c->block >= sb.data_start ? 0 : c->block >= sb.inode_table ? 1 : 2;
            if (group != pass) continue;
            if (!write_block(c->block, c->data)) return err;
            c->dirty = false;
        }
        if (!bdev_flush()) return io_fail(), err;
    }
    sb.state = STATE_CLEAN;
    if (!write_super_to(true) || !bdev_flush()) return io_fail(), err;
    unclean_on_disk = false;
    super_changed = false;
    return FS_OK;
}

/* ---------- Formatting ---------- */
static bool layout(uint32_t start, uint32_t dev_sectors, struct superblock *s) {
    if (dev_sectors <= start) return false;
    uint32_t total = (dev_sectors - start) / SECTORS_PER_BLOCK;
    uint32_t inodes = total / 4;                        /* one file per 16 KiB of disk... */
    if (inodes < 64) inodes = 64;
    if (inodes > 65536) inodes = 65536;                 /* ...up to 65536 files */
    inodes = (inodes + INODES_PER_BLOCK - 1) / INODES_PER_BLOCK * INODES_PER_BLOCK;

    memset(s, 0, sizeof(*s));
    memcpy(s->magic, MAGIC, 8);
    s->version      = VERSION;
    s->block_size   = BLOCK_SIZE;
    s->start_sector = start;
    s->total_blocks = total;
    s->inode_count  = inodes;
    s->inode_bitmap = 0;
    s->block_bitmap = s->inode_bitmap + (inodes + BITS_PER_BLOCK - 1) / BITS_PER_BLOCK;
    s->inode_table  = s->block_bitmap + (total + BITS_PER_BLOCK - 1) / BITS_PER_BLOCK;
    s->data_start   = s->inode_table + inodes / INODES_PER_BLOCK;
    if (s->data_start + 16 > total) return false;       /* too small to be useful */
    s->free_blocks  = total - s->data_start;
    s->free_inodes  = inodes - 2;                       /* inode 0 is "none", 1 is the root */
    s->state        = STATE_CLEAN;
    return true;
}

static uint8_t scratch[BLOCK_SIZE];

/* Writes a bitmap area: bits below `used_below` and at or above `nbits` set. */
static bool write_bitmap(const struct superblock *s, uint32_t first, uint32_t nbits, uint32_t used_below) {
    uint32_t blocks = (nbits + BITS_PER_BLOCK - 1) / BITS_PER_BLOCK;
    for (uint32_t mb = 0; mb < blocks; mb++) {
        memset(scratch, 0, BLOCK_SIZE);
        for (uint32_t bit = 0; bit < BITS_PER_BLOCK; bit++) {
            uint32_t idx = mb * BITS_PER_BLOCK + bit;
            if (idx < used_below || idx >= nbits) set_bit(scratch, bit);
        }
        if (!bdev_write(s->start_sector + (first + mb) * SECTORS_PER_BLOCK, SECTORS_PER_BLOCK, scratch))
            return io_fail();
    }
    return true;
}

/* Lays out an empty filesystem. With write_superblock false, the new
   superblock is only written by the next fs_sync(), so until then the
   disk still describes whatever was there before (used when converting). */
static enum fs_result format_at(uint32_t start, bool write_superblock) {
    struct superblock s;
    if (!layout(start, bdev_sectors(), &s)) return FS_ERR_NO_SPACE;
    mounted = false;
    cache_drop_all();

    if (!write_bitmap(&s, s.inode_bitmap, s.inode_count, 2)) return err;
    if (!write_bitmap(&s, s.block_bitmap, s.total_blocks, s.data_start)) return err;

    /* The first block of the file table, holding the empty root directory.
       The rest of the table needn't be cleared: an inode is only looked at
       if its bit is set, and it's cleared when it's handed out. */
    memset(scratch, 0, BLOCK_SIZE);
    struct inode root;
    memset(&root, 0, sizeof(root));
    root.type = T_DIR;
    memcpy(scratch + ROOT_INODE * INODE_SIZE, &root, INODE_SIZE);
    if (!bdev_write(s.start_sector + s.inode_table * SECTORS_PER_BLOCK, SECTORS_PER_BLOCK, scratch))
        return io_fail(), err;

    sb = s;
    block_hint = inode_hint = 0;
    thread_reset_all_cwd();
    super_changed = false;
    mounted = true;
    if (write_superblock) {
        if (!bdev_flush() || !write_super_to(true) || !bdev_flush()) return io_fail(), err;
        unclean_on_disk = false;
    } else {
        unclean_on_disk = true;       /* don't touch sector 1 until fs_sync */
        super_changed = true;         /* so fs_sync writes it */
    }
    return FS_OK;
}

static enum fs_result fs_format_unlocked(void) {
    if (!bdev_is_open()) return FS_ERR_NOT_READY;
    return format_at(bdev_persistent() ? DISK_START : RAM_START, true);
}

/* ---------- Checking and repairing ---------- */
static uint8_t *seen_blocks;    /* one bit per block: claimed by a file (or metadata) */
static uint8_t *named;          /* one bit per inode: some directory entry names it */

/* Marks a block as used by a file; false if it's out of range or taken. */
static bool claim_block(uint32_t b) {
    if (b < sb.data_start || b >= sb.total_blocks || test_bit(seen_blocks, b)) return false;
    set_bit(seen_blocks, b);
    return true;
}

static bool check_table(uint32_t table, int depth, uint32_t *fixed) {
    for (uint32_t i = 0; i < PTRS; i++) {
        struct cblock *c = get(table);
        if (!c) return false;
        uint32_t v = ((uint32_t *)c->data)[i];
        if (!v) continue;
        if (!claim_block(v)) {
            ((uint32_t *)c->data)[i] = 0;          /* bad or shared: drop it */
            c->dirty = true;
            (*fixed)++;
            continue;
        }
        if (depth == 2 && !check_table(v, 1, fixed)) return false;
    }
    return true;
}

/* Claims every block of a file, dropping pointers that are invalid. */
static bool check_inode(uint32_t ino, uint32_t *fixed) {
    struct inode in;
    if (!iget(ino, &in)) return false;
    uint32_t before = *fixed;
    for (int i = 0; i < NDIRECT; i++)
        if (in.direct[i] && !claim_block(in.direct[i])) { in.direct[i] = 0; (*fixed)++; }
    if (in.indirect) {
        if (!claim_block(in.indirect)) { in.indirect = 0; (*fixed)++; }
        else if (!check_table(in.indirect, 1, fixed)) return false;
    }
    if (in.dindirect) {
        if (!claim_block(in.dindirect)) { in.dindirect = 0; (*fixed)++; }
        else if (!check_table(in.dindirect, 2, fixed)) return false;
    }
    if (in.size > MAX_FILE_BLOCKS * BLOCK_SIZE) { in.size = 0; (*fixed)++; }
    if (*fixed != before) return iput(ino, &in);
    return true;
}

/* Makes the bitmap on the disk match `want` (bits >= nbits always set). */
static bool fix_bitmap(uint32_t first, uint32_t nbits, const uint8_t *want, uint32_t *free_out, uint32_t *fixed) {
    uint32_t blocks = (nbits + BITS_PER_BLOCK - 1) / BITS_PER_BLOCK, free = 0;
    for (uint32_t mb = 0; mb < blocks; mb++) {
        memset(scratch, 0, BLOCK_SIZE);
        for (uint32_t bit = 0; bit < BITS_PER_BLOCK; bit++) {
            uint32_t idx = mb * BITS_PER_BLOCK + bit;
            if (idx >= nbits || test_bit(want, idx)) set_bit(scratch, bit);
            else free++;
        }
        struct cblock *c = get(first + mb);
        if (!c) return false;
        if (memcmp(c->data, scratch, BLOCK_SIZE) != 0) {
            memcpy(c->data, scratch, BLOCK_SIZE);
            c->dirty = true;
            (*fixed)++;
        }
    }
    *free_out = free;
    return true;
}

static enum fs_result fs_check_unlocked(uint32_t *fixed) {
    *fixed = 0;
    if (!mounted) return FS_ERR_NOT_READY;
    /* Check what's really on the disk, not the copies in the cache. */
    enum fs_result saved = fs_sync();
    if (saved != FS_OK) return saved;
    cache_drop_all();

    uint32_t bpages = (sb.total_blocks / 8 + PAGE_SIZE) / PAGE_SIZE;
    uint32_t ipages = (sb.inode_count / 8 + PAGE_SIZE) / PAGE_SIZE;
    uint32_t spages = (sb.inode_count * 4 + PAGE_SIZE - 1) / PAGE_SIZE;
    uint32_t baddr = pmm_alloc_pages(bpages), iaddr = pmm_alloc_pages(ipages);
    uint32_t saddr = pmm_alloc_pages(spages);
    if (!baddr || !iaddr || !saddr) {
        if (baddr) pmm_free_pages(baddr, bpages);
        if (iaddr) pmm_free_pages(iaddr, ipages);
        if (saddr) pmm_free_pages(saddr, spages);
        io_error = "not enough memory to check the disk";
        return FS_ERR_IO;
    }
    seen_blocks = (uint8_t *)(uintptr_t)baddr;
    named = (uint8_t *)(uintptr_t)iaddr;
    memset(seen_blocks, 0, (size_t)bpages * PAGE_SIZE);
    memset(named, 0, (size_t)ipages * PAGE_SIZE);

    enum fs_result r = FS_ERR_IO;
    for (uint32_t b = 0; b < sb.data_start; b++) set_bit(seen_blocks, b);
    set_bit(named, 0);
    set_bit(named, ROOT_INODE);

    /* 1. The root directory must exist; claim its blocks. */
    struct inode root;
    if (!iget(ROOT_INODE, &root)) goto done;
    if (root.type != T_DIR) {
        memset(&root, 0, sizeof(root));
        root.type = T_DIR;
        if (!iput(ROOT_INODE, &root)) goto done;
        (*fixed)++;
    }
    if (!check_inode(ROOT_INODE, fixed)) goto done;

    /* 2. Walk the folder tree from the root. Every name must lead to a file
          or folder in use, nothing may have two names, and each folder must
          know its parent. Whatever is reached has its blocks claimed;
          anything never reached (left by a crash) isn't, so step 3 frees it
          with its blocks. Folders still to visit wait on `stack`; each inode
          is pushed at most once, so it can't overflow. */
    uint32_t *stack = (uint32_t *)(uintptr_t)saddr;
    size_t depth = 0;
    stack[depth++] = ROOT_INODE;
    while (depth > 0) {
        uint32_t d = stack[--depth];
        struct inode dir;
        if (!iget(d, &dir)) goto done;
        uint64_t entries = dir.size / DIRENT_SIZE;
        for (uint64_t s = 0; s < entries; s++) {
            struct dirent e;
            if (!dir_entry(&dir, s, &e)) goto done;
            if (!e.inode) continue;
            struct inode in;
            bool ok = e.inode > ROOT_INODE && e.inode < sb.inode_count && valid_name(e.name) &&
                      !test_bit(named, e.inode);
            /* The file table decides, not the bitmap: a damaged bitmap is
               rebuilt in step 3 rather than costing you the file. */
            if (ok) {
                if (!iget(e.inode, &in)) goto done;
                ok = in.type == T_FILE || in.type == T_DIR;
            }
            if (!ok) {
                if (dir_put(d, s, 0, NULL) != FS_OK) goto done;
                (*fixed)++;
                continue;
            }
            set_bit(named, e.inode);
            if (!check_inode(e.inode, fixed)) goto done;
            if (in.type == T_DIR) {
                if (!iget(e.inode, &in)) goto done;
                if (in.parent != d) {
                    in.parent = d;
                    if (!iput(e.inode, &in)) goto done;
                    (*fixed)++;
                }
                stack[depth++] = e.inode;
            }
        }
    }

    /* 3. Rewrite the bitmaps to match what's really in use. */
    uint32_t free_blocks, free_inodes;
    if (!fix_bitmap(sb.block_bitmap, sb.total_blocks, seen_blocks, &free_blocks, fixed)) goto done;
    if (!fix_bitmap(sb.inode_bitmap, sb.inode_count, named, &free_inodes, fixed)) goto done;
    if (free_blocks != sb.free_blocks || free_inodes != sb.free_inodes) {
        sb.free_blocks = free_blocks;
        sb.free_inodes = free_inodes;
        super_changed = true;
    }
    r = fs_sync();

done:
    pmm_free_pages(baddr, bpages);
    pmm_free_pages(iaddr, ipages);
    pmm_free_pages(saddr, spages);
    return r;
}

/* ---------- Converting from the old format (MyOS Ed4 - Ed5 V6) ----------
   The old 'save' wrote all 32 fixed-size file slots after a header in
   sector 1. Its data sits in sectors 2-68, below where MyFS 2 starts, so
   we can read it, build the new filesystem from sector 2048 on, and only
   overwrite the old header (with the new superblock) once everything else
   is safely written. */
#define LEGACY_MAGIC "MYOSFS01"
#define LEGACY_FILES 32

struct legacy_header {
    char     magic[8];
    uint32_t version, max_files, name_max, file_max, data_bytes, checksum;
} __attribute__((packed));

struct legacy_file {           /* exactly as the old ramfs.h laid it out */
    bool     used;
    char     name[32];
    uint32_t size;
    char     data[1024];
};

static bool convert_legacy(const uint8_t *sector1) {
    struct legacy_header h;
    memcpy(&h, sector1, sizeof(h));
    uint32_t bytes = sizeof(struct legacy_file) * LEGACY_FILES;
    if (h.version != 1 || h.max_files != LEGACY_FILES || h.name_max != 32 ||
        h.file_max != 1024 || h.data_bytes != bytes) {
        kprint("The disk holds files from an older version with different limits; can't convert them.\n");
        return false;
    }
    uint32_t sectors = (bytes + 511) / 512;
    struct legacy_file *old = kmalloc((size_t)sectors * 512);
    if (!old) { kprint("Not enough memory to convert the saved files.\n"); return false; }
    if (!bdev_read(SUPER_SECTOR + 1, sectors, old)) {
        kprint("Couldn't read the saved files: "); kprint(bdev_error()); kputc('\n');
        kfree(old);
        return false;
    }
    if (checksum(old, bytes) != h.checksum) {
        kprint("The files saved by an older version are damaged (checksum mismatch).\n");
        kfree(old);
        return false;
    }

    enum fs_result r = format_at(DISK_START, false);
    uint32_t count = 0;
    for (int i = 0; i < LEGACY_FILES && r == FS_OK; i++) {
        if (!old[i].used) continue;
        old[i].name[31] = '\0';
        uint32_t size = old[i].size <= 1024 ? old[i].size : 1024;
        r = fs_write(old[i].name, old[i].data, size);
        if (r == FS_OK) count++;
    }
    kfree(old);
    if (r == FS_OK) r = fs_sync();
    if (r != FS_OK) {
        mounted = false;
        kprint("Converting the saved files failed: "); kprint(fs_error_string(r)); kputc('\n');
        return false;
    }
    kprint("Converted "); kprint_dec(count);
    kprint(count == 1 ? " file" : " files");
    kprint(" saved by an older version to the new filesystem (MyFS 2).\n");
    return true;
}

/* ---------- Mounting at boot ---------- */
static bool sane(const struct superblock *s) {
    struct superblock copy = *s;
    copy.checksum = 0;
    if (checksum(&copy, sizeof(copy)) != s->checksum) return false;
    if (s->version != VERSION || s->block_size != BLOCK_SIZE) return false;
    if (s->start_sector < 2 || s->total_blocks == 0) return false;
    if ((uint64_t)s->start_sector + (uint64_t)s->total_blocks * SECTORS_PER_BLOCK > bdev_sectors()) return false;
    if (!(s->inode_bitmap < s->block_bitmap && s->block_bitmap < s->inode_table &&
          s->inode_table < s->data_start && s->data_start < s->total_blocks)) return false;
    if (s->inode_count < 2 || s->inode_count % INODES_PER_BLOCK) return false;
    if (s->free_blocks > s->total_blocks || s->free_inodes > s->inode_count) return false;
    return true;
}

static bool all_zero(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) if (p[i]) return false;
    return true;
}

static void print_mb(uint64_t bytes) {
    bool gb = bytes >= 1024ull * 1024 * 1024;
    uint64_t tenths = bytes * 10 / (gb ? 1024ull * 1024 * 1024 : 1024 * 1024);
    kprint_dec((uint32_t)(tenths / 10));
    kputc('.');
    kprint_dec((uint32_t)(tenths % 10));
    kprint(gb ? " GB" : " MB");
}

static void print_ready(void) {
    struct fs_info info;
    fs_get_info(&info);
    kprint("Disk ready: ");
    kprint_dec(info.files);
    kprint(info.files == 1 ? " file or folder, " : " files and folders, ");
    print_mb(info.free_bytes);
    kprint(" free.\n");
}

/* Mounts what's on the disk, converting or setting it up if needed.
   False if the disk can't be used. */
static bool mount_disk(void) {
    uint8_t sector[512];
    if (!bdev_read(SUPER_SECTOR, 1, sector)) {
        kprint("Couldn't read the disk: "); kprint(bdev_error()); kputc('\n');
        return false;
    }

    struct superblock s;
    memcpy(&s, sector, sizeof(s));
    bool primary_ok = memcmp(sector, MAGIC, 8) == 0 && sane(&s);
    bool from_backup = false;
    if (!primary_ok && memcmp(sector, LEGACY_MAGIC, 8) != 0) {
        /* Sector 1 is damaged or missing: is there a good backup? */
        uint8_t backup[512];
        if (bdev_read(BACKUP_SECTOR, 1, backup) && memcmp(backup, MAGIC, 8) == 0) {
            memcpy(&s, backup, sizeof(s));
            from_backup = primary_ok = sane(&s);
        }
        if (!primary_ok && memcmp(sector, MAGIC, 8) == 0) {
            kprint("The filesystem on the disk is damaged (bad superblock); leaving it alone.\n");
            kprint("Type 'format yes' to erase the disk and start again.\n");
            return false;
        }
    }

    if (primary_ok) {
        sb = s;
        cache_drop_all();
        thread_reset_all_cwd();
        mounted = true;
        super_changed = false;
        block_hint = inode_hint = 0;
        unclean_on_disk = (sb.state != STATE_CLEAN);
        if (from_backup) {
            kprint("The disk's superblock was damaged; using its backup copy.\n");
            unclean_on_disk = true;   /* check everything, then fs_sync rewrites sector 1 */
            super_changed = true;
        }
        if (unclean_on_disk) {
            if (!from_backup) kprint("Crimson OS wasn't shut down properly last time. ");
            kprint("Checking the disk... ");
            uint32_t fixed;
            enum fs_result r = fs_check(&fixed);
            if (r != FS_OK) { kprint("failed: "); kprint(fs_error_string(r)); kputc('\n'); }
            else if (fixed == 0) kprint("no problems.\n");
            else { kprint("fixed "); kprint_dec(fixed); kprint(fixed == 1 ? " problem.\n" : " problems.\n"); }
        }
        print_ready();
        return true;
    }

    if (memcmp(sector, LEGACY_MAGIC, 8) == 0) {
        if (!convert_legacy(sector)) {
            kprint("Type 'format yes' to erase the disk and use it anyway.\n");
            return false;
        }
        print_ready();
        return true;
    }

    /* Only set up a disk that looks blank, never one holding something else. */
    bool blank = all_zero(sector, 512);
    if (blank && bdev_read(0, 1, sector)) blank = all_zero(sector, 512);
    if (blank && bdev_sectors() > DISK_START && bdev_read(DISK_START, 1, sector)) blank = all_zero(sector, 512);
    if (!blank) {
        kprint("The disk holds data Crimson OS doesn't recognize, so it was left alone.\n");
        kprint("Type 'format yes' to erase it and use it for files.\n");
        return false;
    }
    enum fs_result r = format_at(DISK_START, true);
    if (r != FS_OK) {
        kprint("Couldn't set up the disk: "); kprint(fs_error_string(r)); kputc('\n');
        return false;
    }
    kprint("Set up the blank disk for files (MyFS 2).\n");
    print_ready();
    return true;
}

static void fs_init_unlocked(void) {
    uint8_t *mem = kmalloc(CACHE_BLOCKS * BLOCK_SIZE);
    if (!mem) { kprint("Not enough memory for the file cache: no files this time.\n"); return; }
    for (size_t i = 0; i < CACHE_BLOCKS; i++) cache[i].data = mem + i * BLOCK_SIZE;

    if (bdev_open_disk()) {
        if (mount_disk()) return;
        kprint("Until then, files are kept in memory and are lost at power off.\n");
    } else if (memmap_from_usb()) {            /* (Ed11 V2) */
        kprint("Running from a USB stick: this PC's own disks are left alone.\n");
        kprint("Your files are kept in memory, and are lost at power off.\n");
    } else {
        kprint("No hard disk found: files are kept in memory and are lost at power off.\n");
    }
    if (!bdev_open_ram() || format_at(RAM_START, true) != FS_OK)
        kprint("Couldn't make a RAM disk either: no files this time.\n");
}

/* ---------- Information ---------- */
static void fs_get_info_unlocked(struct fs_info *info) {
    memset(info, 0, sizeof(*info));
    info->ready = mounted;
    info->persistent = bdev_persistent();
    info->device = bdev_name();
    if (!mounted) return;
    info->total_bytes   = (uint64_t)(sb.total_blocks - sb.data_start) * BLOCK_SIZE;
    info->free_bytes    = (uint64_t)sb.free_blocks * BLOCK_SIZE;
    info->max_files     = sb.inode_count - 2;
    info->files         = sb.inode_count - 2 - sb.free_inodes;   /* files and folders */
    info->max_file_size = MAX_FILE_BLOCKS * BLOCK_SIZE;
}

const char *fs_io_error(void) { return io_error; }

const char *fs_error_string(enum fs_result r) {
    switch (r) {
        case FS_OK:            return "OK";
        case FS_ERR_BAD_NAME:  return "invalid name (1-59 characters, no spaces; '/' separates folders)";
        case FS_ERR_NO_SPACE:  return "the disk is full";
        case FS_ERR_NO_FILES:  return "the file table is full";
        case FS_ERR_TOO_BIG:   return "the file would be too big";
        case FS_ERR_NOT_FOUND: return "no such file or folder";
        case FS_ERR_EXISTS:    return "something with that name already exists";
        case FS_ERR_IO:        return io_error;
        case FS_ERR_NOT_READY: return "no filesystem";
        case FS_ERR_NOT_DIR:   return "not a folder";
        case FS_ERR_IS_DIR:    return "that's a folder";
        case FS_ERR_NOT_EMPTY: return "the folder isn't empty";
        case FS_ERR_BUSY:      return "you're in that folder (cd somewhere else first)";
        case FS_ERR_LOOP:      return "a folder can't go inside itself";
        default:               return "unknown error";
    }
}

/* ---------- Locked entry points ----------
   Threads may call these at the same time; each takes the lock around
   the real work above. */
enum fs_result fs_write(const char *path, const void *data, size_t len) {
    mutex_lock(&fs_lock);
    enum fs_result result = fs_write_unlocked(path, data, len);
    mutex_unlock(&fs_lock);
    return result;
}

enum fs_result fs_append(const char *path, const void *data, size_t len) {
    mutex_lock(&fs_lock);
    enum fs_result result = fs_append_unlocked(path, data, len);
    mutex_unlock(&fs_lock);
    return result;
}

enum fs_result fs_write_at(const char *path, uint64_t offset, const void *data, size_t len) {
    mutex_lock(&fs_lock);
    enum fs_result result = fs_write_at_unlocked(path, offset, data, len);
    mutex_unlock(&fs_lock);
    return result;
}

enum fs_result fs_truncate(const char *path, uint64_t size) {
    mutex_lock(&fs_lock);
    enum fs_result result = fs_truncate_unlocked(path, size);
    mutex_unlock(&fs_lock);
    return result;
}

enum fs_result fs_read(const char *path, uint64_t offset, void *buf, size_t len, size_t *got) {
    mutex_lock(&fs_lock);
    enum fs_result result = fs_read_unlocked(path, offset, buf, len, got);
    mutex_unlock(&fs_lock);
    return result;
}

enum fs_result fs_stat(const char *path, struct fs_stat *st) {
    mutex_lock(&fs_lock);
    enum fs_result result = fs_stat_unlocked(path, st);
    mutex_unlock(&fs_lock);
    return result;
}

enum fs_result fs_size(const char *path, uint64_t *size) {
    mutex_lock(&fs_lock);
    enum fs_result result = fs_size_unlocked(path, size);
    mutex_unlock(&fs_lock);
    return result;
}

enum fs_result fs_delete(const char *path) {
    mutex_lock(&fs_lock);
    enum fs_result result = fs_delete_unlocked(path);
    mutex_unlock(&fs_lock);
    return result;
}

enum fs_result fs_mkdir(const char *path) {
    mutex_lock(&fs_lock);
    enum fs_result result = fs_mkdir_unlocked(path);
    mutex_unlock(&fs_lock);
    return result;
}

enum fs_result fs_rmdir(const char *path) {
    mutex_lock(&fs_lock);
    enum fs_result result = fs_rmdir_unlocked(path);
    mutex_unlock(&fs_lock);
    return result;
}

enum fs_result fs_rename(const char *old_path, const char *new_path) {
    mutex_lock(&fs_lock);
    enum fs_result result = fs_rename_unlocked(old_path, new_path);
    mutex_unlock(&fs_lock);
    return result;
}

enum fs_result fs_chdir(const char *path) {
    mutex_lock(&fs_lock);
    enum fs_result result = fs_chdir_unlocked(path);
    mutex_unlock(&fs_lock);
    return result;
}

void fs_cwd(char *out, size_t max) {
    mutex_lock(&fs_lock);
    fs_cwd_unlocked(out, max);
    mutex_unlock(&fs_lock);
}

bool fs_list(const char *path, size_t *cursor, struct fs_entry *entry) {
    mutex_lock(&fs_lock);
    bool result = fs_list_unlocked(path, cursor, entry);
    mutex_unlock(&fs_lock);
    return result;
}

bool fs_has_changes(void) {
    mutex_lock(&fs_lock);
    bool result = fs_has_changes_unlocked();
    mutex_unlock(&fs_lock);
    return result;
}

enum fs_result fs_sync(void) {
    mutex_lock(&fs_lock);
    enum fs_result result = fs_sync_unlocked();
    mutex_unlock(&fs_lock);
    return result;
}

enum fs_result fs_format(void) {
    mutex_lock(&fs_lock);
    enum fs_result result = fs_format_unlocked();
    mutex_unlock(&fs_lock);
    return result;
}

enum fs_result fs_check(uint32_t *fixed) {
    mutex_lock(&fs_lock);
    enum fs_result result = fs_check_unlocked(fixed);
    mutex_unlock(&fs_lock);
    return result;
}

void fs_init(void) {
    mutex_lock(&fs_lock);
    fs_init_unlocked();
    mutex_unlock(&fs_lock);
}

void fs_get_info(struct fs_info *info) {
    mutex_lock(&fs_lock);
    fs_get_info_unlocked(info);
    mutex_unlock(&fs_lock);
}
