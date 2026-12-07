/* fspersist.c — copies the RAM filesystem's slots to disk and back.

   Layout on disk, starting at sector FS_DISK_START:
     sector FS_DISK_START       header: magic, layout sizes, checksum
     the sectors after it       the raw bytes of all file slots

   The header is written LAST, and it holds a checksum of the data. If a
   save is interrupted, or the data is damaged, the checksum won't match
   and load refuses rather than filling memory with garbage. The layout
   sizes let load refuse data saved by a build with different limits
   (e.g. if you change FS_MAX_FILES). */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "fspersist.h"
#include "ramfs.h"
#include "ata.h"
#include "console.h"
#include "string.h"

#define FS_DISK_START 1          /* sector 0 is left alone for a future partition table */
#define FS_MAGIC      "MYOSFS01"
#define FS_VERSION    1

struct disk_header {
    char     magic[8];
    uint32_t version;
    uint32_t max_files;
    uint32_t name_max;
    uint32_t file_max;
    uint32_t data_bytes;
    uint32_t checksum;
} __attribute__((packed));

enum persist_result {
    P_OK = 0,
    P_NO_DISK,
    P_DISK_TOO_SMALL,
    P_IO_ERROR,          /* details in last_ata_error */
    P_NOTHING_SAVED,     /* no header found on the disk */
    P_INCOMPATIBLE,      /* saved with different limits or version */
    P_CORRUPT,           /* checksum mismatch */
};

static enum ata_result last_ata_error = ATA_OK;

/* FNV-1a: a simple, decent checksum. Not cryptographic, but it catches
   accidental damage well. */
static uint32_t checksum_add(uint32_t h, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}
#define CHECKSUM_START 2166136261u

static uint32_t data_sectors(void) {
    return (uint32_t)((fs_raw_size() + ATA_SECTOR_SIZE - 1) / ATA_SECTOR_SIZE);
}

static enum persist_result save(void) {
    const struct ata_drive *d = ata_first_disk();
    if (!d) return P_NO_DISK;
    if (d->sectors < FS_DISK_START + 1 + data_sectors()) return P_DISK_TOO_SMALL;

    const uint8_t *raw = fs_raw();
    size_t total = fs_raw_size();
    uint8_t sector[ATA_SECTOR_SIZE];

    /* Data first, one sector at a time; the last one is padded with zeros. */
    for (uint32_t i = 0; i < data_sectors(); i++) {
        size_t offset = (size_t)i * ATA_SECTOR_SIZE;
        size_t n = total - offset < ATA_SECTOR_SIZE ? total - offset : ATA_SECTOR_SIZE;
        memset(sector, 0, sizeof(sector));
        memcpy(sector, raw + offset, n);
        last_ata_error = ata_write(d, FS_DISK_START + 1 + i, sector);
        if (last_ata_error != ATA_OK) return P_IO_ERROR;
    }

    /* Then the header, which makes the save "count". */
    struct disk_header h;
    memset(&h, 0, sizeof(h));
    memcpy(h.magic, FS_MAGIC, 8);
    h.version    = FS_VERSION;
    h.max_files  = FS_MAX_FILES;
    h.name_max   = FS_NAME_MAX;
    h.file_max   = FS_FILE_MAX;
    h.data_bytes = (uint32_t)total;
    h.checksum   = checksum_add(CHECKSUM_START, raw, total);

    memset(sector, 0, sizeof(sector));
    memcpy(sector, &h, sizeof(h));
    last_ata_error = ata_write(d, FS_DISK_START, sector);
    return last_ata_error == ATA_OK ? P_OK : P_IO_ERROR;
}

static enum persist_result load(void) {
    const struct ata_drive *d = ata_first_disk();
    if (!d) return P_NO_DISK;
    if (d->sectors < FS_DISK_START + 1 + data_sectors()) return P_NOTHING_SAVED;

    uint8_t sector[ATA_SECTOR_SIZE];
    last_ata_error = ata_read(d, FS_DISK_START, sector);
    if (last_ata_error != ATA_OK) return P_IO_ERROR;

    struct disk_header h;
    memcpy(&h, sector, sizeof(h));
    if (strncmp(h.magic, FS_MAGIC, 8) != 0) return P_NOTHING_SAVED;
    if (h.version != FS_VERSION || h.max_files != FS_MAX_FILES || h.name_max != FS_NAME_MAX ||
        h.file_max != FS_FILE_MAX || h.data_bytes != fs_raw_size())
        return P_INCOMPATIBLE;

    size_t total = fs_raw_size();

    /* Pass 1: verify the checksum without touching the files in memory,
       so a damaged save can't wipe out what you currently have. */
    uint32_t sum = CHECKSUM_START;
    for (uint32_t i = 0; i < data_sectors(); i++) {
        size_t offset = (size_t)i * ATA_SECTOR_SIZE;
        size_t n = total - offset < ATA_SECTOR_SIZE ? total - offset : ATA_SECTOR_SIZE;
        last_ata_error = ata_read(d, FS_DISK_START + 1 + i, sector);
        if (last_ata_error != ATA_OK) return P_IO_ERROR;
        sum = checksum_add(sum, sector, n);
    }
    if (sum != h.checksum) return P_CORRUPT;

    /* Pass 2: it's good, so copy it into memory. */
    uint8_t *raw = fs_raw();
    for (uint32_t i = 0; i < data_sectors(); i++) {
        size_t offset = (size_t)i * ATA_SECTOR_SIZE;
        size_t n = total - offset < ATA_SECTOR_SIZE ? total - offset : ATA_SECTOR_SIZE;
        last_ata_error = ata_read(d, FS_DISK_START + 1 + i, sector);
        if (last_ata_error != ATA_OK) return P_IO_ERROR;
        memcpy(raw + offset, sector, n);
    }
    return P_OK;
}

static void report(enum persist_result r) {
    switch (r) {
        case P_OK:             break;
        case P_NO_DISK:        kprint("Error: no hard disk found (try 'disks').\n"); break;
        case P_DISK_TOO_SMALL: kprint("Error: the disk is too small to hold the filesystem.\n"); break;
        case P_IO_ERROR:
            kprint("Error: ");
            kprint(ata_error_string(last_ata_error));
            kputc('\n');
            break;
        case P_NOTHING_SAVED:  kprint("No saved files found on the disk.\n"); break;
        case P_INCOMPATIBLE:   kprint("Error: the saved files were made by a build with different limits.\n"); break;
        case P_CORRUPT:        kprint("Error: the saved data is damaged (checksum mismatch). Nothing was loaded.\n"); break;
    }
}

void cmd_fs_save(const char *args) {
    (void)args;
    enum persist_result r = save();
    if (r == P_OK) {
        kprint("Saved ");
        kprint_dec((uint32_t)fs_file_count());
        kprint(" files to disk (");
        kprint_dec(data_sectors() + 1);
        kprint(" sectors).\n");
    } else {
        report(r);
    }
}

void cmd_fs_load(const char *args) {
    (void)args;
    enum persist_result r = load();
    if (r == P_OK) {
        kprint("Loaded ");
        kprint_dec((uint32_t)fs_file_count());
        kprint(" files from disk. (This replaced the files in memory.)\n");
    } else {
        report(r);
    }
}

void fs_autoload(void) {
    enum persist_result r = load();
    if (r == P_OK) {
        kprint("Loaded ");
        kprint_dec((uint32_t)fs_file_count());
        kprint(" files from disk.\n");
    } else if (r != P_NO_DISK && r != P_NOTHING_SAVED) {
        report(r);  /* only complain about real problems */
    }
}
