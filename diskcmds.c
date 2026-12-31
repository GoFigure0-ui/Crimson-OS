/* diskcmds.c — commands for looking at the disk directly, one 512-byte
   sector at a time. They always use the first hard disk found. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "diskcmds.h"
#include "ata.h"
#include "memmap.h"
#include "console.h"
#include "string.h"
#include "security.h"
#include "thread.h"

/* Parses a decimal number at *s and advances past it and any spaces after. */
static bool parse_number(const char **s, uint32_t *out) {
    const char *p = *s;
    if (*p < '0' || *p > '9') return false;
    uint32_t n = 0;
    while (*p >= '0' && *p <= '9') {
        if (n > 100000000) return false;  /* keep it sane */
        n = n * 10 + (uint32_t)(*p - '0');
        p++;
    }
    if (*p && *p != ' ') return false;
    while (*p == ' ') p++;
    *s = p;
    *out = n;
    return true;
}

static void print_hex_byte(uint8_t b) {
    const char *digits = "0123456789ABCDEF";
    kputc(digits[b >> 4]);
    kputc(digits[b & 0xF]);
}

static const struct ata_drive *require_disk(void) {
    const struct ata_drive *d = ata_first_disk();
    if (!d) kprint("No hard disk found. Add an IDE or SATA drive to the VM (see 'disks').\n");
    return d;
}

void cmd_disk_list(const char *args) {
    (void)args;
    const struct ata_drive *first = ata_first_disk();
    const struct ata_drive *d;
    for (size_t i = 0; (d = ata_position(i)) != NULL; i++) {
        kprint("  ");
        kprint(d->position);
        kprint(": ");
        if (!d->present) { kprint("(none)\n"); continue; }   /* only IDE positions can be empty */
        kprint(d->model);
        if (!d->is_atapi) {
            kprint(", ");
            kprint_dec(d->sectors / 2048);  /* 2048 sectors = 1 MiB */
            kprint(" MiB");
            if (memmap_from_usb()) kprint("  (left alone: Crimson OS runs from a USB stick)");   /* (Ed11 V2) */
            else if (d == first) kprint("  <- used by the disk commands");
        }
        kputc('\n');
    }
}

/* Shows half a sector (256 bytes) as 16 rows of hex plus the text form. */
void cmd_disk_read(const char *args) {
    uint32_t lba, half = 1;
    const char *p = args;
    if (!parse_number(&p, &lba) || (*p && (!parse_number(&p, &half) || half < 1 || half > 2))) {
        kprint("usage: readsec <sector> [1|2]   (1 = first half, 2 = second half)\n");
        return;
    }
    if (lba == 10) { kprint("Sector 10 holds Crimson OS's machine key: it can't be read.\n"); return; }   /* (Ed9 V3.2) */
    const struct ata_drive *d = require_disk();
    if (!d) return;

    uint8_t buf[ATA_SECTOR_SIZE];
    enum ata_result r = ata_read(d, lba, buf);
    if (r != ATA_OK) { kprint("Error: "); kprint(ata_error_string(r)); kputc('\n'); return; }

    uint32_t start = (half - 1) * 256;
    for (uint32_t row = start; row < start + 256; row += 16) {
        print_hex_byte((uint8_t)(row >> 8)); print_hex_byte((uint8_t)row);
        kprint(": ");
        for (int i = 0; i < 16; i++) { print_hex_byte(buf[row + i]); kputc(' '); }
        kputc(' ');
        for (int i = 0; i < 16; i++) {
            char c = (char)buf[row + i];
            kputc(c >= ' ' && c <= '~' ? c : '.');
        }
        kputc('\n');
    }
}

/* Replaces a whole sector with the given text followed by zeros. */
void cmd_disk_write(const char *args) {
    if (!security_shell_typed("writesec")) return;        /* (Ed9 V3.1) raw writes get round every check */
    uint32_t lba;
    const char *text = args;
    if (!parse_number(&text, &lba) || *text == '\0') {
        kprint("usage: writesec <sector> <text>   (overwrites the whole sector)\n");
        return;
    }
    if (lba == 10) { kprint("Sector 10 holds Crimson OS's machine key: it can't be changed.\n"); return; }   /* (Ed9 V3.2) */
    const struct ata_drive *d = require_disk();
    if (!d) return;

    uint8_t buf[ATA_SECTOR_SIZE];
    memset(buf, 0, sizeof(buf));
    size_t len = strlen(text);
    if (len > sizeof(buf)) len = sizeof(buf);
    memcpy(buf, text, len);

    enum ata_result r = ata_write(d, lba, buf);
    if (r != ATA_OK) { kprint("Error: "); kprint(ata_error_string(r)); kputc('\n'); return; }
    kprint("Wrote "); kprint_dec((uint32_t)len); kprint(" bytes to sector ");
    kprint_dec(lba); kprint(".\n");
}
