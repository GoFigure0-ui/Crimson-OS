/* process.h — programs: separate files that MyOS loads and runs in user
   mode (process.c). */
#ifndef PROCESS_H
#define PROCESS_H

#include <stdbool.h>
#include "isr.h"

/* Where programs live in memory (their own page tables map it). */
#define USER_BASE       0x0000008000000000ull   /* 512 GiB: the second top-level page table entry */
#define USER_TOP        0x0000008040000000ull   /* 1 GiB of room */
#define USER_STACK_SIZE (256 * 1024)

/* Runs the program called `name` (from the apps on the CD) with the given
   arguments, in this terminal, and waits for it to end. False if there's
   no program by that name. */
bool apps_run(const char *name, const char *args);
void cmd_apps(const char *args);              /* lists them */

/* Starts a program without a terminal waiting for it (the sidebar). */
bool apps_spawn(const char *name, const char *args);
/* The programs on the CD, for the sidebar: name, and whether it opens a
   window of its own (an "app") or works in a terminal. */
int  apps_count(void);
bool apps_info(int i, char *name, bool *windowed);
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

#endif
