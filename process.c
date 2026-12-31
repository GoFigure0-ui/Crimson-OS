/* process.c — programs.

   A program is an ordinary ELF file (the standard format for executables,
   produced by the cross-compiler on the Mac; see apps/). This file:

     1. finds it in the apps bundle the bootloader loaded from the CD (/boot/apps.bin);
     2. gives it page tables of its own: the kernel's (which a program can't
        touch, since they lack the "user" bit) plus 64 GiB at USER_BASE that
        only this program sees, holding its code, data and stack;
     3. starts a thread that drops to ring 3 ("user mode") at its entry
        point. From then on the program can only ask MyOS for things
        through system calls ("int $0x80", handled below);
     4. if the program touches memory that isn't its own, or does anything
        else not allowed in user mode, the CPU raises an exception: MyOS
        stops that program, says why, and carries on;
     5. when it ends, every page it had is given back.

   The shell that started it waits meanwhile; Ctrl+C or the window's close
   box stops the program. A program that opens a window of its own (Ed7
   V3, see wm.c) is let go: it carries on by itself, the window's close box
   ends it, and the desktop gives its memory back. Since V4 a program's
   window can be resizable, and a program can start another (Files opens
   pictures in Paint, text in a terminal's editor). */

#include <stdint.h>
#include <stddef.h>
#include "process.h"
#include "thread.h"
#include "pmm.h"
#include "memmap.h"
#include "console.h"
#include "keyboard.h"
#include "crash.h"
#include "timer.h"
#include "string.h"
#include "fs.h"
#include "wm.h"
#include "rtc.h"
#include "gfx.h"
#include "heap.h"
#include "security.h"
#include "hardening.h"
#include "signing.h"
#include "net.h"
#include "programs.h"
#include "sound.h"

extern void enter_user(uint64_t rip, uint64_t rsp, uint64_t argc, uint64_t argv) __attribute__((noreturn));
extern void enter_user_thread(uint64_t rip, uint64_t rsp, uint64_t arg) __attribute__((noreturn));

#define PTE_PRESENT 0x1
#define PTE_WRITE   0x2
#define PTE_USER    0x4
#define PTE_NX      (1ull << 63)         /* Ed7 V10: not runnable (if the CPU has NX) */
#define PTE_ADDR    0x000FFFFFFFFFF000ull

#define MAX_PROCS   32             /* (Ed10 V8) was 16: each Browser tab is a program now */
#define MAX_ARGS    16
#define NAME_MAX    32
#define ARGS_BYTES  512            /* the program's name and arguments, as text */

struct process {
    bool     used;
    int      thread;                 /* its thread's id */
    uint64_t cr3;                    /* its top-level page table */
    char     name[NAME_MAX];
    uint64_t entry, rsp, argc, argv;
    uint64_t image_lo, image_hi;     /* where its code and data are */
    uint64_t heap_lo, brk;           /* its heap: [heap_lo, brk), grown with SYS_SBRK */
    uint64_t stack_top;              /* Ed7 V10: the stack's top, placed at random */
    uint64_t code_lo, code_hi;       /* its code (read-only, runnable) */
    int      exit_code;
    bool     crashed;
    uint8_t  colour;                 /* the text colour when it started */
    int      window;                 /* its window on the desktop (Ed7 V3), or -1 */
    bool     windowed;               /* it opened one: the terminal stops waiting */
    /* Ed7 V8: security */
    int      parent;                 /* the thread of the program that started it, or -1 */
    bool     sandboxed;              /* may only look: no changes, no starting things */
    uint32_t granted;                /* PERM_ bits allowed for this run */
    uint64_t written;                /* bytes it has written to the disk */
    /* V8.1: a sandboxed program sees only its own folder, /sandbox/<name>,
       plus files the user handed it with "Allow once" (for this run). */
    char     handed[8][FS_PATH_MAX];
    bool     handed_change[8];       /* false: only to read */
    int      nhanded;
    /* Ed7 V9: what it has done (the Monitor shows it; the watchdog watches it) */
    uint32_t opened, wrote, listed, started, refused;
    uint32_t w_start;                /* the watchdog's 10-second window */
    uint32_t w_opened, w_listed, w_refused;
    bool     trusted;                /* "Let it continue": the watchdog leaves it alone */
    uint8_t  level;                   /* (Ed8 V7) an unsigned installed program's sandbox: L_NONE.. */
    uint32_t asked;                  /* ticks spent waiting for "allow the internet?" */
    uint32_t conns, w_conns;         /* (Ed8 V3) connections made: all, and in the watchdog's window */
    char     last[72];               /* the last thing it did */
    /* (Ed9 V1) A Windows program: winrun runs, under the .exe's name, with
       the .exe's bytes (read-only) and room for its image. */
    bool     pe;
    bool     sealed;                 /* winrun has set the image's protections (once) */
    bool     played_sound;           /* (Ed9 V5) noted once in its activity */
    uint64_t raw_lo, raw_hi;         /* the .exe file as it came */
    uint64_t pe_lo, pe_hi;           /* its image, laid out by winrun */
    uint64_t pe_code_lo, pe_code_hi; /* its code, once sealed */
    char     args[ARGS_BYTES];       /* (Ed9 V2) its arguments as typed: Windows splits them itself */
    /* (Ed9 V7) Memory it reserved (SYS_VMEM_ALLOC): a page of regions,
       made on first use, and how many pages of them it has committed. */
    struct vregion *vm;
    int      nvm;
    uint64_t vm_pages;
    uint64_t vm_next;                /* where the next reservation is looked for */
    /* (Ed9 V8) Its threads: the first (`thread`, which also names the
       program everywhere) and any it started. It ends when they all have. */
    int      tids[16];
    int      ntids;
    struct mutex lock;               /* its memory, for one thread at a time */
    uint64_t exc_handler;            /* (Ed9 V9) winrun's handler for its faults, or 0 */
    /* (Ed9 V10) Its windows, by number: 0 is `window` (its first); the
       others are extra (dialogs, second windows). -1: none. */
    int      wins[8];
    bool     crash_noted;            /* (Ed10 V1) it has written its one crash report */
    /* (Ed10 V8) A Browser tab: started by its parent with SYS_TAB_START,
       it may use only what a page needs (tab_may), and talks to its parent
       through channel tab_chan. */
    bool     tab;
    int      tab_chan;               /* its channel (chans[]), or -1 */
    bool     exited;                 /* it ended itself (SYS_EXIT), rather than being stopped */
    int      chan_wake;              /* (its address) what a message arriving wakes */
};
#define PROC_WINS 8
#define PROC_THREADS 16

/* (Ed9 V7) One reservation: `pages` pages from `base` (64 KiB-aligned; it
   also owns the rest of its last 64 KiB). Pages inside are committed
   (mapped, with their protection) or only reserved (not mapped). */
struct vregion { uint64_t base; uint32_t pages, flags; };
#define VM_MAX   (PAGE_SIZE / sizeof(struct vregion))   /* 256 */
#define VM_STACK 1                   /* a thread's stack: its lowest page is the guard */
static struct vregion *vm_find(const struct process *p, uint64_t va);
static bool stack_give(struct process *p, uint64_t va);
static bool proc_alive(const struct process *p);
static void tabs_end_of(struct process *p);         /* (Ed10 V8) */
static bool tab_untold(const struct process *p);

/* (Ed8 V7) How a sandboxed program from the internet is kept in (programs.h):
   L_NONE: the ordinary sandbox (or none); L_MILD: its folder, asks for the
   rest and for the internet; L_NET: its folder and the internet, never
   asks; L_STRICT: its folder only, never asks. */
enum { L_NONE, L_MILD, L_NET, L_STRICT, L_TAB };   /* (Ed10 V8) L_TAB: a Browser tab (tab_may) */

static struct process procs[MAX_PROCS];
static struct mutex proc_lock = MUTEX_INIT;

/* ---------- Page tables ---------- */
static uint64_t *table(uint64_t entry) { return (uint64_t *)(uintptr_t)(entry & PTE_ADDR); }

static uint64_t zeroed_page(void) {
    uint32_t p = pmm_alloc_page();
    if (p) memset((void *)(uintptr_t)p, 0, PAGE_SIZE);
    return p;
}

/* The page table one level down from entry i of t, made if needed. */
static uint64_t *down(uint64_t *t, int i) {
    if (!(t[i] & PTE_PRESENT)) {
        uint64_t p = zeroed_page();
        if (!p) return NULL;
        t[i] = p | PTE_PRESENT | PTE_WRITE | PTE_USER;
    }
    return table(t[i]);
}

/* Gives the program a fresh zeroed page at va (if it hasn't one already).
   Returns the page's physical address, or 0 if memory ran out. */
static uint64_t map_page_inner(uint64_t cr3, uint64_t va);
/* (Ed9 V8) With interrupts off: another thread of the same program (a
   page fault growing its stack, say) may be changing the same tables. */
static uint64_t map_page(uint64_t cr3, uint64_t va) {
    uint64_t f = irq_save();
    uint64_t pa = map_page_inner(cr3, va);
    irq_restore(f);
    return pa;
}
static uint64_t map_page_inner(uint64_t cr3, uint64_t va) {
    uint64_t *t = table(cr3);
    if (!(t = down(t, (va >> 39) & 511))) return 0;
    if (!(t = down(t, (va >> 30) & 511))) return 0;
    if (!(t = down(t, (va >> 21) & 511))) return 0;
    uint64_t *pte = &t[(va >> 12) & 511];
    if (!(*pte & PTE_PRESENT)) {
        uint64_t p = zeroed_page();
        if (!p) return 0;
        /* (Ed7 V10) Writable but not runnable: data, heap and stack. Code
           pages are changed by load_elf() once they're filled. */
        *pte = p | PTE_PRESENT | PTE_WRITE | PTE_USER | (cpu_has_nx() ? PTE_NX : 0);
    }
    return *pte & PTE_ADDR;
}

/* The page-table entry for va (NULL if it isn't mapped). */
static uint64_t *pte_of(uint64_t cr3, uint64_t va) {
    uint64_t *t = table(cr3);
    for (int shift = 39; shift >= 21; shift -= 9) {
        uint64_t e = t[(va >> shift) & 511];
        if (!(e & PTE_PRESENT)) return NULL;
        t = table(e);
    }
    return &t[(va >> 12) & 511];
}

/* Copies into the program's memory (already mapped) through the kernel's
   view of physical memory, so it works from any thread. */
static bool copy_in(uint64_t cr3, uint64_t va, const void *src, size_t len) {
    const uint8_t *s = src;
    while (len) {
        uint64_t pa = map_page(cr3, va & ~(uint64_t)(PAGE_SIZE - 1));
        if (!pa) return false;
        size_t off = va & (PAGE_SIZE - 1), n = PAGE_SIZE - off;
        if (n > len) n = len;
        memcpy((void *)(uintptr_t)(pa + off), s, n);
        va += n; s += n; len -= n;
    }
    return true;
}

/* A new set of page tables: the kernel's, plus an empty user area. */
static uint64_t new_address_space(void) {
    uint64_t *kernel = table(thread_kernel_cr3());
    if (kernel[(USER_BASE >> 39) & 511] & PTE_PRESENT) return 0;   /* the kernel never uses that slot */
    uint64_t cr3 = zeroed_page();
    if (cr3) memcpy((void *)(uintptr_t)cr3, kernel, PAGE_SIZE);
    return cr3;
}

/* Gives back every page of the user area, its page tables, and the top one. */
static void free_address_space(uint64_t cr3) {
    uint64_t *l4 = table(cr3);
    uint64_t e4 = l4[(USER_BASE >> 39) & 511];
    if (e4 & PTE_PRESENT) {
        uint64_t *l3 = table(e4);
        for (int i = 0; i < 512; i++) {
            if (!(l3[i] & PTE_PRESENT)) continue;
            uint64_t *l2 = table(l3[i]);
            for (int j = 0; j < 512; j++) {
                if (!(l2[j] & PTE_PRESENT)) continue;
                uint64_t *l1 = table(l2[j]);
                for (int k = 0; k < 512; k++)
                    if (l1[k] & PTE_PRESENT) pmm_free_page((uint32_t)(l1[k] & PTE_ADDR));
                pmm_free_page((uint32_t)(l2[j] & PTE_ADDR));
            }
            pmm_free_page((uint32_t)(l3[i] & PTE_ADDR));
        }
        pmm_free_page((uint32_t)(e4 & PTE_ADDR));
    }
    pmm_free_page((uint32_t)cr3);
}

/* Programs that have ended get their memory back. */
void process_reap(void) {
    mutex_lock(&proc_lock);
    for (int i = 0; i < MAX_PROCS; i++) {
        struct process *p = &procs[i];
        if (p->used && p->thread > 0 && !proc_alive(p)) {
            if (tab_untold(p)) continue;         /* (Ed10 V8) a tab, until its parent has heard how it ended */
            tabs_end_of(p);                      /* (Ed10 V8) and a parent's tabs end with it */
            for (int k = 1; k < PROC_WINS; k++) if (p->wins[k] >= 0) wm_close_window(p->wins[k]);   /* (Ed9 V10) */
            net_release_owner(p->thread);        /* (Ed8 V3) its connections go too */
            sound_release_owner(p->thread);      /* (Ed9 V5) and its sound stops */
            free_address_space(p->cr3);
            if (p->vm) pmm_free_page((uint32_t)(uintptr_t)p->vm);   /* (Ed9 V7) its region table */
            p->vm = NULL;
            p->used = false;
        }
    }
    mutex_unlock(&proc_lock);
}

/* ---------- The apps bundle ----------
   /boot/apps.bin, made by tools/mkapps.py: a header, a table of names,
   then the ELF files one after another. */
#define APPS_MAGIC 0x5041594Du   /* "MYAP" */
struct apps_header { uint32_t magic, count; };
struct apps_entry  { char name[NAME_MAX]; uint32_t offset, size; };   /* name[31]: 1 = has a window */
#define KIND(e) ((uint8_t)(e)->name[NAME_MAX - 1])

static const struct apps_header *apps_bundle(uint32_t *size) {
    uint32_t start, end;
    if (!memmap_module_find("apps", &start, &end)) return NULL;
    const struct apps_header *h = (const struct apps_header *)(uintptr_t)start;
    if (end - start < sizeof *h || h->magic != APPS_MAGIC ||
        sizeof *h + (uint64_t)h->count * sizeof(struct apps_entry) > end - start) return NULL;
    *size = end - start;
    return h;
}

static const struct apps_entry *apps_find(const char *name, const void **data, uint32_t *len) {
    uint32_t size;
    const struct apps_header *h = apps_bundle(&size);
    if (!h) return NULL;
    const struct apps_entry *e = (const struct apps_entry *)(h + 1);
    for (uint32_t i = 0; i < h->count; i++) {
        if (strncmp(e[i].name, name, NAME_MAX) != 0) continue;
        if ((uint64_t)e[i].offset + e[i].size > size) return NULL;
        *data = (const uint8_t *)h + e[i].offset;
        *len = e[i].size;
        return &e[i];
    }
    return NULL;
}

static int cd_count(void) {
    uint32_t size;
    const struct apps_header *h = apps_bundle(&size);
    return h ? (int)h->count : 0;
}

int apps_count(void) { return cd_count() + programs_count(); }

bool apps_info(int i, char *name, bool *windowed) {
    uint32_t size;
    const struct apps_header *h = apps_bundle(&size);
    int on_cd = h ? (int)h->count : 0;
    if (i >= on_cd) {                                   /* (Ed8 V7) installed */
        struct installed e;
        if (!programs_get(i - on_cd, &e)) return false;
        memcpy(name, e.name, NAME_MAX - 1);
        name[NAME_MAX - 1] = '\0';
        *windowed = e.windowed;
        return true;
    }
    if (!h || i < 0 || (uint32_t)i >= h->count) return false;
    const struct apps_entry *e = (const struct apps_entry *)(h + 1) + i;
    memcpy(name, e->name, NAME_MAX - 1);
    name[NAME_MAX - 1] = '\0';
    *windowed = KIND(e) == 1;
    return true;
}

void cmd_apps(const char *args) {
    (void)args;
    uint32_t size;
    const struct apps_header *h = apps_bundle(&size);
    if (!h || h->count == 0) { kprint("There are no programs on this CD.\n"); return; }
    const struct apps_entry *e = (const struct apps_entry *)(h + 1);
    kprint("Programs (type a name to run it; Ctrl+C stops it):\n ");
    for (uint32_t i = 0; i < h->count; i++) {
        kputc(' ');
        char n[NAME_MAX + 1];
        memcpy(n, e[i].name, NAME_MAX);
        n[NAME_MAX] = '\0';
        kprint(n);
    }
    kputc('\n');
    int installed = programs_count();                   /* (Ed8 V7) */
    if (installed) {
        kprint("Installed (see 'installed'):\n ");
        for (int i = 0; i < installed; i++) {
            struct installed e;
            if (!programs_get(i, &e)) break;
            kputc(' ');
            kprint(e.name);
        }
        kputc('\n');
    }
}

/* ---------- Loading an ELF file ---------- */
struct elf_header {
    uint8_t  ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} __attribute__((packed));

struct elf_segment {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
} __attribute__((packed));

#define PT_LOAD 1

static const char *load_elf(struct process *p, const uint8_t *file, uint32_t size) {
    const struct elf_header *h = (const struct elf_header *)file;
    if (size < sizeof *h || h->ident[0] != 0x7F || h->ident[1] != 'E' || h->ident[2] != 'L' || h->ident[3] != 'F')
        return "it isn't a program (not an ELF file)";
    if (h->ident[4] != 2 || h->machine != 62 || h->type != 2)
        return "it isn't a 64-bit x86 program";
    if (h->phentsize != sizeof(struct elf_segment) || h->phoff + (uint64_t)h->phnum * h->phentsize > size)
        return "the file is damaged";
    uint64_t limit = USER_BASE + (8ull << 30);    /* (Ed9 V7) well below its heap's limit and reserved memory */
    p->image_lo = ~0ull;
    p->image_hi = 0;
    for (int i = 0; i < h->phnum; i++) {
        const struct elf_segment *s = (const struct elf_segment *)(file + h->phoff + i * sizeof *s);
        if (s->type != PT_LOAD || s->memsz == 0) continue;
        if (s->vaddr < USER_BASE || s->vaddr + s->memsz > limit || s->vaddr + s->memsz < s->vaddr ||
            s->filesz > s->memsz || s->offset + s->filesz > size)
            return "it wants memory outside the program area";
        for (uint64_t va = s->vaddr & ~(uint64_t)(PAGE_SIZE - 1); va < s->vaddr + s->memsz; va += PAGE_SIZE)
            if (!map_page(p->cr3, va)) return "not enough memory";
        if (!copy_in(p->cr3, s->vaddr, file + s->offset, s->filesz)) return "not enough memory";
        if (s->vaddr < p->image_lo) p->image_lo = s->vaddr;
        if (s->vaddr + s->memsz > p->image_hi) p->image_hi = s->vaddr + s->memsz;
    }
    /* (Ed7 V10) Each page gets what its segment says (ELF flags: 1 run,
       2 write): code is read-only and runnable, data writable and not.
       A page two segments share gets both. */
    p->code_lo = ~0ull; p->code_hi = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < h->phnum; i++) {
            const struct elf_segment *s = (const struct elf_segment *)(file + h->phoff + i * sizeof *s);
            if (s->type != PT_LOAD || s->memsz == 0) continue;
            bool exec = s->flags & 1, write = s->flags & 2;
            if (exec && s->vaddr < p->code_lo) p->code_lo = s->vaddr;
            if (exec && s->vaddr + s->memsz > p->code_hi) p->code_hi = s->vaddr + s->memsz;
            for (uint64_t va = s->vaddr & ~(uint64_t)(PAGE_SIZE - 1); va < s->vaddr + s->memsz; va += PAGE_SIZE) {
                uint64_t *pte = pte_of(p->cr3, va);
                if (!pte) continue;
                if (pass == 0) { *pte &= ~(uint64_t)PTE_WRITE; if (cpu_has_nx()) *pte |= PTE_NX; }   /* start strict */
                else { if (write) *pte |= PTE_WRITE; if (exec) *pte &= ~PTE_NX; }                       /* then allow */
            }
        }
    /* (Ed9 V1) A page that ended up both writable and runnable (code and
       data sharing it) would let the program write code and run it: refuse.
       Crimson's own programs keep them apart (apps/app.ld). */
    if (cpu_has_nx())
        for (int i = 0; i < h->phnum; i++) {
            const struct elf_segment *s = (const struct elf_segment *)(file + h->phoff + i * sizeof *s);
            if (s->type != PT_LOAD || s->memsz == 0) continue;
            for (uint64_t va = s->vaddr & ~(uint64_t)(PAGE_SIZE - 1); va < s->vaddr + s->memsz; va += PAGE_SIZE) {
                uint64_t *pte = pte_of(p->cr3, va);
                if (pte && (*pte & PTE_WRITE) && !(*pte & PTE_NX)) return "its code and data share a page";
            }
        }
    if (p->image_hi == 0) return "the file has nothing to load";
    /* (Ed7 V10) The heap starts somewhere random in the 256 MB after the
       program, so its addresses can't be guessed. */
    p->heap_lo = p->brk = ((p->image_hi + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1))
                          + (random64() % 65536) * PAGE_SIZE;
    if (h->entry < p->image_lo || h->entry >= p->image_hi) return "its starting point is outside it";
    p->entry = h->entry;
    return NULL;
}

/* ---------- Windows programs (Ed9 V1) ----------
   A Windows .exe (PE32+) isn't loaded by the kernel. The kernel checks
   only the fixed parts of its headers, then starts winrun (a signed
   Crimson program, apps/winrun) under the .exe's own name and trust, with
   the .exe's bytes mapped read-only and empty room for its image. winrun
   lays the image out, fixes its addresses and connects it to Crimson's
   own versions of the Windows functions, then asks the kernel once
   (SYS_WIN_SEAL) to lock each part: code read-only, nothing both
   writable and runnable. The complicated parsing of a downloaded file so
   never happens inside the kernel. */
#define PE_IMAGE_MAX (128u << 20)          /* its laid-out size */
#define PE_FILE_MAX  (64u << 20)
#define PE_SEAL_MAX  96

struct pe_facts { uint32_t image_size; };
static uint32_t reserve_pages(void);

static uint16_t rd16(const uint8_t *b) { return (uint16_t)(b[0] | b[1] << 8); }
static uint32_t rd32(const uint8_t *b) { return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }

static bool is_windows_program(const void *file, uint32_t size) {
    const uint8_t *f = file;
    return size >= 2 && f[0] == 'M' && f[1] == 'Z';
}

/* Is this a Windows program Crimson can run? NULL if so, else why not. */
static const char *pe_check(const void *file, uint32_t size, struct pe_facts *out) {
    static const char damaged[] = "the file is damaged";
    const uint8_t *f = file;
    if (size < 0x40 || !is_windows_program(file, size)) return "it isn't a Windows program";
    if (size > PE_FILE_MAX) return "it's too big";
    uint32_t nt = rd32(f + 0x3C);
    if (nt < 0x40 || nt > size || size - nt < 24) return damaged;
    if (f[nt] != 'P' || f[nt + 1] != 'E' || f[nt + 2] || f[nt + 3]) return "it's an old DOS program, which Crimson can't run";
    const uint8_t *coff = f + nt + 4;
    uint16_t machine = rd16(coff), nsec = rd16(coff + 2), opt_size = rd16(coff + 16), chars = rd16(coff + 18);
    if (machine == 0x14C) return "it's a 32-bit Windows program (Crimson runs only 64-bit ones)";
    if (machine == 0xAA64) return "it's a Windows program for ARM chips, not for this computer's";
    if (machine != 0x8664) return "it's a Windows program for another kind of computer";
    if (chars & 0x2000) return "it's a Windows library (a DLL), not a program";
    if (!(chars & 0x0002)) return damaged;
    if (chars & 0x0001) return "it can only run at one fixed address, which Crimson doesn't allow";
    if (opt_size < 112 || (uint64_t)nt + 24 + opt_size > size) return damaged;
    const uint8_t *opt = coff + 20;
    if (rd16(opt) == 0x10B) return "it's a 32-bit Windows program (Crimson runs only 64-bit ones)";
    if (rd16(opt) != 0x20B) return damaged;
    uint32_t entry = rd32(opt + 16), section_align = rd32(opt + 32);
    uint32_t image = rd32(opt + 56), headers = rd32(opt + 60);
    uint16_t subsystem = rd16(opt + 68);
    uint32_t dirs = rd32(opt + 108);
    if (dirs > 16) dirs = 16;
    if (112 + dirs * 8 > opt_size) dirs = (uint32_t)(opt_size - 112) / 8;
    if (dirs > 14 && rd32(opt + 112 + 14 * 8 + 4) != 0) return "it's a .NET program, which Crimson can't run";
    if (nsec == 0 || nsec > PE_SEAL_MAX - 1 || (uint64_t)nt + 24 + opt_size + (uint64_t)nsec * 40 > size) return damaged;
    if (section_align != 0x1000) return "its memory layout isn't one Crimson supports yet";
    if (image == 0 || image > PE_IMAGE_MAX) return "it's too big";
    if (headers == 0 || headers > image || headers > size) return damaged;
    if (entry == 0 || entry >= image) return "its starting point is outside it";
    /* (Ed9 V6) 2: a program with windows (user32.c gives it one); 3: a terminal one. */
    if (subsystem != 2 && subsystem != 3) return "it isn't a kind of Windows program Crimson can run (a driver or a service?)";
    out->image_size = image;
    return NULL;
}

/* (Ed9 V3) For the installer (programs.c): the same check. */
const char *process_windows_check(const void *file, uint32_t size) {
    struct pe_facts f;
    return pe_check(file, size, &f);
}

/* Sets a page's protection: writable or not, runnable or not. */
static void set_prot(uint64_t cr3, uint64_t va, bool write, bool exec) {
    uint64_t *pte = pte_of(cr3, va);
    if (!pte) return;
    *pte &= ~(uint64_t)PTE_WRITE;
    if (write) *pte |= PTE_WRITE;
    if (cpu_has_nx()) { if (exec) *pte &= ~PTE_NX; else *pte |= PTE_NX; }
}

/* After winrun's own program is loaded: the .exe's bytes, read-only and
   not runnable, then its image's room (zeroed, writable, not runnable)
   further on, both at random places; the heap goes after them. */
static const char *pe_place(struct process *p, const uint8_t *file, uint32_t size, const struct pe_facts *f) {
    uint64_t raw_pages = (size + PAGE_SIZE - 1) / PAGE_SIZE, img_pages = (f->image_size + PAGE_SIZE - 1) / PAGE_SIZE;
    if (pmm_free_page_count() < raw_pages + img_pages + reserve_pages()) return "not enough memory";
    uint64_t after = (p->image_hi + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    p->raw_lo = after + (1 + random64() % 1024) * PAGE_SIZE;            /* within 4 MB, a gap first */
    p->raw_hi = p->raw_lo + size;
    if (!copy_in(p->cr3, p->raw_lo, file, size)) return "not enough memory";
    for (uint64_t va = p->raw_lo; va < p->raw_lo + raw_pages * PAGE_SIZE; va += PAGE_SIZE) set_prot(p->cr3, va, false, false);
    uint64_t raw_end = p->raw_lo + raw_pages * PAGE_SIZE;
    p->pe_lo = ((raw_end + 0xFFFF) & ~(uint64_t)0xFFFF) + (1 + random64() % 1024) * 0x10000;   /* within 64 MB, 64 KiB-aligned */
    p->pe_hi = p->pe_lo + img_pages * PAGE_SIZE;
    for (uint64_t va = p->pe_lo; va < p->pe_hi; va += PAGE_SIZE)
        if (!map_page(p->cr3, va)) return "not enough memory";
    p->heap_lo = p->brk = p->pe_hi + PAGE_SIZE + (random64() % 65536) * PAGE_SIZE;
    p->pe = true;
    return NULL;
}

/* The stack, with the program's name and arguments at the top, as
   argv[] strings (argc and argv go to main()). */
static const char *setup_stack(struct process *p, const char *name, const char *args) {
    /* (Ed7 V10) The stack's top is somewhere random in the top 64 MB. */
    p->stack_top = USER_TOP - (random64() % 16384) * PAGE_SIZE;
    for (uint64_t va = p->stack_top - USER_STACK_SIZE; va < p->stack_top; va += PAGE_SIZE)
        if (!map_page(p->cr3, va)) return "not enough memory";
    char words[ARGS_BYTES];
    uint64_t ptr[MAX_ARGS + 1];
    int argc = 0;
    size_t used = 0;
    uint64_t sp = p->stack_top;
    /* Name first, then each word of the arguments. */
    const char *src[MAX_ARGS];
    size_t len[MAX_ARGS];
    src[0] = name; len[0] = strlen(name); argc = 1;
    for (const char *s = args; *s && argc < MAX_ARGS; ) {
        while (*s == ' ') s++;
        if (!*s) break;
        const char *w = s;
        while (*s && *s != ' ') s++;
        src[argc] = w; len[argc] = (size_t)(s - w); argc++;
    }
    for (int i = 0; i < argc; i++) {
        if (used + len[i] + 1 > sizeof words) { argc = i; break; }
        memcpy(words + used, src[i], len[i]);
        words[used + len[i]] = '\0';
        used += len[i] + 1;
    }
    sp -= used;
    sp &= ~(uint64_t)15;
    if (!copy_in(p->cr3, sp, words, used)) return "not enough memory";
    uint64_t at = sp;
    for (int i = 0; i < argc; i++) { ptr[i] = at; at += len[i] + 1; }
    ptr[argc] = 0;
    sp -= (uint64_t)(argc + 1) * 8;
    sp &= ~(uint64_t)15;                  /* 16-byte aligned at the start, as C expects */
    if (!copy_in(p->cr3, sp, ptr, (size_t)(argc + 1) * 8)) return "not enough memory";
    p->rsp = sp;
    p->argc = (uint64_t)argc;
    p->argv = sp;
    return NULL;
}

/* ---------- Running ---------- */
static void process_start(void *arg) {
    struct process *p = arg;
    /* (Ed9 V2) start_program() writes down this thread's id only after
       thread_create() returns; until then the kernel can't tell whose
       system calls these are. A program fast enough to end before that
       (every call refused) crashed as "program". Wait for it. */
    while (*(volatile int *)&p->thread != thread_id()) thread_yield();
    thread_set_address_space(p->cr3);
    enter_user(p->entry, p->rsp, p->argc, p->argv);
}

/* (Ed9 V8) Is thread `id` one of p's? */
static bool proc_has(const struct process *p, int id) {
    if (p->thread == id) return true;
    for (int k = 0; k < p->ntids; k++) if (p->tids[k] == id) return true;
    return false;
}
static struct process *current_process(void) {
    int id = thread_id();
    for (int i = 0; i < MAX_PROCS; i++) if (procs[i].used && proc_has(&procs[i], id)) return &procs[i];
    return NULL;
}
/* Is any of its threads still going? */
static bool proc_alive(const struct process *p) {
    if (p->thread > 0 && thread_alive(p->thread)) return true;
    for (int k = 0; k < p->ntids; k++) if (thread_alive(p->tids[k])) return true;
    return false;
}
/* Stops all its threads (except the one running this). */
static bool proc_kill(struct process *p) {
    bool ok = false;
    if (p->thread > 0 && thread_kill(p->thread)) ok = true;
    for (int k = 0; k < p->ntids; k++) if (thread_kill(p->tids[k])) ok = true;
    return ok;
}
/* The whole program ends, from one of its threads. */
static void proc_exit(struct process *p) __attribute__((noreturn));
static void proc_exit(struct process *p) {
    tabs_end_of(p);                            /* (Ed10 V8) */
    proc_kill(p);
    thread_exit();
}

/* ---------- Tabs and their channels (Ed10 V8) ----------
   The Browser runs each tab as a copy of itself in a strict sandbox
   (L_TAB). The two talk through a channel: a queue of messages each way,
   in pages of their own (not the kernel's heap). A message arriving wakes
   the other side at once (SYS_EVENT waits on chan_wake). The parent may
   lend its tab a rectangle of a window to draw in (SYS_TAB_LEND), stop it
   (SYS_TAB_STOP), and hears when it ends (EVENT_TAB_ENDED, through
   SYS_EVENT). When the parent ends, so do its tabs. */
#define CHAN_PAGES   32                    /* each direction: 128 KB */
#define CHAN_BYTES   (CHAN_PAGES * PAGE_SIZE)
#define CHAN_MSG_MAX 65536                 /* one message, at most */
struct chanq { uint8_t *buf; uint32_t head, used, count; };   /* head: where the oldest starts; used: bytes held */
struct chan {
    bool used, ended, told, stopped;
    struct process *parent, *child;
    int handle;                            /* the parent's number for it (1..) */
    int how, code;                         /* how it ended (TAB_EXITED..), and its exit code */
    struct chanq down, up;                 /* down: to the tab; up: to the parent */
    int lent_k, lent_id, lx, ly, lw, lh;   /* the parent's window (its number and id) and the part lent; lent_k -1: none */
};
#define CHAN_MAX MAX_PROCS
enum { TAB_EXITED, TAB_CRASHED, TAB_STOPPED };
static struct chan chans[CHAN_MAX];
static struct mutex chan_lock = MUTEX_INIT;
static int tab_next_thread = -1, tab_next_chan = -1;   /* the thread starting a tab, and its channel */

static void free_chan(struct chan *c) {    /* (chan_lock held) */
    if (c->down.buf) pmm_free_pages((uint32_t)(uintptr_t)c->down.buf, CHAN_PAGES);
    if (c->up.buf) pmm_free_pages((uint32_t)(uintptr_t)c->up.buf, CHAN_PAGES);
    memset(c, 0, sizeof *c);
    c->lent_k = -1;
}
/* p is ending: its tabs end too, and their channels go. */
static void tabs_end_of(struct process *p) {
    struct process *stop[CHAN_MAX];
    int n = 0;
    mutex_lock(&chan_lock);
    for (int i = 0; i < CHAN_MAX; i++) {
        struct chan *c = &chans[i];
        if (!c->used || c->parent != p) continue;
        if (c->child && !c->ended) stop[n++] = c->child;
        free_chan(c);
    }
    mutex_unlock(&chan_lock);
    for (int i = 0; i < n; i++) proc_kill(stop[i]);
}
/* Is tab p's ending still to be told to its parent? (Then it isn't reaped yet.) */
static bool tab_untold(const struct process *p) {
    if (!p->tab || p->tab_chan < 0) return false;
    mutex_lock(&chan_lock);
    bool held = chans[p->tab_chan].used && chans[p->tab_chan].child == p && !chans[p->tab_chan].told;
    mutex_unlock(&chan_lock);
    return held;
}

static int sandbox_next = -1;     /* the thread whose next program starts sandboxed */
static void make_sandbox_folder(const char *name);

/* Loads program `name` and starts its thread. Returns it, or NULL after
   saying why not. */
static struct process *start_program(const char *name, const char *args, const void *file, uint32_t size, int trust) {
    process_reap();
    /* (Ed7 V10) Is this the program Crimson OS was built with? (Ed8 V7) An
       installed one was checked by programs_load(): signed, or how far you
       chose to trust it. */
    enum sign_result sig = trust < 0 ? signing_check(name, file, size) : trust == TRUST_SIGNED ? SIGNED : NOT_SIGNED;
    if (sig == CHANGED) {
        kprint("Won't run "); kprint(name); kprint(": it has been changed since Crimson OS was built.\n");
        security_log(name, "start (refused: changed since Crimson OS was built)", false);
        return NULL;
    }
    if (sig == NOT_SIGNED && security_safe_mode()) {
        kprint("Safe mode: "); kprint(name); kprint(" isn't signed by Crimson OS, so it doesn't run.\n");
        security_log(name, "start (refused in safe mode: not signed)", false);
        return NULL;
    }

    /* (Ed9 V1) A Windows program: check it, then run winrun with it. */
    const void *exe = file;
    uint32_t exe_size = size;
    bool windows = is_windows_program(file, size);
    struct pe_facts pf;
    if (windows) {
        const char *why = pe_check(file, size, &pf);
        if (why) {
            kprint("Can't run "); kprint(name); kprint(": "); kprint(why); kprint(".\n");
            security_log(name, "start (refused: a Windows program Crimson can't run)", false);
            return NULL;
        }
        const void *w;
        uint32_t wsize;
        if (!apps_find("winrun", &w, &wsize) || signing_check("winrun", w, wsize) != SIGNED) {
            kprint("Can't run "); kprint(name);
            kprint(": it's a Windows program, and winrun (which runs them) is missing or has been changed.\n");
            security_log(name, "start (refused: winrun is missing or changed)", false);
            return NULL;
        }
        file = w;
        size = wsize;
    }

    mutex_lock(&proc_lock);
    struct process *p = NULL;
    for (int i = 0; i < MAX_PROCS; i++) if (!procs[i].used) { p = &procs[i]; break; }
    if (!p) { mutex_unlock(&proc_lock); kprint("Too many programs are running.\n"); return NULL; }
    memset(p, 0, sizeof *p);
    p->used = true;
    p->thread = -1;
    mutex_unlock(&proc_lock);
    memcpy(p->name, name, strlen(name) + 1);
    if (windows && args) {
        size_t n = strlen(args);
        if (n >= ARGS_BYTES) n = ARGS_BYTES - 1;
        memcpy(p->args, args, n);
        p->args[n] = '\0';
    }
    p->colour = console_get_color();
    p->window = -1;
    for (int k = 0; k < PROC_WINS; k++) p->wins[k] = -1;   /* (Ed9 V10) */
    struct process *by = current_process();
    p->parent = by ? by->thread : -1;
    p->tab_chan = -1;
    if (sandbox_next == thread_id()) { p->sandboxed = true; sandbox_next = -1; }   /* `sandbox run` */
    if (tab_next_thread == thread_id() && by) {    /* (Ed10 V8) a tab: SYS_TAB_START */
        p->tab = true;
        p->tab_chan = tab_next_chan;
        p->sandboxed = true;
        p->level = L_TAB;
        p->granted = by->granted & PERM_NETWORK;   /* the internet, if its parent may */
        tab_next_thread = -1;
    }
    if (trust == TRUST_MILD || trust == TRUST_NET || trust == TRUST_STRICT) {
        p->sandboxed = true;
        p->level = trust == TRUST_MILD ? L_MILD : trust == TRUST_NET ? L_NET : L_STRICT;
        if (p->level == L_NET) p->granted |= PERM_NETWORK;
    }
    {
        char what[80] = "start";
        if (by) {                                  /* "start (by files)" */
            size_t n = 5;
            const char *t = " (started by ";
            for (; *t; t++) what[n++] = *t;
            for (const char *q = by->name; *q && n < sizeof what - 2; q++) what[n++] = *q;
            what[n++] = ')'; what[n] = '\0';
        }
        security_log(name, what, true);
    }

    const char *err = NULL;
    p->cr3 = new_address_space();
    if (!p->cr3) err = "not enough memory";
    if (!err) err = load_elf(p, file, size);
    if (!err && windows) err = pe_place(p, exe, exe_size, &pf);
    if (!err) err = setup_stack(p, name, args);
    int tid = -1;
    if (!err && p->tab) {                          /* (Ed10 V8) its channel knows it before it runs */
        mutex_lock(&chan_lock);
        chans[p->tab_chan].child = p;
        mutex_unlock(&chan_lock);
    }
    if (!err) {
        tid = thread_create(name, process_start, p);
        if (tid < 0) err = "too many threads are running";
    }
    if (err) {
        kprint("Can't run "); kprint(name); kprint(": "); kprint(err); kprint(".\n");
        if (p->cr3) free_address_space(p->cr3);
        p->used = false;
        return NULL;
    }
    p->thread = tid;
    if (p->sandboxed && !p->tab) make_sandbox_folder(p->name);   /* (a tab has no files at all) */
    return p;
}

bool apps_builtin(const char *name) {
    const void *file;
    uint32_t size;
    return strlen(name) < NAME_MAX && apps_find(name, &file, &size) != NULL;
}

/* (Ed8 V7) A program from the CD, or else an installed one (checked again
   each time). False: no program by that name; *started: whether it began. */
static bool start_named(const char *name, const char *args, struct process **started) {
    const void *file;
    uint32_t size;
    *started = NULL;
    if (strlen(name) >= NAME_MAX) return false;
    if (apps_find(name, &file, &size)) { *started = start_program(name, args, file, size, -1); return true; }
    struct installed e;
    if (!programs_find(name, &e)) return false;
    struct loaded_program l;
    const char *why = programs_load(name, &l);
    if (why) {
        kprint("Won't run "); kprint(name); kprint(": "); kprint(why); kprint(".\n");
        security_log(name, "start (refused: its file was changed)", false);
        return true;
    }
    *started = start_program(name, args, l.elf, l.elf_size, l.trust);   /* (load_elf copies it) */
    programs_release(&l);
    return true;
}

/* (Ed11 V1) The window of a running program from the CD, or -1. */
int apps_window_of(const char *name) {
    for (int i = 0; i < MAX_PROCS; i++)
        if (procs[i].used && !procs[i].pe && !procs[i].sandboxed && procs[i].window >= 0 && proc_alive(&procs[i]) && !strcmp(procs[i].name, name)) return procs[i].window;
    return -1;
}

/* From the sidebar: starts it without a terminal to wait in. */
bool apps_spawn(const char *name, const char *args) {
    struct process *p;
    if (!start_named(name, args, &p)) return false;
    return p != NULL;
}

bool apps_run(const char *name, const char *args) {
    struct process *p;
    if (!start_named(name, args, &p)) return false;
    if (!p) return true;
    /* Wait for it (all its threads). Ctrl+C or the close box stop it;
       other keys are left for the program. */
    bool stopped = false, closing = false;
    while (proc_alive(p) && !p->windowed) {
        char k = console_peek_key();
        if (k == KEY_CTRL('c') || k == KEY_CLOSE) {
            kbd_getkey();
            if (proc_kill(p)) stopped = true;
            closing = k == KEY_CLOSE;
        }
        thread_sleep_ticks(2);
    }
    if (p->windowed && !stopped && proc_alive(p)) {
        kprint(name); kprint(" is open in its own window.\n");
        return true;                     /* it carries on without us */
    }
    if (stopped && !p->crashed) kprint("^C\n");
    else if (!p->crashed && p->exit_code != 0) {
        kprint("["); kprint(name); kprint(" ended with code "); kprint_dec((uint32_t)p->exit_code); kprint("]\n");
    }
    console_set_color(p->colour);    /* whatever it changed, put it back */
    process_reap();
    if (closing) console_push_key(console_current(), KEY_CLOSE);
    return true;
}

/* A program's exception: stop it and say what happened. */
static const char *fault_name(uint64_t n, uint64_t err, uint64_t addr, const struct process *p) {
    /* (Ed7 V10) Page faults, told apart by the error code: bit 0 = the page
       was there (so it was a protection), bit 1 = a write, bit 4 = running code. */
    if (n == 14 && (err & 0x10) && (err & 1)) return "it tried to run data as code (Crimson OS doesn't allow that)";
    if (n == 14 && (err & 0x3) == 0x3 && p && ((addr >= p->code_lo && addr < p->code_hi) ||
                                               (p->pe && addr >= p->pe_code_lo && addr < p->pe_code_hi)))
        return "it tried to change its own code (code is read-only)";
    /* (Ed9 V7) In memory it reserved. */
    const struct vregion *g = (n == 14 && p && p->vm) ? vm_find(p, addr) : NULL;
    if (g) {
        if ((g->flags & VM_STACK) && addr < g->base + PAGE_SIZE && !(err & 1))
            return "it ran out of stack (a function called itself too deeply, or used too much)";
        if (!(err & 1)) return "it used memory it had only reserved, not committed";
        if (err & 2) return "it wrote to memory it had made read-only";
        return "it touched memory it had made off-limits";
    }
    switch (n) {
        case 0:  return "it divided by zero";
        case 6:  return "it ran an instruction that doesn't exist";
        case 13: return "it did something only Crimson OS may do";
        case 14: return "it touched memory that isn't its own";
        default: return "the CPU stopped it";
    }
}

/* (Ed10 V4) Where a crashed program had been called from: values on its
   stack that point into its code just after a call instruction (they're
   return addresses). Only pages that are there and the program's own are
   read. Fills out[] (up to max); how many. */
static bool user_peek(const struct process *p, uint64_t va, uint64_t len) {
    for (uint64_t pg = va & ~(uint64_t)(PAGE_SIZE - 1); pg < va + len; pg += PAGE_SIZE) {
        const uint64_t *pte = pte_of(p->cr3, pg);
        if (!pte || !(*pte & PTE_PRESENT) || !(*pte & PTE_USER)) return false;
    }
    return true;
}
static bool after_call(const struct process *p, uint64_t a) {
    if (a < p->code_lo + 6 || a >= p->code_hi || !user_peek(p, a - 6, 6)) return false;
    const uint8_t *c = (const uint8_t *)(uintptr_t)a;
    if (c[-5] == 0xE8) return true;                                   /* call rel32 */
    if (c[-2] == 0xFF && ((c[-1] >> 3) & 7) == 2 && (c[-1] >> 6) == 3) return true;   /* call reg */
    if (c[-3] == 0xFF && ((c[-2] >> 3) & 7) == 2 && (c[-2] >> 6) == 1) return true;   /* call [reg+d8] */
    if (c[-6] == 0xFF && ((c[-5] >> 3) & 7) == 2 && ((c[-5] >> 6) == 2 || (c[-5] & 0xC7) == 5)) return true;   /* call [reg+d32], [rip+d32] */
    if (c[-2] == 0xFF && ((c[-1] >> 3) & 7) == 2 && (c[-1] >> 6) == 0) return true;   /* call [reg] */
    return false;
}
static int called_from(const struct process *p, uint64_t rsp, uint64_t *out, int max) {
    int n = 0;
    if (!p || p->pe || p->code_hi <= p->code_lo) return 0;
    rsp &= ~7ull;
    for (int i = 0; i < 2048 && n < max; i++) {                       /* (16 KB of stack at most) */
        uint64_t va = rsp + (uint64_t)i * 8;
        if (!user_peek(p, va, 8)) break;
        uint64_t v = *(const uint64_t *)(uintptr_t)va;
        if (after_call(p, v)) out[n++] = v;
    }
    return n;
}

void process_fault(struct registers *r) {
    __asm__ volatile ("sti");               /* we're just a thread that's ending */
    struct process *p = current_process();
    uint8_t colour = console_get_color();
    console_set_color(0x0C);
    kprint("\n[");
    kprint(p ? p->name : "program");
    kprint(" crashed: ");
    uint64_t cr2 = 0;
    if (r->int_no == 14) __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
    const char *why = fault_name(r->int_no, r->err_code, cr2, p);
    kprint(why);
    if (r->int_no == 14) { kprint(" (address "); kprint_hex64(cr2); kputc(')'); }
    kprint(". Crimson OS is fine.]\n");
    console_set_color(colour);
    /* (Ed10 V1) Written down too: the window it was in may close now. */
    char note[380], hex[20];
    size_t n = 0;
    for (const char *s = why; *s && n < 120; s++) note[n++] = *s;
    if (r->int_no == 14) {
        const char *a = " (address 0x";
        for (const char *s = a; *s; s++) note[n++] = *s;
        for (int k = 15; k >= 0; k--) { int d = (int)(cr2 >> (4 * k) & 15); note[n++] = (char)(d < 10 ? '0' + d : 'A' + d - 10); }
        note[n++] = ')';
    }
    const char *at = ", at instruction 0x";
    for (const char *s = at; *s; s++) note[n++] = *s;
    for (int k = 15; k >= 0; k--) { int d = (int)(r->rip >> (4 * k) & 15); hex[0] = (char)(d < 10 ? '0' + d : 'A' + d - 10); note[n++] = hex[0]; }
    /* (Ed10 V4) and how it got there */
    uint64_t from[6];
    int nf = 0;
    if ((r->cs & 3) == 3) {                                           /* (SMAP: reading its memory is allowed only now) */
        user_access_open();
        nf = called_from(p, r->rsp, from, 6);
        user_access_close();
    }
    for (int i = 0; i < nf && n < sizeof note - 24; i++) {
        const char *c = i ? ", 0x" : ", called from 0x";
        for (const char *s = c; *s; s++) note[n++] = *s;
        int started = 0;
        for (int k = 15; k >= 0; k--) { int d = (int)(from[i] >> (4 * k) & 15); if (!d && !started && k > 0) continue; started = 1; note[n++] = (char)(d < 10 ? '0' + d : 'A' + d - 10); }
    }
    if (nf) {                                                         /* (on the screen too) */
        console_set_color(0x0C);
        kprint("[It was called from:");
        for (int i = 0; i < nf; i++) { kputc(' '); kprint_hex64(from[i]); }
        kprint("]\n");
        console_set_color(colour);
    }
    note[n] = 0;
    crash_note(p ? p->name : "program", note);
    if (p) { p->crashed = true; p->exit_code = 255; proc_exit(p); }   /* (Ed9 V8) all its threads */
    thread_exit();
}

/* ---------- System calls ----------
   rax = which one, arguments in rdi, rsi, rdx and r10; the result goes back
   in rax (negative = an error; for files, minus an fs_result). The numbers
   are shared with apps/libmyos.c. */
enum {
    SYS_EXIT, SYS_WRITE, SYS_GETKEY, SYS_KEY_WAITING, SYS_SLEEP, SYS_UPTIME, SYS_CLEAR, SYS_COLOR,
    SYS_SBRK,                                        /* V2: memory */
    SYS_FILE_READ, SYS_FILE_WRITE, SYS_FILE_INFO, SYS_FILE_DELETE,   /* V2: files */
    SYS_DIR_LIST, SYS_MKDIR, SYS_RENAME,
    SYS_WIN_OPEN, SYS_WIN_SHOW, SYS_EVENT, SYS_DATE_TIME, SYS_FONT,   /* V3: windows */
    SYS_LAUNCH, SYS_WIN_TITLE,                       /* V4: start another program; window title */
    SYS_CLIP_SET, SYS_CLIP_GET,                      /* V6: the clipboard */
    SYS_NET_CONNECT, SYS_NET_SEND, SYS_NET_RECV, SYS_NET_CLOSE,   /* Ed8 V3: the internet */
    SYS_RANDOM,                                      /* Ed8 V4: random numbers for encryption */
    SYS_INSTALL, SYS_UNINSTALL, SYS_PROGRAM_INFO,    /* Ed8 V7: downloaded programs */
    SYS_WIN_INFO, SYS_WIN_SEAL,                      /* Ed9 V1: Windows programs (winrun only) */
    SYS_WIN_SET_TEB, SYS_WIN_PROTECT,                /* Ed9 V2 */
    SYS_FILE_WRITE_AT, SYS_FILE_TRUNCATE,            /* Ed9 V4: writing inside a file; cutting it short */
    SYS_SOUND_OPEN, SYS_SOUND_WRITE, SYS_SOUND_CTL, SYS_BEEP,   /* Ed9 V5: sound */
    SYS_VMEM_ALLOC, SYS_VMEM_PROTECT, SYS_VMEM_FREE, SYS_VMEM_QUERY,   /* Ed9 V7: reserved memory */
    SYS_THREAD_CREATE, SYS_THREAD_EXIT, SYS_THREAD_WAIT, SYS_THREAD_SELF,   /* Ed9 V8: threads */
    SYS_WAIT_ADDR, SYS_WAKE_ADDR,
    SYS_WIN_SET_EXC, SYS_WIN_RESUME,                 /* Ed9 V9: Windows programs' exceptions */
    SYS_WIN_NEW, SYS_WIN_SIZE, SYS_WIN_PUT, SYS_WIN_RETITLE, SYS_WIN_CLOSE, SYS_KEY_MODS,   /* Ed9 V10 */
    SYS_CRASH_NOTE,                                  /* Ed10 V1 */
    SYS_TAB_START, SYS_CHAN_SEND, SYS_CHAN_RECV, SYS_TAB_STOP, SYS_TAB_LEND, SYS_TAB_SHOW,   /* Ed10 V8: tabs */
    SYS_SOUND_GET, SYS_SOUND_SET, SYS_PLAYER,        /* Ed11 V1: the Sound app, and what's playing */
};

/* (Ed8 V7) What a program can learn about an installed one (myos.h). */
struct user_program_info { char name[32], publisher[64], about[128]; int32_t windowed, trust; uint32_t size; };

#define HEAP_LIMIT(p) (VMEM_LO - 16 * PAGE_SIZE)   /* (Ed9 V7) below reserved memory, with a gap */
#define BAD ((uint64_t)-1)

/* Is [va, va+len) memory the program owns? Never trust a program's pointers:
   one pointing into the kernel would otherwise make MyOS read or write
   kernel memory on the program's behalf. */
static bool in_area(const struct process *p, uint64_t va, uint64_t len) {
    if (va + len < va) return false;
    if (va >= p->image_lo && va + len <= p->image_hi) return true;
    if (va >= p->heap_lo && va + len <= p->brk) return true;
    if (p->pe && va >= p->raw_lo && va + len <= p->raw_hi) return true;      /* (Ed9 V1) a Windows program */
    if (p->pe && va >= p->pe_lo && va + len <= p->pe_hi) return true;
    if (va >= VMEM_LO && va + len <= VMEM_HI) return true;                 /* (Ed9 V7) pages_ok() decides */
    return va >= p->stack_top - USER_STACK_SIZE && va + len <= p->stack_top;
}

/* (Ed9 V1) Every page of [va, va+len) is really there for the program,
   and writable if `write`: the kernel would otherwise fault touching a
   gap, or (CR0.WP is now on) a read-only page. Before Ed9, the kernel
   could be asked to write into a program's own code, which got around
   "code is read-only". */
static bool pages_ok(const struct process *p, uint64_t va, uint64_t len, bool write) {
    if (!len) return true;
    for (uint64_t pg = va & ~(uint64_t)(PAGE_SIZE - 1); pg < va + len; pg += PAGE_SIZE) {
        const uint64_t *pte = pte_of(p->cr3, pg);
        /* (Ed9 V7) Stack the program hasn't reached yet is given now, as
           if it had touched it itself. */
        if ((!pte || !(*pte & PTE_PRESENT)) && p->vm && stack_give((struct process *)p, pg)) pte = pte_of(p->cr3, pg);
        if (!pte || !(*pte & PTE_PRESENT) || !(*pte & PTE_USER)) return false;
        if (write && !(*pte & PTE_WRITE)) return false;
    }
    return true;
}

/* Memory the kernel may read for the program, or write for it. */
static bool user_range(const struct process *p, uint64_t va, uint64_t len) {
    return in_area(p, va, len) && pages_ok(p, va, len, false);
}
static bool user_writable(const struct process *p, uint64_t va, uint64_t len) {
    return in_area(p, va, len) && pages_ok(p, va, len, true);
}

/* Copies a path (a '\0'-ended string in the program's memory) into `out`. */
static bool get_path(const struct process *p, uint64_t va, char *out) {
    for (size_t i = 0; i < FS_PATH_MAX; i++) {
        if (!user_range(p, va + i, 1)) return false;
        out[i] = *(const char *)(uintptr_t)(va + i);
        if (!out[i]) return true;
    }
    return false;                                  /* too long */
}

/* (Ed11 V1) A program's text, cut to what fits. */
static bool get_text(const struct process *p, uint64_t va, char *out, size_t max) {
    for (size_t i = 0; i < max - 1; i++) {
        if (!user_range(p, va + i, 1)) return false;
        out[i] = *(const char *)(uintptr_t)(va + i);
        if (!out[i]) return true;
    }
    out[max - 1] = '\0';
    return true;
}

/* What a program's folder listing gets (apps/myos.h has the same). */
struct user_entry { char name[64]; int64_t size; int32_t is_dir; int32_t reserved; };
struct user_info  { int64_t size; int32_t is_dir; int32_t reserved; };

/* Ed7 V8 limits. A program may use MEM_LIMIT of memory before Crimson OS
   asks the user; and it never gets the last RESERVE pages, which the
   kernel keeps for itself (so a greedy program can't starve Crimson OS). */
#define MEM_LIMIT   (512ull << 20)
#define DISK_LIMIT  (256ull << 20)        /* written in one run, before asking */
#define DISK_SPARE  (4ull << 20)          /* never fill the disk past this */
#define MAX_CHILDREN 8
#define DENIED ((uint64_t)-20)            /* "not allowed" (apps/libmyos.c knows it) */

static uint32_t reserve_pages(void) {
    uint32_t r = pmm_usable_pages() / 8;
    return r > 8192 ? 8192 : r;           /* 32 MB, or an eighth of a small machine */
}

/* (Ed9 V7) Forgets what the CPU remembers about one page of the running
   program (one processor, so nothing else to tell). */
static void invlpg(uint64_t va) { __asm__ volatile ("invlpg (%0)" :: "r"(va) : "memory"); }

/* Gives a page back: unmapped, and its memory free again. */
static bool unmap_page(uint64_t cr3, uint64_t va) {
    uint64_t f = irq_save();
    uint64_t *pte = pte_of(cr3, va);
    bool had = pte && (*pte & PTE_PRESENT);
    if (had) {
        pmm_free_page((uint32_t)(*pte & PTE_ADDR));
        *pte = 0;
        invlpg(va);
    }
    irq_restore(f);
    return had;
}

/* All of a program's memory as the Monitor counts it, in KB. */
static uint64_t process_kb(const struct process *q) {
    uint64_t b = q->image_hi - q->image_lo + (q->brk - q->heap_lo) + USER_STACK_SIZE + q->vm_pages * PAGE_SIZE;
    if (q->pe) b += ((q->raw_hi - q->raw_lo + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1)) + (q->pe_hi - q->pe_lo);
    return b / 1024;
}

/* May the program have `more` pages? Crimson OS keeps the last of memory
   for itself, and asks you once before a program passes MEM_LIMIT (its
   heap and committed memory together). */
static bool may_use(struct process *p, uint64_t more) {
    if (pmm_free_page_count() < more + reserve_pages()) {
        security_log(p->name, "use more memory (Crimson OS keeps the last of it)", false);
        return false;
    }
    uint64_t total = (p->brk - p->heap_lo) + (p->vm_pages + more) * PAGE_SIZE;
    if (total > MEM_LIMIT && !(p->granted & PERM_MEMORY)) {
        if (!security_ask(p->name, PERM_MEMORY, "use more than 512 MB of memory",
                          "A program using this much can slow everything down.")) return false;
        p->granted |= PERM_MEMORY;
    }
    return true;
}

static uint64_t sys_sbrk(struct process *p, int64_t change) {
    uint64_t old = p->brk, new = old + (uint64_t)change;
    if (new < p->heap_lo || new > HEAP_LIMIT(p)) return BAD;
    if (new > old) {
        uint64_t pages = (new - old + PAGE_SIZE - 1) / PAGE_SIZE;
        if (!may_use(p, pages)) return BAD;
    }
    for (uint64_t va = (old + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1); va < new; va += PAGE_SIZE)
        if (!map_page(p->cr3, va)) return BAD;     /* (pages already given stay; it's all freed at the end) */
    /* (Ed9 V7) Shrinking really gives the pages back. */
    for (uint64_t va = (new + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1); va < old; va += PAGE_SIZE)
        unmap_page(p->cr3, va);
    p->brk = new;
    return old;
}

/* ---------- Reserved memory (Ed9 V7) ----------
   Windows programs ask for memory in two steps: reserve a range of
   addresses (VirtualAlloc with MEM_RESERVE), then commit pages in it
   (MEM_COMMIT), which only then get real memory. Crimson keeps each
   program's reservations in a table; a committed page is a mapped one.
   Protections are 0 (no access: mapped, but not for the program), 1
   (read) or 3 (read and write). Never runnable: code comes only from the
   sealed image, so nothing a program writes can ever be run. */
#define VM_GRAIN  0x10000ull                       /* reservations start on 64 KiB */
#define VM_RESERVE 1
#define VM_COMMIT  2
#define VM_NOMEM   ((uint64_t)-2)                  /* out of memory or of room */

static uint64_t grain_up(uint64_t v) { return (v + VM_GRAIN - 1) & ~(VM_GRAIN - 1); }
static uint64_t vr_end(const struct vregion *r) { return r->base + (uint64_t)r->pages * PAGE_SIZE; }

static struct vregion *vm_find(const struct process *p, uint64_t va) {
    for (int i = 0; i < p->nvm; i++)
        if (va >= p->vm[i].base && va < vr_end(&p->vm[i])) return &p->vm[i];
    return NULL;
}

/* The first region overlapping [lo, hi) (counting each one's whole 64 KiB), or NULL. */
static struct vregion *vm_overlap(const struct process *p, uint64_t lo, uint64_t hi) {
    for (int i = 0; i < p->nvm; i++)
        if (lo < grain_up(vr_end(&p->vm[i])) && p->vm[i].base < hi) return &p->vm[i];
    return NULL;
}

/* Room for `size` bytes (64 KiB-rounded) in the window, or 0. Starts
   somewhere random, so addresses can't be guessed. */
static uint64_t vm_place(struct process *p, uint64_t size) {
    if (!p->vm_next) p->vm_next = VMEM_LO + (random64() % 4096) * VM_GRAIN;
    uint64_t at = p->vm_next;
    bool wrapped = false;
    for (int tries = 0; tries < 2 * (int)VM_MAX + 4; tries++) {
        if (at + size > VMEM_HI || at + size < at) {
            if (wrapped) return 0;
            wrapped = true;
            at = VMEM_LO;
            continue;
        }
        const struct vregion *r = vm_overlap(p, at, at + size);
        if (!r) {
            p->vm_next = at + size + (random64() % 16) * VM_GRAIN;
            return at;
        }
        at = grain_up(vr_end(r));
    }
    return 0;
}

/* Takes a region out of the table (interrupts off: a page fault may be looking). */
static void vm_forget(struct process *p, struct vregion *g) {
    uint64_t f = irq_save();
    *g = p->vm[--p->nvm];
    irq_restore(f);
}

/* Sets a mapped page's protection (0, 1 or 3). */
static void vm_set_prot(uint64_t *pte, uint64_t va, int prot) {
    uint64_t e = (*pte & PTE_ADDR) | PTE_PRESENT | (cpu_has_nx() ? PTE_NX : 0);
    if (prot & 1) e |= PTE_USER;
    if (prot & 2) e |= PTE_WRITE;
    *pte = e;
    invlpg(va);
}
static int vm_prot_of(uint64_t pte) {
    if (!(pte & PTE_USER)) return 0;
    return 1 | (pte & PTE_WRITE ? 2 : 0) | (!cpu_has_nx() || (pte & PTE_NX) ? 0 : 4);
}

/* Commits [lo, hi) (page-aligned, inside one region) with `prot`: pages
   not yet committed come zeroed; committed ones keep what they hold. */
static uint64_t vm_commit(struct process *p, uint64_t lo, uint64_t hi, int prot) {
    uint64_t missing = 0;
    for (uint64_t va = lo; va < hi; va += PAGE_SIZE) {
        const uint64_t *pte = pte_of(p->cr3, va);
        if (!pte || !(*pte & PTE_PRESENT)) missing++;
    }
    if (missing && !may_use(p, missing)) return DENIED;
    for (uint64_t va = lo; va < hi; va += PAGE_SIZE) {
        uint64_t *pte = pte_of(p->cr3, va);
        if (!pte || !(*pte & PTE_PRESENT)) {
            uint64_t f = irq_save();
            bool got = map_page(p->cr3, va) != 0;
            if (got) p->vm_pages++;
            irq_restore(f);
            if (!got) return VM_NOMEM;             /* (what was committed stays, and is counted) */
            pte = pte_of(p->cr3, va);
        }
        vm_set_prot(pte, va, prot);
    }
    return 0;
}

static void vm_decommit(struct process *p, uint64_t lo, uint64_t hi) {
    for (uint64_t va = lo; va < hi; va += PAGE_SIZE) {
        uint64_t f = irq_save();
        if (unmap_page(p->cr3, va)) p->vm_pages--;
        irq_restore(f);
    }
}

/* (address or 0, size, VM_RESERVE | VM_COMMIT [| VM_STACK << 8], protection)
   -> the address, or an error. */
static uint64_t sys_vmem_alloc(struct process *p, struct registers *r) {
    uint64_t want = r->rdi, size = r->rsi, how = r->rdx & 0xFF, flags = (r->rdx >> 8) & VM_STACK;
    int prot = (int)r->r10;
    if (prot != 0 && prot != 1 && prot != 3) return BAD;     /* (never runnable, never write-only) */
    if (!size || size > VMEM_HI - VMEM_LO || !(how & (VM_RESERVE | VM_COMMIT))) return BAD;
    if (!p->vm) {
        p->vm = (struct vregion *)(uintptr_t)zeroed_page();
        if (!p->vm) return VM_NOMEM;
    }
    if (how & VM_RESERVE) {
        uint64_t base, end;
        if (want) {
            base = want & ~(VM_GRAIN - 1);
            end = (want + size + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
            if (base < VMEM_LO || end > VMEM_HI || end < base || vm_overlap(p, base, grain_up(end))) return VM_NOMEM;
        } else {
            uint64_t bytes = (size + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
            if (!(base = vm_place(p, grain_up(bytes)))) return VM_NOMEM;
            end = base + bytes;
        }
        if (p->nvm >= (int)VM_MAX) return VM_NOMEM;
        struct vregion *g = &p->vm[p->nvm];
        g->base = base; g->pages = (uint32_t)((end - base) / PAGE_SIZE); g->flags = (uint32_t)flags;
        p->nvm++;                                   /* (filled in first: a page fault may look) */
        if (how & VM_COMMIT) {
            uint64_t e = vm_commit(p, base, end, prot);
            if (e) { vm_decommit(p, base, end); vm_forget(p, g); return e; }
        }
        return base;
    }
    /* Commit only: inside one reservation. */
    uint64_t lo = want & ~(uint64_t)(PAGE_SIZE - 1), hi = (want + size + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    const struct vregion *g = vm_find(p, lo);
    if (!g || hi < lo || hi > vr_end(g)) return BAD;
    uint64_t e = vm_commit(p, lo, hi, prot);
    return e ? e : lo;
}

/* (address, size, protection) -> the first page's old protection. Every
   page must be committed, in one reservation. */
static uint64_t sys_vmem_protect(struct process *p, struct registers *r) {
    uint64_t lo = r->rdi & ~(uint64_t)(PAGE_SIZE - 1), hi = (r->rdi + r->rsi + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    int prot = (int)r->rdx;
    if (prot != 0 && prot != 1 && prot != 3) return DENIED;  /* asking for runnable memory */
    const struct vregion *g = p->vm ? vm_find(p, lo) : NULL;
    if (!r->rsi || !g || hi < lo || hi > vr_end(g)) return BAD;
    for (uint64_t va = lo; va < hi; va += PAGE_SIZE) {
        const uint64_t *pte = pte_of(p->cr3, va);
        if (!pte || !(*pte & PTE_PRESENT)) return BAD;
    }
    int old = vm_prot_of(*pte_of(p->cr3, lo));
    for (uint64_t va = lo; va < hi; va += PAGE_SIZE) vm_set_prot(pte_of(p->cr3, va), va, prot);
    return (uint64_t)old;
}

/* (address, size, 1 decommit | 2 release). Releasing takes the whole
   reservation (from its start, size 0); decommitting gives back pages
   but keeps the addresses. */
static uint64_t sys_vmem_free(struct process *p, struct registers *r) {
    uint64_t va = r->rdi, size = r->rsi;
    struct vregion *g = p->vm ? vm_find(p, va) : NULL;
    if (!g) return BAD;
    if (r->rdx == 2) {
        if (va != g->base || size) return BAD;
        vm_decommit(p, g->base, vr_end(g));
        vm_forget(p, g);
        return 0;
    }
    if (r->rdx != 1) return BAD;
    uint64_t lo = va & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t hi = size ? (va + size + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1) : vr_end(g);
    if (!size && va != g->base) return BAD;
    if (hi < lo || hi > vr_end(g)) return BAD;
    vm_decommit(p, lo, hi);
    return 0;
}

/* (Ed9 V7) A stack grows as it's used, as on Windows: touching a page of
   a stack reservation that isn't committed yet commits it, and the
   program carries on. Its lowest page is never given (the guard), so a
   runaway program stops with "out of stack". Called for a program's page
   fault, before it's treated as a crash; never asks (it can't, here). */
static bool stack_give(struct process *p, uint64_t addr) {
    const struct vregion *g = p->vm ? vm_find(p, addr) : NULL;
    if (!g || !(g->flags & VM_STACK)) return false;
    uint64_t va = addr & ~(uint64_t)(PAGE_SIZE - 1);
    if (va < g->base + PAGE_SIZE) return false;               /* the guard */
    const uint64_t *pte = pte_of(p->cr3, va);
    if (pte && (*pte & PTE_PRESENT)) return false;
    if (pmm_free_page_count() < 1 + reserve_pages()) return false;
    if ((p->brk - p->heap_lo) + (p->vm_pages + 1) * PAGE_SIZE > MEM_LIMIT && !(p->granted & PERM_MEMORY)) return false;
    uint64_t f = irq_save();
    bool got = map_page(p->cr3, va) != 0;
    if (got) { p->vm_pages++; vm_set_prot(pte_of(p->cr3, va), va, 3); }
    irq_restore(f);
    return got;
}
bool process_grow_stack(struct registers *r) {
    if (r->int_no != 14 || (r->err_code & 1)) return false;   /* only a page that isn't there */
    uint64_t cr2;
    __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
    struct process *p = current_process();
    return p && stack_give(p, cr2);
}

/* (address, struct user_vm_info *): what's at an address, and how far
   it stays that way. Also the program's whole memory, as the Monitor
   counts it (for GetProcessMemoryInfo). */
struct user_vm_info {
    uint64_t base, alloc_base, size;
    uint32_t state, prot, alloc_flags, pad;        /* state: 0 free, 1 reserved, 2 committed */
    uint64_t process_kb;
};
static int vm_state_at(const struct process *p, uint64_t va, int *prot) {
    const uint64_t *pte = pte_of(p->cr3, va);
    if (pte && (*pte & PTE_PRESENT)) { *prot = vm_prot_of(*pte); return 2; }
    *prot = 0;
    return vm_find(p, va) ? 1 : 0;
}
static uint64_t sys_vmem_query(struct process *p, struct registers *r) {
    if (!user_writable(p, r->rsi, sizeof(struct user_vm_info))) return BAD;
    struct user_vm_info info = { 0 };
    info.process_kb = process_kb(p);
    uint64_t va = r->rdi & ~(uint64_t)(PAGE_SIZE - 1);
    if (r->rdi < USER_BASE || r->rdi >= USER_TOP) {
        memcpy((void *)(uintptr_t)r->rsi, &info, sizeof info);
        return BAD;                                 /* (process_kb is still filled in) */
    }
    const struct vregion *g = p->vm ? vm_find(p, va) : NULL;
    int prot, state = vm_state_at(p, va, &prot);
    uint64_t limit = va + (65536ull << 12);         /* look 256 MB ahead at most */
    if (g) { limit = vr_end(g); info.alloc_base = g->base; info.alloc_flags = g->flags; }
    else if (state == 0 && p->vm)                   /* free: up to the next reservation */
        for (int i = 0; i < p->nvm; i++) if (p->vm[i].base > va && p->vm[i].base < limit) limit = p->vm[i].base;
    if (limit > USER_TOP) limit = USER_TOP;
    uint64_t end = va + PAGE_SIZE;
    while (end < limit) {
        int pr, st = vm_state_at(p, end, &pr);
        if (st != state || pr != prot) break;
        end += PAGE_SIZE;
    }
    info.base = va; info.size = end - va;
    info.state = (uint32_t)state; info.prot = (uint32_t)prot;
    if (!g && state == 2) info.alloc_base = va;
    memcpy((void *)(uintptr_t)r->rsi, &info, sizeof info);
    return 0;
}

static uint64_t fs_status(enum fs_result r) { return r == FS_OK ? 0 : (uint64_t)-(int64_t)r; }

static uint64_t sys_files_inner(struct process *p, struct registers *r);

/* A terminal program's changes are saved to the disk when its command
   ends; a program with a window has no command ending, so its are saved
   straight away (Ed7 V4: a picture saved in Paint is safe at once). */
static uint64_t sys_files(struct process *p, struct registers *r) {
    uint64_t result = sys_files_inner(p, r);
    bool changes = r->rax != SYS_FILE_READ && r->rax != SYS_FILE_INFO && r->rax != SYS_DIR_LIST;
    if (changes && p->windowed && (int64_t)result >= 0 && fs_has_changes()) fs_sync();
    return result;
}

/* May program p change `path` (write, delete, make, rename)? Asks the
   user for protected places. */
static bool may_change(struct process *p, const char *path) {
    char abs[FS_PATH_MAX], what[FS_PATH_MAX + 16];
    if (!security_absolute(path, abs, sizeof abs)) return false;
    size_t n = 0;
    for (const char *t = "change "; *t; t++) what[n++] = *t;
    for (const char *t = abs; *t && n < sizeof what - 1; t++) what[n++] = *t;
    what[n] = '\0';
    int prot = security_protection_program(abs);  /* (Ed9 V3.1: the startup script is 2 for programs) */
    if (prot == 0) return true;
    if (prot == 2) { security_log(p->name, what, false); return false; }   /* the kernel's own */
    return security_ask(p->name, PERM_PROTECTED, what,
                        "Scripts and presets run commands by themselves, so they're protected.");
}

/* ---------- The sandbox (V8.1) ----------
   A sandboxed program's own folder is /sandbox/<its name>: there it may do
   anything (as long as the place isn't protected). Outside it, it can't
   list folders at all (even names can be private), and every file it
   wants to read or change is asked about: "Allow once" hands it that
   file for the rest of this run; there's no "Always". */
static void sandbox_folder(const char *name, char *out) {
    size_t n = 0;
    for (const char *t = "/sandbox/"; *t; t++) out[n++] = *t;
    for (const char *t = name; *t && n < FS_PATH_MAX - 1; t++) out[n++] = *t;
    out[n] = '\0';
}

static void make_sandbox_folder(const char *name) {
    char dir[FS_PATH_MAX];
    struct fs_stat st;
    if (fs_stat("/sandbox", &st) != FS_OK) fs_mkdir("/sandbox");
    sandbox_folder(name, dir);
    if (fs_stat(dir, &st) != FS_OK) fs_mkdir(dir);
}

static bool inside_folder(const char *abs, const char *dir) {
    size_t n = strlen(dir);
    return strncmp(abs, dir, n) == 0 && (abs[n] == '\0' || abs[n] == '/');
}

/* May sandboxed program p touch `path` this way (`verb`: "read", "change"...)? */
static bool sandbox_allows(struct process *p, const char *path, const char *verb, bool listing) {
    char abs[FS_PATH_MAX], dir[FS_PATH_MAX], what[FS_PATH_MAX + 24];
    if (!security_absolute(path, abs, sizeof abs)) return false;
    sandbox_folder(p->name, dir);
    if (inside_folder(abs, dir)) return true;
    size_t n = 0;
    for (const char *t = verb; *t; t++) what[n++] = *t;
    what[n++] = ' ';
    for (const char *t = abs; *t && n < sizeof what - 1; t++) what[n++] = *t;
    what[n] = '\0';
    if (listing) { security_log(p->name, what, false); return false; }   /* (sandboxed) */
    if (p->level == L_NET || p->level == L_STRICT) {   /* (Ed8 V7) these never ask */
        security_log(p->name, what, false);
        return false;
    }
    bool change = verb[0] == 'c';                   /* "change" (else "read") */
    for (int i = 0; i < p->nhanded; i++)            /* handed over already: reading, or changing too? */
        if (strcmp(p->handed[i], abs) == 0 && (p->handed_change[i] || !change)) return true;
    if (!security_ask_once(p->name, what,
                           "It's sandboxed: it only sees its own folder unless you hand it a file.")) return false;
    int slot = -1;
    for (int i = 0; i < p->nhanded; i++) if (strcmp(p->handed[i], abs) == 0) slot = i;
    if (slot < 0 && p->nhanded < 8) slot = p->nhanded++;
    if (slot < 0) {                                 /* full: forget the oldest */
        for (int i = 1; i < 8; i++) { memcpy(p->handed[i - 1], p->handed[i], FS_PATH_MAX); p->handed_change[i - 1] = p->handed_change[i]; }
        slot = 7;
    }
    memcpy(p->handed[slot], abs, strlen(abs) + 1);
    p->handed_change[slot] = change;                /* (allowing a change also allows reading it) */
    return true;
}

/* ---------- The watchdog (Ed7 V9) ----------
   Watches what each program does, ten seconds at a time. A program that
   opens or looks through a great many files, keeps trying forbidden
   things, or reaches for Crimson OS's own security files is stopped where
   it is (in the middle of its request) while the user decides. */
#define W_SECONDS  10
#define W_OPENED   300                    /* files opened in 10 s */
#define W_LISTED   200                    /* folders looked through in 10 s */
#define W_REFUSED  5                      /* refusals in 10 s */

static void note(struct process *p, const char *what) {
    size_t n = strlen(what);
    if (n > sizeof p->last - 1) n = sizeof p->last - 1;
    memcpy(p->last, what, n);
    p->last[n] = '\0';
}

static void window_roll(struct process *p) {
    if (timer_ticks() - p->w_start >= W_SECONDS * TIMER_HZ) {
        p->w_start = timer_ticks();
        p->w_opened = p->w_listed = p->w_refused = p->w_conns = 0;
    }
}

/* Asks the user about p, which is doing `why`. Returns false if this
   request must be refused (sandboxed now); doesn't return if quit. */
static bool watchdog(struct process *p, const char *why) {
    if (p->trusted) return true;
    char text[200], line[120];
    size_t n = 0;
    for (const char *t = p->tab ? "A tab in the program \"" : "The program \""; *t; t++) text[n++] = *t;
    for (const char *t = p->name; *t; t++) text[n++] = *t;
    for (const char *t = "\" "; *t; t++) text[n++] = *t;
    for (const char *t = why; *t && n < sizeof text - 80; t++) text[n++] = *t;
    for (const char *t = ".\nIt's paused. Programs that do this may be spying or causing damage."; *t && n < sizeof text - 1; t++) text[n++] = *t;
    text[n] = '\0';
    n = 0;
    for (const char *t = "WATCHDOG: "; *t; t++) line[n++] = *t;
    for (const char *t = why; *t && n < sizeof line - 1; t++) line[n++] = *t;
    line[n] = '\0';
    security_alert(p->name, line);
    /* (Ed9 V3.1) "Let it continue" first: Esc (the last button) sandboxes it. */
    static const char *const buttons[3] = { "Let it continue", "Quit it", "Sandbox it" };
    static const char *const inside[2] = { "Let it continue", "Stop it" };      /* (Ed11 V3) it's in a sandbox already */
    int c = p->sandboxed ? wm_ask("CRIMSON OS WATCHDOG", text, inside, 2, 1) : wm_ask("CRIMSON OS WATCHDOG", text, buttons, 3, 2);
    if (c == 0) { p->trusted = true; security_log(p->name, "the watchdog was told to let it continue (by you)", true); return true; }
    if (c == 1) {
        security_log(p->name, "quit by the watchdog (your choice)", true);
        p->exit_code = 137;
        p->exited = true;
        proc_exit(p);                             /* (Ed11 V3) every thread of it: before, only the one that was caught ended */
    }
    if (p->sandboxed) return false;               /* (no desktop to ask on) */
    p->sandboxed = true;                          /* the default, and with no desktop */
    p->nhanded = 0;
    make_sandbox_folder(p->name);
    security_log(p->name, "sandboxed by the watchdog", true);
    return false;
}

static uint64_t refuse(struct process *p) {      /* counts it, and the watchdog looks */
    p->refused++;
    window_roll(p);
    if (!p->sandboxed && ++p->w_refused == W_REFUSED)   /* (a sandboxed one is expected to be refused) */
        watchdog(p, "keeps trying things it isn't allowed to");
    return DENIED;
}

/* (Ed8 V8) /private/<name> belongs to the program called <name> alone (the
   Browser keeps cookies there): no other program may look inside, or even
   list /private. Its own folder is made the first time it's used. */
static bool private_ok(struct process *p, const char *path) {
    char abs[FS_PATH_MAX];
    if (!security_absolute(path[0] ? path : ".", abs, sizeof abs)) return true;
    if (strncmp(abs, "/private", 8) != 0 || (abs[8] != '/' && abs[8] != '\0')) return true;
    const char *owner = abs[8] ? abs + 9 : "";
    size_t n = 0;
    while (owner[n] && owner[n] != '/') n++;
    if (n == 0 || n != strlen(p->name) || strncmp(owner, p->name, n) != 0) {
        security_log(p->name, "look in another program's private folder", false);
        return false;
    }
    struct fs_stat st;
    char dir[FS_PATH_MAX];
    if (fs_stat("/private", &st) != FS_OK) fs_mkdir("/private");
    memcpy(dir, abs, 9 + n);
    dir[9 + n] = '\0';
    if (fs_stat(dir, &st) != FS_OK) fs_mkdir(dir);
    return true;
}

/* (Ed9 V3.1) A file name a program gives is plain visible characters:
   no spaces (myfs never allows them anyway), line breaks or control
   codes, which could make a security question say something else. */
static bool plain_path(const char *path) {
    for (const char *c = path; *c; c++) if ((unsigned char)*c < 0x21 || (unsigned char)*c > 0x7E) return false;
    return true;
}

static uint64_t sys_files_inner(struct process *p, struct registers *r) {
    char path[FS_PATH_MAX], path2[FS_PATH_MAX];
    if (!get_path(p, r->rdi, path)) return BAD;
    if (!plain_path(path)) return fs_status(FS_ERR_BAD_NAME);   /* (myfs refuses these names anyway) */
    if (!private_ok(p, path)) { p->refused++; return DENIED; }
    if (r->rax == SYS_RENAME) {                    /* (Ed9 V3.1) the destination, read once */
        if (!get_path(p, r->rsi, path2)) return BAD;
        if (!plain_path(path2)) return fs_status(FS_ERR_BAD_NAME);
        if (!private_ok(p, path2)) { p->refused++; return DENIED; }
    }
    {
        char abs[FS_PATH_MAX];
        if (security_absolute(path[0] ? path : ".", abs, sizeof abs) && security_protection(abs) == 2) {
            security_log(p->name, "look at Crimson OS's own security files", false);
            p->refused++;
            watchdog(p, "reached for Crimson OS's own security files");
            return DENIED;                            /* never, whatever was chosen */
        }
        window_roll(p);
        if (r->rax == SYS_FILE_READ && r->r10 == 0) {     /* a file opened (read from its start) */
            p->opened++;
            char what[FS_PATH_MAX + 8] = "open ";
            size_t k = 5;
            for (const char *t = abs; *t && k < sizeof what - 1; t++) what[k++] = *t;
            what[k] = '\0';
            note(p, what);
            if (++p->w_opened == W_OPENED && !watchdog(p, "is opening many files in a short time")) return DENIED;
        }
        if (r->rax == SYS_DIR_LIST && user_writable(p, r->rsi, 8) && *(uint64_t *)(uintptr_t)r->rsi == 0) {
            p->listed++;
            if (++p->w_listed == W_LISTED && !watchdog(p, "is looking through many folders in a short time")) return DENIED;
        }
        if (r->rax == SYS_FILE_WRITE || r->rax == SYS_FILE_WRITE_AT || r->rax == SYS_FILE_TRUNCATE) {
            p->wrote++;
            char what[FS_PATH_MAX + 8] = "write ";
            size_t k = 6;
            for (const char *t = abs; *t && k < sizeof what - 1; t++) what[k++] = *t;
            what[k] = '\0';
            note(p, what);
        }
    }
    if (p->sandboxed) {
        bool listing = r->rax == SYS_DIR_LIST;
        const char *verb = r->rax == SYS_FILE_READ || r->rax == SYS_FILE_INFO ? "read" :
                           listing ? "look in" : "change";
        if (!sandbox_allows(p, path[0] ? path : ".", verb, listing)) return refuse(p);
        if (r->rax == SYS_RENAME && !sandbox_allows(p, path2, "change", false)) return refuse(p);
    }
    bool change = r->rax == SYS_FILE_WRITE || r->rax == SYS_FILE_DELETE || r->rax == SYS_MKDIR || r->rax == SYS_RENAME ||
                  r->rax == SYS_FILE_WRITE_AT || r->rax == SYS_FILE_TRUNCATE;
    if (change && !may_change(p, path)) return refuse(p);
    if (r->rax == SYS_RENAME) {                    /* both ends of a move */
        if (!may_change(p, path2)) return refuse(p);
        /* (Ed9 V3.1) A program names the exact new place. Moving "into" a
           folder that exists would put it somewhere the checks never
           looked at (a folder moved into "/" became /scripts). Checked
           only now, after the program was allowed to look there. */
        struct fs_stat st;
        if (fs_stat(path2, &st) == FS_OK) return fs_status(FS_ERR_EXISTS);
        /* And a folder doesn't move into, or out of, a protected place:
           whatever is inside it would change without being asked about. */
        char a1[FS_PATH_MAX], a2[FS_PATH_MAX];
        if (fs_stat(path, &st) == FS_OK && st.is_dir &&
            security_absolute(path, a1, sizeof a1) && security_absolute(path2, a2, sizeof a2) &&
            (security_protection_program(a1) || security_protection_program(a2))) {
            security_log(p->name, "move a folder into or out of a protected place (refused)", false);
            return refuse(p);
        }
    }
    if (r->rax == SYS_FILE_WRITE || r->rax == SYS_FILE_WRITE_AT) {   /* how much it writes */
        struct fs_info info;
        fs_get_info(&info);
        if (info.persistent && info.free_bytes < r->rdx + DISK_SPARE) {
            security_log(p->name, "fill the disk (Crimson OS keeps some room)", false);
            return fs_status(FS_ERR_NO_SPACE);
        }
        if (p->written + r->rdx > DISK_LIMIT && !(p->granted & PERM_DISK)) {
            if (!security_ask(p->name, PERM_DISK, "write more than 256 MB to the disk",
                              "That's a lot for one program: it could be filling the disk.")) return refuse(p);
            p->granted |= PERM_DISK;
        }
        p->written += r->rdx;
    }
    switch (r->rax) {
        case SYS_FILE_READ: {                      /* (path, buf, len, offset) -> bytes read */
            if (r->rdx > (16u << 20) || !user_writable(p, r->rsi, r->rdx)) return BAD;
            size_t got = 0;
            enum fs_result e = fs_read(path, r->r10, (void *)(uintptr_t)r->rsi, r->rdx, &got);
            return e == FS_OK ? got : fs_status(e);
        }
        case SYS_FILE_WRITE:                       /* (path, buf, len, append?) */
            if (r->rdx > (16u << 20) || !user_range(p, r->rsi, r->rdx)) return BAD;
            return fs_status(r->r10 ? fs_append(path, (const void *)(uintptr_t)r->rsi, r->rdx)
                                    : fs_write(path, (const void *)(uintptr_t)r->rsi, r->rdx));
        case SYS_FILE_INFO: {                      /* (path, struct user_info *) */
            if (!user_writable(p, r->rsi, sizeof(struct user_info))) return BAD;
            struct fs_stat st;
            enum fs_result e = fs_stat(path, &st);
            if (e != FS_OK) return fs_status(e);
            struct user_info *info = (struct user_info *)(uintptr_t)r->rsi;
            info->size = (int64_t)st.size;
            info->is_dir = st.is_dir;
            return 0;
        }
        case SYS_FILE_DELETE: {                    /* (path): a file, or an empty folder */
            struct fs_stat st;
            enum fs_result e = fs_stat(path, &st);
            if (e != FS_OK) return fs_status(e);
            return fs_status(st.is_dir ? fs_rmdir(path) : fs_delete(path));
        }
        case SYS_DIR_LIST: {                       /* (path, uint64_t *cursor, struct user_entry *) -> 1, or 0 at the end */
            if (!user_writable(p, r->rsi, 8) || !user_writable(p, r->rdx, sizeof(struct user_entry))) return BAD;
            struct fs_stat st;
            enum fs_result e = fs_stat(path[0] ? path : ".", &st);
            if (path[0] && e != FS_OK) return fs_status(e);
            if (path[0] && !st.is_dir) return fs_status(FS_ERR_NOT_DIR);
            size_t cursor = (size_t)*(uint64_t *)(uintptr_t)r->rsi;
            struct fs_entry fe;
            char where[FS_PATH_MAX];
            bool top = security_absolute(path[0] ? path : ".", where, sizeof where) && where[1] == '\0';
            do {                                   /* (programs don't see /system at all) */
                if (!fs_list(path, &cursor, &fe)) return 0;
            } while (top && strcmp(fe.name, "system") == 0);
            *(uint64_t *)(uintptr_t)r->rsi = cursor;
            struct user_entry *ue = (struct user_entry *)(uintptr_t)r->rdx;
            memset(ue, 0, sizeof *ue);
            memcpy(ue->name, fe.name, FS_NAME_MAX < 63 ? FS_NAME_MAX : 63);
            ue->size = (int64_t)fe.size;
            ue->is_dir = fe.is_dir;
            return 1;
        }
        case SYS_MKDIR:  return fs_status(fs_mkdir(path));
        case SYS_FILE_WRITE_AT:                    /* (Ed9 V4) (path, buf, len, offset) */
            if (r->rdx > (16u << 20) || (r->rdx && !user_range(p, r->rsi, r->rdx))) return BAD;
            return fs_status(fs_write_at(path, r->r10, (const void *)(uintptr_t)r->rsi, r->rdx));
        case SYS_FILE_TRUNCATE:                    /* (Ed9 V4) (path, new size) */
            return fs_status(fs_truncate(path, r->rsi));
        case SYS_RENAME:                           /* (old path, new path) */
            return fs_status(fs_rename(path, path2));
    }
    return BAD;
}

/* ---------- Windows (Ed7 V3) ----------
   A program may open one window: a picture it draws itself, in its own
   memory, and hands to MyOS with SYS_WIN_SHOW. Clicks and keys come back
   as events. What apps/myos.h calls struct event and struct date_time. */
struct user_event { int32_t type, x, y, key; };
struct user_time  { int32_t year, month, day, hour, minute, second, weekday; };

/* (width, height, title, flags): flags 1 = the user may resize it (Ed7
   V4; it's also made to fit the screen). Returns width << 32 | height,
   the size it really got. */
static uint64_t sys_win_open(struct process *p, struct registers *r) {
    char title[FS_PATH_MAX];
    if (p->window >= 0 || !get_path(p, r->rdx, title)) return BAD;
    int id = wm_open_window((int)r->rdi, (int)r->rsi, title, r->r10 & 1);
    if (id < 0) return BAD;
    p->window = id;
    p->wins[0] = id;
    p->windowed = true;
    int cw, ch;
    wm_window_pixels(id, &cw, &ch);
    return (uint64_t)cw << 32 | (uint32_t)ch;
}

/* (pixels, x, y, w << 32 | h, picture width << 32 | height): copies that
   part of the program's picture (or all of it, if w and h are 0) into its
   window. 1 = the window has another size now (a resize event follows). */
static uint64_t sys_win_show(struct process *p, struct registers *r) {
    int pw = (int)(r->r8 >> 32), ph = (int)(r->r8 & 0xFFFFFFFF);
    if (p->window < 0 || pw <= 0 || ph <= 0 || pw > 8192 || ph > 8192 ||
        !user_range(p, r->rdi, (uint64_t)pw * ph * 4)) return BAD;
    int put = wm_window_put(p->window, (const uint32_t *)(uintptr_t)r->rdi, pw, ph,
                            (int)r->rsi, (int)r->rdx, (int)(r->r10 >> 32), (int)(r->r10 & 0xFFFFFFFF));
    return put < 0 ? BAD : (uint64_t)put;
}

/* ---------- Several windows (Ed9 V10) ----------
   A program may have up to PROC_WINS windows, by number: 0 is its first
   (SYS_WIN_OPEN, or the first SYS_WIN_NEW), the rest are extra. */
static int win_id(struct process *p, uint64_t k) { return k < PROC_WINS ? (k == 0 ? p->window : p->wins[k]) : -1; }

/* (w, h, title, flags: 1 resizable, 2 extra) -> its number. */
static uint64_t sys_win_new(struct process *p, struct registers *r) {
    if (p->window < 0 && !(r->r10 & 2)) {          /* the first: as SYS_WIN_OPEN (flag 2: an extra one even so) */
        uint64_t got = sys_win_open(p, r);
        return got == BAD ? BAD : 0;
    }
    char title[FS_PATH_MAX];
    if (!get_path(p, r->rdx, title)) return BAD;
    int k = 1;
    while (k < PROC_WINS && p->wins[k] >= 0) k++;
    if (k == PROC_WINS) return (uint64_t)-3;
    int id = wm_open_extra_window((int)r->rdi, (int)r->rsi, title, r->r10 & 1);
    if (id < 0) return BAD;
    p->wins[k] = id;
    return (uint64_t)k;
}
/* (number) -> its picture's size, w << 32 | h. */
static uint64_t sys_win_size(struct process *p, struct registers *r) {
    int id = win_id(p, r->rdi), cw, ch;
    if (id < 0 || !wm_window_pixels(id, &cw, &ch)) return BAD;
    return (uint64_t)cw << 32 | (uint32_t)ch;
}
/* (number, pixels, x << 32 | y, w << 32 | h, picture w << 32 | h): as SYS_WIN_SHOW. */
static uint64_t sys_win_put(struct process *p, struct registers *r) {
    int id = win_id(p, r->rdi);
    int pw = (int)(r->r8 >> 32), ph = (int)(r->r8 & 0xFFFFFFFF);
    if (id < 0 || pw <= 0 || ph <= 0 || pw > 8192 || ph > 8192 ||
        !user_range(p, r->rsi, (uint64_t)pw * ph * 4)) return BAD;
    int put = wm_window_put(id, (const uint32_t *)(uintptr_t)r->rsi, pw, ph,
                            (int)(int32_t)(r->rdx >> 32), (int)(int32_t)r->rdx, (int)(r->r10 >> 32), (int)(r->r10 & 0xFFFFFFFF));
    return put < 0 ? BAD : (uint64_t)put;
}
static uint64_t sys_win_retitle(struct process *p, struct registers *r) {
    char title[FS_PATH_MAX];
    int id = win_id(p, r->rdi);
    if (id < 0 || !get_path(p, r->rsi, title)) return BAD;
    wm_set_window_title(id, title);
    return 0;
}
/* (number): closes an extra window (the first goes with the program). */
static uint64_t sys_win_close(struct process *p, struct registers *r) {
    if (r->rdi == 0 || r->rdi >= PROC_WINS || p->wins[r->rdi] < 0) return BAD;
    wm_close_window(p->wins[r->rdi]);
    p->wins[r->rdi] = -1;
    return 0;
}

/* (name, arguments, how): starts another program (how = 0), or opens a
   terminal and types `name` (a shell command) into it (how = 1). */
static uint64_t sys_launch(struct process *p, struct registers *r) {
    char name[FS_PATH_MAX], args[FS_PATH_MAX];
    if (!get_path(p, r->rdi, name) || !get_path(p, r->rsi, args)) return BAD;
    /* (Ed9 V3.1) A command for a terminal is one line of plain characters:
       a line break would run a second command the question never showed,
       and key codes (arrows, Delete) could change it as it's typed. */
    if (r->rdx == 1)
        for (const char *c = name; *c; c++) if ((unsigned char)*c < 0x20 || (unsigned char)*c > 0x7E) return BAD;
    char what[FS_PATH_MAX + 48];
    size_t n = 0;
    const char *head = r->rdx == 1 ? "type this into a new terminal: " : "start ";
    for (const char *t = head; *t; t++) what[n++] = *t;
    for (const char *t = name; *t && n < sizeof what - 1; t++) what[n++] = *t;
    what[n] = '\0';
    if (p->sandboxed) { security_log(p->name, what, false); return refuse(p); }
    if (r->rdx == 1 && !security_ask(p->name, PERM_TERMINAL, what,
                                     "A terminal can run any command, even ones that erase files.")) return refuse(p);
    p->started++;
    note(p, what);
    if (r->rdx != 1) {                             /* not too many at once */
        int children = 0;
        for (int i = 0; i < MAX_PROCS; i++)
            if (procs[i].used && procs[i].parent == p->thread && proc_alive(&procs[i])) children++;
        if (children >= MAX_CHILDREN) { security_log(p->name, "start more than 8 programs at once", false); return refuse(p); }
    }
    if (r->rdx == 1) {
        size_t n = strlen(name);
        if (n + 2 > sizeof name) return BAD;
        name[n] = '\n'; name[n + 1] = '\0';
        return wm_request_terminal(name) ? 0 : BAD;
    }
    return apps_spawn(name, args) ? 0 : BAD;
}

/* ---------- Tabs (Ed10 V8): the system calls ----------
   Results: CH_FULL, the other side's queue has no room yet (try again
   after an event); CH_GONE, the other side has ended; CH_SMALL, the
   buffer is too small for the next message (it stays). */
#define CH_FULL  ((uint64_t)-11)
#define CH_SMALL ((uint64_t)-7)
#define CH_GONE  ((uint64_t)-32)
enum { EV_MESSAGE = 8, EV_TAB_ENDED = 9 };   /* after WM_EV_WHEEL (apps/myos.h: EVENT_MESSAGE, EVENT_TAB_ENDED) */
static struct mutex tab_start_lock = MUTEX_INIT;   /* one tab starting at a time (tab_next_*) */

/* The channel `h` of p: a tab's is 0 (its parent); a parent's are 1.. (chan_lock held). */
static struct chan *chan_of(const struct process *p, uint64_t h) {
    if (p->tab) {
        if (h != 0 || p->tab_chan < 0) return NULL;
        struct chan *c = &chans[p->tab_chan];
        return c->used && c->child == p ? c : NULL;
    }
    if (h == 0) return NULL;
    for (int i = 0; i < CHAN_MAX; i++)
        if (chans[i].used && chans[i].parent == p && (uint64_t)chans[i].handle == h) return &chans[i];
    return NULL;
}
/* Has its tab ended? Noted once, with how (chan_lock held). */
static void chan_check(struct chan *c) {
    if (c->ended || !c->child || proc_alive(c->child)) return;
    c->ended = true;
    c->how = c->child->crashed ? TAB_CRASHED : c->stopped || !c->child->exited ? TAB_STOPPED : TAB_EXITED;
    c->code = c->child->exit_code;
    c->lent_k = -1;
}

static void ring_put(struct chanq *q, uint32_t at, const void *src, uint32_t n) {
    at %= CHAN_BYTES;
    uint32_t first = n < CHAN_BYTES - at ? n : CHAN_BYTES - at;
    memcpy(q->buf + at, src, first);
    memcpy(q->buf, (const uint8_t *)src + first, n - first);
}
static void ring_get(const struct chanq *q, uint32_t at, void *dst, uint32_t n) {
    at %= CHAN_BYTES;
    uint32_t first = n < CHAN_BYTES - at ? n : CHAN_BYTES - at;
    memcpy(dst, q->buf + at, first);
    memcpy((uint8_t *)dst + first, q->buf, n - first);
}

/* (arguments) -> the new tab's number (1..). A program may start only
   itself as a tab, and not from a sandbox. */
static uint64_t sys_tab_start(struct process *p, struct registers *r) {
    char args[FS_PATH_MAX];
    if (!get_path(p, r->rdi, args)) return BAD;
    if (p->sandboxed || p->tab || p->pe) { security_log(p->name, "start a tab (not from a sandbox)", false); return refuse(p); }
    int children = 0;
    for (int i = 0; i < MAX_PROCS; i++)
        if (procs[i].used && procs[i].parent == p->thread && proc_alive(&procs[i])) children++;
    if (children >= MAX_CHILDREN) { security_log(p->name, "start more than 8 programs at once", false); return refuse(p); }
    mutex_lock(&chan_lock);
    int slot = -1, h = 1;
    for (int i = 0; i < CHAN_MAX && slot < 0; i++) if (!chans[i].used) slot = i;
    for (bool taken = true; taken; ) {             /* its smallest free number */
        taken = false;
        for (int i = 0; i < CHAN_MAX; i++) if (chans[i].used && chans[i].parent == p && chans[i].handle == h) { taken = true; h++; break; }
    }
    struct chan *c = slot >= 0 ? &chans[slot] : NULL;
    if (c) {
        memset(c, 0, sizeof *c);
        c->down.buf = (uint8_t *)(uintptr_t)pmm_alloc_pages(CHAN_PAGES);
        c->up.buf = (uint8_t *)(uintptr_t)pmm_alloc_pages(CHAN_PAGES);
        if (!c->down.buf || !c->up.buf) { free_chan(c); c = NULL; }
    }
    if (!c) { mutex_unlock(&chan_lock); return BAD; }
    c->used = true;
    c->parent = p;
    c->handle = h;
    c->lent_k = -1;
    mutex_unlock(&chan_lock);
    struct process *t = NULL;
    mutex_lock(&tab_start_lock);
    tab_next_thread = thread_id();
    tab_next_chan = slot;
    bool found = start_named(p->name, args, &t);
    tab_next_thread = -1;
    mutex_unlock(&tab_start_lock);
    if (t && !t->tab) { proc_kill(t); t = NULL; }  /* (never a tab outside its sandbox) */
    if (!found || !t) {
        mutex_lock(&chan_lock);
        free_chan(c);
        mutex_unlock(&chan_lock);
        return BAD;
    }
    p->started++;
    note(p, "start a tab");
    return (uint64_t)h;
}

/* (number, message, length 1..64 KB) -> 0, CH_FULL or CH_GONE. */
static uint64_t sys_chan_send(struct process *p, struct registers *r) {
    uint64_t len = r->rdx;
    if (len == 0 || len > CHAN_MSG_MAX || !user_range(p, r->rsi, len)) return BAD;
    mutex_lock(&chan_lock);
    struct chan *c = chan_of(p, r->rdi);
    if (!c) { mutex_unlock(&chan_lock); return p->tab ? CH_GONE : BAD; }
    if (!p->tab) chan_check(c);
    bool down = !p->tab;
    struct process *to = down ? c->child : c->parent;
    if (c->ended || !to) { mutex_unlock(&chan_lock); return CH_GONE; }
    struct chanq *q = down ? &c->down : &c->up;
    if (q->used + 4 + len > CHAN_BYTES) { mutex_unlock(&chan_lock); return CH_FULL; }
    uint32_t n = (uint32_t)len;
    ring_put(q, q->head + q->used, &n, 4);
    ring_put(q, q->head + q->used + 4, (const void *)(uintptr_t)r->rsi, n);
    q->used += 4 + n;
    q->count++;
    mutex_unlock(&chan_lock);
    thread_wake(&to->chan_wake);
    return 0;
}

/* (number, buffer, room) -> the message's length; 0: none waiting;
   CH_SMALL: it doesn't fit (it stays); CH_GONE: none, and the other side has ended. */
static uint64_t sys_chan_recv(struct process *p, struct registers *r) {
    mutex_lock(&chan_lock);
    struct chan *c = chan_of(p, r->rdi);
    if (!c) { mutex_unlock(&chan_lock); return p->tab ? CH_GONE : BAD; }
    struct chanq *q = p->tab ? &c->down : &c->up;
    if (!q->count) {
        if (!p->tab) chan_check(c);
        uint64_t res = !p->tab && c->ended ? CH_GONE : 0;
        mutex_unlock(&chan_lock);
        return res;
    }
    uint32_t n;
    ring_get(q, q->head, &n, 4);
    if (n > r->rdx) { mutex_unlock(&chan_lock); return CH_SMALL; }
    if (!user_writable(p, r->rsi, n)) { mutex_unlock(&chan_lock); return BAD; }
    ring_get(q, q->head + 4, (void *)(uintptr_t)r->rsi, n);
    q->head = (q->head + 4 + n) % CHAN_BYTES;
    q->used -= 4 + n;
    q->count--;
    mutex_unlock(&chan_lock);
    return n;
}

/* (number): ends that tab now (EVENT_TAB_ENDED follows, as TAB_STOPPED). */
static uint64_t sys_tab_stop(struct process *p, struct registers *r) {
    if (p->tab) return BAD;
    mutex_lock(&chan_lock);
    struct chan *c = chan_of(p, r->rdi);
    struct process *t = c && !c->ended ? c->child : NULL;
    if (t) c->stopped = true;
    mutex_unlock(&chan_lock);
    if (!c) return BAD;
    if (t) proc_kill(t);
    return 0;
}

/* (number, window number, x << 32 | y, w << 32 | h): the tab may draw in
   that part of the window (w or h 0: nowhere, for now). */
static uint64_t sys_tab_lend(struct process *p, struct registers *r) {
    if (p->tab) return BAD;
    int x = (int)(int32_t)(r->rdx >> 32), y = (int)(int32_t)r->rdx;
    int w = (int)(int32_t)(r->r10 >> 32), h = (int)(int32_t)r->r10;
    if (w < 0 || h < 0 || w > 8192 || h > 8192 || x < -8192 || x > 8192 || y < -8192 || y > 8192) return BAD;
    int id = w && h ? win_id(p, r->rsi) : -1;
    if (w && h && id < 0) return BAD;
    mutex_lock(&chan_lock);
    struct chan *c = chan_of(p, r->rdi);
    if (c) {
        c->lent_k = id >= 0 ? (int)r->rsi : -1;
        c->lent_id = id;
        c->lx = x; c->ly = y; c->lw = w; c->lh = h;
    }
    mutex_unlock(&chan_lock);
    return c ? 0 : BAD;
}

/* A tab: (pixels, picture w << 32 | h, x << 32 | y, w << 32 | h) puts
   that part of its picture (all of it if w and h are 0) into the part of
   its parent's window lent to it. The picture must be the lent part's
   size. 0 done; 1 the lent part has another size (wait for word of it);
   2 nothing is lent now. */
static uint64_t sys_tab_show(struct process *p, struct registers *r) {
    if (!p->tab) return BAD;
    int pw = (int)(r->rsi >> 32), ph = (int)(r->rsi & 0xFFFFFFFF);
    if (pw <= 0 || ph <= 0 || pw > 8192 || ph > 8192 || !user_range(p, r->rdi, (uint64_t)pw * ph * 4)) return BAD;
    mutex_lock(&chan_lock);
    struct chan *c = chan_of(p, 0);
    if (!c) { mutex_unlock(&chan_lock); return CH_GONE; }
    uint64_t res = 0;
    if (c->lent_k < 0 || win_id(c->parent, (uint64_t)c->lent_k) != c->lent_id) res = 2;   /* (its window may have closed) */
    else if (pw != c->lw || ph != c->lh) res = 1;
    else wm_window_put_area(c->lent_id, (const uint32_t *)(uintptr_t)r->rdi, pw, ph,
                            (int)(int32_t)(r->rdx >> 32), (int)(int32_t)r->rdx,
                            (int)(r->r10 >> 32), (int)(r->r10 & 0xFFFFFFFF), c->lx, c->ly);
    mutex_unlock(&chan_lock);
    return res;
}

/* For SYS_EVENT: a message waiting, or a tab that has ended (told once,
   after its last messages; then its channel goes). Fills e and returns
   true. A tab whose parent has gone ends. */
static bool chan_event(struct process *p, struct wm_event *e) {
    bool got = false, orphan = false;
    mutex_lock(&chan_lock);
    if (p->tab) {
        struct chan *c = chan_of(p, 0);
        if (!c) orphan = true;
        else if (c->down.count) { e->type = EV_MESSAGE; e->x = 0; e->y = 0; e->value = 0; got = true; }
    } else {
        for (int i = 0; i < CHAN_MAX && !got; i++) {
            struct chan *c = &chans[i];
            if (!c->used || c->parent != p) continue;
            if (c->up.count) { e->type = EV_MESSAGE; e->x = c->handle; e->y = 0; e->value = 0; got = true; break; }
            chan_check(c);
            if (c->ended && !c->told) {
                e->type = EV_TAB_ENDED; e->x = c->handle; e->y = c->code; e->value = c->how;
                c->told = true;
                free_chan(c);
                got = true;
            }
        }
    }
    mutex_unlock(&chan_lock);
    if (orphan) proc_exit(p);
    return got;
}
/* Is a message waiting for p? (A quick look, before sleeping.) */
static bool chan_pending(const struct process *p) {
    if (p->tab) return p->tab_chan >= 0 && chans[p->tab_chan].used && chans[p->tab_chan].child == p && chans[p->tab_chan].down.count;
    for (int i = 0; i < CHAN_MAX; i++) if (chans[i].used && chans[i].parent == p && chans[i].up.count) return true;
    return false;
}

/* (Ed10 V8) What a tab may do: what a page needs, and nothing else (no
   files, no windows, no clipboard, no sound, no starting programs, no
   terminal). Kept as a list of what's allowed, so a new system call is
   refused to tabs until it's added here on purpose. */
static bool tab_may(uint64_t call) {
    switch (call) {
        case SYS_EXIT: case SYS_SLEEP: case SYS_UPTIME: case SYS_SBRK: case SYS_EVENT: case SYS_DATE_TIME: case SYS_FONT:
        case SYS_NET_CONNECT: case SYS_NET_SEND: case SYS_NET_RECV: case SYS_NET_CLOSE: case SYS_RANDOM:
        case SYS_VMEM_ALLOC: case SYS_VMEM_PROTECT: case SYS_VMEM_FREE: case SYS_VMEM_QUERY:
        case SYS_THREAD_CREATE: case SYS_THREAD_EXIT: case SYS_THREAD_WAIT: case SYS_THREAD_SELF:
        case SYS_WAIT_ADDR: case SYS_WAKE_ADDR: case SYS_CRASH_NOTE:
        case SYS_CHAN_SEND: case SYS_CHAN_RECV: case SYS_TAB_SHOW:
            return true;
        default:
            return false;
    }
}

/* (struct user_event *, wait in ms): 1 = got one, 0 = none came in time. */
static uint64_t sys_event(struct process *p, struct registers *r) {
    if (!user_writable(p, r->rdi, sizeof(struct user_event))) return BAD;
    uint64_t ms = r->rsi > 600000 ? 600000 : r->rsi;
    uint32_t end = timer_ticks() + (uint32_t)((ms * TIMER_HZ + 999) / 1000);
    struct wm_event e;
    console_flush();
    /* (Ed9 V10) From any of its windows; the window's number is in the
       type's upper 16 bits (0 for the first, so one-window programs see
       nothing new). */
    int from = 0;
    for (;;) {
        bool got = false;
        for (int k = 0; k < PROC_WINS && !got; k++) {
            if (p->wins[k] < 0 && !(k == 0 && p->window >= 0)) continue;
            int id = k == 0 ? p->window : p->wins[k];
            if (id >= 0 && wm_take_event(id, &e)) { from = k; got = true; break; }
            void *con = k == 0 ? console_current() : wm_window_console(id);
            char c = con ? console_take_key(con) : 0;
            if (c) {
                e.type = c == KEY_CLOSE ? WM_EV_CLOSE : WM_EV_KEY;
                if (c == KEY_CLOSE) wm_close_seen(id);
                e.x = e.y = 0;
                e.value = (uint8_t)c;
                from = k; got = true;
            }
        }
        if (!got && chan_event(p, &e)) { from = 0; got = true; }   /* (Ed10 V8) a message, or a tab ended */
        if (!got && p->window < 0 && !p->tab) {    /* (no window yet: the terminal's keys) */
            char c = console_take_key(console_current());
            if (c) { e.type = c == KEY_CLOSE ? WM_EV_CLOSE : WM_EV_KEY; e.x = e.y = 0; e.value = (uint8_t)c; got = true; }
        }
        if (got) break;
        if ((int32_t)(timer_ticks() - end) >= 0) return 0;
        /* (Ed10 V8) Until the next tick, or at once when a message arrives. */
        uint64_t f = irq_save();
        if (!chan_pending(p)) thread_wait(&p->chan_wake, 1);
        irq_restore(f);
    }
    struct user_event *ue = (struct user_event *)(uintptr_t)r->rdi;
    ue->type = e.type | from << 16; ue->x = e.x; ue->y = e.y; ue->key = e.value;
    return 1;
}

static uint64_t sys_date_time(struct process *p, struct registers *r) {
    if (!user_writable(p, r->rdi, sizeof(struct user_time))) return BAD;
    struct rtc_time t;
    struct rtc_date d;
    if (!rtc_read(&t) || !rtc_read_date(&d)) return BAD;
    struct user_time *u = (struct user_time *)(uintptr_t)r->rdi;
    u->year = d.year; u->month = d.month; u->day = d.day;
    u->hour = t.hour; u->minute = t.minute; u->second = t.second;
    /* Day of the week (0 = Sunday), Sakamoto's method. */
    static const int k[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    int y = d.year - (d.month < 3);
    u->weekday = (y + y / 4 - y / 100 + y / 400 + k[d.month - 1] + d.day) % 7;
    return 0;
}

/* ---------- The clipboard (Ed7 V6) ----------
   One piece of text shared by all programs, so what's copied in one
   window can be pasted in another. Kept in the kernel's heap. */
#define CLIP_MAX (256 * 1024)
static char  *clip;
static size_t clip_len;
static struct mutex clip_lock = MUTEX_INIT;

static uint64_t sys_clip_set(struct process *p, struct registers *r) {   /* (text, length) */
    if (r->rsi > CLIP_MAX || (r->rsi && !user_range(p, r->rdi, r->rsi))) return BAD;
    char *copy = r->rsi ? kmalloc(r->rsi) : NULL;
    if (r->rsi && !copy) return BAD;
    if (copy) memcpy(copy, (const void *)(uintptr_t)r->rdi, r->rsi);
    mutex_lock(&clip_lock);
    kfree(clip);
    clip = copy;
    clip_len = r->rsi;
    mutex_unlock(&clip_lock);
    return 0;
}

static uint64_t sys_clip_get(struct process *p, struct registers *r) {   /* (buffer, room) -> its whole length */
    if (p->sandboxed) { if (r->rsi) security_log(p->name, "read the clipboard (sandboxed)", false); return 0; }   /* looks empty */
    if (r->rsi > CLIP_MAX || (r->rsi && !user_writable(p, r->rdi, r->rsi))) return BAD;   /* (room 0: just the length) */
    mutex_lock(&clip_lock);
    size_t n = clip_len < r->rsi ? clip_len : r->rsi;
    if (n) memcpy((void *)(uintptr_t)r->rdi, clip, n);
    uint64_t whole = clip_len;
    mutex_unlock(&clip_lock);
    return whole;
}

/* ---------- The internet (Ed8 V3) ----------
   (host, port) -> a connection's handle. The first time, the user is
   asked; a sandboxed program never gets one; the watchdog counts them. */
#define W_CONNS 30                         /* connections in 10 s */
static uint64_t sys_net_connect(struct process *p, struct registers *r) {
    char host[FS_PATH_MAX], what[FS_PATH_MAX + 40];
    if (!get_path(p, r->rdi, host) || r->rsi == 0 || r->rsi > 65535) return BAD;
    size_t n = 0;
    for (const char *t = "connect to "; *t; t++) what[n++] = *t;
    for (const char *t = host; *t && n < sizeof what - 8; t++) what[n++] = *t;
    what[n++] = ':';
    char d[6]; int k = 0; uint32_t port = (uint32_t)r->rsi;
    do { d[k++] = (char)('0' + port % 10); port /= 10; } while (port);
    while (k) what[n++] = d[--k];
    what[n] = '\0';
    if (p->sandboxed && p->level == L_MILD && !(p->granted & PERM_NETWORK)) {   /* (Ed8 V7) asks, each run */
        if (!security_ask_once(p->name, "use the internet",
                               "It isn't signed: nobody vouches for what it sends.")) { refuse(p); return (uint64_t)-36; }
        p->granted |= PERM_NETWORK;
    } else if (p->sandboxed && p->level != L_NET && p->level != L_MILD && p->level != L_TAB) { security_log(p->name, what, false); refuse(p); return (uint64_t)-36; }
    struct process *parent = NULL;                 /* (Ed10 V8) a tab may if its parent may; asked once for both */
    if (p->tab) {
        mutex_lock(&chan_lock);
        struct chan *c = chan_of(p, 0);
        parent = c ? c->parent : NULL;
        if (parent && (parent->granted & PERM_NETWORK)) p->granted |= PERM_NETWORK;
        mutex_unlock(&chan_lock);
        if (!parent) { refuse(p); return (uint64_t)-36; }
    }
    if (!(p->granted & PERM_NETWORK)) {
        char first[FS_PATH_MAX + 60];
        size_t m = 0;
        for (const char *t = "use the internet (first: "; *t; t++) first[m++] = *t;
        for (const char *t = what + 11; *t && m < sizeof first - 2; t++) first[m++] = *t;
        first[m++] = ')'; first[m] = '\0';
        uint32_t t0 = timer_ticks();
        bool ok = security_ask(p->name, PERM_NETWORK, first, "A program on the internet could send away what it can read.");
        p->asked += timer_ticks() - t0;
        if (!ok) { refuse(p); return (uint64_t)-36; }
        p->granted |= PERM_NETWORK;
        if (parent) {
            mutex_lock(&chan_lock);
            if (chan_of(p, 0)) parent->granted |= PERM_NETWORK;
            mutex_unlock(&chan_lock);
        }
    }
    p->conns++;
    note(p, what);
    security_log(p->name, what, true);
    window_roll(p);
    if (++p->w_conns == W_CONNS && !watchdog(p, "is opening many connections in a short time")) return (uint64_t)-36;
    uint32_t ip;
    const char *why = "";
    if (!net_resolve(host, &ip, &why)) return (uint64_t)-34;
    return (uint64_t)(int64_t)net_connect(ip, (uint16_t)r->rsi, p->thread);
}

/* (Ed9 V1) What winrun learns about the .exe it runs (apps/winrun/win.h). */
struct user_win_info {
    uint64_t raw, raw_size, image, image_size;
    uint64_t stack_lo, stack_hi;              /* (Ed9 V2) its stack, for the thread block */
    char     args[ARGS_BYTES];                /* (Ed9 V2) the arguments as typed */
    char     cdrive[FS_PATH_MAX];             /* (Ed9 V4) the folder that is its C: drive */
    char     cwd[FS_PATH_MAX];                /* (Ed9 V4) the folder it starts in */
};
struct user_seal { uint32_t rva, len, prot; };       /* prot: 1 read, 2 write, 4 run */

static uint64_t sys_win_info(struct process *p, struct registers *r) {
    if (!p->pe || !user_writable(p, r->rdi, sizeof(struct user_win_info))) return BAD;
    struct user_win_info *u = (struct user_win_info *)(uintptr_t)r->rdi;
    u->raw = p->raw_lo; u->raw_size = p->raw_hi - p->raw_lo;
    u->image = p->pe_lo; u->image_size = p->pe_hi - p->pe_lo;
    u->stack_lo = p->stack_top - USER_STACK_SIZE; u->stack_hi = p->stack_top;
    memcpy(u->args, p->args, ARGS_BYTES);
    /* (Ed9 V4) Its C: drive is /sandbox/<name>/c, inside the folder that's
       its own when sandboxed, with the folders Windows programs expect. A
       strict or internet-only sandbox can't reach anything else, so it
       starts there; otherwise in the folder it was run from. */
    char dir[FS_PATH_MAX];
    sandbox_folder(p->name, dir);
    size_t n = strlen(dir);
    if (n + 12 >= FS_PATH_MAX) return BAD;
    memcpy(dir + n, "/c", 3);
    make_sandbox_folder(p->name);
    struct fs_stat st;
    if (fs_stat(dir, &st) != FS_OK) fs_mkdir(dir);
    static const char *const inside[] = { "/Windows", "/Temp" };
    for (int i = 0; i < 2; i++) {
        char sub[FS_PATH_MAX];
        memcpy(sub, dir, n + 2);
        memcpy(sub + n + 2, inside[i], strlen(inside[i]) + 1);
        if (fs_stat(sub, &st) != FS_OK) fs_mkdir(sub);
    }
    memcpy(u->cdrive, dir, n + 3);
    if (p->sandboxed && (p->level == L_NET || p->level == L_STRICT)) memcpy(u->cwd, dir, n + 3);
    else fs_cwd(u->cwd, sizeof u->cwd);
    return 0;
}

/* (Ed9 V2) (address): where gs: points for this thread, as Windows
   programs expect (their thread information block, about 6 KB, in memory
   the program may write). */
#define TEB_SIZE 0x1838
static uint64_t sys_win_set_teb(struct process *p, struct registers *r) {
    if (!p->pe || !user_writable(p, r->rdi, TEB_SIZE)) return BAD;
    thread_set_gs_base(r->rdi);
    return 0;
}

/* (Ed9 V2) (address, length, writable?): after the seal, a Windows
   program's start-up code may make some of its DATA writable for a moment
   (to fix addresses in it) and read-only again. Code is never touched,
   and nothing ever becomes runnable. */
static uint64_t sys_win_protect(struct process *p, struct registers *r) {
    uint64_t va = r->rdi, len = r->rsi;
    if (!p->pe || !p->sealed || !len || va < p->pe_lo || va > p->pe_hi || len > p->pe_hi - va) return BAD;
    uint64_t lo = va & ~(uint64_t)(PAGE_SIZE - 1);
    for (uint64_t pg = lo; pg < va + len; pg += PAGE_SIZE) {
        const uint64_t *pte = pte_of(p->cr3, pg);
        if (!pte || !(*pte & PTE_PRESENT)) return BAD;
        bool runnable = cpu_has_nx() ? !(*pte & PTE_NX) : (pg >= p->pe_code_lo && pg < p->pe_code_hi);
        if (runnable) return BAD;
    }
    for (uint64_t pg = lo; pg < va + len; pg += PAGE_SIZE) set_prot(p->cr3, pg, r->rdx != 0, false);
    uint64_t cr3;
    __asm__ volatile ("mov %%cr3, %0; mov %0, %%cr3" : "=r"(cr3) :: "memory");
    return 0;
}

/* (table, count): once only. Everything in the image starts read-only and
   not runnable; then each part gets what it asked for, except that
   nothing may be both writable and runnable. Afterwards nothing in the
   image can be changed again. */
static uint64_t sys_win_seal(struct process *p, struct registers *r) {
    if (!p->pe || p->sealed) return BAD;
    uint64_t n = r->rsi;
    if (n == 0 || n > PE_SEAL_MAX || !user_range(p, r->rdi, n * sizeof(struct user_seal))) return BAD;
    struct user_seal t[PE_SEAL_MAX];
    memcpy(t, (const void *)(uintptr_t)r->rdi, n * sizeof *t);
    p->sealed = true;
    uint64_t size = p->pe_hi - p->pe_lo;
    bool bad = false;
    for (uint64_t i = 0; i < n; i++)
        if (t[i].len == 0 || t[i].rva > size || t[i].len > size - t[i].rva || (t[i].prot & 6) == 6) bad = true;
    /* Writable and runnable parts may not share a page either. */
    for (uint64_t i = 0; i < n && !bad; i++)
        for (uint64_t j = 0; j < n && !bad; j++) {
            if (!(t[i].prot & 2) || !(t[j].prot & 4)) continue;
            uint64_t a0 = t[i].rva / PAGE_SIZE, a1 = (t[i].rva + t[i].len - 1) / PAGE_SIZE;
            uint64_t b0 = t[j].rva / PAGE_SIZE, b1 = (t[j].rva + t[j].len - 1) / PAGE_SIZE;
            if (a0 <= b1 && b0 <= a1) bad = true;
        }
    for (uint64_t va = p->pe_lo; va < p->pe_hi; va += PAGE_SIZE) set_prot(p->cr3, va, false, false);
    if (!bad) {
        p->pe_code_lo = ~0ull; p->pe_code_hi = 0;
        for (uint64_t i = 0; i < n; i++) {
            if (!(t[i].prot & 6)) continue;
            uint64_t lo = p->pe_lo + (t[i].rva & ~(uint64_t)(PAGE_SIZE - 1)), hi = p->pe_lo + t[i].rva + t[i].len;
            for (uint64_t va = lo; va < hi; va += PAGE_SIZE) set_prot(p->cr3, va, t[i].prot & 2, t[i].prot & 4);
            if ((t[i].prot & 4) && lo < p->pe_code_lo) p->pe_code_lo = lo;
            if ((t[i].prot & 4) && hi > p->pe_code_hi) p->pe_code_hi = hi;
        }
    }
    uint64_t cr3;                                   /* forget the old protections */
    __asm__ volatile ("mov %%cr3, %0; mov %0, %%cr3" : "=r"(cr3) :: "memory");
    if (bad) { security_log(p->name, "Windows program refused: it asked for memory both writable and runnable", false); return BAD; }
    return 0;
}

/* ---------- Threads (Ed9 V8) ----------
   A program may run up to PROC_THREADS threads at once, all in its
   address space, under its name, sandbox and limits. Each new thread
   starts at an address in the program's own code (never in data, so W^X
   still holds) on a stack the program made. */
struct thread_start { struct process *p; uint64_t rip, rsp, arg; };

static void process_thread_start(void *arg) {
    struct thread_start s = *(struct thread_start *)arg;
    kfree(arg);
    if (!proc_has(s.p, thread_id())) thread_exit();   /* (can't happen: it's written down first) */
    thread_set_address_space(s.p->cr3);
    enter_user_thread(s.rip, s.rsp, s.arg);
}

/* (start, stack top, argument) -> the new thread's id. */
static uint64_t sys_thread_create(struct process *p, struct registers *r) {
    uint64_t rip = r->rdi, rsp = r->rsi;
    if (rip < p->code_lo || rip >= p->code_hi) return BAD;       /* only its own (Crimson) code */
    if ((rsp & 15) || rsp < 64 || !user_writable(p, rsp - 64, 64)) return BAD;
    struct thread_start *s = kmalloc(sizeof *s);
    if (!s) return (uint64_t)-2;
    s->p = p; s->rip = rip; s->rsp = rsp - 8; s->arg = r->rdx;   /* (as if called: a return address' room) */
    uint64_t f = irq_save();
    int n = 0;                                     /* forget threads that have ended */
    for (int k = 0; k < p->ntids; k++) if (thread_alive(p->tids[k])) p->tids[n++] = p->tids[k];
    p->ntids = n;
    if (n >= PROC_THREADS - 1) {
        irq_restore(f);
        kfree(s);
        security_log(p->name, "start more than 16 threads", false);
        return (uint64_t)-3;
    }
    /* Created and written down with interrupts off, so it can't run (or
       be missed by a "stop") before it belongs to the program. */
    int tid = thread_create(p->name, process_thread_start, s);
    if (tid > 0) p->tids[p->ntids++] = tid;
    irq_restore(f);
    if (tid <= 0) { kfree(s); return (uint64_t)-2; }
    return (uint64_t)tid;
}

/* What a thread's end wakes (thread ids are never reused). */
static const void *thread_key(int tid) { return (const void *)(uintptr_t)(0xFFFF900000000000ull | (uint32_t)tid); }

/* (exit code): this thread ends; if it was the last, so does the program. */
static void sys_thread_exit(struct process *p, struct registers *r) {
    int me = thread_id(), others = 0;
    if (p->thread != me && thread_alive(p->thread)) others++;
    for (int k = 0; k < p->ntids; k++) if (p->tids[k] != me && thread_alive(p->tids[k])) others++;
    if (!others) p->exit_code = p->pe ? (int)(uint32_t)r->rdi : (int)(r->rdi & 0xFF);
    thread_wake(thread_key(me));
    thread_exit();
}

static uint32_t ms_to_ticks(uint64_t ms) { return (uint32_t)((ms * TIMER_HZ + 999) / 1000); }

/* (thread id, ms) -> 0 it has ended, 2 time ran out. 0xFFFFFFFF ms: forever. */
static uint64_t sys_thread_wait(struct process *p, struct registers *r) {
    int tid = (int)r->rdi;
    if (!thread_alive(tid)) return 0;
    if (!proc_has(p, tid) || tid == thread_id()) return BAD;
    bool forever = r->rsi == 0xFFFFFFFFull;
    uint32_t end = timer_ticks() + ms_to_ticks(r->rsi);
    while (thread_alive(tid)) {
        int32_t left = (int32_t)(end - timer_ticks());
        if (!forever && left <= 0) return 2;
        thread_wait(thread_key(tid), forever || left > 10 ? 10 : (uint32_t)left);   /* (and look again now and then: a stopped thread wakes no one) */
    }
    return 0;
}

/* (address, expected value, ms) -> 0 woken, 1 the value wasn't that, 2
   time ran out. The waiting a lock needs ("futex"): checked and begun
   with interrupts off, so a wake-up can't slip in between. */
static uint64_t sys_wait_addr(struct process *p, struct registers *r) {
    uint64_t addr = r->rdi;
    if ((addr & 3) || !user_range(p, addr, 4)) return BAD;
    const void *key = (const void *)(uintptr_t)(addr | (uint64_t)(p - procs + 1) << 48);
    bool forever = r->rdx == 0xFFFFFFFFull;
    uint32_t ticks = forever ? 0 : ms_to_ticks(r->rdx), end = timer_ticks() + ticks;
    uint64_t f = irq_save();
    if (*(volatile uint32_t *)(uintptr_t)addr != (uint32_t)r->rsi) { irq_restore(f); return 1; }
    if (!forever && !ticks) { irq_restore(f); return 2; }
    thread_wait(key, ticks);
    irq_restore(f);
    return (!forever && (int32_t)(timer_ticks() - end) >= 0) ? 2 : 0;
}

/* ---------- Windows programs' exceptions (Ed9 V9) ----------
   When a Windows program does something the CPU stops (touches memory
   that isn't there, divides by zero, ...), Windows lets the program
   handle it: C++ exceptions, __try/__except, or at least a clear report.
   So for a Windows program with a handler (winrun's), the kernel doesn't
   end it: it saves the registers on the program's own stack exactly as
   Windows lays them out (a CONTEXT, followed by what happened) and
   starts winrun's handler there. Nothing about the kernel is exposed:
   only the program's own registers. winrun continues it later with
   SYS_WIN_RESUME, which the kernel checks. A second fault before that
   (the handler itself crashing), or a stack too full to hold the
   CONTEXT, ends the program as before. */
#define CTX_SIZE   0x4D0                  /* Windows' CONTEXT (x64) */
#define FAULT_SIZE (CTX_SIZE + 0x30)      /* plus: code, vector, error, address, read/write/run */
static void put64(uint8_t *b, int off, uint64_t v) { memcpy(b + off, &v, 8); }
static void put32(uint8_t *b, int off, uint32_t v) { memcpy(b + off, &v, 4); }
static uint64_t get64(const uint8_t *b, int off) { uint64_t v; memcpy(&v, b + off, 8); return v; }
static uint32_t get32(const uint8_t *b, int off) { uint32_t v; memcpy(&v, b + off, 4); return v; }
/* CONTEXT offsets: Rax, Rcx, Rdx, Rbx, Rsp, Rbp, Rsi, Rdi, R8..R15 from 0x78, Rip at 0xF8. */
#define CTX_REG(i) (0x78 + 8 * (i))

/* Windows' code for what happened (0: not one to hand over). */
static uint32_t win_exception_code(uint64_t n, uint64_t err) {
    switch (n) {
        case 0:  return 0xC0000094;                       /* EXCEPTION_INT_DIVIDE_BY_ZERO */
        case 1:  return 0x80000004;                       /* EXCEPTION_SINGLE_STEP */
        case 3:  return 0x80000003;                       /* EXCEPTION_BREAKPOINT */
        case 4:  return 0xC0000095;                       /* EXCEPTION_INT_OVERFLOW */
        case 5:  return 0xC000008C;                       /* EXCEPTION_ARRAY_BOUNDS_EXCEEDED */
        case 6:  return 0xC000001D;                       /* EXCEPTION_ILLEGAL_INSTRUCTION */
        case 13: return err == ((3 << 3) | 2) ? 0x80000003 : 0xC0000005;   /* int3 from ring 3 arrives as #GP */
        case 14: return 0xC0000005;                       /* EXCEPTION_ACCESS_VIOLATION */
        case 16: return 0xC0000090;                       /* EXCEPTION_FLT_INVALID_OPERATION */
        case 17: return 0x80000002;                       /* EXCEPTION_DATATYPE_MISALIGNMENT */
        case 19: return 0xC00002B5;                       /* STATUS_FLOAT_MULTIPLE_TRAPS */
    }
    return 0;
}

bool process_win_exception(struct registers *r) {
    struct process *p = current_process();
    if (!p || !p->pe || !p->exc_handler || thread_exc_depth()) return false;
    uint32_t code = win_exception_code(r->int_no, r->err_code);
    if (!code) return false;
    uint64_t cr2 = 0;
    if (r->int_no == 14) __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
    uint64_t frame = ((r->rsp - 128 - FAULT_SIZE) & ~(uint64_t)15);   /* (past a red zone: winrun's own code may have one) */
    if (r->rsp < USER_BASE + 4096 || !user_writable(p, frame - 8, FAULT_SIZE + 8)) return false;
    static uint8_t ctx[FAULT_SIZE] __attribute__((aligned(16)));    /* (one CPU, interrupts off: one at a time) */
    memset(ctx, 0, sizeof ctx);
    put32(ctx, 0x30, 0x10000B);                        /* CONTEXT_FULL */
    __asm__ volatile ("fxsaveq %0" : "=m"(*(uint8_t (*)[512])(ctx + 0x100)));   /* its SSE/x87 registers (live: the kernel doesn't use them) */
    put32(ctx, 0x34, get32(ctx, 0x100 + 24));          /* MxCsr */
    ctx[0x38] = 0x33; ctx[0x3A] = ctx[0x3C] = ctx[0x42] = 0x2B; ctx[0x3E] = 0x53; ctx[0x40] = 0x2B;   /* as Windows has them */
    put32(ctx, 0x44, (uint32_t)r->rflags);
    const uint64_t g[16] = { r->rax, r->rcx, r->rdx, r->rbx, r->rsp, r->rbp, r->rsi, r->rdi,
                             r->r8, r->r9, r->r10, r->r11, r->r12, r->r13, r->r14, r->r15 };
    for (int i = 0; i < 16; i++) put64(ctx, CTX_REG(i), g[i]);
    put64(ctx, 0xF8, r->rip);
    put32(ctx, CTX_SIZE, code);
    put32(ctx, CTX_SIZE + 4, (uint32_t)r->int_no);
    put64(ctx, CTX_SIZE + 8, r->err_code);
    put64(ctx, CTX_SIZE + 16, cr2);
    put64(ctx, CTX_SIZE + 24, (r->err_code & 0x10) ? 8 : (r->err_code & 2) ? 1 : 0);   /* read 0, write 1, run 8 */
    user_access_open();
    memcpy((void *)(uintptr_t)frame, ctx, FAULT_SIZE);
    *(uint64_t *)(uintptr_t)(frame - 8) = 0;           /* (no return address: the handler never returns) */
    user_access_close();
    thread_set_exc_depth(1);
    r->rip = p->exc_handler;
    r->rsp = frame - 8;
    r->rdi = frame;
    r->rflags = (r->rflags & ~(uint64_t)0x500) | 0x200;   /* no single-step, direction forwards, interrupts on */
    return true;
}

/* (CONTEXT *): carries on from that state: any registers, but only in
   the program's own memory and with the program's own privileges. */
static bool sys_win_resume(struct process *p, struct registers *r) {
    if (!p->pe || !user_range(p, r->rdi, CTX_SIZE)) return false;
    static uint8_t ctx[CTX_SIZE] __attribute__((aligned(16)));
    uint64_t f = irq_save();                           /* (the buffer is shared) */
    memcpy(ctx, (const void *)(uintptr_t)r->rdi, CTX_SIZE);
    uint64_t rip = get64(ctx, 0xF8), rsp = get64(ctx, CTX_REG(4));
    if (rip < USER_BASE || rip >= USER_TOP || rsp < USER_BASE || rsp >= USER_TOP) { irq_restore(f); return false; }
    /* MXCSR bits the CPU doesn't have would make fxrstor fault in the kernel. */
    uint32_t mask = get32(ctx, 0x100 + 28);
    if (!mask) mask = 0xFFBF;
    put32(ctx, 0x100 + 24, get32(ctx, 0x34) & mask);
    __asm__ volatile ("fxrstorq %0" :: "m"(*(const uint8_t (*)[512])(ctx + 0x100)));
    r->rax = get64(ctx, CTX_REG(0)); r->rcx = get64(ctx, CTX_REG(1)); r->rdx = get64(ctx, CTX_REG(2));
    r->rbx = get64(ctx, CTX_REG(3)); r->rsp = rsp;                    r->rbp = get64(ctx, CTX_REG(5));
    r->rsi = get64(ctx, CTX_REG(6)); r->rdi = get64(ctx, CTX_REG(7));
    r->r8  = get64(ctx, CTX_REG(8)); r->r9  = get64(ctx, CTX_REG(9)); r->r10 = get64(ctx, CTX_REG(10)); r->r11 = get64(ctx, CTX_REG(11));
    r->r12 = get64(ctx, CTX_REG(12)); r->r13 = get64(ctx, CTX_REG(13)); r->r14 = get64(ctx, CTX_REG(14)); r->r15 = get64(ctx, CTX_REG(15));
    r->rip = rip;
    r->rflags = (get32(ctx, 0x44) & 0xCD5) | 0x202;    /* arithmetic flags and direction only; interrupts on */
    irq_restore(f);
    thread_set_exc_depth(0);
    return true;
}

/* (Ed9 V8) The kernel touched a program's memory (for a system call) and
   it wasn't there, or was read-only: another of the program's threads
   freed it or changed it after the system call checked it. That's the
   program racing itself, not something to stop Crimson OS for: the page
   is given back (fresh, or writable again; never runnable), and the
   system call carries on. */
bool process_kernel_fault(struct registers *r) {
    if (r->int_no != 14) return false;
    uint64_t cr2, cr3;
    __asm__ volatile ("mov %%cr2, %0; mov %%cr3, %1" : "=r"(cr2), "=r"(cr3));
    if (cr2 < USER_BASE || cr2 >= USER_TOP) return false;
    struct process *p = current_process();
    if (!p || (cr3 & PTE_ADDR) != (p->cr3 & PTE_ADDR)) return false;
    uint64_t va = cr2 & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t *pte = pte_of(p->cr3, va);
    if (!pte || !(*pte & PTE_PRESENT)) {
        if (!map_page(p->cr3, va)) return false;
        if (p->vm && vm_find(p, va)) p->vm_pages++;
        return true;
    }
    if (cpu_has_nx() ? !(*pte & PTE_NX) : ((va >= p->code_lo && va < p->code_hi) ||
                                          (p->pe && va >= p->pe_code_lo && va < p->pe_code_hi)))
        return false;                              /* code: never made writable */
    *pte |= PTE_USER | ((r->err_code & 2) ? PTE_WRITE : 0);
    invlpg(va);
    return true;
}

void syscall_handler(struct registers *r) {
    struct process *p = current_process();
    if (!p) { r->rax = BAD; return; }
    if (p->tab && !tab_may(r->rax)) {                  /* (Ed10 V8) a tab: only what a page needs */
        if (r->rax != SYS_WRITE && r->rax != SYS_GETKEY && r->rax != SYS_KEY_WAITING) {
            char what[64] = "use system call ";
            size_t n = strlen(what);
            uint64_t v = r->rax; char d[20]; int k = 0;
            do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v && k < 20);
            while (k) what[n++] = d[--k];
            const char *t = " (tabs can't)";
            while (*t) what[n++] = *t++;
            what[n] = '\0';
            security_log(p->name, what, false);
        }
        r->rax = refuse(p);
        return;
    }
    switch (r->rax) {
        case SYS_EXIT:
            p->exit_code = p->pe ? (int)(uint32_t)r->rdi : (int)(r->rdi & 0xFF);   /* (Ed9 V2) Windows codes are 32-bit */
            p->exited = true;                          /* (Ed10 V8) */
            proc_exit(p);                              /* (Ed9 V8) every thread of it */
        case SYS_WRITE: {
            uint64_t buf = r->rdi, len = r->rsi;
            if (len > 65536 || !user_range(p, buf, len)) { r->rax = BAD; return; }
            const char *s = (const char *)(uintptr_t)buf;
            for (uint64_t i = 0; i < len; i++) kputc(s[i]);
            r->rax = len;
            return;
        }
        case SYS_GETKEY: {
            char c = kbd_getchar();
            if (c == KEY_CTRL('c') || c == KEY_CLOSE) {   /* the program was waiting: stop it here */
                if (c == KEY_CLOSE) console_push_key(console_current(), KEY_CLOSE);
                kprint("^C\n");
                p->exit_code = 0;
                proc_exit(p);
            }
            r->rax = (uint8_t)c;
            return;
        }
        case SYS_KEY_WAITING: r->rax = kbd_key_waiting(); return;
        case SYS_SLEEP: {
            uint64_t ms = r->rdi > 600000 ? 600000 : r->rdi;
            console_flush();
            if (ms == 0) thread_yield();              /* (Ed9 V2) "let others run", not a whole tick */
            else thread_sleep_ticks((uint32_t)((ms * TIMER_HZ + 999) / 1000));
            r->rax = 0;
            return;
        }
        case SYS_UPTIME: r->rax = (uint64_t)(r->rdi == 1 ? p->asked : timer_ticks()) * (1000 / TIMER_HZ); return;
        case SYS_CLEAR:  console_clear(); r->rax = 0; return;
        case SYS_COLOR:  /* 0 = back to the colour it started with */
            console_set_color(r->rdi == 0 ? p->colour : (uint8_t)(r->rdi & 0xFF));
            r->rax = 0; return;
        case SYS_SBRK:   mutex_lock(&p->lock); r->rax = sys_sbrk(p, (int64_t)r->rdi); mutex_unlock(&p->lock); return;
        case SYS_FILE_READ: case SYS_FILE_WRITE: case SYS_FILE_INFO: case SYS_FILE_DELETE:
        case SYS_DIR_LIST: case SYS_MKDIR: case SYS_RENAME:
        case SYS_FILE_WRITE_AT: case SYS_FILE_TRUNCATE:
            r->rax = sys_files(p, r);
            return;
        case SYS_WIN_OPEN:  r->rax = sys_win_open(p, r); return;
        case SYS_WIN_NEW:     r->rax = sys_win_new(p, r); return;
        case SYS_WIN_SIZE:    r->rax = sys_win_size(p, r); return;
        case SYS_WIN_PUT:     r->rax = sys_win_put(p, r); return;
        case SYS_WIN_RETITLE: r->rax = sys_win_retitle(p, r); return;
        case SYS_WIN_CLOSE:   r->rax = sys_win_close(p, r); return;
        case SYS_KEY_MODS:    r->rax = (uint64_t)kbd_mods(); return;
        case SYS_TAB_START: r->rax = sys_tab_start(p, r); return;   /* (Ed10 V8) */
        case SYS_CHAN_SEND: r->rax = sys_chan_send(p, r); return;
        case SYS_CHAN_RECV: r->rax = sys_chan_recv(p, r); return;
        case SYS_TAB_STOP:  r->rax = sys_tab_stop(p, r); return;
        case SYS_TAB_LEND:  r->rax = sys_tab_lend(p, r); return;
        case SYS_TAB_SHOW:  r->rax = sys_tab_show(p, r); return;
        case SYS_CRASH_NOTE: {                         /* (text): a program's own crash report, once */
            char text[FS_PATH_MAX];
            if (p->crash_noted || !get_path(p, r->rdi, text)) { r->rax = BAD; return; }
            p->crash_noted = true;
            crash_note(p->name, text);
            r->rax = 0; return;
        }
        case SYS_WIN_SHOW:  r->rax = sys_win_show(p, r); return;
        case SYS_EVENT:     r->rax = sys_event(p, r); return;
        case SYS_DATE_TIME: r->rax = sys_date_time(p, r); return;
        case SYS_LAUNCH:    r->rax = sys_launch(p, r); return;
        case SYS_CLIP_SET:  r->rax = sys_clip_set(p, r); return;
        case SYS_CLIP_GET:  r->rax = sys_clip_get(p, r); return;
        case SYS_NET_CONNECT: r->rax = sys_net_connect(p, r); return;
        case SYS_NET_SEND:
            if (r->rdx > (1u << 20) || !user_range(p, r->rsi, r->rdx)) { r->rax = BAD; return; }
            r->rax = (uint64_t)net_send((int)r->rdi, (const void *)(uintptr_t)r->rsi, r->rdx, p->thread);
            return;
        case SYS_NET_RECV:
            if (r->rdx > (1u << 20) || !user_writable(p, r->rsi, r->rdx)) { r->rax = BAD; return; }
            r->rax = (uint64_t)net_recv((int)r->rdi, (void *)(uintptr_t)r->rsi, r->rdx, (uint32_t)(r->r10 > 600000 ? 600000 : r->r10), p->thread);
            return;
        case SYS_NET_CLOSE: net_close((int)r->rdi, p->thread); r->rax = 0; return;
        case SYS_SOUND_OPEN:                           /* (Ed9 V5) (rate, channels, bits) -> a voice */
            r->rax = (uint64_t)(int64_t)sound_open((int)r->rdi, (int)r->rsi, (int)r->rdx, p->thread);
            if ((int64_t)r->rax >= 0 && !p->played_sound) { p->played_sound = true; note(p, "play sound"); }
            return;
        case SYS_SOUND_WRITE:                          /* (voice, samples, bytes) -> bytes taken */
            if (r->rdx > (1u << 20) || !user_range(p, r->rsi, r->rdx)) { r->rax = BAD; return; }
            r->rax = (uint64_t)sound_write((int)r->rdi, (const void *)(uintptr_t)r->rsi, r->rdx, p->thread, 100);
            return;
        case SYS_SOUND_GET: {                          /* (Ed11 V1) (struct sound_state *): what you set, how loud each band is, what's playing */
            struct sound_state s;
            if (p->sandboxed) { r->rax = (uint64_t)refuse(p); return; }
            if (!user_writable(p, r->rdi, sizeof s)) { r->rax = BAD; return; }
            sound_get(&s);
            memcpy((void *)(uintptr_t)r->rdi, &s, sizeof s);
            r->rax = 0;
            return;
        }
        case SYS_SOUND_SET:                            /* (what, value): only the Sound app; 100 = keep it, 200 = ask the player for something */
            if (p->sandboxed || p->pe || strcmp(p->name, SOUND_APP) != 0) {
                security_log(p->name, "change the sound settings (refused)", false);
                r->rax = (uint64_t)refuse(p);
                return;
            }
            if (r->rdi == 100) sound_save();
            else if (r->rdi == 200) { r->rax = sound_player_ask((int)r->rsi) ? 0 : BAD; return; }
            else if (r->rdi > 99 || !sound_set((int)r->rdi, (int)r->rsi)) { r->rax = BAD; return; }
            r->rax = 0;
            return;
        case SYS_PLAYER: {                             /* (title, playing, at ms, how long in ms) -> what your buttons asked for */
            char title[SOUND_TITLE];
            if (p->sandboxed) { r->rax = 0; return; }   /* (nothing is shown; it's no attack, so the watchdog needn't count it) */
            if (r->rsi > PLAYER_PAUSED || !get_text(p, r->rdi, title, sizeof title)) { r->rax = BAD; return; }
            r->rax = (uint64_t)sound_player_report(p->thread, title, (int)r->rsi, (long)r->rdx, (long)r->r10);
            return;
        }
        case SYS_SOUND_CTL:                            /* (voice, 0 close / 1 finish / 2 ms waiting / 3 pause / 4 go on / 5 forget) */
            r->rax = (uint64_t)sound_control((int)r->rdi, (int)r->rsi, p->thread);
            return;
        case SYS_BEEP:                                 /* (Hz, ms): returns when it has played */
            console_flush();
            sound_beep((uint32_t)r->rdi, (uint32_t)(r->rsi > 10000 ? 10000 : r->rsi));
            r->rax = 0;
            return;
        case SYS_INSTALL: {                            /* (path): the kernel asks you */
            char path[FS_PATH_MAX], abs[FS_PATH_MAX];
            if (!get_path(p, r->rdi, path) || !security_absolute(path, abs, sizeof abs)) { r->rax = BAD; return; }
            if (p->sandboxed || security_protection(abs) == 2) { security_log(p->name, "install a program", false); r->rax = (uint64_t)refuse(p); return; }
            if (!private_ok(p, abs)) { p->refused++; r->rax = DENIED; return; }   /* (Ed9 V3.1) not another program's private files */
            r->rax = (uint64_t)(int64_t)programs_install(abs, p->name);
            return;
        }
        case SYS_UNINSTALL: {                          /* (name): the kernel asks you */
            char name[FS_PATH_MAX];
            if (!get_path(p, r->rdi, name)) { r->rax = BAD; return; }
            if (p->sandboxed) { security_log(p->name, "remove a program", false); r->rax = (uint64_t)refuse(p); return; }
            r->rax = (uint64_t)(int64_t)programs_uninstall(name, true);
            return;
        }
        case SYS_PROGRAM_INFO: {                       /* (index, struct user_program_info *) -> 1, or 0 past the end */
            struct installed e;
            if (!user_writable(p, r->rsi, sizeof(struct user_program_info))) { r->rax = BAD; return; }
            if (!programs_get((int)r->rdi, &e)) { r->rax = 0; return; }
            struct user_program_info *u = (struct user_program_info *)(uintptr_t)r->rsi;
            memcpy(u->name, e.name, 32); memcpy(u->publisher, e.publisher, 64); memcpy(u->about, e.about, 128);
            u->windowed = e.windowed; u->trust = e.trust; u->size = e.size;
            r->rax = 1;
            return;
        }
        case SYS_RANDOM:                               /* (buffer, length up to 4096) */
            if (r->rsi > 4096 || !user_writable(p, r->rdi, r->rsi)) { r->rax = BAD; return; }
            r->rax = random_strong((void *)(uintptr_t)r->rdi, r->rsi) ? 0 : (uint64_t)-37;
            return;
        case SYS_WIN_TITLE: {                          /* (title, taskbar name) */
            char title[FS_PATH_MAX], task[FS_PATH_MAX];
            if (p->window < 0 || !get_path(p, r->rdi, title) || !get_path(p, r->rsi, task)) { r->rax = BAD; return; }
            wm_set_title(title, task);
            r->rax = 0; return;
        }
        case SYS_FONT:                                 /* (buffer of 4096 bytes): the 8x16 font */
            if (!user_writable(p, r->rdi, sizeof font8x16)) { r->rax = BAD; return; }
            memcpy((void *)(uintptr_t)r->rdi, font8x16, sizeof font8x16);
            r->rax = 0; return;
        case SYS_WIN_INFO: r->rax = sys_win_info(p, r); return;
        case SYS_WIN_SEAL: r->rax = sys_win_seal(p, r); return;
        case SYS_WIN_SET_TEB: r->rax = sys_win_set_teb(p, r); return;
        case SYS_WIN_PROTECT: r->rax = sys_win_protect(p, r); return;
        case SYS_VMEM_ALLOC:   mutex_lock(&p->lock); r->rax = sys_vmem_alloc(p, r); mutex_unlock(&p->lock); return;
        case SYS_VMEM_PROTECT: mutex_lock(&p->lock); r->rax = sys_vmem_protect(p, r); mutex_unlock(&p->lock); return;
        case SYS_VMEM_FREE:    mutex_lock(&p->lock); r->rax = sys_vmem_free(p, r); mutex_unlock(&p->lock); return;
        case SYS_VMEM_QUERY:   mutex_lock(&p->lock); r->rax = sys_vmem_query(p, r); mutex_unlock(&p->lock); return;
        case SYS_THREAD_CREATE: r->rax = sys_thread_create(p, r); return;
        case SYS_THREAD_EXIT:   sys_thread_exit(p, r); return;
        case SYS_THREAD_WAIT:   r->rax = sys_thread_wait(p, r); return;
        case SYS_THREAD_SELF:   r->rax = (uint64_t)thread_id(); return;
        case SYS_WAIT_ADDR:     r->rax = sys_wait_addr(p, r); return;
        case SYS_WIN_SET_EXC:
            if (!p->pe || r->rdi < p->code_lo || r->rdi >= p->code_hi) { r->rax = BAD; return; }
            p->exc_handler = r->rdi; r->rax = 0; return;
        case SYS_WIN_RESUME: if (!sys_win_resume(p, r)) r->rax = BAD; return;
        case SYS_WAKE_ADDR:
            thread_wake((const void *)(uintptr_t)(r->rdi | (uint64_t)(p - procs + 1) << 48));
            r->rax = 0; return;
        default:         r->rax = BAD; return;
    }
}

/* ---------- Seeing and managing programs (Ed7 V8) ---------- */
static struct process *find_program(const char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) return NULL;
    bool number = true;
    uint32_t id = 0;
    for (const char *q = arg; *q && *q != ' '; q++) { if (*q < '0' || *q > '9') number = false; else id = id * 10 + (uint32_t)(*q - '0'); }
    for (int i = 0; i < MAX_PROCS; i++) {
        struct process *q = &procs[i];
        if (!q->used || q->thread < 0 || !proc_alive(q)) continue;
        if (number ? (uint32_t)q->thread == id : strcmp(q->name, arg) == 0) return q;
    }
    return NULL;
}

static const char *name_of_thread(int tid) {
    for (int i = 0; i < MAX_PROCS; i++) if (procs[i].used && procs[i].thread == tid) return procs[i].name;
    return NULL;
}

void cmd_programs(const char *args) {
    (void)args;
    mutex_lock(&proc_lock);
    int shown = 0;
    for (int i = 0; i < MAX_PROCS; i++) {
        struct process *q = &procs[i];
        if (!q->used || q->thread < 0 || !proc_alive(q)) continue;
        if (!shown) kprint("  ID  PROGRAM      MEMORY     STARTED BY   NOTES\n");
        shown++;
        char line[96];
        size_t n = 0;
        uint64_t kb = process_kb(q);
        char num[24]; int k;
        #define PAD(to) do { while (n < (to)) line[n++] = ' '; } while (0)
        #define NUM(v) do { uint64_t _v = (v); k = 0; do { num[k++] = (char)('0' + _v % 10); _v /= 10; } while (_v); while (k) line[n++] = num[--k]; } while (0)
        #define STR(str) do { for (const char *_s = (str); *_s && n < sizeof line - 2; _s++) line[n++] = *_s; } while (0)
        PAD(2); NUM((uint64_t)q->thread); PAD(6); STR(q->name); PAD(19);
        NUM(kb); STR(" KB"); PAD(30);
        const char *by = q->parent >= 0 ? name_of_thread(q->parent) : NULL;
        STR(by ? by : "you"); PAD(43);
        if (q->windowed) STR("window ");
        if (q->sandboxed) STR("SANDBOXED");
        line[n++] = '\n'; line[n] = '\0';
        kprint(line);
        #undef PAD
        #undef NUM
        #undef STR
    }
    mutex_unlock(&proc_lock);
    if (!shown) kprint("No programs are running.\n");
    else kprint("'stop <id>' ends one; 'sandbox <id>' shuts it in its own folder.\n");
}

void cmd_sandbox(const char *args) {
    while (*args == ' ') args++;
    if (strncmp(args, "run ", 4) == 0) {           /* start one already in the sandbox */
        args += 4;
        while (*args == ' ') args++;
        char name[NAME_MAX];
        size_t n = 0;
        while (args[n] && args[n] != ' ' && n < NAME_MAX - 1) { name[n] = args[n]; n++; }
        name[n] = '\0';
        const char *rest = args + n;
        while (*rest == ' ') rest++;
        sandbox_next = thread_id();
        if (!apps_run(name, rest)) { kprint("There's no program called '"); kprint(name); kprint("' ('apps' lists them).\n"); }
        sandbox_next = -1;
        return;
    }
    bool off = strncmp(args, "off ", 4) == 0;
    if (off) args += 4;
    if (off && !security_shell_typed("sandbox off")) return;      /* (Ed9 V3.1) */
    mutex_lock(&proc_lock);
    struct process *q = find_program(args);
    if (!q) { mutex_unlock(&proc_lock); kprint("usage: sandbox <id or name>   or   sandbox off <id or name>   ('programs' lists them)\n"); return; }
    if (off && q->level != L_NONE) {
        /* (Ed9 V3.1) One you installed in a sandbox: the same question as
           the Monitor's "Let out of sandbox". */
        int id = q->thread;
        mutex_unlock(&proc_lock);
        if (!wm_running()) { kprint("Letting it out needs the desktop, to ask you there. It stays in its sandbox.\n"); return; }
        kprint(process_action(id, PA_UNSANDBOX) ? "It's out of the sandbox for this run.\n" : "It stays in its sandbox.\n");
        return;
    }
    q->sandboxed = !off;
    if (off) q->level = L_NONE;
    q->nhanded = 0;
    char name[NAME_MAX];
    memcpy(name, q->name, NAME_MAX);
    mutex_unlock(&proc_lock);
    if (!off) make_sandbox_folder(name);
    security_log(name, off ? "let out of the sandbox (by you)" : "put in the sandbox (by you)", true);
    kprint(name);
    if (off) { kprint(" is out of the sandbox.\n"); return; }
    kprint(" is in the sandbox: it sees only /sandbox/"); kprint(name);
    kprint(".\nAnything else it wants to read or change, Crimson OS asks you about first.\n"
           "(What it read before being sandboxed, it may still remember: 'sandbox run' starts one sandboxed.)\n");
}

void cmd_stop(const char *args) {
    mutex_lock(&proc_lock);
    struct process *q = find_program(args);
    int tid = q ? q->thread : -1;
    char name[NAME_MAX] = "";
    if (q) memcpy(name, q->name, NAME_MAX);
    mutex_unlock(&proc_lock);
    if (tid < 0) { kprint("usage: stop <id or name>   ('programs' lists them)\n"); return; }
    mutex_lock(&proc_lock);
    q = NULL;
    for (int i = 0; i < MAX_PROCS; i++) if (procs[i].used && procs[i].thread == tid) q = &procs[i];
    bool killed = q && proc_kill(q);
    if (q) tabs_end_of(q);                         /* (Ed10 V8) */
    mutex_unlock(&proc_lock);
    if (!killed) { kprint("It couldn't be stopped.\n"); return; }
    security_log(name, "stopped (by you)", true);
    kprint(name); kprint(" stopped.\n");
}

/* ---------- For the Monitor (Ed7 V9) ---------- */
size_t process_snapshot(struct process_info *out, size_t max) {
    struct thread_info th[THREAD_MAX];
    size_t nth = thread_list(th, THREAD_MAX);
    size_t n = 0;
    mutex_lock(&proc_lock);
    for (int i = 0; i < MAX_PROCS && n < max; i++) {
        struct process *q = &procs[i];
        if (!q->used || q->thread < 0 || !proc_alive(q)) continue;
        struct process_info *o = &out[n++];
        memset(o, 0, sizeof *o);
        o->id = q->thread;
        o->parent = q->parent;
        memcpy(o->name, q->name, NAME_MAX);
        o->memory_kb = process_kb(q);
        for (size_t k = 0; k < nth; k++) {
            if (th[k].id == q->thread) o->started_tick = th[k].started;
            if (proc_has(q, th[k].id)) o->cpu_ticks += th[k].cpu_ticks;   /* (Ed9 V8) all its threads */
        }
        o->opened = q->opened; o->wrote = q->wrote; o->listed = q->listed;
        o->launched = q->started; o->refused = q->refused;
        o->sandboxed = q->sandboxed; o->windowed = q->windowed; o->trusted = q->trusted;
        o->conns = q->conns;
        o->windows = q->pe;
        o->level = q->level;
        memcpy(o->last, q->last, sizeof o->last);
    }
    mutex_unlock(&proc_lock);
    for (size_t i = 0; i < n; i++) out[i].open_conns = net_connections_of(out[i].id, &out[i].net_in, &out[i].net_out);
    return n;
}

bool process_action(int id, int action) {
    /* (Ed9 V3) An installed program you put in a sandbox when you
       installed it only comes out if you confirm. Asked before taking
       the lock: the question waits for you, and nothing else should. */
    if (action == PA_UNSANDBOX) {
        mutex_lock(&proc_lock);
        char who[NAME_MAX] = "";
        uint8_t level = L_NONE;
        bool windows = false;
        for (int i = 0; i < MAX_PROCS; i++)
            if (procs[i].used && procs[i].thread == id) { memcpy(who, procs[i].name, NAME_MAX); level = procs[i].level; windows = procs[i].pe; }
        mutex_unlock(&proc_lock);
        if (level != L_NONE) {
            static char text[300];
            size_t n = 0;
            const char *parts[] = { "Let ", who, " out of its sandbox for this run?\n\nYou installed it ",
                                    level == L_STRICT ? "in the strict sandbox" : level == L_NET ? "with the internet only" : "in the mild sandbox",
                                    windows ? " (a Windows program nobody vouches for).\n" : ".\n",
                                    "Out of the sandbox, it could read and change your files." };
            for (size_t k = 0; k < sizeof parts / sizeof *parts; k++)
                for (const char *c = parts[k]; *c && n < sizeof text - 1; c++) text[n++] = *c;
            text[n] = '\0';
            static const char *const b[] = { "Let it out", "Keep it in" };
            if (wm_ask("Let a program out of its sandbox?", text, b, 2, 1) != 0) return false;
        }
    }
    mutex_lock(&proc_lock);
    struct process *q = NULL;
    for (int i = 0; i < MAX_PROCS; i++)
        if (procs[i].used && procs[i].thread == id && proc_alive(&procs[i])) q = &procs[i];
    if (!q) { mutex_unlock(&proc_lock); return false; }
    char name[NAME_MAX];
    memcpy(name, q->name, NAME_MAX);
    bool ok = true;
    if (action == PA_SANDBOX) { q->sandboxed = true; q->nhanded = 0; }
    else if (action == PA_UNSANDBOX) { q->sandboxed = false; q->level = L_NONE; }
    else if (action == PA_TRUST) q->trusted = true;
    if (action == PA_QUIT) { ok = proc_kill(q); tabs_end_of(q); }   /* (Ed9 V8) all its threads; (Ed10 V8) and its tabs */
    mutex_unlock(&proc_lock);
    if (action == PA_SANDBOX) make_sandbox_folder(name);
    static const char *const said[] = { "quit (from the Monitor)", "sandboxed (from the Monitor)",
                                        "let out of the sandbox (by you, after asking)", "trusted: the watchdog leaves it alone (from the Monitor)" };
    if (ok) security_log(name, said[action], true);
    return ok;
}
