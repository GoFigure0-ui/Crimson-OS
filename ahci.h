/* ahci.h — SATA disks through an AHCI controller: what newer PCs use, and
   what QEMU/UTM's "q35" machine has instead of an old IDE controller.
   ata.c uses this behind the scenes, so the rest of MyOS sees one list of
   drives whichever kind of controller they're on. */
#ifndef AHCI_H
#define AHCI_H

#include <stddef.h>
#include "ata.h"

/* Finds the first AHCI controller and fills slots[0..max) with the drives
   on its ports (needs the page allocator). Returns how many it filled. */
size_t ahci_probe(struct ata_drive *slots, size_t max);

/* Same rules as ata_read_many / ata_write_many / ata_flush. */
enum ata_result ahci_read(const struct ata_drive *d, uint32_t lba, uint32_t count, void *buf);
enum ata_result ahci_write(const struct ata_drive *d, uint32_t lba, uint32_t count, const void *buf);
enum ata_result ahci_flush(const struct ata_drive *d);

#endif
