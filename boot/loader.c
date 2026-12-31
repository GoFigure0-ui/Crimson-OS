/* boot/loader.c — stage 2 of Crimson OS's bootloader, the part written in C.

   stage2.s switches to 32-bit protected mode and calls loader_main(). From
   here we do what GRUB used to do for Crimson OS:
     1. switch on the A20 line, so memory above 1 MiB really is memory,
     2. ask the BIOS for the memory map,
     3. find /boot/myos.bin on the CD and copy the kernel to 1 MiB,
     4. load the files Crimson OS looks up by name ("modules"): the programs,
        and the AI's model and instructions if the CD has them,
     5. fill in a Multiboot information structure and jump to the kernel.
   (The graphics screen comes in milestone 4.)

   The BIOS does the actual reading and asking; bios_int() in stage2.s
   calls it from here. Text goes to the screen (through the BIOS) and to
   the serial port (COM1). */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ---------- From stage1.s and stage2.s ---------- */

struct bios_regs {
    uint32_t eax, ebx, ecx, edx, esi, edi, ebp;
    uint16_t ds, es;
    uint32_t eflags;             /* out only: bit 0 is the carry flag */
} __attribute__((packed));
#define CARRY 1u

void bios_int(uint8_t n, struct bios_regs *r);
void start_kernel(uint32_t entry, uint32_t info) __attribute__((noreturn));

extern uint8_t  boot_drive;      /* the CD drive's BIOS number */
extern uint32_t bi_pvd_lba;      /* where the CD's volume descriptor is */
extern uint8_t  from_usb;        /* (Ed11 V2) 1: this "CD" is a USB stick, with 512-byte sectors */
extern uint8_t  live;            /* 1: leave the PC's own disks alone */

/* ---------- Memory the loader uses ----------
   All below 1 MiB, which Crimson OS keeps to itself (pmm.c), so anything left
   here, like the Multiboot information, is safe once Crimson OS is running.
   The BIOS can only reach these with a real-mode segment:offset address. */
#define MB_INFO_ADDR   0x10000   /* the Multiboot information (116 bytes) */
#define MB_MMAP_ADDR   0x10100   /* its memory map */
#define MB_MMAP_MAX    128       /* entries (24 bytes each: to 0x10D00) */
#define MB_MODS_ADDR   0x10E00   /* the module list (16 bytes each) */
#define MB_NAME_ADDR   0x11000   /* the loader's name, then the module names */
#define MB_CMD_ADDR    0x11F00   /* (Ed11 V2) the kernel's command line */
#define E820_ADDR      0x12000   /* one memory map entry from the BIOS */
#define DAP_ADDR       0x12100   /* a disk address packet (CD reads) */
#define SCRATCH_ADDR   0x13000   /* 8 KB: the start of the kernel file */
#define VBE_INFO_ADDR  0x16000   /* the graphics card's VBE information (512 bytes) */
#define VBE_MODE_ADDR  0x16200   /* one screen mode's details (256 bytes) */
#define DISK_BUF_ADDR  0x20000   /* CD sectors arrive here first ... */
#define DISK_BUF_SECTS 31        /* ... up to 31 of them (62 KB; 124 of a stick's sectors, and a BIOS takes at most 127) */
#define SECTOR         2048      /* bytes in a CD sector */

#define SEG(a) ((uint16_t)((uint32_t)(a) >> 4))    /* real-mode segment ... */
#define OFF(a) ((uint16_t)((uint32_t)(a) & 0xF))   /* ... and offset */

/* ---------- Small helpers ---------- */

/* GCC may call these for struct copies and clears, so they keep their names. */
void *memcpy(void *dst, const void *src, size_t n) {
    void *d = dst;
    __asm__ volatile ("rep movsb" : "+D"(d), "+S"(src), "+c"(n) :: "memory");
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    void *d = dst;
    __asm__ volatile ("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory");
    return dst;
}

static inline void outb(uint16_t port, uint8_t v) {
    __asm__ volatile ("outb %0, %1" :: "a"(v), "Nd"(port));
}

static inline uint8_t inb(uint16_t port) {
    uint8_t v;
    __asm__ volatile ("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

/* ---------- Text output ---------- */

/* False once the screen is in graphics mode: from then on, text only goes
   to the serial port (the BIOS's text would scribble on Crimson OS's screen). */
static bool screen_is_text = true;

static void putc(char c) {
    if (c == '\n') putc('\r');
    if (screen_is_text) {
        struct bios_regs r = {0};
        r.eax = 0x0E00 | (uint8_t)c;        /* BIOS "teletype" */
        r.ebx = 0x0007;                     /* page 0, light grey */
        bios_int(0x10, &r);
    }
    for (int i = 0; i < 100000 && !(inb(0x3FD) & 0x20); i++) ;  /* COM1 ready? */
    outb(0x3F8, (uint8_t)c);
}

static void print(const char *s) {
    while (*s) putc(*s++);
}

static void print_dec(uint32_t n) {
    char buf[11];
    int i = 0;
    do { buf[i++] = (char)('0' + n % 10); n /= 10; } while (n);
    while (i) putc(buf[--i]);
}

static void print_hex(uint32_t n) {
    print("0x");
    for (int shift = 28; shift >= 0; shift -= 4)
        putc("0123456789ABCDEF"[(n >> shift) & 0xF]);
}

static void __attribute__((noreturn)) fail(const char *why) {
    print("\nCan't start Crimson OS: ");
    print(why);
    print("\n");
    for (;;) __asm__ volatile ("cli; hlt");
}

/* ---------- 1. The A20 line ----------
   The original PC had 20 address lines; address 1 MiB wrapped round to 0,
   and some old programs relied on it. Later PCs kept that behaviour, with
   a switch ("A20") to turn it off. Until it's off, every other MiB is a
   copy of the one below. There are three common ways to flip the switch;
   we try them from the most to the least polite. */

static bool a20_is_on(void) {
    volatile uint32_t *low  = (volatile uint32_t *)0x00012F00;
    volatile uint32_t *high = (volatile uint32_t *)0x00112F00;   /* low + 1 MiB */
    uint32_t save_low = *low, save_high = *high;
    bool on = true;
    for (uint32_t i = 0; i < 2 && on; i++) {      /* two patterns: no fluke */
        *low  = 0x5A5A0000u + i;
        *high = 0xA5A50000u + i;
        on = (*low != *high);                     /* wrapped: same memory */
    }
    *high = save_high;
    *low  = save_low;
    return on;
}

/* Waits until the keyboard controller can take a byte. False if it never
   can (some machines, like the UTM one, have no keyboard controller). */
static bool kbc_wait_input(void) {
    for (uint32_t i = 0; i < 100000; i++)
        if (!(inb(0x64) & 0x02)) return true;
    return false;
}

static bool kbc_wait_output(void) {
    for (uint32_t i = 0; i < 100000; i++)
        if (inb(0x64) & 0x01) return true;
    return false;
}

static bool a20_settled(void) {             /* some chipsets take a moment */
    for (int i = 0; i < 1000; i++)
        if (a20_is_on()) return true;
    return false;
}

static const char *enable_a20(void) {
    if (a20_is_on()) return "already on";

    struct bios_regs r = {0};               /* 1. Ask the BIOS. */
    r.eax = 0x2401;
    bios_int(0x15, &r);
    if (a20_settled()) return "switched on by the BIOS";

    uint8_t v = inb(0x92);                  /* 2. "Fast A20": port 0x92, bit 1. */
    if (!(v & 0x02)) outb(0x92, (uint8_t)((v | 0x02) & ~0x01));   /* (bit 0 resets!) */
    if (a20_settled()) return "switched on through port 0x92";

    /* 3. The keyboard controller's output port, bit 1 (the original way). */
    if (kbc_wait_input()) {
        outb(0x64, 0xAD);                   /* keyboard off while we do this */
        kbc_wait_input();
        outb(0x64, 0xD0);                   /* read the output port */
        if (kbc_wait_output()) {
            uint8_t port = inb(0x60);
            kbc_wait_input();
            outb(0x64, 0xD1);               /* write the output port */
            kbc_wait_input();
            outb(0x60, port | 0x02);
        }
        kbc_wait_input();
        outb(0x64, 0xAE);                   /* keyboard back on */
        kbc_wait_input();
        if (a20_settled()) return "switched on through the keyboard controller";
    }
    return NULL;
}

/* ---------- 2. The memory map ----------
   BIOS function E820 lists the machine's memory one region at a time:
   start, length and type (1 = usable RAM). Multiboot passes the same list
   on, with a 4-byte size in front of each entry. */

struct e820_entry {
    uint64_t base, len;
    uint32_t type;
    uint32_t acpi;               /* ACPI 3 extra bits; bit 0 = "use this entry" */
} __attribute__((packed));

struct mb_mmap_entry {
    uint32_t size;               /* of the rest of the entry: 20 */
    uint64_t addr, len;
    uint32_t type;
} __attribute__((packed));

#define SMAP 0x534D4150          /* "SMAP": E820's signature */

static uint32_t read_memory_map(struct mb_mmap_entry *out, uint32_t max) {
    volatile struct e820_entry *e = (volatile struct e820_entry *)E820_ADDR;
    uint32_t n = 0, next = 0;
    do {
        memset((void *)e, 0, sizeof *e);
        e->acpi = 1;             /* if the BIOS doesn't write this, keep the entry */
        struct bios_regs r = {0};
        r.eax = 0xE820;
        r.ebx = next;            /* 0 the first time, then what it handed back */
        r.ecx = sizeof *e;
        r.edx = SMAP;
        r.es  = SEG(E820_ADDR);
        r.edi = OFF(E820_ADDR);
        bios_int(0x15, &r);
        if ((r.eflags & CARRY) || r.eax != SMAP) break;   /* none, or no more */
        bool keep = e->len != 0 && (r.ecx < 24 || (e->acpi & 1));
        if (keep && n < max) {
            out[n].size = 20;
            out[n].addr = e->base;
            out[n].len  = e->len;
            out[n].type = e->type;
            n++;
        }
        next = r.ebx;
    } while (next != 0);
    return n;
}

/* Is [start, end) inside usable RAM, by the map? */
static bool is_usable(const struct mb_mmap_entry *map, uint32_t n, uint64_t start, uint64_t end) {
    for (uint32_t i = 0; i < n; i++)
        if (map[i].type == 1 && map[i].addr <= start && end <= map[i].addr + map[i].len)
            return true;
    return false;
}

/* ---------- 3. Reading the CD ---------- */

struct dap {                     /* "disk address packet" for INT 13h AH=42h */
    uint8_t  size, zero;
    uint16_t count;
    uint16_t off, seg;
    uint64_t lba;
} __attribute__((packed));

/* Reads `count` (at most DISK_BUF_SECTS) sectors into the disk buffer. */
static void cd_read_sectors(uint32_t lba, uint32_t count) {
    for (int attempt = 0; ; attempt++) {
        volatile struct dap *d = (volatile struct dap *)DAP_ADDR;
        d->size = 0x10;
        d->zero = 0;
        d->count = (uint16_t)(from_usb ? count * 4 : count);
        d->off = OFF(DISK_BUF_ADDR);
        d->seg = SEG(DISK_BUF_ADDR);
        d->lba = from_usb ? (uint64_t)lba * 4 : lba;
        struct bios_regs r = {0};
        r.eax = 0x4200;
        r.edx = boot_drive;
        r.ds  = SEG(DAP_ADDR);
        r.esi = OFF(DAP_ADDR);
        bios_int(0x13, &r);
        if (!(r.eflags & CARRY)) return;
        if (attempt == 2) {
            print(from_usb ? "\nUSB stick: read failed at sector " : "\nCD read failed at sector ");
            print_dec(lba);
            print(", BIOS error ");
            print_hex((r.eax >> 8) & 0xFF);
            fail(from_usb ? "the USB stick couldn't be read" : "the CD couldn't be read");
        }
        struct bios_regs reset = {0};       /* reset the drive and try again */
        reset.edx = boot_drive;
        bios_int(0x13, &reset);
    }
}

/* Copies `len` bytes, starting `offset` bytes into the file that begins at
   sector `lba`, to `dest` (anywhere in memory). */
static void cd_read(uint32_t lba, uint32_t offset, void *dest, uint32_t len) {
    uint8_t *d = dest;
    lba += offset / SECTOR;
    offset %= SECTOR;
    while (len) {
        uint32_t count = (offset + len + SECTOR - 1) / SECTOR;
        if (count > DISK_BUF_SECTS) count = DISK_BUF_SECTS;
        cd_read_sectors(lba, count);
        uint32_t take = count * SECTOR - offset;
        if (take > len) take = len;
        memcpy(d, (const uint8_t *)DISK_BUF_ADDR + offset, take);
        d += take;
        len -= take;
        lba += count;
        offset = 0;
    }
}

/* ---------- The CD's file system (ISO 9660) ----------
   Folders are lists of "directory records". We use the plain ISO 9660
   names, which xorriso writes in capitals, cut to 8.3 and ending ";1":
   /boot/myos.bin is BOOT/MYOS.BIN;1. Names are compared ignoring case and
   the ";1". */

struct iso_file {
    uint32_t lba, size;
    bool is_dir;
};

static char upper(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }

/* Does the on-CD name (len bytes) match `want`, up to `want_len`? */
static bool iso_name_matches(const char *name, uint32_t len, const char *want, uint32_t want_len) {
    for (uint32_t i = 0; i < len; i++)
        if (name[i] == ';') { len = i; break; }            /* drop ";1" */
    if (len && name[len - 1] == '.') len--;               /* "FILE." = "FILE" */
    if (len != want_len) return false;
    for (uint32_t i = 0; i < len; i++)
        if (upper(name[i]) != upper(want[i])) return false;
    return true;
}

static void iso_record(const uint8_t *rec, struct iso_file *out) {
    out->lba    = *(const uint32_t *)(rec + 2);           /* little-endian copies */
    out->size   = *(const uint32_t *)(rec + 10);
    out->is_dir = (rec[25] & 0x02) != 0;
}

static bool iso_find_in(const struct iso_file *dir, const char *want, uint32_t want_len,
                        struct iso_file *out) {
    uint32_t sectors = (dir->size + SECTOR - 1) / SECTOR;
    for (uint32_t s = 0; s < sectors; s++) {
        cd_read_sectors(dir->lba + s, 1);
        const uint8_t *p = (const uint8_t *)DISK_BUF_ADDR;
        for (uint32_t i = 0; i + 33 < SECTOR; ) {
            uint8_t rec_len = p[i];
            if (rec_len == 0) break;            /* records never cross sectors */
            uint8_t name_len = p[i + 32];
            if (iso_name_matches((const char *)p + i + 33, name_len, want, want_len)) {
                iso_record(p + i, out);
                return true;
            }
            i += rec_len;
        }
    }
    return false;
}

/* Finds a file by its path, like "/boot/myos.bin". */
static bool iso_find(const char *path, struct iso_file *out) {
    cd_read_sectors(bi_pvd_lba, 1);
    const uint8_t *pvd = (const uint8_t *)DISK_BUF_ADDR;
    if (pvd[0] != 1 || pvd[1] != 'C' || pvd[2] != 'D' || pvd[3] != '0' || pvd[4] != '0' || pvd[5] != '1')
        fail("the CD's volume descriptor isn't where it should be");
    struct iso_file cur;
    iso_record(pvd + 156, &cur);                /* the root folder */

    while (*path) {
        while (*path == '/') path++;
        if (!*path) break;
        uint32_t len = 0;
        while (path[len] && path[len] != '/') len++;
        if (!cur.is_dir || !iso_find_in(&cur, path, len, &cur)) return false;
        path += len;
    }
    *out = cur;
    return true;
}

/* ---------- 4. The kernel ----------
   myos.bin is a 64-bit ELF file. Its "program headers" say which parts of
   the file go where in memory; anything past a part's file size (.bss) is
   zeroed. Crimson OS also has a Multiboot header near the start, which is how we
   check that this really is a kernel we can start. */

struct elf64_header {
    uint8_t  ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} __attribute__((packed));

struct elf64_phdr {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
} __attribute__((packed));

#define PT_LOAD   1
#define MAX_PHDRS 16

/* The screen the kernel asks for in its Multiboot header (boot.s). */
static struct {
    bool wanted;                 /* header flag bit 2 */
    uint32_t width, height, bpp; /* 0 = "don't mind" */
} video_request;

/* Finds the Multiboot header (magic, flags, checksum adding up to 0, on a
   4-byte boundary) and notes the screen the kernel would like. */
static bool read_multiboot_header(const uint8_t *start, uint32_t len) {
    for (uint32_t i = 0; i + 12 <= len; i += 4) {
        const uint32_t *h = (const uint32_t *)(start + i);
        if (h[0] != 0x1BADB002 || h[0] + h[1] + h[2] != 0) continue;
        /* Video fields: mode type, width, height, depth at bytes 32-44
           (mode type 0 = a graphics screen). */
        if ((h[1] & (1u << 2)) && i + 48 <= len && h[8] == 0) {
            video_request.wanted = true;
            video_request.width  = h[9];
            video_request.height = h[10];
            video_request.bpp    = h[11];
        }
        return true;
    }
    return false;
}

/* Loads the kernel. Returns its entry point; *end is where it ends. */
static uint32_t load_kernel(const struct iso_file *f, const struct mb_mmap_entry *map,
                            uint32_t map_n, uint32_t *end) {
    uint32_t head = f->size < 8192 ? f->size : 8192;
    uint8_t *scratch = (uint8_t *)SCRATCH_ADDR;
    cd_read(f->lba, 0, scratch, head);
    if (!read_multiboot_header(scratch, head))
        fail("/boot/myos.bin has no Multiboot header in its first 8 KB");

    const struct elf64_header *h = (const struct elf64_header *)scratch;
    if (head < sizeof *h || h->ident[0] != 0x7F || h->ident[1] != 'E' || h->ident[2] != 'L' ||
        h->ident[3] != 'F' || h->ident[4] != 2 || h->machine != 0x3E)
        fail("/boot/myos.bin isn't a 64-bit x86 ELF file");
    if (h->phnum == 0 || h->phnum > MAX_PHDRS || h->phentsize != sizeof(struct elf64_phdr))
        fail("/boot/myos.bin has unexpected program headers");
    if (h->entry >= 0x100000000ull)
        fail("the kernel's entry point is above 4 GiB");
    uint32_t entry = (uint32_t)h->entry;

    struct elf64_phdr ph[MAX_PHDRS];
    cd_read(f->lba, (uint32_t)h->phoff, ph, h->phnum * sizeof ph[0]);

    *end = 0;
    for (uint32_t i = 0; i < h->phnum; i++) {
        if (ph[i].type != PT_LOAD || ph[i].memsz == 0) continue;
        uint64_t start = ph[i].paddr, stop = ph[i].paddr + ph[i].memsz;
        if (start < 0x100000 || stop > 0x100000000ull)
            fail("a part of the kernel isn't between 1 MiB and 4 GiB");
        if (ph[i].filesz > ph[i].memsz || ph[i].offset + ph[i].filesz > f->size)
            fail("a part of the kernel is bigger than the file");
        if (!is_usable(map, map_n, start, stop))
            fail("a part of the kernel would go where there's no usable RAM");

        print("  ");
        print_hex((uint32_t)start);
        print(" - ");
        print_hex((uint32_t)stop - 1);
        print("  ");
        print_dec((uint32_t)(ph[i].memsz >> 10));
        print(" KB\n");

        cd_read(f->lba, (uint32_t)ph[i].offset, (void *)(uintptr_t)start, (uint32_t)ph[i].filesz);
        memset((void *)(uintptr_t)(start + ph[i].filesz), 0, (size_t)(ph[i].memsz - ph[i].filesz));
        if ((uint32_t)stop > *end) *end = (uint32_t)stop;
    }
    if (*end == 0) fail("/boot/myos.bin has nothing to load");
    return entry;
}

/* ---------- 5. Modules ----------
   The files Crimson OS finds by name (memmap_module_find): the same ones that
   grub.cfg loads. Each goes on the next 4 KB boundary after the kernel (or
   the module before), in usable RAM below 4 GiB. Where a file doesn't fit,
   a required one stops the boot; an optional one is left out with a note,
   and Crimson OS says the feature is missing (GRUB stopped with "out of memory"). */

struct module_file {
    const char *path;            /* on the CD */
    const char *name;            /* what Crimson OS looks it up by */
    bool required;
    const char *needs;           /* only loaded if this one was (or NULL) */
};

static const struct module_file module_files[] = {
    { "/boot/apps.bin", "apps",     true,  NULL },        /* the programs */
    { "/boot/ai-do.myai", "ai-do",  false, NULL },        /* the AI's model for `do`: first, in case only one fits */
    { "/boot/ai.myai",  "ai-model", false, NULL },        /* ...and for `ai` */
    { "/boot/ai.kv",    "ai-kv",    false, NULL },        /* their pre-read instructions (2 MB) */
};
#define MODULE_FILES (sizeof module_files / sizeof module_files[0])

struct mb_module {
    uint32_t start, end;         /* [start, end) */
    uint32_t string;             /* address of its name */
    uint32_t reserved;
} __attribute__((packed));

#define PAGE 4096u
static uint32_t page_up(uint32_t a) { return (a + PAGE - 1) & ~(PAGE - 1); }

/* The first 4 KB-aligned address at or after `from` where `size` bytes fit
   in usable RAM below 4 GiB, or 0 if there's none. */
static uint32_t find_room(const struct mb_mmap_entry *map, uint32_t n, uint32_t from, uint32_t size) {
    uint64_t best = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (map[i].type != 1) continue;
        uint64_t s = map[i].addr, e = map[i].addr + map[i].len;
        if (e > 0x100000000ull) e = 0x100000000ull;
        uint64_t a = s < from ? from : s;
        a = (a + PAGE - 1) & ~(uint64_t)(PAGE - 1);
        if (a + size <= e && (best == 0 || a < best)) best = a;
    }
    return (uint32_t)best;
}

/* An optional file has to leave this much memory for Crimson OS and its
   programs, or it's left out: a PC that starts without the AI is better
   than one that's full once it has started. */
#define KEEP_FREE (256u << 20)

/* How much usable RAM below 4 GiB there is from `from` on. */
static uint32_t room_after(const struct mb_mmap_entry *map, uint32_t n, uint32_t from) {
    uint64_t sum = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (map[i].type != 1) continue;
        uint64_t s = map[i].addr, e = map[i].addr + map[i].len;
        if (e > 0x100000000ull) e = 0x100000000ull;
        if (s < from) s = from;
        if (e > s) sum += e - s;
    }
    return sum > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)sum;
}

/* (Ed11 V2) Keys while it loads, which can take minutes from a slow stick:
   N: without the AI's files (also halfway), Q: without the sound card. */
static bool skip_ai, no_sound;
static void look_at_keys(void) {
    for (int i = 0; i < 16; i++) {
        struct bios_regs r = {0};
        r.eax = 0x0100;                                  /* is there a key? */
        bios_int(0x16, &r);
        if (r.eflags & 0x40) return;                     /* (the zero flag: no) */
        r = (struct bios_regs){0};
        bios_int(0x16, &r);                              /* take it */
        char c = (char)(r.eax & 0xDF);                   /* (small letters as capitals) */
        if (c == 'N') skip_ai = true;
        if (c == 'Q' && !no_sound) { no_sound = true; print("\n  (without the sound card)\n"); }
    }
}

/* Copies a file from the CD to `dest`, showing how far it's got. Updates
   the percentage only when it changes (each update is a trip to the BIOS).
   False if it was skipped on the way. */
static bool load_with_progress(const struct iso_file *f, const char *label, uint32_t dest, bool required) {
    const uint32_t step = 1024 * 1024;                   /* 1 MB at a time */
    int shown = -1;
    for (uint32_t done = 0; ; ) {
        /* (32-bit maths only: 64-bit division would need libgcc.) */
        uint32_t hundredth = f->size / 100;
        int pct = done == f->size ? 100 : hundredth ? (int)(done / hundredth) : 0;
        if (pct > 99 && done != f->size) pct = 99;
        if (pct != shown) {
            print("\r  ");
            print(label);
            print(": ");
            print_dec((uint32_t)pct);
            print("%");
            shown = pct;
        }
        if (done == f->size) return true;
        look_at_keys();
        if (skip_ai && !required) return false;
        uint32_t len = f->size - done < step ? f->size - done : step;
        cd_read(f->lba, done, (void *)(uintptr_t)(dest + done), len);
        done += len;
    }
}

/* Loads the modules after `cursor`. Fills in the list for the kernel and
   returns how many there are. */
static uint32_t load_modules(const struct mb_mmap_entry *map, uint32_t map_n, uint32_t cursor,
                             struct mb_module *mods, char *strings) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < MODULE_FILES; i++) {
        const struct module_file *m = &module_files[i];
        if (m->needs) {
            bool have = false;
            for (uint32_t j = 0; j < count; j++) {
                const char *a = (const char *)(uintptr_t)mods[j].string, *b = m->needs;
                while (*a && *a == *b) { a++; b++; }
                if (*a == *b) have = true;
            }
            if (!have) continue;
        }

        struct iso_file f;
        if (!iso_find(m->path, &f) || f.is_dir) {
            if (m->required) { print(m->path); fail(" isn't on the CD"); }
            continue;                                   /* e.g. a CD without the AI */
        }
        look_at_keys();
        if (skip_ai && !m->required) { print("  "); print(m->name); print(": skipped\n"); continue; }
        uint32_t at = find_room(map, map_n, cursor, f.size);
        if (at && !m->required && room_after(map, map_n, at + f.size) < KEEP_FREE) at = 0;
        if (at == 0) {
            if (m->required) { print(m->path); fail(" doesn't fit in memory"); }
            print("  ");
            print(m->name);
            print(": left out, not enough memory (");
            print_dec(f.size >> 20);
            print(" MB).\n");
            continue;
        }

        if (!load_with_progress(&f, m->name, at, m->required)) { print("  skipped\n"); continue; }
        print("  (");
        print_dec(f.size >> 10);
        print(" KB at ");
        print_hex(at);
        print(")\n");

        uint32_t len = 0;                               /* its name, for the kernel */
        while (m->name[len]) len++;
        memcpy(strings, m->name, len + 1);
        mods[count].start = at;
        mods[count].end = at + f.size;
        mods[count].string = (uint32_t)(uintptr_t)strings;
        mods[count].reserved = 0;
        strings += len + 1;
        count++;
        cursor = page_up(at + f.size);
    }
    return count;
}

/* ---------- 6. The graphics screen (VBE) ----------
   The graphics card's BIOS (VESA BIOS Extensions) lists its screen modes
   and switches to one. We want a "linear framebuffer" mode: the whole
   screen as one block of memory, which is what gfx.c draws into. We try
   the kernel's request (boot.s: 1280 x 720 x 32) first, then the same list
   grub.cfg tries, then the best mode on offer. With none, Crimson OS stays in
   text mode. This happens last, so the loader's messages stay readable. */

struct vbe_info {                /* VBE function 00h */
    char     signature[4];       /* "VESA" (we put "VBE2" in to ask for VBE 2+) */
    uint16_t version;            /* e.g. 0x0300 */
    uint32_t oem_string;
    uint32_t capabilities;
    uint16_t modes_off, modes_seg;  /* where the list of mode numbers is */
    uint16_t total_memory;       /* in 64 KB blocks */
    uint8_t  rest[512 - 20];
} __attribute__((packed));

struct vbe_mode_info {           /* VBE function 01h */
    uint16_t attributes;         /*  0: bit 0 supported, 4 graphics, 7 linear */
    uint8_t  win_a, win_b;
    uint16_t granularity, win_size, seg_a, seg_b;
    uint32_t win_func;
    uint16_t pitch;              /* 16: bytes per row */
    uint16_t width, height;      /* 18, 20 */
    uint8_t  char_w, char_h, planes, bpp, banks;
    uint8_t  memory_model;       /* 27: 6 = direct colour (RGB) */
    uint8_t  bank_size, image_pages, reserved0;
    uint8_t  red_size, red_pos, green_size, green_pos, blue_size, blue_pos;   /* 31-36 */
    uint8_t  rsv_size, rsv_pos, direct_color_info;
    uint32_t framebuffer;        /* 40: its physical address */
    uint32_t off_screen;
    uint16_t off_screen_size;
    uint16_t lin_pitch;          /* 50: bytes per row in linear modes (VBE 3) */
    uint8_t  rest[256 - 52];
} __attribute__((packed));

_Static_assert(sizeof(struct vbe_info) == 512, "VBE info block is 512 bytes");
_Static_assert(sizeof(struct vbe_mode_info) == 256, "VBE mode info block is 256 bytes");

#define VBE_OK        0x004F     /* AX after a successful VBE call */
#define MAX_MODES     256

struct screen {                  /* the mode we switched to */
    uint16_t mode;
    uint16_t vbe_version;
    struct vbe_mode_info info;
    uint32_t pitch;
};

static uint16_t vbe_modes[MAX_MODES];
static uint32_t vbe_mode_count;

static bool vbe_mode_details(uint16_t mode, struct vbe_mode_info *out) {
    struct bios_regs r = {0};
    memset((void *)VBE_MODE_ADDR, 0, sizeof *out);
    r.eax = 0x4F01;
    r.ecx = mode;
    r.es  = SEG(VBE_MODE_ADDR);
    r.edi = OFF(VBE_MODE_ADDR);
    bios_int(0x10, &r);
    if ((r.eax & 0xFFFF) != VBE_OK) return false;
    memcpy(out, (const void *)VBE_MODE_ADDR, sizeof *out);
    return true;
}

/* A mode Crimson OS can use: supported, graphics, with a linear framebuffer, in
   RGB with 15, 16, 24 or 32 bits per pixel (what gfx.c handles). */
static bool vbe_mode_usable(const struct vbe_mode_info *m) {
    if ((m->attributes & 0x91) != 0x91) return false;
    if (m->memory_model != 6 || m->framebuffer == 0) return false;
    return m->bpp == 32 || m->bpp == 24 || m->bpp == 16 || m->bpp == 15;
}

static bool vbe_set_mode(uint16_t mode) {
    struct bios_regs r = {0};
    r.eax = 0x4F02;
    r.ebx = mode | 0x4000u;      /* bit 14: use the linear framebuffer */
    bios_int(0x10, &r);
    return (r.eax & 0xFFFF) == VBE_OK;
}

/* Reads the card's list of modes. False if there's no VBE 2 or later. */
static bool vbe_read_modes(uint16_t *version) {
    struct vbe_info *vi = (struct vbe_info *)VBE_INFO_ADDR;
    memset(vi, 0, sizeof *vi);
    memcpy(vi->signature, "VBE2", 4);
    struct bios_regs r = {0};
    r.eax = 0x4F00;
    r.es  = SEG(VBE_INFO_ADDR);
    r.edi = OFF(VBE_INFO_ADDR);
    bios_int(0x10, &r);
    if ((r.eax & 0xFFFF) != VBE_OK || vi->signature[0] != 'V' || vi->signature[1] != 'E' ||
        vi->signature[2] != 'S' || vi->signature[3] != 'A' || vi->version < 0x0200)
        return false;
    *version = vi->version;
    /* Copy the list now: it may sit in memory the next calls reuse. */
    const uint16_t *list = (const uint16_t *)(uintptr_t)(((uint32_t)vi->modes_seg << 4) + vi->modes_off);
    vbe_mode_count = 0;
    while (vbe_mode_count < MAX_MODES && list[vbe_mode_count] != 0xFFFF) {
        vbe_modes[vbe_mode_count] = list[vbe_mode_count];
        vbe_mode_count++;
    }
    return true;
}

/* Tries to switch to width x height x bpp (bpp 0: the deepest on offer). */
static bool vbe_try(uint32_t width, uint32_t height, uint32_t bpp, struct screen *s) {
    struct vbe_mode_info m, best;
    uint16_t best_mode = 0;
    bool found = false;
    for (uint32_t i = 0; i < vbe_mode_count; i++) {
        if (!vbe_mode_details(vbe_modes[i], &m) || !vbe_mode_usable(&m)) continue;
        if (m.width != width || m.height != height) continue;
        if (bpp ? m.bpp != bpp : (found && m.bpp <= best.bpp)) continue;
        best = m;
        best_mode = vbe_modes[i];
        found = true;
    }
    if (!found || !vbe_set_mode(best_mode)) return false;
    s->mode = best_mode;
    s->info = best;
    return true;
}

/* "auto": the deepest colour, then the most pixels, up to 1920 x 1200
   (bigger screens make Crimson OS's drawing slow under emulation). */
static bool vbe_try_best(struct screen *s) {
    struct vbe_mode_info m;
    uint32_t best_w = 0, best_h = 0, best_bpp = 0;
    for (uint32_t i = 0; i < vbe_mode_count; i++) {
        if (!vbe_mode_details(vbe_modes[i], &m) || !vbe_mode_usable(&m)) continue;
        if (m.width < 640 || m.height < 480 || m.width > 1920 || m.height > 1200) continue;
        uint32_t area = (uint32_t)m.width * m.height, best_area = best_w * best_h;
        if (m.bpp > best_bpp || (m.bpp == best_bpp && area > best_area)) {
            best_w = m.width;
            best_h = m.height;
            best_bpp = m.bpp;
        }
    }
    return best_bpp && vbe_try(best_w, best_h, best_bpp, s);
}

/* Picks and switches to a screen mode. False: stay in text mode. */
static bool choose_screen(struct screen *s) {
    if (!video_request.wanted) {
        print("Screen: text mode (the kernel didn't ask for graphics).\n");
        return false;
    }
    if (!vbe_read_modes(&s->vbe_version)) {
        print("Screen: text mode (no VBE 2 graphics BIOS).\n");
        return false;
    }
    /* The list from grub.cfg, after the kernel's own request. */
    static const struct { uint16_t w, h, bpp; } fallback[] = {
        { 1280, 720, 32 }, { 1280, 720, 0 }, { 1920, 1080, 32 }, { 1600, 900, 32 },
        { 1366, 768, 32 }, { 1024, 768, 32 }, { 1024, 768, 0 },
    };

    /* Say what we're about to do while the screen can still show it. */
    print("Screen: ");
    bool ok = false;
    if (video_request.width && video_request.height) {
        screen_is_text = false;
        ok = vbe_try(video_request.width, video_request.height, video_request.bpp, s);
    }
    for (uint32_t i = 0; !ok && i < sizeof fallback / sizeof fallback[0]; i++) {
        screen_is_text = false;
        ok = vbe_try(fallback[i].w, fallback[i].h, fallback[i].bpp, s);
    }
    if (!ok) ok = vbe_try_best(s);
    if (!ok) {
        screen_is_text = true;
        print("text mode (no suitable graphics mode).\n");
        return false;
    }
    /* From here, only the serial port shows our text. */
    s->pitch = (s->vbe_version >= 0x0300 && s->info.lin_pitch) ? s->info.lin_pitch : s->info.pitch;
    print_dec(s->info.width);
    print(" x ");
    print_dec(s->info.height);
    print(", ");
    print_dec(s->info.bpp);
    print(" bits per pixel (VBE mode ");
    print_hex(s->mode);
    print(", framebuffer at ");
    print_hex(s->info.framebuffer);
    print(").\n");
    memcpy((void *)VBE_MODE_ADDR, &s->info, sizeof s->info);   /* for the kernel */
    return true;
}

/* ---------- The Multiboot information ----------
   The Multiboot 1 structure. Offsets in the comments. */

struct multiboot_info {
    uint32_t flags;                          /*   0 */
    uint32_t mem_lower, mem_upper;           /*   4: KB below 640 KB / above 1 MiB */
    uint32_t boot_device;                    /*  12 */
    uint32_t cmdline;                        /*  16 */
    uint32_t mods_count, mods_addr;          /*  20 */
    uint32_t syms[4];                        /*  28 */
    uint32_t mmap_length, mmap_addr;         /*  44 */
    uint32_t drives_length, drives_addr;     /*  52 */
    uint32_t config_table;                   /*  60 */
    uint32_t boot_loader_name;               /*  64 */
    uint32_t apm_table;                      /*  68 */
    uint32_t vbe_control_info, vbe_mode_info;/*  72 */
    uint16_t vbe_mode, vbe_interface_seg;    /*  80 */
    uint16_t vbe_interface_off, vbe_interface_len;
    uint64_t framebuffer_addr;               /*  88 */
    uint32_t framebuffer_pitch;              /*  96 */
    uint32_t framebuffer_width;              /* 100 */
    uint32_t framebuffer_height;             /* 104 */
    uint8_t  framebuffer_bpp;                /* 108 */
    uint8_t  framebuffer_type;               /* 109: 1 = RGB */
    /* The specification puts the colour layout at 110, but GRUB's own
       structure aligns it to 112, and gfx.c reads it there. We do as GRUB
       does, so the kernel works with either loader. */
    uint8_t  pad110[2];                      /* 110 */
    uint8_t  red_pos, red_size;              /* 112 */
    uint8_t  green_pos, green_size;          /* 114 */
    uint8_t  blue_pos, blue_size;            /* 116 */
    uint8_t  pad118[2];                      /* 118: GRUB's is 120 bytes too */
} __attribute__((packed));

_Static_assert(sizeof(struct multiboot_info) == 120, "Multiboot info must match GRUB's 120 bytes");
_Static_assert(sizeof(struct bios_regs) == 36, "stage2.s's REGS_SIZE must match");

#define MB_FLAG_MEM  (1u << 0)
#define MB_FLAG_CMD  (1u << 2)
#define MB_FLAG_MODS (1u << 3)
#define MB_FLAG_MMAP (1u << 6)
#define MB_FLAG_NAME (1u << 9)
#define MB_FLAG_VBE  (1u << 11)
#define MB_FLAG_FB   (1u << 12)

/* mem_lower and mem_upper, from the map: the usable RAM starting at 0
   (at most 640 KB), and the usable RAM starting at 1 MiB without a gap. */
static void basic_memory(const struct mb_mmap_entry *map, uint32_t n, uint32_t *lower, uint32_t *upper) {
    *lower = *upper = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (map[i].type != 1) continue;
        uint64_t s = map[i].addr, e = map[i].addr + map[i].len;
        if (s == 0) {
            uint64_t kb = (e > 0xA0000 ? 0xA0000 : e) >> 10;
            *lower = (uint32_t)kb;
        }
        if (s <= 0x100000 && e > 0x100000) {
            uint64_t kb = (e - 0x100000) >> 10;
            *upper = kb > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)kb;
        }
    }
}

/* ---------- Putting it together ---------- */

void loader_main(void) {
    print("Stage 2: 32-bit protected mode.\n");
    if (live) print("Starting from a USB stick: this PC's own disks are left alone.\n");

    const char *how = enable_a20();
    if (!how) fail("couldn't switch on the A20 line");
    print("A20 line: ");
    print(how);
    print(".\n");

    struct mb_mmap_entry *map = (struct mb_mmap_entry *)MB_MMAP_ADDR;
    uint32_t map_n = read_memory_map(map, MB_MMAP_MAX);
    if (map_n == 0) fail("the BIOS gave no memory map (E820)");
    uint64_t usable = 0;
    for (uint32_t i = 0; i < map_n; i++)
        if (map[i].type == 1) usable += map[i].len;
    print("Memory: ");
    print_dec(map_n);
    print(" regions, ");
    print_dec((uint32_t)(usable >> 20));
    print(" MB usable.\n");

    struct iso_file kernel;
    if (!iso_find("/boot/myos.bin", &kernel) || kernel.is_dir)
        fail("/boot/myos.bin isn't on the CD");
    print("Kernel: /boot/myos.bin, ");
    print_dec(kernel.size >> 10);
    print(" KB.\n");
    uint32_t kernel_end;
    uint32_t entry = load_kernel(&kernel, map, map_n, &kernel_end);

    /* The names live below 1 MiB (MB_NAME_ADDR), which Crimson OS never hands
       out: it compares the module names each time a program starts. */
    static const char name[] = "Crimson OS loader";
    char *strings = (char *)MB_NAME_ADDR;
    memcpy(strings, name, sizeof name);
    print("Files (press N to start without the AI, Q to start without the sound card):\n");
    struct mb_module *mods = (struct mb_module *)MB_MODS_ADDR;
    uint32_t mods_n = load_modules(map, map_n, page_up(kernel_end), mods, strings + sizeof name);

    struct multiboot_info *mbi = (struct multiboot_info *)MB_INFO_ADDR;
    memset(mbi, 0, sizeof *mbi);
    uint32_t lower, upper;
    basic_memory(map, map_n, &lower, &upper);
    mbi->mem_lower = lower;
    mbi->mem_upper = upper;
    mbi->mmap_addr = MB_MMAP_ADDR;
    mbi->mmap_length = map_n * sizeof(struct mb_mmap_entry);
    mbi->mods_count = mods_n;
    mbi->mods_addr = MB_MODS_ADDR;
    mbi->boot_loader_name = MB_NAME_ADDR;
    mbi->flags = MB_FLAG_MEM | MB_FLAG_MODS | MB_FLAG_MMAP | MB_FLAG_NAME;
    /* What the kernel should know, as words (memmap_option): "usb": it then leaves
       the PC's own disks alone; "noai", "nosound": you skipped them. */
    char *words = (char *)MB_CMD_ADDR;
    words[0] = 0;
    if (live)     { memcpy(words, "usb ", 5); words += 4; }
    if (skip_ai)  { memcpy(words, "noai ", 6); words += 5; }
    if (no_sound) { memcpy(words, "nosound ", 9); }
    mbi->cmdline = MB_CMD_ADDR;
    mbi->flags |= MB_FLAG_CMD;

    struct screen s;
    if (choose_screen(&s)) {
        mbi->vbe_control_info   = VBE_INFO_ADDR;
        mbi->vbe_mode_info      = VBE_MODE_ADDR;
        mbi->vbe_mode           = s.mode;
        mbi->framebuffer_addr   = s.info.framebuffer;
        mbi->framebuffer_pitch  = s.pitch;
        mbi->framebuffer_width  = s.info.width;
        mbi->framebuffer_height = s.info.height;
        mbi->framebuffer_bpp    = s.info.bpp;
        mbi->framebuffer_type   = 1;
        mbi->red_pos   = s.info.red_pos;   mbi->red_size   = s.info.red_size;
        mbi->green_pos = s.info.green_pos; mbi->green_size = s.info.green_size;
        mbi->blue_pos  = s.info.blue_pos;  mbi->blue_size  = s.info.blue_size;
        mbi->flags |= MB_FLAG_VBE | MB_FLAG_FB;
    }

    print("Starting Crimson OS at ");
    print_hex(entry);
    print(".\n\n");
    start_kernel(entry, MB_INFO_ADDR);
}
