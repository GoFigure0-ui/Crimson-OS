/* thread.c — threads and the scheduler.

   How a switch works: every interrupt saves the running code's registers
   on its stack (isr_common in interrupts.s) as a struct registers, calls
   isr_handler(), and restores registers from whatever that returns. If we
   return a *different* thread's saved registers, the "return from
   interrupt" lands in that thread instead, exactly where it was stopped.
   A new thread gets a made-up set of saved registers on its new stack,
   as if it had been interrupted just before thread_start().

   Threads switch on the timer tick (100 times a second, round-robin among
   the ready ones), when one waits, sleeps or yields (a software interrupt,
   int 48), and right after an interrupt wakes a waiting thread. */

#include "thread.h"
#include "pmm.h"
#include "timer.h"
#include "string.h"
#include "gdt.h"

struct thread {
    enum thread_state state;
    int      id;
    char     name[THREAD_NAME_MAX];
    struct registers *regs;       /* saved registers while not running */
    uint32_t stack;               /* its stack's pages (0: the boot stack) */
    uint32_t wake_at;             /* sleeping/waiting: tick to wake at */
    const void *wait_on;          /* waiting: what for */
    uint32_t cpu_ticks, started;
    int      locks_held;
    bool     kill_pending;
    bool     system;              /* part of Crimson OS (desktop, Monitor): can't be stopped */
    void    *console;             /* where it prints (NULL: the main console) */
    uint32_t cwd;                 /* current folder (0: the top) */
    bool     unattended;          /* (Ed9 V3.1) its shell runs commands nobody typed (a script, startup, a program's request) */
    /* The SSE (floating-point) registers while not running, saved with
       FXSAVE. Only the AI (llm.c) uses them; the rest of the kernel is
       built without floating point. */
    uint8_t  fpu[512] __attribute__((aligned(16)));
    uint64_t cr3;                 /* its page tables (0: the kernel's, shared by all kernel threads) */
    uint64_t gs_base;             /* (Ed9 V2) where gs: points for its program (a Windows thread block), or 0 */
    int      exc_depth;           /* (Ed9 V9) a fault handed to its program's handler, not yet resumed */
};

#define MSR_GS_BASE 0xC0000101u
static void write_gs_base(uint64_t v) {
    __asm__ volatile ("wrmsr" :: "c"(MSR_GS_BASE), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

static struct thread threads[THREAD_MAX];
static int  current = 0;          /* index of the running thread */
static int  idle = -1;
static int  next_id = 1;
static bool running = false;
static volatile bool need_resched = false;
static uint8_t fpu_clean[512] __attribute__((aligned(16)));   /* what a new thread starts with */
static uint64_t kernel_cr3;      /* the kernel's page tables, set up in boot.s */
extern char stack_top[];         /* the boot stack's top (boot.s): thread 1's stack */

uint64_t thread_kernel_cr3(void) { return kernel_cr3; }

static uint64_t cr3_of(const struct thread *t) { return t->cr3 ? t->cr3 : kernel_cr3; }

/* (Ed9 V2) The running thread's gs: base (process.c checks the address). */
void thread_set_gs_base(uint64_t base) {
    uint64_t f = irq_save();
    threads[current].gs_base = base;
    write_gs_base(base);
    irq_restore(f);
}

void thread_set_address_space(uint64_t cr3) {
    uint64_t f = irq_save();
    threads[current].cr3 = cr3;
    __asm__ volatile ("mov %0, %%cr3" :: "r"(cr3_of(&threads[current])) : "memory");
    irq_restore(f);
}

#define STACK_PAGES (THREAD_STACK / PAGE_SIZE)

bool threads_running(void) { return running; }
int  thread_id(void) { return running ? threads[current].id : 1; }

static void copy_name(char *dst, const char *src) {
    size_t i = 0;
    for (; src && src[i] && i < THREAD_NAME_MAX - 1; i++) dst[i] = src[i];
    dst[i] = '\0';
}

/* ---------- Starting and ending ---------- */
static void thread_start(void (*fn)(void *), void *arg) {
    fn(arg);
    thread_exit();
}

static void idle_loop(void *arg) {
    (void)arg;
    for (;;) __asm__ volatile ("sti; hlt");   /* sleep until the next interrupt */
}

int thread_create(const char *name, void (*fn)(void *), void *arg) {
    uint32_t stack = pmm_alloc_pages(STACK_PAGES);
    if (!stack) return -1;

    uint64_t f = irq_save();
    int slot = -1;
    for (int i = 0; i < THREAD_MAX; i++) if (threads[i].state == T_FREE) { slot = i; break; }
    if (slot < 0) { irq_restore(f); pmm_free_pages(stack, STACK_PAGES); return -1; }

    struct thread *t = &threads[slot];
    memset(t, 0, sizeof *t);
    t->id = next_id++;
    copy_name(t->name, name);
    t->stack = stack;
    memcpy(t->fpu, fpu_clean, sizeof fpu_clean);
    t->started = timer_ticks();
    if (running) {                            /* inherit the creator's window and folder */
        t->console = threads[current].console;
        t->cwd = threads[current].cwd;
        t->unattended = threads[current].unattended;   /* (Ed9 V3.1) "bg" inside a script stays unattended */
    }

    /* The made-up interrupted state, near the top of the new stack. */
    uint8_t *top = (uint8_t *)(uintptr_t)(stack + THREAD_STACK);
    struct registers *r = (struct registers *)(top - 64 - sizeof(struct registers));
    memset(r, 0, sizeof *r);
    r->rip    = (uint64_t)(uintptr_t)thread_start;
    r->cs     = 0x08;                         /* kernel code */
    r->rflags = 0x202;                        /* interrupts on */
    r->rsp    = (uint64_t)(uintptr_t)top - 8; /* as if thread_start had just been called */
    r->ss     = 0x10;
    r->rdi    = (uint64_t)(uintptr_t)fn;      /* thread_start's two arguments */
    r->rsi    = (uint64_t)(uintptr_t)arg;
    t->regs = r;
    t->state = T_READY;
    int id = t->id;
    irq_restore(f);
    return id;
}

/* Switches on SSE, which the CPU starts with off: CR0.EM off (no
   emulation), CR0.MP on, CR4.OSFXSR (we save the registers with FXSAVE)
   and CR4.OSXMMEXCPT (report SSE errors as exception 19 — though with all
   of them masked, as below, none are raised). */
static void sse_init(void) {
    uint64_t cr0, cr4;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    cr0 = (cr0 & ~(1ull << 2)) | (1ull << 1);
    __asm__ volatile ("mov %0, %%cr0" :: "r"(cr0));
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ull << 9) | (1ull << 10);
    __asm__ volatile ("mov %0, %%cr4" :: "r"(cr4));
    uint32_t mxcsr = 0x1F80;                  /* all SSE exceptions masked, round to nearest */
    __asm__ volatile ("fninit; ldmxcsr %0" :: "m"(mxcsr));
    __asm__ volatile ("fxsave %0" : "=m"(fpu_clean));
}

void thread_init(void) {
    sse_init();
    __asm__ volatile ("mov %%cr3, %0" : "=r"(kernel_cr3));
    memset(threads, 0, sizeof threads);
    struct thread *main = &threads[0];
    main->state = T_RUNNING;
    main->id = next_id++;                     /* 1 */
    copy_name(main->name, "shell");
    main->started = timer_ticks();
    current = 0;
    int id = thread_create("idle", idle_loop, NULL);
    for (int i = 0; i < THREAD_MAX; i++) if (threads[i].id == id) idle = i;
    running = idle >= 0;
}

void thread_exit(void) {
    __asm__ volatile ("cli");
    threads[current].state = T_DEAD;
    need_resched = true;
    for (;;) __asm__ volatile ("int $48");    /* never comes back */
}

static bool alive(const struct thread *t) {
    return t->state != T_FREE && t->state != T_DEAD;
}

void    *thread_console(void)         { return running ? threads[current].console : NULL; }
void     thread_set_console(void *c)  { threads[current].console = c; }
uint32_t thread_cwd(void)             { return threads[current].cwd; }
bool thread_unattended(void)         { return threads[current].unattended; }
void thread_set_unattended(bool on)  { threads[current].unattended = on; }
void     thread_set_cwd(uint32_t d)   { threads[current].cwd = d; }
void     thread_set_name(const char *n) { copy_name(threads[current].name, n); }

void thread_reset_all_cwd(void) {
    for (int i = 0; i < THREAD_MAX; i++) threads[i].cwd = 0;
}

bool thread_cwd_in_use(uint32_t d) {
    for (int i = 0; i < THREAD_MAX; i++) if (alive(&threads[i]) && threads[i].cwd == d) return true;
    return false;
}

size_t thread_count_on_console(const void *c) {
    size_t n = 0;
    uint64_t f = irq_save();
    for (int i = 0; i < THREAD_MAX; i++) if (alive(&threads[i]) && threads[i].console == c) n++;
    irq_restore(f);
    return n;
}

bool thread_alive(int id) {
    for (int i = 0; i < THREAD_MAX; i++) if (threads[i].id == id && alive(&threads[i])) return true;
    return false;
}

bool thread_waiting_on(int id, const void *obj) {
    for (int i = 0; i < THREAD_MAX; i++)
        if (threads[i].id == id && threads[i].state == T_WAITING && threads[i].wait_on == obj) return true;
    return false;
}

void thread_protect(void) { threads[current].system = true; }
int  thread_exc_depth(void)       { return threads[current].exc_depth; }
void thread_set_exc_depth(int d)  { threads[current].exc_depth = d; }

void thread_kill_console(const void *c) {
    for (int i = 0; i < THREAD_MAX; i++)
        if (alive(&threads[i]) && threads[i].console == c && i != current) thread_kill(threads[i].id);
}

bool thread_kill(int id) {
    if (id <= 1) return false;
    uint64_t f = irq_save();
    bool ok = false;
    for (int i = 0; i < THREAD_MAX; i++) {
        struct thread *t = &threads[i];
        if (t->state == T_FREE || t->state == T_DEAD || t->id != id || i == idle || i == current || t->system) continue;
        if (t->locks_held > 0) t->kill_pending = true;   /* stops when it unlocks */
        else t->state = T_DEAD;
        ok = true;
    }
    irq_restore(f);
    return ok;
}

/* ---------- Taking turns ---------- */
void thread_yield(void) {
    if (!running) return;
    uint64_t f = irq_save();
    need_resched = true;
    __asm__ volatile ("int $48");
    irq_restore(f);
}

void thread_sleep_ticks(uint32_t ticks) {
    if (!running) {
        uint32_t start = timer_ticks();
        while (timer_ticks() - start < ticks) __asm__ volatile ("sti; hlt");
        return;
    }
    uint64_t f = irq_save();
    threads[current].wake_at = timer_ticks() + (ticks ? ticks : 1);
    threads[current].state = T_SLEEPING;
    __asm__ volatile ("int $48");
    irq_restore(f);
}

void thread_wait(const void *obj, uint32_t timeout) {
    uint64_t f = irq_save();
    if (!running) {                           /* before threads: just wait for an interrupt */
        __asm__ volatile ("sti; hlt; cli");
    } else {
        struct thread *t = &threads[current];
        t->wait_on = obj;
        t->wake_at = timer_ticks() + (timeout ? timeout : 0x7FFFFFFF);
        t->state = T_WAITING;
        __asm__ volatile ("int $48");
        t->wait_on = NULL;
    }
    irq_restore(f);
}

void thread_wake(const void *obj) {
    if (!running) return;
    uint64_t f = irq_save();
    for (int i = 0; i < THREAD_MAX; i++)
        if (threads[i].state == T_WAITING && threads[i].wait_on == obj) {
            threads[i].state = T_READY;
            need_resched = true;
        }
    irq_restore(f);
}

/* Runs with interrupts off, at the end of every interrupt. */
struct registers *thread_schedule(struct registers *r, bool tick) {
    if (!running) return r;
    struct thread *cur = &threads[current];
    uint32_t now = timer_ticks();

    if (tick) {
        cur->cpu_ticks++;
        for (int i = 0; i < THREAD_MAX; i++) {
            struct thread *t = &threads[i];
            if ((t->state == T_SLEEPING || t->state == T_WAITING) && (int32_t)(now - t->wake_at) >= 0)
                t->state = T_READY;
        }
    }
    if (!tick && !need_resched && cur->state == T_RUNNING) return r;
    need_resched = false;

    cur->regs = r;
    if (cur->state == T_RUNNING) cur->state = T_READY;

    /* The next ready thread after this one (the idle thread only if
       nothing else is ready); this one again if it's the only one. */
    int next = -1;
    for (int k = 1; k <= THREAD_MAX; k++) {
        int i = (current + k) % THREAD_MAX;
        if (i != idle && threads[i].state == T_READY) { next = i; break; }
    }
    if (next < 0) next = idle;

    /* Give back the stacks of threads that have ended (not the one we're
       still standing on: that's done on a later switch). */
    for (int i = 0; i < THREAD_MAX; i++) {
        struct thread *t = &threads[i];
        if (t->state == T_DEAD && i != current) {
            if (t->stack) pmm_free_pages(t->stack, STACK_PAGES);
            t->state = T_FREE;
        }
    }

    if (next != current) {                    /* swap the SSE registers too */
        __asm__ volatile ("fxsave %0"  : "=m"(threads[current].fpu));
        __asm__ volatile ("fxrstor %0" :: "m"(threads[next].fpu));
        /* A program's thread has page tables of its own. */
        if (cr3_of(&threads[next]) != cr3_of(&threads[current]))
            __asm__ volatile ("mov %0, %%cr3" :: "r"(cr3_of(&threads[next])) : "memory");
        /* If it's interrupted while running a program, the CPU switches to
           the top of the thread's own stack. */
        gdt_set_kernel_stack(threads[next].stack ? (uint64_t)threads[next].stack + THREAD_STACK
                                                 : (uint64_t)(uintptr_t)stack_top);
        /* (Ed9 V2) Each thread's own gs: (one program never sees another's). */
        write_gs_base(threads[next].gs_base);
    }
    current = next;
    threads[next].state = T_RUNNING;
    return threads[next].regs;
}

size_t thread_list(struct thread_info *out, size_t max) {
    size_t n = 0;
    uint64_t f = irq_save();
    for (int i = 0; i < THREAD_MAX && n < max; i++) {
        struct thread *t = &threads[i];
        if (t->state == T_FREE) continue;
        out[n].id = t->id;
        memcpy(out[n].name, t->name, THREAD_NAME_MAX);
        out[n].state = t->state;
        out[n].cpu_ticks = t->cpu_ticks;
        out[n].started = t->started;
        n++;
    }
    irq_restore(f);
    return n;
}

/* ---------- Mutexes ---------- */
void mutex_lock(struct mutex *m) {
    uint64_t f = irq_save();
    int me = thread_id();
    while (m->owner && m->owner != me) thread_wait(m, 50);
    if (m->owner != me) {
        m->owner = me;
        m->depth = 0;
        if (running) threads[current].locks_held++;
    }
    m->depth++;
    irq_restore(f);
}

void mutex_unlock(struct mutex *m) {
    uint64_t f = irq_save();
    if (m->owner == thread_id() && --m->depth == 0) {
        m->owner = 0;
        thread_wake(m);
        if (running) {
            struct thread *t = &threads[current];
            if (--t->locks_held == 0 && t->kill_pending) thread_exit();
        }
    }
    irq_restore(f);
}
