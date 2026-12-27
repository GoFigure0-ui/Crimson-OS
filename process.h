/* process.h — programs: separate files that MyOS loads and runs in user
   mode (process.c). */
#ifndef PROCESS_H
#define PROCESS_H

#include <stdbool.h>
#include "isr.h"
#include <stddef.h>
#include <stdint.h>

/* Where programs live in memory (their own page tables map it). */
#define USER_BASE       0x0000008000000000ull   /* 512 GiB: the second top-level page table entry */
#define USER_TOP        0x0000009000000000ull   /* (Ed9 V7) 64 GiB of room (was 1 GiB) */
#define USER_STACK_SIZE (256 * 1024)
/* (Ed9 V7) Where a program's reserved memory goes (SYS_VMEM_ALLOC, Windows'
   VirtualAlloc): from 16 GiB in, up to 1 GiB below the top, where the
   stack is. The heap (SYS_SBRK) grows below it. */
#define VMEM_LO         (USER_BASE + (16ull << 30))
#define VMEM_HI         (USER_TOP - (1ull << 30))

/* Runs the program called `name` (from the apps on the CD) with the given
   arguments, in this terminal, and waits for it to end. False if there's
   no program by that name. */
bool apps_run(const char *name, const char *args);
void cmd_apps(const char *args);              /* lists them */
bool apps_builtin(const char *name);          /* (Ed8 V7) a program on the CD has this name */
/* (Ed9 V3) Is this a Windows program (.exe) Crimson can run? NULL if so,
   else why not ("it's a 32-bit Windows program", ...). */
const char *process_windows_check(const void *file, uint32_t size);

/* Starts a program without a terminal waiting for it (the sidebar). */
bool apps_spawn(const char *name, const char *args);
#define SOUND_APP "mixer"                    /* (Ed11 V1) the one program that may change the sound settings */
int  apps_window_of(const char *name);       /* the window of a running program from the CD, or -1 */
/* The programs on the CD, for the sidebar: name, and whether it opens a
   window of its own (an "app") or works in a terminal. */
int  apps_count(void);
bool apps_info(int i, char *name, bool *windowed);
/* Ed7 V9: what the Monitor shows about each running program. */
struct process_info {
    int      id, parent;              /* thread ids (parent -1: you started it) */
    char     name[32];
    uint64_t memory_kb;
    uint32_t cpu_ticks, started_tick;
    uint32_t opened, wrote, listed, launched, refused;
    bool     sandboxed, windowed, trusted;
    char     last[72];                /* the last thing it did */
    uint32_t conns;                   /* (Ed8 V3) connections it has made */
    int      open_conns;              /* open now */
    uint32_t net_in, net_out;         /* bytes, on the open ones */
    bool     windows;                 /* (Ed9 V3) a Windows program (winrun runs it) */
    uint8_t  level;                   /* (Ed9 V3) an installed program's sandbox: 0 none, 1 mild, 2 internet only, 3 strict */
};
size_t process_snapshot(struct process_info *out, size_t max);
enum { PA_QUIT, PA_SANDBOX, PA_UNSANDBOX, PA_TRUST };
bool   process_action(int id, int action);

/* Ed7 V8: the shell's `programs`, `sandbox` and `stop`. */
void cmd_programs(const char *args);
void cmd_sandbox(const char *args);
void cmd_stop(const char *args);

/* Gives back the memory of programs that have ended. */
void process_reap(void);

/* For isr.c: a program's system call, and an exception that happened
   while a program was running (it's stopped; MyOS carries on). */
void syscall_handler(struct registers *r);
void process_fault(struct registers *r) __attribute__((noreturn));
/* (Ed9 V7) A page fault that only means "the stack needs another page":
   given, and true (the program carries on). */
bool process_grow_stack(struct registers *r);
/* (Ed9 V8) The kernel faulted on a program's memory during a system call
   because another of its threads freed it meanwhile: repaired, true. */
bool process_kernel_fault(struct registers *r);
/* (Ed9 V9) A Windows program's fault, handed to its own handler: true. */
bool process_win_exception(struct registers *r);

#endif
