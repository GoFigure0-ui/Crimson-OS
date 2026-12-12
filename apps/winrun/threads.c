/* threads.c — Windows programs' threads and waits (Ed9 V8): CreateThread
   and friends, critical sections, slim reader/writer locks, condition
   variables, events, mutexes, semaphores, and WaitForSingleObject /
   WaitForMultipleObjects. Written for Crimson from what the functions
   are documented to do.

   Each Windows thread is a Crimson thread of the program (thread_create_raw
   in libmyos), with its own stack (reserved memory that grows as it's
   used), its own thread block (TEB: last error, errno, TlsAlloc slots)
   and its own copy of the program's thread-local variables.

   Waiting: every thread, event, mutex and semaphore lives under one lock
   (`sync`). Whenever any of them changes, the generation word `sync_gen`
   goes up and waiters are woken; each looks again at what it's waiting
   for. Simple, and it makes waiting for several things at once easy. */
#include "win.h"

struct lock win_lock = LOCK_INIT;
void win_pthread_keys_end(void);

#define ERROR_ACCESS_DENIED     5
#define ERROR_INVALID_HANDLE    6
#define ERROR_NOT_ENOUGH_MEMORY 8
#define ERROR_NOT_SUPPORTED     50
#define ERROR_INVALID_PARAMETER 87
#define ERROR_MAX_THRDS_REACHED 164
#define ERROR_ALREADY_EXISTS    183
#define ERROR_NOT_OWNER         288
#define ERROR_TOO_MANY_POSTS    298
#define ERROR_TIMEOUT           1460
#define WAIT_OBJECT_0  0u
#define WAIT_TIMEOUT   0x102u
#define WAIT_FAILED    0xFFFFFFFFu
#define INFINITE       0xFFFFFFFFu
#define STILL_ACTIVE   259
#define CREATE_SUSPENDED 0x4
#define STACK_SIZE_PARAM_IS_A_RESERVATION 0x10000
#define FOREVER 0xFFFFFFFFul

enum { OB_THREAD = 1, OB_EVENT, OB_MUTEX, OB_SEM };

struct wthread {
    long ktid;                       /* Crimson's id for it */
    DWORD id;                        /* Windows' (GetCurrentThreadId) */
    volatile DWORD done;
    DWORD exit_code;
    BYTE *teb;
    u64 stack, stack_size;           /* its stack reservation (0: the main thread's) */
    void *tls_block; u64 *tls_array; /* its copy of the thread-local variables */
    void *fn, *arg;
    int beginthread;                 /* started by _beginthread: void fn(void *); its handle closes itself */
    HANDLE self_handle;
    volatile unsigned suspend;       /* CreateThread(CREATE_SUSPENDED) until ResumeThread */
    struct wthread *next;            /* every thread, for TlsAlloc and mutex clean-up */
    void *pt;                        /* started by pthread_create: where its result goes */
};

struct wobj {
    int kind, refs;                  /* refs: handles, plus 1 while a thread runs */
    char name[64];                   /* named objects can be opened again by name */
    struct wthread *t;
    int manual, state;               /* event */
    DWORD owner; int count;          /* mutex: owner's id, times taken */
    long sem, sem_max;               /* semaphore */
    struct wobj *zombie_next;
};

#define MAX_OBJS 1024
#define OBJ_BASE 0x1000              /* handles 0x1000, 0x1004, ... (files are below) */
static struct wobj *objs[MAX_OBJS];
static struct lock sync = LOCK_INIT;
static volatile unsigned sync_gen;
static struct wthread *all_threads;
static struct wobj *zombies;         /* threads ended and closed: memory to give back */

static void changed(void) { __sync_fetch_and_add(&sync_gen, 1); }
static void wake_all(void) { wake_addr(&sync_gen); }

static void *zalloc(u64 n) {
    BYTE *p = malloc((long)n);
    if (p) for (u64 i = 0; i < n; i++) p[i] = 0;
    return p;
}

DWORD win_thread_id(void) { BYTE *t = cur_teb(); return t ? *(DWORD *)(t + TEB_THREAD_ID) : 0; }
/* The running thread's object (kept in its thread block). */
static struct wobj *cur_obj(void) { BYTE *t = cur_teb(); return t ? (struct wobj *)*(u64 *)(t + TEB_WTHREAD) : 0; }
static DWORD id_for(long ktid) { return 0x2000 + 4 * (DWORD)ktid; }

/* ---------- Handles ---------- */
static HANDLE add_handle(struct wobj *o) {          /* (sync held) */
    for (int i = 0; i < MAX_OBJS; i++)
        if (!objs[i]) { objs[i] = o; o->refs++; return (HANDLE)(u64)(OBJ_BASE + 4 * i); }
    return 0;
}
static int index_of(HANDLE h) {
    u64 v = (u64)h;
    if (v < OBJ_BASE || (v - OBJ_BASE) % 4 || (v - OBJ_BASE) / 4 >= MAX_OBJS) return -1;
    return (int)((v - OBJ_BASE) / 4);
}
static struct wobj *obj_of(HANDLE h) {               /* (sync held) */
    int i = index_of(h);
    return i < 0 ? 0 : objs[i];
}

/* Gives back the memory of threads that have ended and have no handles,
   once Crimson says the thread has really stopped (it runs on its stack
   until its very last instruction). */
static void reap(void) {
    lock_take(&sync);
    struct wobj **at = &zombies;
    while (*at) {
        struct wobj *o = *at;
        struct wthread *t = o->t;
        if (thread_join(t->ktid, 0) != 0) { at = &o->zombie_next; continue; }
        *at = o->zombie_next;
        for (struct wthread **l = &all_threads; *l; l = &(*l)->next) if (*l == t) { *l = t->next; break; }
        if (t->stack) vm_release((unsigned long)t->stack);
        if (t->teb) vm_release((unsigned long)t->teb);
        free(t);
        free(o);
    }
    lock_give(&sync);
}
static void drop(struct wobj *o) {                   /* (sync held) one reference less */
    if (--o->refs > 0) return;
    if (o->kind == OB_THREAD && !o->t->stack) return; /* (the main thread's: never freed) */
    if (o->kind == OB_THREAD) { o->zombie_next = zombies; zombies = o; return; }
    free(o);
}

int win_sync_close(HANDLE h) {
    int i = index_of(h);
    if (i < 0) return 0;
    lock_take(&sync);
    struct wobj *o = objs[i];
    if (o) { objs[i] = 0; drop(o); }
    lock_give(&sync);
    if (!o) { k32_set_last_error(ERROR_INVALID_HANDLE); return -1; }
    reap();
    return 1;
}

/* ---------- Threads ---------- */
static const u64 *tls_callbacks; static int tls_ncallbacks;
static u64 tls_start, tls_end, tls_zero, default_stack = 1u << 20;
static struct wobj *main_obj;

void win_threads_setup(u64 start, u64 end, u64 zero, const u64 *callbacks, int ncallbacks, u64 stack_reserve) {
    tls_start = start; tls_end = end; tls_zero = zero;
    tls_callbacks = callbacks; tls_ncallbacks = ncallbacks;
    if (stack_reserve) default_stack = stack_reserve;
}

/* The main thread gets an object too (GetCurrentThread, DuplicateHandle). */
void win_threads_main(void) {
    struct wthread *t = zalloc(sizeof *t);
    struct wobj *o = zalloc(sizeof *o);
    if (!t || !o) return;
    t->ktid = thread_self();
    t->id = id_for(t->ktid);
    t->teb = win_teb;
    o->kind = OB_THREAD; o->t = t; o->refs = 1;
    main_obj = o;
    t->next = all_threads; all_threads = t;
    *(u64 *)(win_teb + TEB_WTHREAD) = (u64)o;
    *(u64 *)(win_teb + TEB_THREAD_ID) = t->id;
}

void win_threads_clear_slot(int i) {
    lock_take(&sync);
    for (struct wthread *t = all_threads; t; t = t->next)
        if (!t->done && t->teb) *(u64 *)(t->teb + TEB_TLS_SLOTS + 8 * i) = 0;
    lock_give(&sync);
}

typedef void (WINAPI *tls_fn)(void *module, DWORD reason, void *reserved);
static void run_tls_callbacks(DWORD reason) {
    for (int i = 0; i < tls_ncallbacks; i++) ((tls_fn)tls_callbacks[i])(win_image, reason, 0);
}

/* Ends the running thread: its thread-local clean-up (DLL_THREAD_DETACH),
   mutexes it still holds are let go, and anyone waiting for it wakes. */
static __attribute__((noreturn)) void finish(DWORD code) {
    struct wobj *o = cur_obj();
    win_pthread_keys_end();
    run_tls_callbacks(3);
    lock_take(&sync);
    DWORD me = win_thread_id();
    for (int i = 0; i < MAX_OBJS; i++)
        if (objs[i] && objs[i]->kind == OB_MUTEX && objs[i]->owner == me) { objs[i]->owner = 0; objs[i]->count = 0; }
    HANDLE auto_close = 0;
    if (o) {
        struct wthread *t = o->t;
        t->exit_code = code;
        t->done = 1;
        if (t->beginthread) auto_close = t->self_handle;
        if (t->tls_block) { free(t->tls_block); free(t->tls_array); t->tls_block = 0; t->tls_array = 0; }
        if (t->stack) drop(o);                       /* (its running reference) */
    }
    changed();
    lock_give(&sync);
    wake_all();
    if (auto_close) win_sync_close(auto_close);
    thread_end((int)code);
}

/* A new thread starts here (Crimson's calling convention: the object in rdi). */
static void thread_entry(struct wobj *o) {
    struct wthread *t = o->t;
    win_set_teb(t->teb);
    *(u64 *)(t->teb + TEB_THREAD_ID) = id_for(thread_self());
    for (;;) {                                       /* CREATE_SUSPENDED: until ResumeThread */
        unsigned s = t->suspend;
        if (!s) break;
        wait_addr(&t->suspend, s, FOREVER);
    }
    run_tls_callbacks(2);                            /* DLL_THREAD_ATTACH */
    DWORD code = 0;
    if (t->beginthread) ((void (WINAPI *)(void *))t->fn)(t->arg);
    else code = ((DWORD (WINAPI *)(void *))t->fn)(t->arg);
    finish(code);
}

static HANDLE start_thread(u64 stack, void *fn, void *arg, DWORD flags, DWORD *tid, int beginthread) {
    reap();
    if (!fn) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    u64 reserve = (flags & STACK_SIZE_PARAM_IS_A_RESERVATION) && stack ? stack : default_stack;
    if (!(flags & STACK_SIZE_PARAM_IS_A_RESERVATION) && stack > reserve) reserve = stack;
    if (reserve < (64u << 10)) reserve = 64u << 10;
    if (reserve > (256ull << 20)) reserve = 256ull << 20;
    reserve = (reserve + 0xFFFF) & ~(u64)0xFFFF;
    struct wthread *t = zalloc(sizeof *t);
    struct wobj *o = zalloc(sizeof *o);
    long base = vm_alloc(0, reserve, VM_RESERVE | VM_STACK_REGION, VM_READ_WRITE);
    long teb = vm_alloc(0, TEB_SIZE, VM_RESERVE | VM_COMMIT, VM_READ_WRITE);
    if (!t || !o || base < 0 || teb < 0 ||
        vm_alloc((unsigned long)base + reserve - (64u << 10), 64u << 10, VM_COMMIT, VM_READ_WRITE) < 0) goto nomem;
    t->stack = (u64)base; t->stack_size = reserve; t->teb = (BYTE *)teb;
    t->fn = fn; t->arg = arg; t->beginthread = beginthread;
    t->suspend = (flags & CREATE_SUSPENDED) ? 1 : 0;
    BYTE *b = t->teb;
    *(u64 *)(b + TEB_EXCEPTION_LIST) = (u64)-1;
    *(u64 *)(b + TEB_STACK_BASE) = (u64)base + reserve;
    *(u64 *)(b + TEB_STACK_LIMIT) = (u64)base + reserve - (64u << 10);
    *(u64 *)(b + TEB_DEALLOCATION_STACK) = (u64)base;
    *(u64 *)(b + TEB_SELF) = (u64)b;
    *(u64 *)(b + TEB_PROCESS_ID) = 0x1004;
    *(u64 *)(b + TEB_PEB) = (u64)win_peb;
    *(u64 *)(b + TEB_WTHREAD) = (u64)o;
    if (tls_end > tls_start || tls_zero) {           /* its own thread-local variables */
        t->tls_block = malloc((long)(tls_end - tls_start + tls_zero + 16));
        t->tls_array = zalloc(8 * 8);
        if (!t->tls_block || !t->tls_array) goto nomem;
        BYTE *blk = t->tls_block;
        for (u64 i = 0; i < tls_end - tls_start; i++) blk[i] = ((const BYTE *)tls_start)[i];
        for (u64 i = 0; i < tls_zero; i++) blk[tls_end - tls_start + i] = 0;
        t->tls_array[0] = (u64)blk;
        *(u64 *)(b + TEB_TLS_POINTER) = (u64)t->tls_array;
    }
    o->kind = OB_THREAD; o->t = t;
    o->refs = 1;                                     /* (while it runs) */
    lock_take(&sync);
    HANDLE h = add_handle(o);
    if (h) { t->next = all_threads; all_threads = t; }
    lock_give(&sync);
    if (!h) { k32_set_last_error(ERROR_NOT_ENOUGH_MEMORY); goto fail; }
    t->self_handle = h;
    long ktid = thread_create_raw((void *)thread_entry, (u64)base + reserve, o);
    if (ktid < 0) {
        lock_take(&sync);
        objs[index_of(h)] = 0;
        for (struct wthread **l = &all_threads; *l; l = &(*l)->next) if (*l == t) { *l = t->next; break; }
        lock_give(&sync);
        k32_set_last_error(ktid == -3 ? ERROR_MAX_THRDS_REACHED : ERROR_NOT_ENOUGH_MEMORY);
        goto fail;
    }
    t->ktid = ktid;
    t->id = id_for(ktid);
    *(u64 *)(b + TEB_THREAD_ID) = t->id;
    if (tid) *tid = t->id;
    return h;
nomem:
    k32_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
fail:
    if (t) { free(t->tls_block); free(t->tls_array); }
    if (base >= 0) vm_release((unsigned long)base);
    if (teb >= 0) vm_release((unsigned long)teb);
    free(t); free(o);
    return 0;
}

static WINAPI HANDLE CreateThread(void *sec, u64 stack, void *fn, void *arg, DWORD flags, DWORD *tid) {
    (void)sec;
    return start_thread(stack, fn, arg, flags, tid, 0);
}
static WINAPI HANDLE CreateRemoteThread(HANDLE proc, void *sec, u64 stack, void *fn, void *arg, DWORD flags, DWORD *tid) {
    if (proc != (HANDLE)-1) { k32_set_last_error(ERROR_ACCESS_DENIED); return 0; }
    return CreateThread(sec, stack, fn, arg, flags, tid);
}
static WINAPI __attribute__((noreturn)) void ExitThread(DWORD code) { finish(code); }
static WINAPI BOOL TerminateThread(HANDLE h, DWORD code) {
    (void)h; (void)code;                             /* (stopping another thread mid-way isn't offered) */
    k32_set_last_error(ERROR_ACCESS_DENIED);
    return 0;
}

/* A thread handle, or the pseudo-handle GetCurrentThread() gives (-2). */
static struct wthread *thread_of(HANDLE h) {
    if (h == (HANDLE)-2) return cur_obj() ? cur_obj()->t : 0;
    lock_take(&sync);
    struct wobj *o = obj_of(h);
    lock_give(&sync);
    return o && o->kind == OB_THREAD ? o->t : 0;
}
static WINAPI HANDLE GetCurrentThread(void) { return (HANDLE)-2; }
static WINAPI DWORD GetCurrentThreadId(void) { return win_thread_id(); }
static WINAPI DWORD GetThreadId(HANDLE h) {
    struct wthread *t = thread_of(h);
    if (!t) { k32_set_last_error(ERROR_INVALID_HANDLE); return 0; }
    return t->id;
}
static WINAPI BOOL GetExitCodeThread(HANDLE h, DWORD *code) {
    struct wthread *t = thread_of(h);
    if (!t || !code) { k32_set_last_error(ERROR_INVALID_HANDLE); return 0; }
    *code = t->done ? t->exit_code : STILL_ACTIVE;
    return 1;
}
static WINAPI DWORD ResumeThread(HANDLE h) {
    struct wthread *t = thread_of(h);
    if (!t) { k32_set_last_error(ERROR_INVALID_HANDLE); return 0xFFFFFFFFu; }
    lock_take(&sync);
    DWORD prev = t->suspend;
    if (prev) t->suspend--;
    lock_give(&sync);
    if (prev == 1) wake_addr(&t->suspend);
    return prev;
}
static WINAPI DWORD SuspendThread(HANDLE h) {
    (void)h;                                         /* (pausing a thread from outside isn't offered) */
    k32_set_last_error(ERROR_ACCESS_DENIED);
    return 0xFFFFFFFFu;
}
static WINAPI BOOL SetThreadPriority(HANDLE h, int prio) { (void)h; (void)prio; return 1; }   /* (all threads are equal on Crimson) */
static WINAPI int GetThreadPriority(HANDLE h) { (void)h; return 0; }
static WINAPI BOOL SetThreadPriorityBoost(HANDLE h, BOOL off) { (void)h; (void)off; return 1; }
static WINAPI u64 SetThreadAffinityMask(HANDLE h, u64 mask) { (void)h; (void)mask; return 1; }
static WINAPI BOOL SwitchToThread(void) { sleep_ms(0); return 1; }
static WINAPI DWORD SleepEx(DWORD ms, BOOL alertable) { (void)alertable; sleep_ms(ms == INFINITE ? 0x7FFFFFFF : ms); return 0; }

/* The C runtime's thread functions. */
static WINAPI u64 beginthreadex(void *sec, unsigned stack, void *fn, void *arg, unsigned flags, unsigned *tid) {
    HANDLE h = CreateThread(sec, stack, fn, arg, flags, (DWORD *)tid);
    if (!h) errno_ = 11;                             /* EAGAIN */
    return (u64)h;
}
static WINAPI u64 beginthread(void *fn, unsigned stack, void *arg) {
    HANDLE h = start_thread(stack, fn, arg, 0, 0, 1);
    if (!h) { errno_ = 11; return (u64)-1; }
    return (u64)h;
}
static WINAPI __attribute__((noreturn)) void endthreadex(unsigned code) { finish(code); }
static WINAPI __attribute__((noreturn)) void endthread(void) { finish(0); }

/* ---------- Events, mutexes and semaphores ---------- */
static void narrow(char *out, const void *name, int wide) {
    int n = 0;
    if (name) {
        if (wide) { const WORD *w = name; while (w[n] && n < 63) { out[n] = (char)(w[n] < 128 ? w[n] : '?'); n++; } }
        else { const char *a = name; while (a[n] && n < 63) { out[n] = a[n]; n++; } }
    }
    out[n] = 0;
}
/* A new object, or (for a name already used, of the same kind) a new
   handle to the existing one, with ERROR_ALREADY_EXISTS. */
static HANDLE create(int kind, const void *name, int wide, struct wobj *init) {
    char nm[64];
    narrow(nm, name, wide);
    lock_take(&sync);
    if (nm[0])
        for (int i = 0; i < MAX_OBJS; i++)
            if (objs[i] && objs[i]->name[0] && objs[i]->kind != OB_THREAD) {
                const char *a = objs[i]->name, *b = nm;
                while (*a && *a == *b) { a++; b++; }
                if (*a || *b) continue;
                if (objs[i]->kind != kind) { lock_give(&sync); k32_set_last_error(ERROR_INVALID_HANDLE); return 0; }
                HANDLE h = add_handle(objs[i]);
                lock_give(&sync);
                k32_set_last_error(h ? ERROR_ALREADY_EXISTS : ERROR_NOT_ENOUGH_MEMORY);
                return h;
            }
    struct wobj *o = zalloc(sizeof *o);
    HANDLE h = 0;
    if (o) {
        *o = *init;
        o->kind = kind; o->refs = 0;
        for (int i = 0; i < 64; i++) o->name[i] = nm[i];
        h = add_handle(o);
        if (!h) free(o);
    }
    lock_give(&sync);
    k32_set_last_error(h ? 0 : ERROR_NOT_ENOUGH_MEMORY);
    return h;
}
static HANDLE open_named(int kind, const void *name, int wide) {
    char nm[64];
    narrow(nm, name, wide);
    lock_take(&sync);
    for (int i = 0; nm[0] && i < MAX_OBJS; i++)
        if (objs[i] && objs[i]->kind == kind) {
            const char *a = objs[i]->name, *b = nm;
            while (*a && *a == *b) { a++; b++; }
            if (*a || *b) continue;
            HANDLE h = add_handle(objs[i]);
            lock_give(&sync);
            return h;
        }
    lock_give(&sync);
    k32_set_last_error(2);                           /* ERROR_FILE_NOT_FOUND */
    return 0;
}

static HANDLE new_event(const void *name, int wide, BOOL manual, BOOL initial) {
    struct wobj init = { 0 };
    init.manual = manual != 0; init.state = initial != 0;
    return create(OB_EVENT, name, wide, &init);
}
static WINAPI HANDLE CreateEventA(void *sec, BOOL manual, BOOL initial, const char *name) { (void)sec; return new_event(name, 0, manual, initial); }
static WINAPI HANDLE CreateEventW(void *sec, BOOL manual, BOOL initial, const WORD *name) { (void)sec; return new_event(name, 1, manual, initial); }
static WINAPI HANDLE CreateEventExA(void *sec, const char *name, DWORD flags, DWORD access) { (void)sec; (void)access; return new_event(name, 0, flags & 1, flags & 2); }
static WINAPI HANDLE CreateEventExW(void *sec, const WORD *name, DWORD flags, DWORD access) { (void)sec; (void)access; return new_event(name, 1, flags & 1, flags & 2); }
static WINAPI HANDLE OpenEventA(DWORD access, BOOL inherit, const char *name) { (void)access; (void)inherit; return open_named(OB_EVENT, name, 0); }
static WINAPI HANDLE OpenEventW(DWORD access, BOOL inherit, const WORD *name) { (void)access; (void)inherit; return open_named(OB_EVENT, name, 1); }

static BOOL set_event(HANDLE h, int state) {
    lock_take(&sync);
    struct wobj *o = obj_of(h);
    if (!o || o->kind != OB_EVENT) { lock_give(&sync); k32_set_last_error(ERROR_INVALID_HANDLE); return 0; }
    o->state = state;
    if (state) changed();
    lock_give(&sync);
    if (state) wake_all();
    return 1;
}
static WINAPI BOOL SetEvent(HANDLE h) { return set_event(h, 1); }
static WINAPI BOOL ResetEvent(HANDLE h) { return set_event(h, 0); }
static WINAPI BOOL PulseEvent(HANDLE h) {            /* (approximately: set, let waiters run, reset) */
    if (!set_event(h, 1)) return 0;
    sleep_ms(0);
    return set_event(h, 0);
}

static HANDLE new_mutex(const void *name, int wide, BOOL owned) {
    struct wobj init = { 0 };
    if (owned) { init.owner = win_thread_id(); init.count = 1; }
    return create(OB_MUTEX, name, wide, &init);    /* (an existing one isn't taken just by asking) */
}
static WINAPI HANDLE CreateMutexA(void *sec, BOOL owned, const char *name) { (void)sec; return new_mutex(name, 0, owned); }
static WINAPI HANDLE CreateMutexW(void *sec, BOOL owned, const WORD *name) { (void)sec; return new_mutex(name, 1, owned); }
static WINAPI HANDLE CreateMutexExA(void *sec, const char *name, DWORD flags, DWORD access) { (void)sec; (void)access; return new_mutex(name, 0, flags & 1); }
static WINAPI HANDLE CreateMutexExW(void *sec, const WORD *name, DWORD flags, DWORD access) { (void)sec; (void)access; return new_mutex(name, 1, flags & 1); }
static WINAPI HANDLE OpenMutexA(DWORD access, BOOL inherit, const char *name) { (void)access; (void)inherit; return open_named(OB_MUTEX, name, 0); }
static WINAPI HANDLE OpenMutexW(DWORD access, BOOL inherit, const WORD *name) { (void)access; (void)inherit; return open_named(OB_MUTEX, name, 1); }
static WINAPI BOOL ReleaseMutex(HANDLE h) {
    lock_take(&sync);
    struct wobj *o = obj_of(h);
    if (!o || o->kind != OB_MUTEX) { lock_give(&sync); k32_set_last_error(ERROR_INVALID_HANDLE); return 0; }
    if (o->owner != win_thread_id() || o->count <= 0) { lock_give(&sync); k32_set_last_error(ERROR_NOT_OWNER); return 0; }
    int freed = --o->count == 0;
    if (freed) { o->owner = 0; changed(); }
    lock_give(&sync);
    if (freed) wake_all();
    return 1;
}

static HANDLE new_semaphore(const void *name, int wide, long initial, long max) {
    if (max <= 0 || initial < 0 || initial > max) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    struct wobj init = { 0 };
    init.sem = initial; init.sem_max = max;
    return create(OB_SEM, name, wide, &init);
}
static WINAPI HANDLE CreateSemaphoreA(void *sec, LONG initial, LONG max, const char *name) { (void)sec; return new_semaphore(name, 0, initial, max); }
static WINAPI HANDLE CreateSemaphoreW(void *sec, LONG initial, LONG max, const WORD *name) { (void)sec; return new_semaphore(name, 1, initial, max); }
static WINAPI HANDLE CreateSemaphoreExW(void *sec, LONG initial, LONG max, const WORD *name, DWORD flags, DWORD access) {
    (void)sec; (void)flags; (void)access;
    return new_semaphore(name, 1, initial, max);
}
static WINAPI HANDLE OpenSemaphoreW(DWORD access, BOOL inherit, const WORD *name) { (void)access; (void)inherit; return open_named(OB_SEM, name, 1); }
static WINAPI BOOL ReleaseSemaphore(HANDLE h, LONG n, LONG *prev) {
    lock_take(&sync);
    struct wobj *o = obj_of(h);
    if (!o || o->kind != OB_SEM) { lock_give(&sync); k32_set_last_error(ERROR_INVALID_HANDLE); return 0; }
    if (n <= 0 || o->sem + n > o->sem_max) { lock_give(&sync); k32_set_last_error(ERROR_TOO_MANY_POSTS); return 0; }
    if (prev) *prev = (LONG)o->sem;
    o->sem += n;
    changed();
    lock_give(&sync);
    wake_all();
    return 1;
}

/* ---------- Waiting ---------- */
static int ready(const struct wobj *o, DWORD me) {
    switch (o->kind) {
        case OB_THREAD: return o->t->done != 0;
        case OB_EVENT:  return o->state;
        case OB_MUTEX:  return o->count == 0 || o->owner == me;
        case OB_SEM:    return o->sem > 0;
    }
    return 0;
}
static void take(struct wobj *o, DWORD me) {
    if (o->kind == OB_EVENT && !o->manual) o->state = 0;
    else if (o->kind == OB_MUTEX) { o->owner = me; o->count++; }
    else if (o->kind == OB_SEM) o->sem--;
}

static DWORD wait_for(DWORD n, const HANDLE *hs, BOOL all, DWORD ms) {
    if (!n || n > 64 || !hs) { k32_set_last_error(ERROR_INVALID_PARAMETER); return WAIT_FAILED; }
    DWORD me = win_thread_id();
    long end = uptime_ms() + (ms == INFINITE ? 0 : (long)ms);
    struct wobj *o[64];
    for (;;) {
        lock_take(&sync);
        int got = -1, all_ready = 1;
        for (DWORD i = 0; i < n; i++) {
            int r;
            o[i] = hs[i] == (HANDLE)-2 ? cur_obj() : obj_of(hs[i]);
            if (o[i]) r = ready(o[i], me);
            else if (k32_is_file(hs[i]) || k32_is_console(hs[i])) r = 1;   /* (a file or the console: always "signalled") */
            else {
                lock_give(&sync);
                k32_set_last_error(ERROR_INVALID_HANDLE);
                return WAIT_FAILED;
            }
            if (r) { if (got < 0) got = (int)i; }
            else all_ready = 0;
        }
        if (all ? all_ready : got >= 0) {
            if (all) { for (DWORD i = 0; i < n; i++) if (o[i]) take(o[i], me); }
            else if (o[got]) take(o[got], me);
            changed();                               /* (a semaphore or mutex taken may matter to others) */
            lock_give(&sync);
            return all ? WAIT_OBJECT_0 : WAIT_OBJECT_0 + (DWORD)got;
        }
        unsigned g = sync_gen;
        lock_give(&sync);
        long left = end - uptime_ms();
        if (ms != INFINITE && left <= 0) return WAIT_TIMEOUT;
        wait_addr(&sync_gen, g, ms == INFINITE ? FOREVER : (unsigned long)left);
    }
}
static WINAPI DWORD WaitForSingleObject(HANDLE h, DWORD ms) { return wait_for(1, &h, 0, ms); }
static WINAPI DWORD WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL alertable) { (void)alertable; return wait_for(1, &h, 0, ms); }
static WINAPI DWORD WaitForMultipleObjects(DWORD n, const HANDLE *hs, BOOL all, DWORD ms) { return wait_for(n, hs, all, ms); }
static WINAPI DWORD WaitForMultipleObjectsEx(DWORD n, const HANDLE *hs, BOOL all, DWORD ms, BOOL alertable) { (void)alertable; return wait_for(n, hs, all, ms); }
static WINAPI DWORD SignalObjectAndWait(HANDLE sig, HANDLE h, DWORD ms, BOOL alertable) {
    (void)alertable;
    lock_take(&sync);
    struct wobj *o = obj_of(sig);
    int kind = o ? o->kind : 0;
    lock_give(&sync);
    BOOL ok = kind == OB_EVENT ? SetEvent(sig) : kind == OB_MUTEX ? ReleaseMutex(sig) : kind == OB_SEM ? ReleaseSemaphore(sig, 1, 0) : 0;
    if (!ok) { k32_set_last_error(ERROR_INVALID_HANDLE); return WAIT_FAILED; }
    return wait_for(1, &h, 0, ms);
}

static WINAPI BOOL DuplicateHandle(HANDLE sp, HANDLE src, HANDLE dp, HANDLE *dst, DWORD access, BOOL inherit, DWORD options) {
    (void)access; (void)inherit;
    if (sp != (HANDLE)-1 || dp != (HANDLE)-1 || !dst) { k32_set_last_error(ERROR_ACCESS_DENIED); return 0; }
    lock_take(&sync);
    struct wobj *o = src == (HANDLE)-2 ? cur_obj() : obj_of(src);
    HANDLE h = o ? add_handle(o) : 0;
    lock_give(&sync);
    if (!h) { k32_set_last_error(o ? ERROR_NOT_ENOUGH_MEMORY : ERROR_NOT_SUPPORTED); return 0; }
    *dst = h;
    if (options & 1) win_sync_close(src);           /* DUPLICATE_CLOSE_SOURCE */
    return 1;
}

/* ---------- Critical sections ----------
   Windows' CRITICAL_SECTION (40 bytes). The lock word is kept in its
   LockSemaphore field, which programs never look at; OwningThread and
   RecursionCount mean what they do on Windows. */
struct critical_section { void *debug; LONG lock_count, recursion; HANDLE owner, sem; u64 spin; };
static struct lock *cs_lock(struct critical_section *cs) { return (struct lock *)&cs->sem; }
static WINAPI void InitializeCriticalSection(struct critical_section *cs) {
    BYTE *b = (BYTE *)cs;
    for (unsigned i = 0; i < sizeof *cs; i++) b[i] = 0;
    cs->lock_count = -1;
}
static WINAPI BOOL InitializeCriticalSectionAndSpinCount(struct critical_section *cs, DWORD spin) {
    InitializeCriticalSection(cs); cs->spin = spin; return 1;
}
static WINAPI BOOL InitializeCriticalSectionEx(struct critical_section *cs, DWORD spin, DWORD flags) {
    (void)flags; return InitializeCriticalSectionAndSpinCount(cs, spin);
}
static WINAPI void EnterCriticalSection(struct critical_section *cs) {
    DWORD me = win_thread_id();
    if ((DWORD)(u64)cs->owner == me) { cs->recursion++; return; }
    lock_take(cs_lock(cs));
    cs->owner = (HANDLE)(u64)me;
    cs->recursion = 1;
}
static WINAPI BOOL TryEnterCriticalSection(struct critical_section *cs) {
    DWORD me = win_thread_id();
    if ((DWORD)(u64)cs->owner == me) { cs->recursion++; return 1; }
    if (__sync_val_compare_and_swap(&cs_lock(cs)->v, 0, 1) != 0) return 0;
    cs->owner = (HANDLE)(u64)me;
    cs->recursion = 1;
    return 1;
}
static WINAPI void LeaveCriticalSection(struct critical_section *cs) {
    if (cs->recursion <= 0 || --cs->recursion) return;
    cs->owner = 0;
    lock_give(cs_lock(cs));
}
static WINAPI void DeleteCriticalSection(struct critical_section *cs) { (void)cs; }
static WINAPI DWORD SetCriticalSectionSpinCount(struct critical_section *cs, DWORD spin) {
    DWORD old = (DWORD)cs->spin; cs->spin = spin; return old;
}

/* ---------- Slim reader/writer locks (SRWLOCK, one word) ---------- */
#define SRW_WRITER 0x80000000u
static WINAPI void InitializeSRWLock(volatile unsigned *w) { *w = 0; }
static WINAPI void AcquireSRWLockExclusive(volatile unsigned *w) {
    for (;;) {
        unsigned v = *w;
        if (!v && __sync_val_compare_and_swap(w, 0, SRW_WRITER) == 0) return;
        if (v) wait_addr(w, v, FOREVER);
    }
}
static WINAPI BOOL TryAcquireSRWLockExclusive(volatile unsigned *w) { return __sync_val_compare_and_swap(w, 0, SRW_WRITER) == 0; }
static WINAPI void ReleaseSRWLockExclusive(volatile unsigned *w) { __atomic_store_n(w, 0, __ATOMIC_SEQ_CST); wake_addr(w); }
static WINAPI void AcquireSRWLockShared(volatile unsigned *w) {
    for (;;) {
        unsigned v = *w;
        if (!(v & SRW_WRITER) && __sync_val_compare_and_swap(w, v, v + 1) == v) return;
        if (v & SRW_WRITER) wait_addr(w, v, FOREVER);
    }
}
static WINAPI BOOL TryAcquireSRWLockShared(volatile unsigned *w) {
    unsigned v = *w;
    return !(v & SRW_WRITER) && __sync_val_compare_and_swap(w, v, v + 1) == v;
}
static WINAPI void ReleaseSRWLockShared(volatile unsigned *w) { if (__sync_sub_and_fetch(w, 1) == 0) wake_addr(w); }

/* ---------- Condition variables (one word: a count of wake-ups) ---------- */
static WINAPI void InitializeConditionVariable(volatile unsigned *cv) { *cv = 0; }
static WINAPI void WakeConditionVariable(volatile unsigned *cv) { __sync_fetch_and_add(cv, 1); wake_addr(cv); }
static BOOL cv_result(int r) {
    if (r == 2) { k32_set_last_error(ERROR_TIMEOUT); return 0; }
    return 1;
}
static WINAPI BOOL SleepConditionVariableCS(volatile unsigned *cv, struct critical_section *cs, DWORD ms) {
    unsigned seq = *cv;
    LeaveCriticalSection(cs);
    int r = wait_addr(cv, seq, ms == INFINITE ? FOREVER : ms);
    EnterCriticalSection(cs);
    return cv_result(r);
}
static WINAPI BOOL SleepConditionVariableSRW(volatile unsigned *cv, volatile unsigned *srw, DWORD ms, DWORD flags) {
    unsigned seq = *cv;
    int shared = flags & 1;                          /* CONDITION_VARIABLE_LOCKMODE_SHARED */
    if (shared) ReleaseSRWLockShared(srw); else ReleaseSRWLockExclusive(srw);
    int r = wait_addr(cv, seq, ms == INFINITE ? FOREVER : ms);
    if (shared) AcquireSRWLockShared(srw); else AcquireSRWLockExclusive(srw);
    return cv_result(r);
}

/* ---------- Run once (INIT_ONCE: 0 new, 1 running, 2 done) ---------- */
static WINAPI void InitOnceInitialize(volatile unsigned *once) { *once = 0; }
static WINAPI BOOL InitOnceExecuteOnce(volatile unsigned *once, BOOL (WINAPI *fn)(void *, void *, void **), void *param, void **ctx) {
    for (;;) {
        unsigned v = *once;
        if (v == 2) return 1;
        if (v == 0 && __sync_val_compare_and_swap(once, 0, 1) == 0) {
            BOOL ok = fn((void *)once, param, ctx);
            __atomic_store_n(once, ok ? 2u : 0u, __ATOMIC_SEQ_CST);
            wake_addr(once);
            return ok;
        }
        wait_addr(once, 1, FOREVER);
    }
}

static const struct win_export thread_list[] = {
    { "kernel32", "AcquireSRWLockExclusive",   (void *)AcquireSRWLockExclusive },
    { "kernel32", "AcquireSRWLockShared",      (void *)AcquireSRWLockShared },
    { "kernel32", "CreateEventA",              (void *)CreateEventA },
    { "kernel32", "CreateEventExA",            (void *)CreateEventExA },
    { "kernel32", "CreateEventExW",            (void *)CreateEventExW },
    { "kernel32", "CreateEventW",              (void *)CreateEventW },
    { "kernel32", "CreateMutexA",              (void *)CreateMutexA },
    { "kernel32", "CreateMutexExA",            (void *)CreateMutexExA },
    { "kernel32", "CreateMutexExW",            (void *)CreateMutexExW },
    { "kernel32", "CreateMutexW",              (void *)CreateMutexW },
    { "kernel32", "CreateRemoteThread",        (void *)CreateRemoteThread },
    { "kernel32", "CreateSemaphoreA",          (void *)CreateSemaphoreA },
    { "kernel32", "CreateSemaphoreExW",        (void *)CreateSemaphoreExW },
    { "kernel32", "CreateSemaphoreW",          (void *)CreateSemaphoreW },
    { "kernel32", "CreateThread",              (void *)CreateThread },
    { "kernel32", "DeleteCriticalSection",     (void *)DeleteCriticalSection },
    { "kernel32", "DuplicateHandle",           (void *)DuplicateHandle },
    { "kernel32", "EnterCriticalSection",      (void *)EnterCriticalSection },
    { "kernel32", "ExitThread",                (void *)ExitThread },
    { "kernel32", "GetCurrentThread",          (void *)GetCurrentThread },
    { "kernel32", "GetCurrentThreadId",        (void *)GetCurrentThreadId },
    { "kernel32", "GetExitCodeThread",         (void *)GetExitCodeThread },
    { "kernel32", "GetThreadId",               (void *)GetThreadId },
    { "kernel32", "GetThreadPriority",         (void *)GetThreadPriority },
    { "kernel32", "InitOnceExecuteOnce",       (void *)InitOnceExecuteOnce },
    { "kernel32", "InitOnceInitialize",        (void *)InitOnceInitialize },
    { "kernel32", "InitializeConditionVariable", (void *)InitializeConditionVariable },
    { "kernel32", "InitializeCriticalSection", (void *)InitializeCriticalSection },
    { "kernel32", "InitializeCriticalSectionAndSpinCount", (void *)InitializeCriticalSectionAndSpinCount },
    { "kernel32", "InitializeCriticalSectionEx", (void *)InitializeCriticalSectionEx },
    { "kernel32", "InitializeSRWLock",         (void *)InitializeSRWLock },
    { "kernel32", "LeaveCriticalSection",      (void *)LeaveCriticalSection },
    { "kernel32", "OpenEventA",                (void *)OpenEventA },
    { "kernel32", "OpenEventW",                (void *)OpenEventW },
    { "kernel32", "OpenMutexA",                (void *)OpenMutexA },
    { "kernel32", "OpenMutexW",                (void *)OpenMutexW },
    { "kernel32", "OpenSemaphoreW",            (void *)OpenSemaphoreW },
    { "kernel32", "PulseEvent",                (void *)PulseEvent },
    { "kernel32", "ReleaseMutex",              (void *)ReleaseMutex },
    { "kernel32", "ReleaseSRWLockExclusive",   (void *)ReleaseSRWLockExclusive },
    { "kernel32", "ReleaseSRWLockShared",      (void *)ReleaseSRWLockShared },
    { "kernel32", "ReleaseSemaphore",          (void *)ReleaseSemaphore },
    { "kernel32", "ResetEvent",                (void *)ResetEvent },
    { "kernel32", "ResumeThread",              (void *)ResumeThread },
    { "kernel32", "SetCriticalSectionSpinCount", (void *)SetCriticalSectionSpinCount },
    { "kernel32", "SetEvent",                  (void *)SetEvent },
    { "kernel32", "SetThreadAffinityMask",     (void *)SetThreadAffinityMask },
    { "kernel32", "SetThreadPriority",         (void *)SetThreadPriority },
    { "kernel32", "SetThreadPriorityBoost",    (void *)SetThreadPriorityBoost },
    { "kernel32", "SignalObjectAndWait",       (void *)SignalObjectAndWait },
    { "kernel32", "SleepConditionVariableCS",  (void *)SleepConditionVariableCS },
    { "kernel32", "SleepConditionVariableSRW", (void *)SleepConditionVariableSRW },
    { "kernel32", "SleepEx",                   (void *)SleepEx },
    { "kernel32", "SuspendThread",             (void *)SuspendThread },
    { "kernel32", "SwitchToThread",            (void *)SwitchToThread },
    { "kernel32", "TerminateThread",           (void *)TerminateThread },
    { "kernel32", "TryAcquireSRWLockExclusive", (void *)TryAcquireSRWLockExclusive },
    { "kernel32", "TryAcquireSRWLockShared",   (void *)TryAcquireSRWLockShared },
    { "kernel32", "TryEnterCriticalSection",   (void *)TryEnterCriticalSection },
    { "kernel32", "WaitForMultipleObjects",    (void *)WaitForMultipleObjects },
    { "kernel32", "WaitForMultipleObjectsEx",  (void *)WaitForMultipleObjectsEx },
    { "kernel32", "WaitForSingleObject",       (void *)WaitForSingleObject },
    { "kernel32", "WaitForSingleObjectEx",     (void *)WaitForSingleObjectEx },
    { "kernel32", "WakeAllConditionVariable",  (void *)WakeConditionVariable },
    { "kernel32", "WakeConditionVariable",     (void *)WakeConditionVariable },
    { "crt",      "_beginthread",              (void *)beginthread },
    { "crt",      "_beginthreadex",            (void *)beginthreadex },
    { "crt",      "_endthread",                (void *)endthread },
    { "crt",      "_endthreadex",              (void *)endthreadex },
};
const struct win_module thread_module = { thread_list, sizeof thread_list / sizeof *thread_list };

/* ---------- MinGW's thread library (libwinpthread-1.dll) ----------
   MinGW programs get POSIX threads from libwinpthread-1.dll, and its
   `__thread` variables need it too. Crimson has its own version of the
   common functions, on the same locks as above. In that library a mutex
   or condition is one pointer-sized word; -1 (or -2, -3) means "made by
   an initializer, not set up yet"; a key is a number; pthread_t is a
   number naming the thread. */
#define PT_EBUSY 16
#define PT_EINVAL 22
#define PT_ESRCH 3
#define PT_KEYS 16                                   /* (the top 16 of the 64 TLS slots) */
static void (WINAPI *key_destructor[PT_KEYS])(void *);   /* (the program's: Windows' calling convention) */
static BYTE key_used[PT_KEYS];

static struct lock *pt_lock(volatile i64 *m) {
    i64 v = *m;
    if (v < 0) __sync_val_compare_and_swap(m, v, 0);   /* (made by PTHREAD_MUTEX_INITIALIZER) */
    return (struct lock *)m;
}
static WINAPI int pt_mutex_init(volatile i64 *m, void *attr) { (void)attr; *m = 0; return 0; }
static WINAPI int pt_mutex_destroy(volatile i64 *m) { (void)m; return 0; }
static WINAPI int pt_mutex_lock(volatile i64 *m) { lock_take(pt_lock(m)); return 0; }
static WINAPI int pt_mutex_trylock(volatile i64 *m) { return __sync_val_compare_and_swap(&pt_lock(m)->v, 0, 1) == 0 ? 0 : PT_EBUSY; }
static WINAPI int pt_mutex_unlock(volatile i64 *m) { lock_give(pt_lock(m)); return 0; }

static volatile unsigned *pt_cond(volatile i64 *c) {
    i64 v = *c;
    if (v < 0) __sync_val_compare_and_swap(c, v, 0);
    return (volatile unsigned *)c;
}
static WINAPI int pt_cond_init(volatile i64 *c, void *attr) { (void)attr; *c = 0; return 0; }
static WINAPI int pt_cond_destroy(volatile i64 *c) { (void)c; return 0; }
static WINAPI int pt_cond_signal(volatile i64 *c) { WakeConditionVariable(pt_cond(c)); return 0; }
static WINAPI int pt_cond_wait(volatile i64 *c, volatile i64 *m) {
    volatile unsigned *w = pt_cond(c);
    unsigned seq = *w;
    pt_mutex_unlock(m);
    wait_addr(w, seq, FOREVER);
    pt_mutex_lock(m);
    return 0;
}

static WINAPI int pt_once(volatile unsigned *once, void (WINAPI *fn)(void)) {
    for (;;) {
        unsigned v = *once;
        if (v == 2) return 0;
        if (v == 0 && __sync_val_compare_and_swap(once, 0, 1) == 0) {
            fn();
            __atomic_store_n(once, 2u, __ATOMIC_SEQ_CST);
            wake_addr(once);
            return 0;
        }
        wait_addr(once, 1, FOREVER);
    }
}

/* Keys are TlsAlloc slots, from the top down (TlsAlloc hands them out from the bottom). */
static WINAPI int pt_key_create(unsigned *key, void (WINAPI *destructor)(void *)) {
    lock_take(&sync);
    for (int i = TLS_SLOTS - 1; i >= TLS_SLOTS - PT_KEYS && i >= 0; i--)
        if (!key_used[TLS_SLOTS - 1 - i] && !win_tls_slot_used(i)) {
            key_used[TLS_SLOTS - 1 - i] = 1;
            key_destructor[TLS_SLOTS - 1 - i] = destructor;
            win_tls_slot_take(i);
            lock_give(&sync);
            win_threads_clear_slot(i);
            *key = (unsigned)i;
            return 0;
        }
    lock_give(&sync);
    return 11;                                       /* EAGAIN */
}
static WINAPI int pt_key_delete(unsigned key) {
    if (key >= TLS_SLOTS) return PT_EINVAL;
    key_used[TLS_SLOTS - 1 - key] = 0;
    win_tls_slot_give((int)key);
    return 0;
}
static WINAPI void *pt_getspecific(unsigned key) { return key < TLS_SLOTS ? (void *)*teb_u64(TEB_TLS_SLOTS + 8 * (int)key) : 0; }
static WINAPI int pt_setspecific(unsigned key, const void *v) {
    if (key >= TLS_SLOTS) return PT_EINVAL;
    *teb_u64(TEB_TLS_SLOTS + 8 * (int)key) = (u64)v;
    return 0;
}
/* At a thread's end, its keys' values are handed to their destructors. */
void win_pthread_keys_end(void) {
    for (int k = 0; k < PT_KEYS; k++) {
        int slot = TLS_SLOTS - 1 - k;
        if (!key_used[k] || !key_destructor[k] || slot < 0) continue;
        void *v = (void *)*teb_u64(TEB_TLS_SLOTS + 8 * slot);
        if (v) { *teb_u64(TEB_TLS_SLOTS + 8 * slot) = 0; key_destructor[k](v); }
    }
}

/* Threads: pthread_t is the thread's Windows handle. */
struct pt_start { void *(WINAPI *fn)(void *); void *arg; void *result; };
static DWORD WINAPI pt_trampoline(void *p) {
    struct pt_start *s = p;
    s->result = s->fn(s->arg);
    return 0;
}
static WINAPI int pt_create(u64 *th, void *attr, void *(WINAPI *fn)(void *), void *arg) {
    (void)attr;
    struct pt_start *s = malloc(sizeof *s);
    if (!s) return 11;
    s->fn = fn; s->arg = arg; s->result = 0;
    HANDLE h = start_thread(0, (void *)pt_trampoline, s, 0, 0, 0);
    if (!h) { free(s); return 11; }
    lock_take(&sync);
    struct wobj *o = obj_of(h);
    if (o) o->t->pt = s;
    lock_give(&sync);
    *th = (u64)h;
    return 0;
}
static WINAPI int pt_join(u64 th, void **result) {
    HANDLE h = (HANDLE)th;
    lock_take(&sync);
    struct wobj *o = obj_of(h);
    struct pt_start *s = o && o->kind == OB_THREAD ? o->t->pt : 0;
    lock_give(&sync);
    if (!o) return PT_ESRCH;
    if (wait_for(1, &h, 0, INFINITE) != WAIT_OBJECT_0) return PT_EINVAL;
    if (result) *result = s ? s->result : 0;
    free(s);
    win_sync_close(h);
    return 0;
}
static WINAPI int pt_detach(u64 th) { win_sync_close((HANDLE)th); return 0; }
static WINAPI u64 pt_self(void) { return (u64)win_thread_id(); }
static WINAPI int pt_equal(u64 a, u64 b) { return a == b; }
static WINAPI __attribute__((noreturn)) void pt_exit(void *result) { (void)result; finish(0); }

static const struct win_export pthread_list[] = {
    { "winpthread", "pthread_cond_broadcast",  (void *)pt_cond_signal },
    { "winpthread", "pthread_cond_destroy",    (void *)pt_cond_destroy },
    { "winpthread", "pthread_cond_init",       (void *)pt_cond_init },
    { "winpthread", "pthread_cond_signal",     (void *)pt_cond_signal },
    { "winpthread", "pthread_cond_wait",       (void *)pt_cond_wait },
    { "winpthread", "pthread_create",          (void *)pt_create },
    { "winpthread", "pthread_detach",          (void *)pt_detach },
    { "winpthread", "pthread_equal",           (void *)pt_equal },
    { "winpthread", "pthread_exit",            (void *)pt_exit },
    { "winpthread", "pthread_getspecific",     (void *)pt_getspecific },
    { "winpthread", "pthread_join",            (void *)pt_join },
    { "winpthread", "pthread_key_create",      (void *)pt_key_create },
    { "winpthread", "pthread_key_delete",      (void *)pt_key_delete },
    { "winpthread", "pthread_mutex_destroy",   (void *)pt_mutex_destroy },
    { "winpthread", "pthread_mutex_init",      (void *)pt_mutex_init },
    { "winpthread", "pthread_mutex_lock",      (void *)pt_mutex_lock },
    { "winpthread", "pthread_mutex_trylock",   (void *)pt_mutex_trylock },
    { "winpthread", "pthread_mutex_unlock",    (void *)pt_mutex_unlock },
    { "winpthread", "pthread_once",            (void *)pt_once },
    { "winpthread", "pthread_self",            (void *)pt_self },
    { "winpthread", "pthread_setspecific",     (void *)pt_setspecific },
};
const struct win_module pthread_module = { pthread_list, sizeof pthread_list / sizeof *pthread_list };
