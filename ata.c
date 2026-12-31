/* ata.c — talks to IDE disks using "PIO" mode: the CPU moves every byte
   itself through I/O ports, 2 bytes at a time. It's slow compared to DMA,
   but simple and supported by every IDE controller and emulator.

   Each IDE channel has 8 command registers starting at io_base, plus a
   control register. Sectors are addressed by number ("LBA", logical block
   address), 28 bits wide here, which covers disks up to 128 GiB.

   The driver waits by polling the status register rather than using
   interrupts (IRQ 14/15 stay masked), which keeps it short. */

#include "ata.h"
#include "memmap.h"
#include "io.h"
#include "ahci.h"
#include "thread.h"
static struct mutex disk_lock = MUTEX_INIT;   /* one disk command at a time */

/* Register offsets from io_base */
#define REG_DATA     0
#define REG_ERROR    1
#define REG_SECCOUNT 2
#define REG_LBA_LO   3
#define REG_LBA_MID  4
#define REG_LBA_HI   5
#define REG_DRIVE    6
#define REG_STATUS   7   /* when read */
#define REG_COMMAND  7   /* when written */

/* Status bits */
#define ST_ERR  0x01
#define ST_DRQ  0x08     /* drive is ready to send or receive data */
#define ST_DF   0x20     /* drive fault */
#define ST_BSY  0x80

#define CMD_READ     0x20
#define CMD_WRITE    0x30
#define CMD_FLUSH    0xE7
#define CMD_IDENTIFY 0xEC

#define CTRL_NO_IRQ  0x02  /* nIEN: don't raise interrupts */

#define POLL_LIMIT 1000000  /* status checks before giving up */

static struct ata_drive drives[ATA_MAX_DRIVES] = {
    { .position = "Primary master",   .io_base = 0x1F0, .ctrl_base = 0x3F6, .slave = false },
    { .position = "Primary slave",    .io_base = 0x1F0, .ctrl_base = 0x3F6, .slave = true  },
    { .position = "Secondary master", .io_base = 0x170, .ctrl_base = 0x376, .slave = false },
    { .position = "Secondary slave",  .io_base = 0x170, .ctrl_base = 0x376, .slave = true  },
};
static bool initialized = false;
static size_t sata_count = 0;


/* Drives need ~400 ns after being selected before their status is valid.
   Reading the alternate status register takes ~100 ns each time. */
static void delay_400ns(const struct ata_drive *d) {
    for (int i = 0; i < 4; i++) inb(d->ctrl_base);
}

static enum ata_result wait_not_busy(const struct ata_drive *d) {
    for (uint32_t i = 0; i < POLL_LIMIT; i++)
        if (!(inb(d->io_base + REG_STATUS) & ST_BSY)) return ATA_OK;
    return ATA_ERR_TIMEOUT;
}

static enum ata_result wait_data_ready(const struct ata_drive *d) {
    for (uint32_t i = 0; i < POLL_LIMIT; i++) {
        uint8_t st = inb(d->io_base + REG_STATUS);
        if (st & ST_BSY) continue;
        if (st & (ST_ERR | ST_DF)) return ATA_ERR_DEVICE;
        if (st & ST_DRQ) return ATA_OK;
    }
    return ATA_ERR_TIMEOUT;
}

/* Asks the drive to describe itself; fills in d->present, size and model. */
static void identify(struct ata_drive *d) {
    d->present = false;
    uint16_t io = d->io_base;

    if (inb(io + REG_STATUS) == 0xFF) return;  /* "floating bus": no controller here */

    outb(d->ctrl_base, CTRL_NO_IRQ);
    outb(io + REG_DRIVE, d->slave ? 0xB0 : 0xA0);
    delay_400ns(d);
    outb(io + REG_SECCOUNT, 0);
    outb(io + REG_LBA_LO, 0);
    outb(io + REG_LBA_MID, 0);
    outb(io + REG_LBA_HI, 0);
    outb(io + REG_COMMAND, CMD_IDENTIFY);
    delay_400ns(d);

    if (inb(io + REG_STATUS) == 0) return;     /* no drive in this position */
    if (wait_not_busy(d) != ATA_OK) return;

    /* CD/DVD drives (ATAPI) and SATA drives in some modes refuse IDENTIFY and
       leave a signature in the LBA registers instead. */
    uint8_t mid = inb(io + REG_LBA_MID), hi = inb(io + REG_LBA_HI);
    if ((mid == 0x14 && hi == 0xEB) || (mid == 0x69 && hi == 0x96)) {
        d->present = true;
        d->is_atapi = true;
        const char *m = "CD/DVD drive (ATAPI)";
        size_t i = 0;
        for (; m[i]; i++) d->model[i] = m[i];
        d->model[i] = '\0';
        return;
    }
    if (mid || hi) return;                     /* not an ATA device */
    if (wait_data_ready(d) != ATA_OK) return;

    uint16_t id[256];
    for (int i = 0; i < 256; i++) id[i] = inw(io + REG_DATA);

    d->sectors = (uint32_t)id[60] | ((uint32_t)id[61] << 16);  /* LBA28 sector count */

    /* Model name: words 27-46, with the two bytes of each word swapped. */
    for (int i = 0; i < 20; i++) {
        d->model[2 * i]     = (char)(id[27 + i] >> 8);
        d->model[2 * i + 1] = (char)(id[27 + i] & 0xFF);
    }
    d->model[40] = '\0';
    for (int i = 39; i >= 0 && d->model[i] == ' '; i--) d->model[i] = '\0';

    d->present = true;
    d->is_atapi = false;
}

void ata_init(void) {
    if (initialized) return;
    for (size_t i = 0; i < ATA_POSITIONS; i++) identify(&drives[i]);
    sata_count = ahci_probe(&drives[ATA_POSITIONS], ATA_MAX_DRIVES - ATA_POSITIONS);
    initialized = true;
}

const struct ata_drive *ata_position(size_t i) {
    ata_init();
    return i < ATA_POSITIONS + sata_count ? &drives[i] : NULL;
}

const struct ata_drive *ata_first_disk(void) {
    ata_init();
    for (size_t i = 0; i < ATA_POSITIONS + sata_count; i++)
        if (drives[i].present && !drives[i].is_atapi) return &drives[i];
    return NULL;
}

/* Selects the drive and sectors, and sends the command. */
static enum ata_result start_command(const struct ata_drive *d, uint32_t lba, uint32_t count, uint8_t cmd) {
    if (!d || !d->present || d->is_atapi) return ATA_ERR_NO_DISK;
    if (count == 0 || count > ATA_MAX_SECTORS) return ATA_ERR_RANGE;
    if (lba >= d->sectors || count > d->sectors - lba || lba + count > (1u << 28)) return ATA_ERR_RANGE;

    uint16_t io = d->io_base;
    enum ata_result r = wait_not_busy(d);
    if (r != ATA_OK) return r;

    outb(io + REG_DRIVE, (uint8_t)(0xE0 | (d->slave ? 0x10 : 0) | ((lba >> 24) & 0x0F)));
    delay_400ns(d);
    outb(io + REG_SECCOUNT, (uint8_t)count);   /* 1-255 (we never ask for 256, which is sent as 0) */
    outb(io + REG_LBA_LO,  (uint8_t)lba);
    outb(io + REG_LBA_MID, (uint8_t)(lba >> 8));
    outb(io + REG_LBA_HI,  (uint8_t)(lba >> 16));
    outb(io + REG_COMMAND, cmd);
    delay_400ns(d);
    return ATA_OK;
}

/* Several sectors in one command: the drive signals "data ready" before
   each 512-byte sector, and we move it 2 bytes at a time. */
static enum ata_result ata_read_many_unlocked(const struct ata_drive *d, uint32_t lba, uint32_t count, void *buf) {
    if (d && d->sata) return ahci_read(d, lba, count, buf);
    enum ata_result r = start_command(d, lba, count, CMD_READ);
    if (r != ATA_OK) return r;
    uint16_t *words = buf;
    for (uint32_t s = 0; s < count; s++) {
        r = wait_data_ready(d);
        if (r != ATA_OK) return r;
        for (int i = 0; i < 256; i++) *words++ = inw(d->io_base + REG_DATA);
        delay_400ns(d);
    }
    return ATA_OK;
}

static enum ata_result ata_write_many_unlocked(const struct ata_drive *d, uint32_t lba, uint32_t count, const void *buf) {
    if (d && d->sata) return ahci_write(d, lba, count, buf);
    enum ata_result r = start_command(d, lba, count, CMD_WRITE);
    if (r != ATA_OK) return r;
    const uint16_t *words = buf;
    for (uint32_t s = 0; s < count; s++) {
        r = wait_data_ready(d);
        if (r != ATA_OK) return r;
        for (int i = 0; i < 256; i++) outw(d->io_base + REG_DATA, *words++);
        delay_400ns(d);
    }
    r = wait_not_busy(d);
    if (r != ATA_OK) return r;
    if (inb(d->io_base + REG_STATUS) & (ST_ERR | ST_DF)) return ATA_ERR_DEVICE;
    return ATA_OK;
}

/* Makes sure everything written so far has reached the disk itself, not
   just the drive's own cache. */
static enum ata_result ata_flush_unlocked(const struct ata_drive *d) {
    if (d && d->sata) return ahci_flush(d);
    if (!d || !d->present || d->is_atapi) return ATA_ERR_NO_DISK;
    enum ata_result r = wait_not_busy(d);
    if (r != ATA_OK) return r;
    outb(d->io_base + REG_DRIVE, d->slave ? 0xF0 : 0xE0);
    delay_400ns(d);
    outb(d->io_base + REG_COMMAND, CMD_FLUSH);
    delay_400ns(d);
    r = wait_not_busy(d);
    if (r != ATA_OK) return r;
    if (inb(d->io_base + REG_STATUS) & (ST_ERR | ST_DF)) return ATA_ERR_DEVICE;
    return ATA_OK;
}

enum ata_result ata_read(const struct ata_drive *d, uint32_t lba, void *buf) {
    return ata_read_many(d, lba, 1, buf);
}

enum ata_result ata_write(const struct ata_drive *d, uint32_t lba, const void *buf) {
    enum ata_result r = ata_write_many(d, lba, 1, buf);
    return r == ATA_OK ? ata_flush(d) : r;
}

const char *ata_error_string(enum ata_result r) {
    switch (r) {
        case ATA_OK:          return "OK";
        case ATA_ERR_NO_DISK: return "no hard disk found";
        case ATA_ERR_RANGE:   return "sector number is past the end of the disk";
        case ATA_ERR_TIMEOUT: return "the disk stopped responding";
        case ATA_ERR_DEVICE:  return "the disk reported an error";
        case ATA_ERR_OFF_LIMITS: return "Crimson OS runs from a USB stick, so this PC's own disks are off-limits";
        default:              return "unknown error";
    }
}

/* ---------- Locked entry points ----------
   Threads may call these at the same time; each takes the lock around
   the real work above.
   (Ed11 V2) Everything that reads or writes a disk comes through here, so
   this is where a PC's own disks are kept safe from a live USB stick. */
enum ata_result ata_read_many(const struct ata_drive *d, uint32_t lba, uint32_t count, void *buf) {
    if (memmap_from_usb()) return ATA_ERR_OFF_LIMITS;
    mutex_lock(&disk_lock);
    enum ata_result result = ata_read_many_unlocked(d, lba, count, buf);
    mutex_unlock(&disk_lock);
    return result;
}

enum ata_result ata_write_many(const struct ata_drive *d, uint32_t lba, uint32_t count, const void *buf) {
    if (memmap_from_usb()) return ATA_ERR_OFF_LIMITS;
    mutex_lock(&disk_lock);
    enum ata_result result = ata_write_many_unlocked(d, lba, count, buf);
    mutex_unlock(&disk_lock);
    return result;
}

enum ata_result ata_flush(const struct ata_drive *d) {
    if (memmap_from_usb()) return ATA_ERR_OFF_LIMITS;
    mutex_lock(&disk_lock);
    enum ata_result result = ata_flush_unlocked(d);
    mutex_unlock(&disk_lock);
    return result;
}
