/* thread.h — kernel threads: several things running "at once".

   There's one CPU, so threads take turns: the timer interrupts 100 times a
   second, and each time the scheduler may switch to another thread that's
   ready to run ("preemptive multitasking"). A thread that waits (for a
   key, for time to pass, for a lock) steps aside until it's woken, and
   when nothing is ready the idle thread halts the CPU, so an idle MyOS
   uses almost no power. */
#ifndef THREAD_H
#define THREAD_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "isr.h"

#define THREAD_MAX       64          /* (Ed9 V8) was 32: programs may have several now */
#define THREAD_NAME_MAX  24
#define THREAD_STACK     (32 * 1024)

enum thread_state { T_FREE, T_READY, T_RUNNING, T_SLEEPING, T_WAITING, T_DEAD };

struct thread_info {             /* for the 'threads' command */
    int      id;
    char     name[THREAD_NAME_MAX];
    enum thread_state state;
    uint32_t cpu_ticks;          /* timer ticks it was running for */
    uint32_t started;            /* tick it was created */
};

/* Turns the code that's running (the boot code, which becomes the shell)
   into thread 1 and starts the idle thread. Needs the page allocator. */
void thread_init(void);
bool threads_running(void);

/* Starts fn(arg) in a new thread. Returns its id, or -1. */
int  thread_create(const char *name, void (*fn)(void *), void *arg);
void thread_exit(void) __attribute__((noreturn));
int  thread_id(void);                         /* the running thread's id */
void thread_yield(void);                      /* let others run now */
void thread_sleep_ticks(uint32_t ticks);

/* Waiting for something to happen. thread_wait() steps aside until
   thread_wake(obj) is called (from anywhere, interrupts included) or
   `timeout` ticks pass. To avoid missing a wake-up, check your condition
   with interrupts off, then call thread_wait() without turning them on. */
void thread_wait(const void *obj, uint32_t timeout);
void thread_wake(const void *obj);

/* Stops a thread. Refuses threads 1 (the shell) and the idle thread. A
   thread holding a lock stops as soon as it lets go of it. */
bool thread_kill(int id);
/* (Ed7 V9) The running thread becomes part of Crimson OS: nothing can stop it. */
void thread_protect(void);
/* (Ed9 V9) A Windows program's thread is in its own exception handler. */
int  thread_exc_depth(void);
void thread_set_exc_depth(int d);

/* Each thread has a console it prints to and reads keys from (its window,
   in the desktop), and a current folder. New threads start with their
   creator's. NULL / 0 mean the main console / the top folder. */
void    *thread_console(void);
void     thread_set_console(void *console);
uint32_t thread_cwd(void);
/* (Ed9 V3.1) Is this thread's shell running commands nobody typed? Set
   while a script, the startup script, a preset or a program-requested
   command runs; such a shell may not change protected places or trust. */
bool     thread_unattended(void);
void     thread_set_unattended(bool on);
void     thread_set_cwd(uint32_t folder);
void     thread_reset_all_cwd(void);                 /* after a format */
bool     thread_cwd_in_use(uint32_t folder);         /* someone is "in" it */
size_t   thread_count_on_console(const void *console);   /* alive ones */
void     thread_kill_console(const void *console);   /* stop all its threads */
bool     thread_alive(int id);
bool     thread_waiting_on(int id, const void *obj);
void     thread_set_name(const char *name);

/* A copy of each thread's details; returns how many. */
size_t thread_list(struct thread_info *out, size_t max);

/* ---------- Locks ----------
   A mutex lets one thread at a time into a piece of code (e.g. the
   filesystem). The same thread may lock it again inside; it's free once
   unlocked as many times. Others wanting it wait without using the CPU. */
struct mutex { volatile int owner; volatile int depth; };
#define MUTEX_INIT { 0, 0 }
void mutex_lock(struct mutex *m);
void mutex_unlock(struct mutex *m);

/* Short critical sections: interrupts off, then back as they were. */
static inline uint64_t irq_save(void) {
    uint64_t f;
    __asm__ volatile ("pushfq; pop %0; cli" : "=r"(f) :: "memory");
    return f;
}
static inline void irq_restore(uint64_t f) {
    __asm__ volatile ("push %0; popfq" :: "r"(f) : "memory", "cc");
}

/* Programs (process.c): the running thread switches to page tables of
   its own (0: back to the kernel's). They stay with the thread. */
void     thread_set_address_space(uint64_t cr3);
void     thread_set_gs_base(uint64_t base);     /* (Ed9 V2) for a Windows program's thread */
uint64_t thread_kernel_cr3(void);

/* For isr.c: called at the end of each interrupt; returns the registers
   of the thread to continue with (often the same one). */
struct registers *thread_schedule(struct registers *r, bool timer_tick);
#define THREAD_YIELD_VECTOR 48

#endif
