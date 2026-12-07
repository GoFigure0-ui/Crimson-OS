/* ata.h — a PIO driver for ATA (IDE) hard disks. */
#ifndef ATA_H
#define ATA_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define ATA_SECTOR_SIZE 512
#define ATA_POSITIONS   4    /* primary/secondary channel x master/slave */

struct ata_drive {
    bool        present;
    bool        is_atapi;      /* a CD/DVD drive; we only use hard disks */
    const char *position;      /* "Primary master", etc. */
    uint16_t    io_base;       /* first of 8 command ports for this channel */
    uint16_t    ctrl_base;     /* control / alternate status port */
    bool        slave;
    uint32_t    sectors;       /* size in 512-byte sectors */
    char        model[41];
};

enum ata_result {
    ATA_OK = 0,
    ATA_ERR_NO_DISK,     /* no hard disk found */
    ATA_ERR_RANGE,       /* sector number past the end of the disk */
    ATA_ERR_TIMEOUT,     /* the drive stopped responding */
    ATA_ERR_DEVICE,      /* the drive reported an error */
};

void ata_init(void);                           /* safe to call more than once */
const struct ata_drive *ata_position(size_t i);  /* 0-3, whether present or not */
const struct ata_drive *ata_first_disk(void);    /* first hard disk, or NULL */

/* Read or write one 512-byte sector. */
enum ata_result ata_read(const struct ata_drive *d, uint32_t lba, void *buf);
enum ata_result ata_write(const struct ata_drive *d, uint32_t lba, const void *buf);

const char *ata_error_string(enum ata_result r);

#endif
