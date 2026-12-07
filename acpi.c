/* acpi.c — switching the machine off.

   PCs describe their power controls in ACPI tables that the firmware leaves
   in memory:

     RSDP  "RSD PTR ", found by searching the BIOS area; points to...
     RSDT  (or XSDT, its 64-bit version): a list of all the other tables
     FADT  signature "FACP": the I/O port of the power control register
           (PM1a_CNT), and where the DSDT is
     DSDT  the firmware's own program (in "AML" bytecode). Somewhere in it,
           an object named _S5_ ("soft off") holds the value to write.

   Writing that value, plus the "sleep enable" bit, into PM1a_CNT turns
   the machine off. A complete AML interpreter is a big project; like most
   hobby kernels we just find the bytes of _S5_ and read its two numbers,
   which works on virtual machines and most real PCs. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "acpi.h"
#include "io.h"
#include "string.h"
#include "timer.h"

struct sdt_header {
    char     signature[4];
    uint32_t length;
    uint8_t  revision, checksum;
    char     oem[6], oem_table[8];
    uint32_t oem_revision, creator_id, creator_revision;
} __attribute__((packed));

#define FADT_DSDT        40
#define FADT_SMI_CMD     48
#define FADT_ACPI_ENABLE 52
#define FADT_PM1A_CNT    64
#define FADT_PM1B_CNT    68
#define FADT_X_DSDT      140

#define SLP_EN  (1u << 13)
#define SCI_EN  1u

static bool sum_ok(const void *p, size_t n) {
    const uint8_t *b = p;
    uint8_t s = 0;
    for (size_t i = 0; i < n; i++) s += b[i];
    return s == 0;
}

/* Only memory below 4 GiB is mapped. */
static const void *phys(uint64_t addr) {
    return addr && addr < 0x100000000ull ? (const void *)(uintptr_t)addr : NULL;
}

static const uint8_t *find_rsdp(void) {
    /* 1. The first KiB of the "extended BIOS data area"; its segment is at 0x40E. */
    const volatile uint16_t *bda = (const volatile uint16_t *)(uintptr_t)0x40E;
    __asm__ ("" : "+r"(bda));   /* GCC objects to fixed low addresses; this hides where it came from */
    uintptr_t ebda = (uintptr_t)*bda << 4;
    /* 2. The BIOS read-only area, 0xE0000-0xFFFFF. */
    uintptr_t ranges[2][2] = { { ebda, ebda + 1024 }, { 0xE0000, 0x100000 } };
    for (int r = 0; r < 2; r++) {
        if (ranges[r][0] == 0) continue;
        for (uintptr_t a = ranges[r][0]; a + 20 <= ranges[r][1]; a += 16) {
            const uint8_t *p = (const uint8_t *)a;
            if (memcmp(p, "RSD PTR ", 8) == 0 && sum_ok(p, 20)) return p;
        }
    }
    return NULL;
}

static const struct sdt_header *find_table(const uint8_t *rsdp, const char *sig) {
    uint8_t revision = rsdp[15];
    uint64_t xsdt = revision >= 2 ? *(const uint64_t *)(rsdp + 24) : 0;
    const struct sdt_header *root = phys(xsdt);
    size_t entry_size = 8;
    if (!root) { root = phys(*(const uint32_t *)(rsdp + 16)); entry_size = 4; }
    if (!root || !sum_ok(root, root->length)) return NULL;

    const uint8_t *entries = (const uint8_t *)root + sizeof(struct sdt_header);
    size_t n = (root->length - sizeof(struct sdt_header)) / entry_size;
    for (size_t i = 0; i < n; i++) {
        uint64_t addr = entry_size == 8 ? *(const uint64_t *)(entries + 8 * i)
                                        : *(const uint32_t *)(entries + 4 * i);
        const struct sdt_header *t = phys(addr);
        if (t && memcmp(t->signature, sig, 4) == 0) return t;
    }
    return NULL;
}

/* Reads the two "sleep type" numbers from the DSDT's _S5_ package. */
static bool find_s5(const struct sdt_header *dsdt, uint16_t *typ_a, uint16_t *typ_b) {
    const uint8_t *p = (const uint8_t *)dsdt + sizeof(struct sdt_header);
    const uint8_t *end = (const uint8_t *)dsdt + dsdt->length;
    for (; p + 4 < end; p++) {
        if (memcmp(p, "_S5_", 4) != 0) continue;
        /* It must be "Name(_S5_, Package(...))": a NameOp (0x08) just before,
           maybe with a root prefix '\', and a PackageOp (0x12) after. */
        bool named = p[-1] == 0x08 || (p[-2] == 0x08 && p[-1] == '\\');
        if (!named || p + 12 > end || p[4] != 0x12) continue;
        const uint8_t *q = p + 5;
        q += ((*q & 0xC0) >> 6) + 2;          /* skip the package length and element count */
        if (*q == 0x0A) q++;                  /* BytePrefix */
        *typ_a = (uint16_t)(*q++ << 10);
        if (*q == 0x0A) q++;
        *typ_b = (uint16_t)(*q << 10);
        return true;
    }
    return false;
}

static void acpi_off(void) {
    const uint8_t *rsdp = find_rsdp();
    if (!rsdp) return;
    const uint8_t *fadt = (const uint8_t *)find_table(rsdp, "FACP");
    if (!fadt) return;
    uint32_t len = ((const struct sdt_header *)fadt)->length;

    const struct sdt_header *dsdt = NULL;
    if (len >= FADT_X_DSDT + 8) dsdt = phys(*(const uint64_t *)(fadt + FADT_X_DSDT));
    if (!dsdt) dsdt = phys(*(const uint32_t *)(fadt + FADT_DSDT));
    if (!dsdt || memcmp(dsdt->signature, "DSDT", 4) != 0) return;

    uint16_t typ_a, typ_b;
    if (!find_s5(dsdt, &typ_a, &typ_b)) return;

    uint16_t pm1a = (uint16_t)*(const uint32_t *)(fadt + FADT_PM1A_CNT);
    uint16_t pm1b = (uint16_t)*(const uint32_t *)(fadt + FADT_PM1B_CNT);
    uint32_t smi_cmd = *(const uint32_t *)(fadt + FADT_SMI_CMD);
    uint8_t enable = fadt[FADT_ACPI_ENABLE];
    if (!pm1a) return;

    /* ACPI may still be off (the firmware is handling power itself). Ask it
       to switch over, and give it up to 3 seconds. */
    if (!(inw(pm1a) & SCI_EN) && smi_cmd && enable) {
        outb((uint16_t)smi_cmd, enable);
        for (int i = 0; i < 300 && !(inw(pm1a) & SCI_EN); i++) timer_sleep_ms(10);
    }

    outw(pm1a, typ_a | SLP_EN);
    if (pm1b) outw(pm1b, typ_b | SLP_EN);
    timer_sleep_ms(100);
}

void acpi_power_off(void) {
    acpi_off();
    /* Still here? Shortcuts that emulators accept: */
    outw(0x604, 0x2000);    /* QEMU (newer machine types) */
    outw(0xB004, 0x2000);   /* Bochs and older QEMU */
    outw(0x4004, 0x3400);   /* VirtualBox */
    timer_sleep_ms(100);
}
