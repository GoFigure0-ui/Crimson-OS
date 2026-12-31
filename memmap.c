/* memmap.c — reads the Multiboot information structure the bootloader
   (MyOS's own, in boot/, or GRUB) leaves in memory.
   The part we care about is the memory map: a list of regions, each with a
   start address, a length, and a type (usable RAM, reserved by hardware, ...).
   Addresses and lengths are 64-bit, because the format supports machines
   with more than 4 GiB of RAM. */

#include "memmap.h"
#include "console.h"

/* Only the fields we use; the real structure continues past mmap_addr. */
struct multiboot_info {
    uint32_t flags;          /* which of the fields below are valid */
    uint32_t mem_lower;      /* KiB of memory below 1 MiB   (flags bit 0) */
    uint32_t mem_upper;      /* KiB of memory above 1 MiB   (flags bit 0) */
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count;
    uint32_t mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length;    /* size of the memory map in bytes (flags bit 6) */
    uint32_t mmap_addr;      /* address of the first entry      (flags bit 6) */
} __attribute__((packed));

struct multiboot_mmap_entry {
    uint32_t size;           /* size of the rest of this entry (not counting this field) */
    uint64_t addr;
    uint64_t len;
    uint32_t type;
} __attribute__((packed));

#define MB_FLAG_MEM  (1 << 0)
#define MB_FLAG_MODS (1 << 3)

/* A file the bootloader loaded for us (a "module"). */
struct multiboot_module {
    uint32_t start, end;     /* where it is in memory: [start, end) */
    uint32_t name;           /* address of its command line, e.g. "/boot/ai.myai" */
    uint32_t reserved;
} __attribute__((packed));
#define MB_FLAG_MMAP (1 << 6)

/* Symbols defined in linker.ld. Only their addresses are meaningful. */
extern char kernel_start[], kernel_end[];

static const struct multiboot_info *info = 0;

/* Multiboot flag bit 9: boot_loader_name, at offset 64 (past the fields
   declared in struct multiboot_info above). The string may be in memory
   the page allocator later hands out (GRUB doesn't say where it puts it),
   so we keep a copy. */
#define MB_FLAG_LOADER_NAME (1 << 9)
static char loader_name[40] = "an unknown bootloader";

static void save_loader_name(void) {
    if (!(info->flags & MB_FLAG_LOADER_NAME)) return;
    const char *s = (const char *)(uintptr_t)*(const uint32_t *)((const uint8_t *)info + 64);
    if (!s || !*s) return;
    size_t i = 0;
    for (; s[i] && i < sizeof loader_name - 1; i++) loader_name[i] = s[i];
    loader_name[i] = '\0';
}

const char *memmap_loader_name(void) { return loader_name; }

/* (Ed11 V2) The kernel's command line: words from the loader (or grub.cfg), like
   "usb". Copied at once, like the name. */
#define MB_FLAG_CMD (1 << 2)
static char command_line[128];
static bool from_usb;
static void save_command_line(void) {
    if (!(info->flags & MB_FLAG_CMD) || !info->cmdline) return;
    const char *s = (const char *)(uintptr_t)info->cmdline;
    size_t i = 0;
    for (; s[i] && i < sizeof command_line - 1; i++) command_line[i] = s[i];
    command_line[i] = '\0';
    from_usb = memmap_option("usb");
}
bool memmap_option(const char *word) {
    for (const char *p = command_line; *p; ) {
        const char *w = word;
        while (*w && *p == *w) { p++; w++; }
        if (!*w && (!*p || *p == ' ')) return true;
        while (*p && *p != ' ') p++;
        while (*p == ' ') p++;
    }
    return false;
}
bool memmap_from_usb(void) { return from_usb; }

bool memmap_init(uint32_t magic, uint32_t info_addr) {
    if (magic != MULTIBOOT_BOOTLOADER_MAGIC) return false;
    info = (const struct multiboot_info *)(uintptr_t)info_addr;
    save_loader_name();
    save_command_line();
    return (info->flags & MB_FLAG_MMAP) != 0;
}

static const char *type_name(uint32_t type) {
    switch (type) {
        case 1:  return "Available";
        case 2:  return "Reserved";
        case 3:  return "ACPI (reclaimable)";
        case 4:  return "ACPI NVS";
        case 5:  return "Bad memory";
        default: return "Unknown";
    }
}

/* Prints a 64-bit value as 0x followed by 16 hex digits. */
static void print_hex64(uint64_t n) {
    const char *digits = "0123456789ABCDEF";
    kprint("0x");
    for (int shift = 60; shift >= 0; shift -= 4)
        kputc(digits[(n >> shift) & 0xF]);
}

/* Prints n right-aligned in a field `width` characters wide. */
static void print_dec_padded(uint32_t n, int width) {
    int digits = 1;
    for (uint32_t t = n; t >= 10; t /= 10) digits++;
    for (int i = digits; i < width; i++) kputc(' ');
    kprint_dec(n);
}

void memmap_print(void) {
    if (!info || !(info->flags & MB_FLAG_MMAP)) {
        kprint("No memory map available from the bootloader.\n");
        return;
    }

    kprint("Start               End                           Size  Type\n");

    uint64_t usable = 0;
    uint32_t addr = info->mmap_addr;
    uint32_t end  = info->mmap_addr + info->mmap_length;

    while (addr < end) {
        const struct multiboot_mmap_entry *e = (const struct multiboot_mmap_entry *)(uintptr_t)addr;

        print_hex64(e->addr);
        kprint("  ");
        print_hex64(e->addr + e->len - 1);
        print_dec_padded((uint32_t)(e->len >> 10), 12);
        kprint(" KiB  ");
        kprint(type_name(e->type));
        kputc('\n');

        if (e->type == 1) usable += e->len;
        addr += e->size + sizeof(e->size);  /* entries can vary in size */
    }

    kprint("\nUsable RAM: ");
    kprint_dec((uint32_t)(usable >> 10));
    kprint(" KiB (");
    kprint_dec((uint32_t)(usable >> 20));
    kprint(" MiB)\n");

    uint32_t ks = (uint32_t)(uintptr_t)kernel_start, ke = (uint32_t)(uintptr_t)kernel_end;
    kprint("Kernel:     ");
    kprint_hex(ks); kprint(" - "); kprint_hex(ke - 1);
    kprint(" (");
    kprint_dec((ke - ks) >> 10);
    kprint(" KiB, including its 16 KiB stack and page tables)\n");
}

bool memmap_region(size_t i, uint64_t *base, uint64_t *len, uint32_t *type) {
    if (!info || !(info->flags & MB_FLAG_MMAP)) return false;
    uint32_t addr = info->mmap_addr;
    uint32_t end  = info->mmap_addr + info->mmap_length;
    for (size_t n = 0; addr < end; n++) {
        const struct multiboot_mmap_entry *e = (const struct multiboot_mmap_entry *)(uintptr_t)addr;
        if (n == i) {
            *base = e->addr;
            *len  = e->len;
            *type = e->type;
            return true;
        }
        addr += e->size + sizeof(e->size);
    }
    return false;
}

bool memmap_module_find(const char *name, uint32_t *start, uint32_t *end) {
    if (!info || !(info->flags & MB_FLAG_MODS)) return false;
    const struct multiboot_module *m = (const struct multiboot_module *)(uintptr_t)info->mods_addr;
    for (size_t i = 0; i < info->mods_count; i++) {
        const char *s = (const char *)(uintptr_t)m[i].name, *n = name;
        if (!s) continue;
        while (*s == ' ') s++;
        while (*n && *s == *n) { s++; n++; }
        if (*n == '\0' && (*s == '\0' || *s == ' ')) { *start = m[i].start; *end = m[i].end; return true; }
    }
    return false;
}

bool memmap_module(size_t i, uint32_t *start, uint32_t *end) {
    if (!info || !(info->flags & MB_FLAG_MODS) || i >= info->mods_count) return false;
    const struct multiboot_module *m = (const struct multiboot_module *)(uintptr_t)info->mods_addr;
    *start = m[i].start;
    *end   = m[i].end;
    return true;
}

size_t memmap_boot_data(uint32_t starts[MEMMAP_BOOT_RANGES], uint32_t ends[MEMMAP_BOOT_RANGES]) {
    if (!info) return 0;
    size_t n = 0;
    /* The full Multiboot 1 information structure is 116 bytes; we only
       declare the fields we use, so reserve the real size. */
    starts[n] = (uint32_t)(uintptr_t)info;
    ends[n++] = (uint32_t)(uintptr_t)info + 116;
    if (info->flags & MB_FLAG_MMAP) {
        starts[n] = info->mmap_addr;
        ends[n++] = info->mmap_addr + info->mmap_length;
    }
    /* Modules: the list of them, and the first two files themselves. */
    if ((info->flags & MB_FLAG_MODS) && info->mods_count) {
        starts[n] = info->mods_addr;
        ends[n++] = info->mods_addr + info->mods_count * sizeof(struct multiboot_module);
        for (size_t i = 0; i < info->mods_count && n < MEMMAP_BOOT_RANGES; i++)
            memmap_module(i, &starts[n], &ends[n]), n++;
    }
    return n;
}
