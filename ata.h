/* ata.h — hard disks: IDE ones (a PIO driver, here) and SATA ones (on an
   AHCI controller, ahci.c), behind the same functions. */
#ifndef ATA_H
#define ATA_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define ATA_SECTOR_SIZE 512
#define ATA_POSITIONS   4    /* IDE: primary/secondary channel x master/slave */
#define ATA_MAX_DRIVES  12   /* those 4, then up to 8 SATA drives (ahci.c) */

struct ata_drive {
    bool        present;
    bool        is_atapi;      /* a CD/DVD drive; we only use hard disks */
    const char *position;      /* "Primary master", etc. */
    uint16_t    io_base;       /* first of 8 command ports for this channel */
    uint16_t    ctrl_base;     /* control / alternate status port */
    bool        slave;
    bool        sata;          /* on an AHCI (SATA) controller, not IDE */
    uint8_t     port;          /* SATA: which port of the controller */
    uint32_t    sectors;       /* size in 512-byte sectors */
    char        model[41];
};

enum ata_result {
    ATA_OK = 0,
    ATA_ERR_NO_DISK,     /* no hard disk found */
    ATA_ERR_RANGE,       /* sector number past the end of the disk */
    ATA_ERR_TIMEOUT,     /* the drive stopped responding */
    ATA_ERR_DEVICE,      /* the drive reported an error */
    ATA_ERR_OFF_LIMITS,  /* (Ed11 V2) running from a USB stick: the PC's own disks are left alone */
};

void ata_init(void);                           /* safe to call more than once; needs the page allocator */
/* 0-3: the IDE positions, whether present or not. 4 and up: SATA drives
   found (NULL past the last). */
const struct ata_drive *ata_position(size_t i);
const struct ata_drive *ata_first_disk(void);    /* first hard disk, or NULL */

/* Read or write one 512-byte sector. ata_write also flushes the drive's
   cache, so the sector is really on the disk when it returns. */
enum ata_result ata_read(const struct ata_drive *d, uint32_t lba, void *buf);
enum ata_result ata_write(const struct ata_drive *d, uint32_t lba, const void *buf);

/* Up to ATA_MAX_SECTORS sectors in one go. ata_write_many does NOT flush:
   call ata_flush when the data must be safe. */
#define ATA_MAX_SECTORS 128
enum ata_result ata_read_many(const struct ata_drive *d, uint32_t lba, uint32_t count, void *buf);
enum ata_result ata_write_many(const struct ata_drive *d, uint32_t lba, uint32_t count, const void *buf);
enum ata_result ata_flush(const struct ata_drive *d);

const char *ata_error_string(enum ata_result r);

#endif
