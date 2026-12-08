/* blockdev.c — one interface over two kinds of storage, so the filesystem
   doesn't care which it's on. */

#include "blockdev.h"
#include "ata.h"
#include "pmm.h"
#include "string.h"

#define RAM_DISK_SECTORS 4096          /* 2 MiB */

static const struct ata_drive *disk = NULL;
static uint8_t *ram = NULL;
static uint32_t sectors = 0;
static const char *last_error = "no error";

bool bdev_open_disk(void) {
    disk = ata_first_disk();
    if (!disk) return false;
    sectors = disk->sectors;
    if (!disk->sata && sectors > (1u << 28)) sectors = 1u << 28;   /* the IDE driver's 28-bit limit: 128 GiB */
    ram = NULL;
    return true;
}

bool bdev_open_ram(void) {
    uint32_t pages = RAM_DISK_SECTORS * 512 / PAGE_SIZE;
    uint32_t addr = pmm_alloc_pages(pages);
    if (!addr) return false;
    ram = (uint8_t *)(uintptr_t)addr;
    memset(ram, 0, (size_t)pages * PAGE_SIZE);
    sectors = RAM_DISK_SECTORS;
    disk = NULL;
    return true;
}

bool bdev_is_open(void)    { return disk || ram; }
bool bdev_persistent(void) { return disk != NULL; }
const char *bdev_name(void) { return disk ? disk->model : ram ? "RAM disk" : "none"; }
uint32_t bdev_sectors(void) { return sectors; }
const char *bdev_error(void) { return last_error; }

static bool in_range(uint32_t lba, uint32_t count) {
    if (lba >= sectors || count > sectors - lba) {
        last_error = "sector number is past the end of the disk";
        return false;
    }
    return true;
}

bool bdev_read(uint32_t lba, uint32_t count, void *buf) {
    if (!in_range(lba, count)) return false;
    if (ram) { memcpy(buf, ram + (size_t)lba * 512, (size_t)count * 512); return true; }
    if (!disk) { last_error = "no disk"; return false; }
    uint8_t *p = buf;
    while (count > 0) {
        uint32_t n = count < ATA_MAX_SECTORS ? count : ATA_MAX_SECTORS;
        enum ata_result r = ata_read_many(disk, lba, n, p);
        if (r != ATA_OK) { last_error = ata_error_string(r); return false; }
        lba += n; count -= n; p += (size_t)n * 512;
    }
    return true;
}

bool bdev_write(uint32_t lba, uint32_t count, const void *buf) {
    if (!in_range(lba, count)) return false;
    if (ram) { memcpy(ram + (size_t)lba * 512, buf, (size_t)count * 512); return true; }
    if (!disk) { last_error = "no disk"; return false; }
    const uint8_t *p = buf;
    while (count > 0) {
        uint32_t n = count < ATA_MAX_SECTORS ? count : ATA_MAX_SECTORS;
        enum ata_result r = ata_write_many(disk, lba, n, p);
        if (r != ATA_OK) { last_error = ata_error_string(r); return false; }
        lba += n; count -= n; p += (size_t)n * 512;
    }
    return true;
}

bool bdev_flush(void) {
    if (!disk) return true;
    enum ata_result r = ata_flush(disk);
    if (r != ATA_OK) { last_error = ata_error_string(r); return false; }
    return true;
}
