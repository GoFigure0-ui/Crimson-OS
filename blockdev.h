/* blockdev.h — where the filesystem keeps its data: the first hard disk
   (IDE or SATA) if there is one, otherwise a small disk in RAM (lost at power off). */
#ifndef BLOCKDEV_H
#define BLOCKDEV_H

#include <stdint.h>
#include <stdbool.h>

bool        bdev_open_disk(void);     /* use the first hard disk; false if none */
bool        bdev_open_ram(void);      /* use a RAM disk; false if out of memory */
bool        bdev_is_open(void);
bool        bdev_persistent(void);    /* true for a real disk */
const char *bdev_name(void);
uint32_t    bdev_sectors(void);       /* size in 512-byte sectors */

/* count may be any size; it's split into pieces the hardware accepts. */
bool bdev_read(uint32_t lba, uint32_t count, void *buf);
bool bdev_write(uint32_t lba, uint32_t count, const void *buf);
bool bdev_flush(void);                /* make earlier writes safe on the disk */

const char *bdev_error(void);         /* what went wrong in the last failed call */

#endif
