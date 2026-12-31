/* hardening.h — memory hardening (Edition 7 V10).

   Switches on the CPU's protections, where the CPU has them:
     NX    "no-execute" pages: a program's data, heap and stack can't be
           run as code, so code smuggled into them never runs;
     SMEP  the kernel never runs code from a program's memory;
     SMAP  the kernel only touches a program's memory while doing a system
           call for it (isr.c opens and closes that door).
   Also: random numbers for placing programs' stacks and heaps at
   unpredictable addresses, and the "canary" that catches stack overflows
   in the kernel (-fstack-protector-strong). */
#ifndef HARDENING_H
#define HARDENING_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* Early in kernel_main, before anything is mapped with NX. */
void hardening_init(void);

bool cpu_has_nx(void);
bool cpu_has_smep(void);
bool cpu_has_smap(void);

/* Not secure enough for keys, but unpredictable enough for placement. */
uint64_t random64(void);

/* (Ed8 V4) Random numbers good enough for encryption keys: straight from
   the CPU's own generator (RDRAND), or (Ed11 V3) from entropy.c if it has
   none; there the mouse has to be moved a little first. False if there
   aren't any (yet); nothing weaker is passed off instead. */
bool cpu_has_rdrand(void);
bool random_strong(void *out, size_t len);

/* RFLAGS.AC: with SMAP on, the kernel may touch user memory only while
   it's set. Plain pushf/popf, so it works on every CPU. */
static inline void user_access_open(void) {
    __asm__ volatile ("pushfq; orq $0x40000, (%%rsp); popfq" ::: "memory", "cc");
}
static inline void user_access_close(void) {
    __asm__ volatile ("pushfq; andq $~0x40000, (%%rsp); popfq" ::: "memory", "cc");
}

#endif
