/* blockdev.c — one interface over two kinds of storage, so the filesystem
   doesn't care which it's on. */

#include "blockdev.h"
#include "ata.h"
#include "pmm.h"
#include "string.h"
#include "memmap.h"

/* 2 MiB. (Ed11 V2) From a USB stick it's all there is for your files, so it gets an eighth
   of the free memory, up to 256 MiB. */
static uint32_t ram_disk_sectors(void) {
    uint32_t pages = memmap_from_usb() ? pmm_free_page_count() / 8 : 0;
    if (pages > (256u << 20) / PAGE_SIZE) pages = (256u << 20) / PAGE_SIZE;
    return pages * (PAGE_SIZE / 512) < 4096 ? 4096 : pages * (PAGE_SIZE / 512);
}

static const struct ata_drive *disk = NULL;
static uint8_t *ram = NULL;
static uint32_t sectors = 0;
static const char *last_error = "no error";

bool bdev_open_disk(void) {
    if (memmap_from_usb()) return false;       /* (Ed11 V2) never this PC's own */
    disk = ata_first_disk();
    if (!disk) return false;
    sectors = disk->sectors;
    if (!disk->sata && sectors > (1u << 28)) sectors = 1u << 28;   /* the IDE driver's 28-bit limit: 128 GiB */
    ram = NULL;
    return true;
}

bool bdev_open_ram(void) {
    uint32_t size = ram_disk_sectors(), addr;
    while (!(addr = pmm_alloc_pages(size / (PAGE_SIZE / 512)))) {      /* (it has to be in one piece) */
        if (size <= 4096) return false;
        size = size / 2 < 4096 ? 4096 : size / 2 & ~7u;
    }
    uint32_t pages = size / (PAGE_SIZE / 512);
    ram = (uint8_t *)(uintptr_t)addr;
    memset(ram, 0, (size_t)pages * PAGE_SIZE);
    sectors = size;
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
