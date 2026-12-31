/* hardening.c — memory hardening (Edition 7 V10); see hardening.h.
   Built without the stack canary itself (Makefile), since it's what sets
   the canary's value. */

#include <stdint.h>
#include <stdbool.h>
#include "hardening.h"
#include "console.h"
#include "entropy.h"

static bool has_nx, has_smep, has_smap;

static void cpuid(uint32_t leaf, uint32_t sub, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    __asm__ volatile ("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(sub));
}

static uint64_t rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}

/* ---------- Random numbers ----------
   xorshift64*, seeded from the time-stamp counter (and RDRAND, if the
   CPU has it). Re-mixed with the counter on every call. */
static uint64_t state = 0x9E3779B97F4A7C15ull;
static bool has_rdrand;

uint64_t random64(void) {
    state ^= rdtsc();
    if (has_rdrand) {
        uint64_t r;
        unsigned char ok;
        __asm__ volatile ("rdrand %0; setc %1" : "=r"(r), "=qm"(ok));
        if (ok) state ^= r;
    }
    state ^= state >> 12;
    state ^= state << 25;
    state ^= state >> 27;
    return state * 0x2545F4914F6CDD1Dull;
}

/* ---------- The kernel's stack canary ----------
   gcc puts __stack_chk_guard's value below each protected function's
   return address and checks it on the way out; an overflow that reached
   the return address will have changed it. */
uintptr_t __stack_chk_guard = 0x595E9FBD94FDA766ull;

void __stack_chk_fail(void) __attribute__((noreturn));
void __stack_chk_fail(void) {
    __asm__ volatile ("cli");
    console_set_color(0x4F);
    kprint("\n*** KERNEL STOPPED: a stack overflow was caught (the canary changed). ***\n"
           "Crimson OS stopped itself rather than run with damaged memory.\n");
    console_panic_flush();
    for (;;) __asm__ volatile ("cli; hlt");
}

/* ---------- Switching it all on ---------- */
#define EFER        0xC0000080
#define EFER_NXE    (1u << 11)
#define CR4_SMEP    (1ull << 20)
#define CR4_SMAP    (1ull << 21)

void hardening_init(void) {
    uint32_t a, b, c, d;
    cpuid(0, 0, &a, &b, &c, &d);
    uint32_t max_leaf = a;
    cpuid(1, 0, &a, &b, &c, &d);
    has_rdrand = c & (1u << 30);
    if (has_rdrand) {                             /* (Ed11 V3) does it really work? Some gave only ones after sleeping */
        uint64_t last = 0;
        int fine = 0;
        for (int i = 0; i < 16; i++) {
            uint64_t r = 0;
            unsigned char ok;
            __asm__ volatile ("rdrand %0; setc %1" : "=r"(r), "=qm"(ok));
            if (ok && r && r != ~0ull && r != last) fine++;
            last = r;
        }
        if (fine < 12) has_rdrand = false;        /* (then entropy.c does it) */
    }
    cpuid(0x80000000, 0, &a, &b, &c, &d);
    if (a >= 0x80000001) { cpuid(0x80000001, 0, &a, &b, &c, &d); has_nx = d & (1u << 20); }
    if (max_leaf >= 7) { cpuid(7, 0, &a, &b, &c, &d); has_smep = b & (1u << 7); has_smap = b & (1u << 20); }

    user_access_close();                          /* (before SMAP is on) */
    if (has_nx) {
        uint32_t lo, hi;
        __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(EFER));
        lo |= EFER_NXE;
        __asm__ volatile ("wrmsr" :: "a"(lo), "d"(hi), "c"(EFER));
    }
    /* (Ed9 V1) CR0.WP: read-only pages are read-only for the kernel too.
       Without it, a program could ask the kernel (say, to read a file)
       into its own code and so change it. process.c also checks first. */
    uint64_t cr0;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= 1ull << 16;
    __asm__ volatile ("mov %0, %%cr0" :: "r"(cr0) : "memory");

    uint64_t cr4;
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    if (has_smep) cr4 |= CR4_SMEP;
    if (has_smap) cr4 |= CR4_SMAP;
    __asm__ volatile ("mov %0, %%cr4" :: "r"(cr4) : "memory");

    /* A fresh canary. The only function on the stack now that checks it
       is none: kernel_main and this file are built without it. */
    __stack_chk_guard = (uintptr_t)random64();
    __stack_chk_guard &= ~(uintptr_t)0xFF;        /* a zero byte stops string overflows from copying past it */
}

bool cpu_has_rdrand(void) { return has_rdrand; }
bool random_strong(void *out, size_t len) {
    if (!has_rdrand) return entropy_get(out, len);           /* (Ed11 V3) */
    uint8_t *o = out;
    while (len) {
        uint64_t r = 0;
        unsigned char ok = 0;
        for (int tries = 0; tries < 10 && !ok; tries++)      /* (Intel: retry up to 10 times) */
            __asm__ volatile ("rdrand %0; setc %1" : "=r"(r), "=qm"(ok));
        if (!ok || r == 0 || r == ~0ull) return false;       /* (some processors once gave only ones after sleeping) */
        size_t n = len < 8 ? len : 8;
        for (size_t i = 0; i < n; i++) o[i] = (uint8_t)(r >> (8 * i));
        o += n; len -= n;
    }
    return true;
}

bool cpu_has_nx(void)   { return has_nx; }
bool cpu_has_smep(void) { return has_smep; }
bool cpu_has_smap(void) { return has_smap; }
