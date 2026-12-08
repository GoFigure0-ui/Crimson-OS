/* ahci.c — a driver for SATA disks on an AHCI controller.

   An AHCI controller is used through memory, not I/O ports: its registers
   sit at the address in PCI BAR 5 (the "ABAR"), with a block of registers
   for each of up to 32 ports (one drive per port).

   To give a drive a command, we fill in three things in RAM and tell the
   port where they are:
     - the command list: 32 slots, each saying where a command table is;
       we only ever use slot 0, one command at a time;
     - the command table: the command itself (a "FIS", the packet SATA
       sends to the drive) and a list of RAM areas for the data (the PRDT);
     - the received-FIS area, where the controller stores the drive's replies.
   Then we set bit 0 of the port's Command Issue register; the controller
   moves the data itself (DMA) and clears the bit when the command is done.
   We wait for that by polling, with interrupts left off, like ata.c.

   Data goes through one 64 KiB "bounce buffer" per controller, which is
   always properly aligned for DMA, then gets copied to or from the
   caller's buffer. */

#include <stdint.h>
#include <stdbool.h>
#include "ahci.h"
#include "pci.h"
#include "pmm.h"
#include "timer.h"
#include "string.h"

/* Controller (HBA) registers */
#define HBA_GHC   0x04
#define HBA_PI    0x0C            /* which ports exist */
#define GHC_AE    (1u << 31)      /* AHCI mode on */

/* Port registers, at 0x100 + port * 0x80 */
#define P_CLB     0x00            /* command list address (low, high) */
#define P_CLBU    0x04
#define P_FB      0x08            /* received-FIS area address */
#define P_FBU     0x0C
#define P_IS      0x10            /* what happened (write 1s to clear) */
#define P_IE      0x14
#define P_CMD     0x18
#define P_TFD     0x20            /* the drive's status and error */
#define P_SIG     0x24            /* what kind of device it is */
#define P_SSTS    0x28            /* link status */
#define P_SERR    0x30
#define P_CI      0x38            /* command issue */

#define CMD_ST    (1u << 0)       /* start processing commands */
#define CMD_FRE   (1u << 4)       /* receive FISes */
#define CMD_FR    (1u << 14)      /* FIS receiving is running */
#define CMD_CR    (1u << 15)      /* command list is running */
#define IS_TFES   (1u << 30)      /* the drive reported an error */
#define TFD_BSY   0x80
#define TFD_DRQ   0x08
#define TFD_ERR   0x01

#define SIG_ATA   0x00000101
#define SIG_ATAPI 0xEB140101

#define ATA_READ_DMA_EXT  0x25
#define ATA_WRITE_DMA_EXT 0x35
#define ATA_FLUSH_EXT     0xEA
#define ATA_IDENTIFY      0xEC

#define MAX_PORTS   32
#define BOUNCE_SIZE (ATA_MAX_SECTORS * ATA_SECTOR_SIZE)   /* 64 KiB */
#define TIMEOUT_TICKS 500                                  /* 5 seconds */

/* A command list slot (32 bytes). */
struct cmd_header {
    uint16_t flags;               /* bits 0-4: FIS length in dwords; bit 6: write */
    uint16_t prdt_entries;
    volatile uint32_t bytes_done;
    uint32_t table_lo, table_hi;
    uint32_t reserved[4];
} __attribute__((packed));

/* One data area in the PRDT (16 bytes). */
struct prd {
    uint32_t addr_lo, addr_hi;
    uint32_t reserved;
    uint32_t count;               /* bytes - 1, in bits 0-21 */
} __attribute__((packed));

/* The command table: the command FIS, then the PRDT from offset 0x80. */
struct cmd_table {
    uint8_t    fis[64];
    uint8_t    atapi[16];
    uint8_t    reserved[48];
    struct prd prd[1];
} __attribute__((packed));

static volatile uint8_t *abar;            /* the controller's registers */
static uint8_t *bounce;
static struct {
    struct cmd_header *list;
    struct cmd_table  *table;
} ports[MAX_PORTS];
static char names[MAX_PORTS][12];         /* "SATA port 0" */

static inline uint32_t rd(uint32_t off) { return *(volatile uint32_t *)(abar + off); }
static inline void wr(uint32_t off, uint32_t v) { *(volatile uint32_t *)(abar + off) = v; }
static inline uint32_t preg(int p, uint32_t r) { return 0x100u + (uint32_t)p * 0x80u + r; }

/* Waits until (register & mask) == want, for up to 5 seconds. Counts loops
   too, in case interrupts are off and the timer isn't moving. */
static bool wait_reg(uint32_t off, uint32_t mask, uint32_t want) {
    uint32_t start = timer_ticks();
    for (uint32_t i = 0; i < 50000000; i++) {
        if ((rd(off) & mask) == want) return true;
        if (timer_ticks() - start > TIMEOUT_TICKS) return false;
    }
    return false;
}

static bool stop_port(int p) {
    wr(preg(p, P_CMD), rd(preg(p, P_CMD)) & ~CMD_ST);
    if (!wait_reg(preg(p, P_CMD), CMD_CR, 0)) return false;
    wr(preg(p, P_CMD), rd(preg(p, P_CMD)) & ~CMD_FRE);
    return wait_reg(preg(p, P_CMD), CMD_FR, 0);
}

/* Gives the port its memory and starts it. One page each:
   command list (1 KiB) | received FISes (256 B) | ... | command table (from 2 KiB). */
static bool start_port(int p) {
    if (!stop_port(p)) return false;
    uint32_t page = pmm_alloc_page();
    if (!page) return false;
    uint8_t *mem = (uint8_t *)(uintptr_t)page;
    memset(mem, 0, PAGE_SIZE);
    ports[p].list  = (struct cmd_header *)mem;
    ports[p].table = (struct cmd_table *)(mem + 2048);
    ports[p].list[0].table_lo = page + 2048;
    ports[p].list[0].table_hi = 0;

    wr(preg(p, P_CLB), page);        wr(preg(p, P_CLBU), 0);
    wr(preg(p, P_FB), page + 1024);  wr(preg(p, P_FBU), 0);
    wr(preg(p, P_SERR), 0xFFFFFFFF);  /* clear old errors */
    wr(preg(p, P_IS), 0xFFFFFFFF);
    wr(preg(p, P_IE), 0);             /* no interrupts: we poll */
    wr(preg(p, P_CMD), rd(preg(p, P_CMD)) | CMD_FRE);
    wr(preg(p, P_CMD), rd(preg(p, P_CMD)) | CMD_ST);
    return true;
}

/* Sends one command on slot 0 and waits for it. `bytes` of data move
   between the drive and the bounce buffer (0 for none). */
static enum ata_result run(int p, uint8_t command, uint64_t lba, uint32_t sectors,
                           uint32_t bytes, bool write) {
    if (!wait_reg(preg(p, P_TFD), TFD_BSY | TFD_DRQ, 0)) return ATA_ERR_TIMEOUT;

    struct cmd_header *h = &ports[p].list[0];
    struct cmd_table *t = ports[p].table;
    memset(t, 0, sizeof *t);

    uint8_t *f = t->fis;
    f[0] = 0x27;                      /* FIS type: register, host to device */
    f[1] = 0x80;                      /* this is a command */
    f[2] = command;
    f[4] = (uint8_t)lba;  f[5] = (uint8_t)(lba >> 8);  f[6] = (uint8_t)(lba >> 16);
    f[7] = 0x40;                      /* LBA addressing */
    f[8] = (uint8_t)(lba >> 24); f[9] = (uint8_t)(lba >> 32); f[10] = (uint8_t)(lba >> 40);
    f[12] = (uint8_t)sectors; f[13] = (uint8_t)(sectors >> 8);

    h->flags = (uint16_t)(5 | (write ? 0x40 : 0));   /* the FIS is 5 dwords */
    h->prdt_entries = bytes ? 1 : 0;
    h->bytes_done = 0;
    if (bytes) {
        t->prd[0].addr_lo = (uint32_t)(uintptr_t)bounce;
        t->prd[0].addr_hi = 0;
        t->prd[0].count = bytes - 1;
    }

    wr(preg(p, P_IS), 0xFFFFFFFF);
    __asm__ volatile ("" ::: "memory");   /* everything above is in RAM before we go */
    wr(preg(p, P_CI), 1);

    uint32_t start = timer_ticks();
    for (uint32_t i = 0; ; i++) {
        if (rd(preg(p, P_IS)) & IS_TFES) break;
        if (!(rd(preg(p, P_CI)) & 1)) break;
        if (timer_ticks() - start > TIMEOUT_TICKS || i > 50000000) return ATA_ERR_TIMEOUT;
    }
    if ((rd(preg(p, P_IS)) & IS_TFES) || (rd(preg(p, P_TFD)) & TFD_ERR)) {
        /* Recover: restart the port so the next command can run. */
        stop_port(p);
        wr(preg(p, P_SERR), 0xFFFFFFFF);
        wr(preg(p, P_IS), 0xFFFFFFFF);
        wr(preg(p, P_CMD), rd(preg(p, P_CMD)) | CMD_FRE);
        wr(preg(p, P_CMD), rd(preg(p, P_CMD)) | CMD_ST);
        return ATA_ERR_DEVICE;
    }
    return ATA_OK;
}

static void identify(struct ata_drive *d, int p) {
    if (run(p, ATA_IDENTIFY, 0, 0, 512, false) != ATA_OK) return;
    const uint16_t *id = (const uint16_t *)bounce;
    uint64_t n = (uint32_t)id[60] | ((uint32_t)id[61] << 16);       /* 28-bit count */
    if (id[83] & (1u << 10))                                       /* 48-bit addressing */
        n = (uint64_t)id[100] | ((uint64_t)id[101] << 16) | ((uint64_t)id[102] << 32) | ((uint64_t)id[103] << 48);
    d->sectors = n > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)n;    /* MyOS counts sectors in 32 bits: 2 TiB */
    for (int i = 0; i < 20; i++) {
        d->model[2 * i]     = (char)(id[27 + i] >> 8);
        d->model[2 * i + 1] = (char)(id[27 + i] & 0xFF);
    }
    d->model[40] = '\0';
    for (int i = 39; i >= 0 && d->model[i] == ' '; i--) d->model[i] = '\0';
    d->present = true;
}

size_t ahci_probe(struct ata_drive *slots, size_t max) {
    const struct pci_device *dev = pci_find_class(0x01, 0x06, 0x01);   /* mass storage, SATA, AHCI */
    if (!dev || pci_bar_is_io(dev->bar[5]) || pci_bar_address(dev->bar[5]) == 0) return 0;

    /* Let it reach memory and move data on its own (memory space + bus master). */
    uint32_t cmd = pci_config_read32(dev->bus, dev->slot, dev->func, 0x04);
    pci_config_write32(dev->bus, dev->slot, dev->func, 0x04, cmd | 0x06);

    abar = (volatile uint8_t *)(uintptr_t)pci_bar_address(dev->bar[5]);
    wr(HBA_GHC, rd(HBA_GHC) | GHC_AE);
    wr(HBA_GHC, rd(HBA_GHC) & ~2u);              /* controller interrupts off */

    uint32_t pages = BOUNCE_SIZE / PAGE_SIZE;
    uint32_t b = pmm_alloc_pages(pages);
    if (!b) return 0;
    bounce = (uint8_t *)(uintptr_t)b;

    size_t found = 0;
    uint32_t implemented = rd(HBA_PI);
    for (int p = 0; p < MAX_PORTS && found < max; p++) {
        if (!(implemented & (1u << p))) continue;
        uint32_t ssts = rd(preg(p, P_SSTS));
        if ((ssts & 0x0F) != 3 || ((ssts >> 8) & 0x0F) != 1) continue;   /* nothing attached, or asleep */
        uint32_t sig = rd(preg(p, P_SIG));
        if (sig != SIG_ATA && sig != SIG_ATAPI) continue;

        struct ata_drive *d = &slots[found];
        memset(d, 0, sizeof *d);
        const char *base = "SATA port ";
        size_t n = 0;
        for (; base[n]; n++) names[p][n] = base[n];
        if (p >= 10) names[p][n++] = (char)('0' + p / 10);
        names[p][n++] = (char)('0' + p % 10);
        names[p][n] = '\0';
        d->position = names[p];
        d->sata = true;
        d->port = (uint8_t)p;

        if (sig == SIG_ATAPI) {
            const char *m = "CD/DVD drive (ATAPI)";
            for (n = 0; m[n]; n++) d->model[n] = m[n];
            d->model[n] = '\0';
            d->present = d->is_atapi = true;
            found++;
            continue;
        }
        if (!start_port(p)) continue;
        identify(d, p);
        if (d->present) found++;
    }
    return found;
}

static enum ata_result check(const struct ata_drive *d, uint32_t lba, uint32_t count) {
    if (!d || !d->present || d->is_atapi || !d->sata || !bounce) return ATA_ERR_NO_DISK;
    if (count == 0 || count > ATA_MAX_SECTORS) return ATA_ERR_RANGE;
    if (lba >= d->sectors || count > d->sectors - lba) return ATA_ERR_RANGE;
    return ATA_OK;
}

enum ata_result ahci_read(const struct ata_drive *d, uint32_t lba, uint32_t count, void *buf) {
    enum ata_result r = check(d, lba, count);
    if (r == ATA_OK) r = run(d->port, ATA_READ_DMA_EXT, lba, count, count * ATA_SECTOR_SIZE, false);
    if (r == ATA_OK) memcpy(buf, bounce, (size_t)count * ATA_SECTOR_SIZE);
    return r;
}

enum ata_result ahci_write(const struct ata_drive *d, uint32_t lba, uint32_t count, const void *buf) {
    enum ata_result r = check(d, lba, count);
    if (r != ATA_OK) return r;
    memcpy(bounce, buf, (size_t)count * ATA_SECTOR_SIZE);
    return run(d->port, ATA_WRITE_DMA_EXT, lba, count, count * ATA_SECTOR_SIZE, true);
}

enum ata_result ahci_flush(const struct ata_drive *d) {
    if (!d || !d->present || d->is_atapi || !d->sata || !bounce) return ATA_ERR_NO_DISK;
    return run(d->port, ATA_FLUSH_EXT, 0, 0, 0, false);
}
