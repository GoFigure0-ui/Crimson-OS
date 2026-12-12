/* exc.c — Windows programs' exceptions (Ed9 V9): clear crash reports,
   and the machinery C++ exceptions and __try/__except run on. Written
   for Crimson from what the functions and formats are documented to do.

   A fault (touching memory that isn't there, dividing by zero, ...)
   arrives from the kernel at fault_entry() with the registers as a
   Windows CONTEXT. RaiseException (which C++'s `throw` uses) builds the
   same itself. Either way dispatch() looks for someone to handle it, in
   Windows' order:
     1. vectored handlers (AddVectoredExceptionHandler);
     2. the program's own functions, innermost first: each function's
        unwind information (its .pdata and .xdata, which every x64
        compiler emits) says how to undo it and whether it has a handler
        (C++'s, or __C_specific_handler for __try/__except);
     3. the unhandled-exception filter (SetUnhandledExceptionFilter);
     4. otherwise a crash report, and the program ends.
   A handler that catches it unwinds the stack to its frame with
   RtlUnwindEx, which runs every frame's clean-up on the way, then
   continues there (SYS_WIN_RESUME, checked by the kernel). */
#include "win.h"

/* ---------- Windows' structures ---------- */
#define CTX_SIZE 0x4D0
#define C_FLAGS  0x30
#define C_MXCSR  0x34
#define C_EFLAGS 0x44
#define C_REG(i) (0x78 + 8 * (i))        /* Rax Rcx Rdx Rbx Rsp Rbp Rsi Rdi R8..R15: unwind codes' order */
#define C_RSP    C_REG(4)
#define C_RIP    0xF8
#define C_XMM(i) (0x1A0 + 16 * (i))
typedef struct { BYTE b[CTX_SIZE]; } __attribute__((aligned(16))) CONTEXT;
static u64 *reg(CONTEXT *c, int i) { return (u64 *)(c->b + C_REG(i)); }
static u64 *rsp_of(CONTEXT *c) { return (u64 *)(c->b + C_RSP); }
static u64 *rip_of(CONTEXT *c) { return (u64 *)(c->b + C_RIP); }

typedef struct exception_record {
    DWORD code, flags;
    struct exception_record *next;
    void *address;
    DWORD nparams, pad;
    u64 info[15];
} EXCEPTION_RECORD;
typedef struct { EXCEPTION_RECORD *rec; CONTEXT *ctx; } EXCEPTION_POINTERS;
typedef struct { DWORD begin, end, unwind; } RUNTIME_FUNCTION;
typedef struct {
    u64 control_pc, image_base;
    RUNTIME_FUNCTION *function;
    u64 establisher, target_ip;
    CONTEXT *ctx;
    void *handler, *handler_data, *history;
    DWORD scope_index, fill;
} DISPATCHER_CONTEXT;
typedef int (WINAPI *exception_routine)(EXCEPTION_RECORD *, u64, CONTEXT *, DISPATCHER_CONTEXT *);

#define EH_NONCONTINUABLE 0x01
#define EH_UNWINDING      0x02
#define EH_EXIT_UNWIND    0x04
#define EH_TARGET_UNWIND  0x20
#define ExceptionContinueExecution 0
#define ExceptionContinueSearch    1
#define EXCEPTION_EXECUTE_HANDLER     1
#define EXCEPTION_CONTINUE_SEARCH     0
#define EXCEPTION_CONTINUE_EXECUTION  (-1)
#define STATUS_UNWIND 0xC0000027
#define UNW_FLAG_EHANDLER  1
#define UNW_FLAG_UHANDLER  2
#define UNW_FLAG_CHAININFO 4

/* ---------- Finding a function's unwind information (.pdata) ---------- */
static RUNTIME_FUNCTION *pdata;
static DWORD npdata;
static u64 img_lo, img_hi;

void win_exc_setup(u64 pdata_rva, u64 pdata_size) {
    img_lo = (u64)win_image; img_hi = img_lo + win_image_size;
    if (pdata_rva && pdata_size >= 12 && pdata_rva <= win_image_size && pdata_size <= win_image_size - pdata_rva) {
        pdata = (RUNTIME_FUNCTION *)(win_image + pdata_rva);
        npdata = (DWORD)(pdata_size / 12);
    }
}
static int in_img(u64 a) { return a >= img_lo && a < img_hi; }

static WINAPI RUNTIME_FUNCTION *RtlLookupFunctionEntry(u64 pc, u64 *base, void *history) {
    (void)history;
    if (!in_img(pc) || !npdata) return 0;
    DWORD rva = (DWORD)(pc - img_lo), lo = 0, hi = npdata;
    while (lo < hi) {
        DWORD mid = (lo + hi) / 2;
        if (rva < pdata[mid].begin) hi = mid;
        else if (rva >= pdata[mid].end) lo = mid + 1;
        else { if (base) *base = img_lo; return &pdata[mid]; }
    }
    return 0;
}

/* ---------- Undoing one function's frame (its unwind codes) ---------- */
enum { UWOP_PUSH_NONVOL, UWOP_ALLOC_LARGE, UWOP_ALLOC_SMALL, UWOP_SET_FPREG, UWOP_SAVE_NONVOL,
       UWOP_SAVE_NONVOL_FAR, UWOP_EPILOG, UWOP_SPARE, UWOP_SAVE_XMM128, UWOP_SAVE_XMM128_FAR, UWOP_PUSH_MACHFRAME };
static int opcode_slots(const BYTE *op) {
    switch (op[1] & 15) {
        case UWOP_ALLOC_LARGE: return (op[1] >> 4) ? 3 : 2;
        case UWOP_SAVE_NONVOL: case UWOP_SAVE_XMM128: case UWOP_EPILOG: return 2;
        case UWOP_SAVE_NONVOL_FAR: case UWOP_SAVE_XMM128_FAR: case UWOP_SPARE: return 3;
    }
    return 1;
}
static int readable(u64 a, u64 n) {               /* (memory the unwinder may read: the program's stack and image) */
    return a >= 0x8000000000ull && a + n <= 0x9000000000ull && a + n >= a;
}

static WINAPI void *RtlVirtualUnwind(DWORD type, u64 base, u64 pc, RUNTIME_FUNCTION *fn, CONTEXT *c,
                                     void **data, u64 *establisher, void *ctx_pointers) {
    (void)ctx_pointers;
    u64 frame = *rsp_of(c);
    *establisher = frame;
    int mach_frame = 0;
    u64 prolog_offset = ~(u64)0;
    for (int chain = 0; chain < 32; chain++) {
        const BYTE *info = (const BYTE *)(base + fn->unwind);
        int version = info[0] & 7, flags = info[0] >> 3, prolog = info[1], count = info[2];
        int frame_reg = info[3] & 15, frame_off = info[3] >> 4;
        if (version != 1 && version != 2) return 0;
        if (frame_reg) frame = *reg(c, frame_reg) - (u64)frame_off * 16;
        if (pc >= base + fn->begin && pc < base + fn->begin + prolog) prolog_offset = pc - base - fn->begin;
        else prolog_offset = ~(u64)0;
        const BYTE *ops = info + 4;
        for (int i = 0; i < count; i += opcode_slots(ops + 2 * i)) {
            const BYTE *op = ops + 2 * i;
            int code = op[1] & 15, inf = op[1] >> 4;
            if (prolog_offset < op[0]) continue;     /* not done yet at this point of the prologue */
            u64 off;
            switch (code) {
                case UWOP_PUSH_NONVOL:
                    if (!readable(*rsp_of(c), 8)) return 0;
                    *reg(c, inf) = *(u64 *)*rsp_of(c);
                    *rsp_of(c) += 8;
                    break;
                case UWOP_ALLOC_LARGE:
                    *rsp_of(c) += inf ? *(const DWORD *)(op + 2) : (u64)*(const WORD *)(op + 2) * 8;
                    break;
                case UWOP_ALLOC_SMALL: *rsp_of(c) += (u64)(inf + 1) * 8; break;
                case UWOP_SET_FPREG:   *rsp_of(c) = *establisher = frame; break;
                case UWOP_SAVE_NONVOL:
                    off = frame + (u64)*(const WORD *)(op + 2) * 8;
                    if (readable(off, 8)) *reg(c, inf) = *(u64 *)off;
                    break;
                case UWOP_SAVE_NONVOL_FAR:
                    off = frame + *(const DWORD *)(op + 2);
                    if (readable(off, 8)) *reg(c, inf) = *(u64 *)off;
                    break;
                case UWOP_SAVE_XMM128:
                    off = frame + (u64)*(const WORD *)(op + 2) * 16;
                    if (readable(off, 16)) for (int k = 0; k < 16; k++) c->b[C_XMM(inf) + k] = ((const BYTE *)off)[k];
                    break;
                case UWOP_SAVE_XMM128_FAR:
                    off = frame + *(const DWORD *)(op + 2);
                    if (readable(off, 16)) for (int k = 0; k < 16; k++) c->b[C_XMM(inf) + k] = ((const BYTE *)off)[k];
                    break;
                case UWOP_PUSH_MACHFRAME:              /* (an interrupt's frame) */
                    if (inf) *rsp_of(c) += 8;
                    if (!readable(*rsp_of(c), 32)) return 0;
                    *rip_of(c) = *(u64 *)*rsp_of(c);
                    *rsp_of(c) = *(u64 *)(*rsp_of(c) + 24);
                    mach_frame = 1;
                    break;
            }
        }
        if (!(flags & UNW_FLAG_CHAININFO)) {
            if (!mach_frame) {
                if (!readable(*rsp_of(c), 8)) return 0;
                *rip_of(c) = *(u64 *)*rsp_of(c);
                *rsp_of(c) += 8;
            }
            if (!(flags & type) || prolog_offset != ~(u64)0) return 0;
            const BYTE *after = ops + 2 * ((count + 1) & ~1);
            if (data) *data = (void *)(after + 4);
            return (void *)(base + *(const DWORD *)after);
        }
        fn = (RUNTIME_FUNCTION *)(ops + 2 * ((count + 1) & ~1));   /* the function this one continues */
    }
    return 0;
}

/* The bridge over winrun's own frames. A handler (C++'s, say) that
   unwinds starts from where it runs: inside winrun's dispatcher, whose
   frames have no unwind information (on Windows, the dispatcher's frames
   do). So while winrun runs a handler, it notes in the thread block
   where the walk should go on from: the place the exception happened
   (while searching), or the frame being cleaned up (while unwinding). */
#define TEB_BRIDGE 0x1F10
/* Handlers can raise or unwind in turn, so bridges form a chain (newest
   first), each one living in the winrun frame that made it. */
struct bridge { CONTEXT *ctx; struct bridge *prev; };
static struct bridge **bridge_top(void) { BYTE *t = cur_teb(); return t ? (struct bridge **)(t + TEB_BRIDGE) : 0; }
static void bridge_push(struct bridge *b, CONTEXT *c) {
    struct bridge **top = bridge_top();
    b->ctx = c; b->prev = top ? *top : 0;
    if (top) *top = b;
}
static void bridge_pop(struct bridge *b) { struct bridge **top = bridge_top(); if (top) *top = b->prev; }

/* One step outwards from the frame `c` is in. False if it can't be taken
   (code without unwind information outside the image: winrun's own,
   with no bridge left to cross it). After crossing a bridge,
   d->establisher is 0: no frame of the program's was undone. *cursor is
   the next bridge to use (NULL: none). */
static int step(DWORD type, CONTEXT *c, DISPATCHER_CONTEXT *d, struct bridge **cursor) {
    u64 pc = *rip_of(c);
    d->control_pc = pc;
    d->function = RtlLookupFunctionEntry(pc, &d->image_base, 0);
    d->handler = 0; d->handler_data = 0;
    if (!d->function) {
        if (!in_img(pc)) {                             /* (not the program's code) */
            if (!cursor || !*cursor) return 0;
            *c = *(*cursor)->ctx;
            *cursor = (*cursor)->prev;
            d->establisher = 0;
            return 1;
        }
        d->establisher = *rsp_of(c);                   /* a leaf function: only the return address */
        if (!readable(*rsp_of(c), 8)) return 0;
        *rip_of(c) = *(u64 *)*rsp_of(c);
        *rsp_of(c) += 8;
        return 1;
    }
    d->handler = RtlVirtualUnwind(type, d->image_base, pc, d->function, c, &d->handler_data, &d->establisher, 0);
    return 1;
}

/* ---------- Continuing ---------- */
static __attribute__((noreturn)) void resume(CONTEXT *c) {
    struct bridge **top = bridge_top();               /* bridges in frames being left behind go */
    while (top && *top && (u64)*top < *rsp_of(c)) *top = (*top)->prev;
    win_resume(c);
    print("[winrun: Crimson refused to continue the program from that point]\n");
    exit(255);
}
static WINAPI __attribute__((noreturn)) void RtlRestoreContext(CONTEXT *c, EXCEPTION_RECORD *rec) { (void)rec; resume(c); }

/* ---------- Finding a handler ---------- */
struct veh { int (WINAPI *fn)(EXCEPTION_POINTERS *); struct veh *next; };
static struct veh *vectored;
static struct lock veh_lock = LOCK_INIT;
static int (WINAPI *unhandled_filter)(EXCEPTION_POINTERS *);

static int stack_ok(u64 sp) {
    BYTE *t = cur_teb();
    u64 base = t ? *(u64 *)(t + TEB_STACK_BASE) : 0, low = t ? *(u64 *)(t + TEB_DEALLOCATION_STACK) : 0;
    if (!base) return readable(sp, 8);
    return sp >= (low ? low : base - (256ull << 20)) && sp < base;
}

/* 1: something said "continue" (with *ctx as it is now); 0: no one handled it. */
static int dispatch(EXCEPTION_RECORD *rec, CONTEXT *ctx) {
    EXCEPTION_POINTERS ptrs = { rec, ctx };
    lock_take(&veh_lock);
    struct veh *list = vectored;
    lock_give(&veh_lock);
    for (struct veh *v = list; v; v = v->next)
        if (v->fn(&ptrs) == EXCEPTION_CONTINUE_EXECUTION) return 1;

    CONTEXT walk = *ctx, here, origin = *ctx;
    DISPATCHER_CONTEXT d;
    struct bridge **top = bridge_top(), *cursor = top ? *top : 0, mine;
    int result = 0;
    for (int frames = 0; frames < 4096 && stack_ok(*rsp_of(&walk)); frames++) {
        here = walk;                                   /* (the frame's own state, for its handler) */
        for (unsigned i = 0; i < sizeof d; i++) ((BYTE *)&d)[i] = 0;
        if (!step(UNW_FLAG_EHANDLER, &walk, &d, &cursor)) break;
        if (d.handler && d.establisher) {
            d.ctx = &here;
            bridge_push(&mine, &origin);               /* (a walk from inside the handler goes on from where it happened) */
            int r = ((exception_routine)d.handler)(rec, d.establisher, &here, &d);
            bridge_pop(&mine);
            if (r == ExceptionContinueExecution) {
                result = !(rec->flags & EH_NONCONTINUABLE);
                break;
            }
        }
        if (!*rip_of(&walk)) break;
    }
    return result;
}

/* ---------- Crash reports ---------- */
static void hex(char *out, int *n, u64 v) {
    static const char d[] = "0123456789ABCDEF";
    char t[17]; int k = 0;
    do { t[k++] = d[v & 15]; v >>= 4; } while (v);
    out[(*n)++] = '0'; out[(*n)++] = 'x';
    while (k) out[(*n)++] = t[--k];
}
static void add(char *out, int *n, const char *s) { while (*s && *n < 500) out[(*n)++] = *s++; }
/* "hello.exe+0x1234", or where in winrun it was. */
static void where(char *out, int *n, u64 pc) {
    if (in_img(pc)) { add(out, n, win_program); add(out, n, "+"); hex(out, n, pc - img_lo); return; }
    const char *dll = 0, *name = win_export_near(pc, &dll);
    if (name) { add(out, n, "Crimson's version of "); add(out, n, dll); add(out, n, "!"); add(out, n, name); add(out, n, " (or near it)"); }
    else { add(out, n, "address "); hex(out, n, pc); }
}

static __attribute__((noreturn)) void crash(EXCEPTION_RECORD *rec, CONTEXT *ctx, int raised) {
    char m[600]; int n = 0;
    add(m, &n, win_program); add(m, &n, " crashed: ");
    switch (rec->code) {
        case 0xC0000005:
            if (rec->info[0] == 8 && rec->info[1] >= 0x10000) {
                add(m, &n, "it tried to run its data as code (at "); hex(m, &n, rec->info[1]);
                add(m, &n, "), which Crimson never allows");
                break;
            }
            add(m, &n, rec->info[0] == 8 ? "it tried to run code at " : rec->info[0] == 1 ? "it tried to write to " : "it tried to read from ");
            if (rec->info[1] < 0x10000) { add(m, &n, "a null pointer ("); hex(m, &n, rec->info[1]); add(m, &n, ")"); }
            else { add(m, &n, "memory it doesn't have ("); hex(m, &n, rec->info[1]); add(m, &n, ")"); }
            break;
        case 0xC0000094: add(m, &n, "it divided by zero"); break;
        case 0xC0000095: add(m, &n, "a number overflowed"); break;
        case 0xC000001D: add(m, &n, "it ran an instruction that doesn't exist"); break;
        case 0x80000003: add(m, &n, "it stopped at a breakpoint (int3), and no debugger is there"); break;
        case 0xC00000FD: add(m, &n, "it ran out of stack"); break;
        case 0x20474343: add(m, &n, "a C++ exception nobody caught"); break;
        default:
            add(m, &n, raised ? "it raised an exception nobody handled (" : "the CPU stopped it (");
            hex(m, &n, rec->code); add(m, &n, ")");
    }
    int what_end = n;
    add(m, &n, ", at ");
    int where_at = n;
    where(m, &n, (u64)rec->address);
    int where_end = n;
    /* Where it was called from: up to 4 frames of its own code. */
    CONTEXT walk = *ctx;
    DISPATCHER_CONTEXT d;
    int shown = 0;
    u64 sp = *rsp_of(&walk);                           /* (outside its code, e.g. jumped into data: the caller is on the stack) */
    if (!in_img(*rip_of(&walk)) && readable(sp, 8) && in_img(*(u64 *)sp)) { *rip_of(&walk) = *(u64 *)sp; *rsp_of(&walk) = sp + 8; }
    if (*rip_of(&walk) != *rip_of(ctx)) { add(m, &n, ".\n  Called from +"); hex(m, &n, *rip_of(&walk) - img_lo); shown++; }
    for (int f = 0; f < 32 && shown < 4 && stack_ok(*rsp_of(&walk)); f++) {
        if (!step(0, &walk, &d, 0) || !*rip_of(&walk)) break;
        if (!in_img(*rip_of(&walk))) continue;
        add(m, &n, shown ? ", " : ".\n  Called from ");
        add(m, &n, "+"); hex(m, &n, *rip_of(&walk) - img_lo);
        shown++;
    }
    m[n] = 0;
    print("\n["); print(m); print(". Crimson OS is fine.]\n");
    {                                                 /* (Ed10 V1) the crash log keeps it too (one line) */
        char one[256];
        int k = 0, from = 0;
        while (m[from] && m[from] != ':') from++;
        for (int i = from ? from + 2 : 0; m[i] && k < 250; i++) one[k++] = m[i] == '\n' ? ' ' : m[i];
        one[k] = 0;
        crash_note(one);
    }
    if (win_gui) {                                    /* (and in a box, in short lines: it doesn't wrap) */
        char b[600]; int k = 0;
        add(b, &k, win_program); add(b, &k, " crashed.\n");
        int from = 0;
        while (m[from] && m[from] != ':') from++;
        for (int i = from + 2; i < what_end && k < 500; i++) b[k++] = (i == from + 2 && m[i] >= 'a' && m[i] <= 'z') ? (char)(m[i] - 32) : m[i];
        add(b, &k, ".\nAt ");
        for (int i = where_at; i < where_end && k < 590; i++) b[k++] = m[i];
        add(b, &k, ".");
        b[k] = 0;
        win_message_box(b, "This program stopped", 0x10);   /* MB_ICONERROR */
    }
    exit((int)rec->code);
}

/* The last say: the program's filter, then a crash report. */
static int unhandled(EXCEPTION_RECORD *rec, CONTEXT *ctx, int raised) {
    if (unhandled_filter) {
        EXCEPTION_POINTERS ptrs = { rec, ctx };
        int r = unhandled_filter(&ptrs);
        if (r == EXCEPTION_CONTINUE_EXECUTION) return 1;
        if (r == EXCEPTION_EXECUTE_HANDLER) exit((int)rec->code);
    }
    crash(rec, ctx, raised);
}

/* A fault, from the kernel (the CONTEXT is followed by what happened). */
static __attribute__((used)) void fault_entry(BYTE *frame) {
    CONTEXT *ctx = (CONTEXT *)frame;
    EXCEPTION_RECORD rec;
    for (unsigned i = 0; i < sizeof rec; i++) ((BYTE *)&rec)[i] = 0;
    rec.code = *(DWORD *)(frame + CTX_SIZE);
    rec.address = (void *)*rip_of(ctx);
    if (rec.code == 0xC0000005) {
        rec.nparams = 2;
        rec.info[0] = *(u64 *)(frame + CTX_SIZE + 24);
        rec.info[1] = *(u64 *)(frame + CTX_SIZE + 16);
        if (*(DWORD *)(frame + CTX_SIZE + 4) == 13) { rec.info[0] = 0; rec.info[1] = ~(u64)0; }   /* (#GP: no address) */
    }
    if (dispatch(&rec, ctx) || unhandled(&rec, ctx, 0)) resume(ctx);
    crash(&rec, ctx, 0);
}

/* ---------- Capturing the caller's registers ----------
   RaiseException, RtlUnwindEx and RtlUnwind need the registers exactly
   as their caller had them: these entry points save them into a CONTEXT
   on the stack before anything else, then call the C part. (The C part
   uses Crimson's calling convention, so rsi, rdi and xmm6-15, which the
   Windows caller expects kept, are put back afterwards.) */
#define SAVE_CALLER                                                       \
    "  subq $0x4E8, %rsp\n"                                               \
    "  movq %rax, 0x78(%rsp)\n  movq %rcx, 0x80(%rsp)\n  movq %rdx, 0x88(%rsp)\n  movq %rbx, 0x90(%rsp)\n" \
    "  movq %rbp, 0xA0(%rsp)\n  movq %rsi, 0xA8(%rsp)\n  movq %rdi, 0xB0(%rsp)\n"                          \
    "  movq %r8, 0xB8(%rsp)\n  movq %r9, 0xC0(%rsp)\n  movq %r10, 0xC8(%rsp)\n  movq %r11, 0xD0(%rsp)\n"   \
    "  movq %r12, 0xD8(%rsp)\n  movq %r13, 0xE0(%rsp)\n  movq %r14, 0xE8(%rsp)\n  movq %r15, 0xF0(%rsp)\n" \
    "  leaq 0x4F0(%rsp), %rax\n  movq %rax, 0x98(%rsp)\n"                                                 \
    "  movq 0x4E8(%rsp), %rax\n  movq %rax, 0xF8(%rsp)\n"                                                 \
    "  pushfq\n  popq %rax\n  movl %eax, 0x44(%rsp)\n"                                                    \
    "  fxsaveq 0x100(%rsp)\n  stmxcsr 0x34(%rsp)\n  movl $0x10000B, 0x30(%rsp)\n"                         \
    "  movw $0x33, 0x38(%rsp)\n  movw $0x2B, 0x42(%rsp)\n"                                                \
    "  movq 0x80(%rsp), %rcx\n  movq 0x88(%rsp), %rdx\n"
#define RESTORE_CALLER                                                    \
    "  movq 0xA8(%rsp), %rsi\n  movq 0xB0(%rsp), %rdi\n  fxrstorq 0x100(%rsp)\n  addq $0x4E8, %rsp\n  ret\n"

static void raise_body(CONTEXT *ctx, DWORD code, DWORD flags, DWORD n, const u64 *args);
static void unwind_body(CONTEXT *caller, u64 target_frame, u64 target_ip, EXCEPTION_RECORD *rec, u64 retval, CONTEXT *ctx, void *history);
/* (Declared as what they are to the program: Windows functions. Called
   from C as anything else, GCC would use Crimson's calling convention.) */
WINAPI void win_RaiseException(DWORD code, DWORD flags, DWORD n, const u64 *args);
WINAPI void win_RtlUnwindEx(u64 frame, u64 ip, EXCEPTION_RECORD *rec, u64 retval, CONTEXT *ctx, void *history);
WINAPI void win_RtlUnwind(u64 frame, u64 ip, EXCEPTION_RECORD *rec, u64 retval);
WINAPI void win_RtlCaptureContext(CONTEXT *ctx);
__asm__(".text\n"
    /* RaiseException(code: rcx, flags: rdx, count: r8, args: r9) */
    ".globl win_RaiseException\nwin_RaiseException:\n" SAVE_CALLER
    "  movq %rsp, %rdi\n  movl %ecx, %esi\n  movq %r8, %rcx\n  movq %r9, %r8\n  call raise_body\n" RESTORE_CALLER
    /* RtlUnwindEx(frame: rcx, ip: rdx, rec: r8, retval: r9, ctx: [rsp+40], history: [rsp+48]) */
    ".globl win_RtlUnwindEx\nwin_RtlUnwindEx:\n" SAVE_CALLER
    "  movq %rsp, %rdi\n  movq %rcx, %rsi\n  movq %r8, %rcx\n  movq %r9, %r8\n  movq 0x510(%rsp), %r9\n"
    "  subq $16, %rsp\n  movq 0x528(%rsp), %rax\n  movq %rax, (%rsp)\n  call unwind_body\n  addq $16, %rsp\n" RESTORE_CALLER
    /* RtlUnwind(frame: rcx, ip: rdx, rec: r8, retval: r9) */
    ".globl win_RtlUnwind\nwin_RtlUnwind:\n" SAVE_CALLER
    "  movq %rsp, %rdi\n  movq %rcx, %rsi\n  movq %r8, %rcx\n  movq %r9, %r8\n  xorl %r9d, %r9d\n"
    "  subq $16, %rsp\n  movq $0, (%rsp)\n  call unwind_body\n  addq $16, %rsp\n" RESTORE_CALLER
    /* RtlCaptureContext(ctx: rcx): the caller's registers, as at the call's return */
    ".globl win_RtlCaptureContext\nwin_RtlCaptureContext:\n"
    "  movq %rax, 0x78(%rcx)\n  movq %rcx, 0x80(%rcx)\n  movq %rdx, 0x88(%rcx)\n  movq %rbx, 0x90(%rcx)\n"
    "  movq %rbp, 0xA0(%rcx)\n  movq %rsi, 0xA8(%rcx)\n  movq %rdi, 0xB0(%rcx)\n"
    "  movq %r8, 0xB8(%rcx)\n  movq %r9, 0xC0(%rcx)\n  movq %r10, 0xC8(%rcx)\n  movq %r11, 0xD0(%rcx)\n"
    "  movq %r12, 0xD8(%rcx)\n  movq %r13, 0xE0(%rcx)\n  movq %r14, 0xE8(%rcx)\n  movq %r15, 0xF0(%rcx)\n"
    "  leaq 8(%rsp), %rax\n  movq %rax, 0x98(%rcx)\n  movq (%rsp), %rax\n  movq %rax, 0xF8(%rcx)\n"
    "  pushfq\n  popq %rax\n  movl %eax, 0x44(%rcx)\n"
    "  fxsaveq 0x100(%rcx)\n  stmxcsr 0x34(%rcx)\n  movl $0x10000B, 0x30(%rcx)\n"
    "  movw $0x33, 0x38(%rcx)\n  movw $0x2B, 0x42(%rcx)\n  movq 0x78(%rcx), %rax\n  ret\n");

/* RaiseException: dispatched like a fault, from where it was called. */
static __attribute__((used)) void raise_body(CONTEXT *ctx, DWORD code, DWORD flags, DWORD n, const u64 *args) {
    EXCEPTION_RECORD rec;
    for (unsigned i = 0; i < sizeof rec; i++) ((BYTE *)&rec)[i] = 0;
    rec.code = code;
    rec.flags = flags & EH_NONCONTINUABLE;
    rec.address = (void *)*rip_of(ctx);
    if (n > 15) n = 15;
    rec.nparams = args ? n : 0;
    for (DWORD i = 0; i < rec.nparams; i++) rec.info[i] = args[i];
    if (dispatch(&rec, ctx)) return;                   /* "continue": back to the caller */
    if (unhandled(&rec, ctx, 1)) return;
    crash(&rec, ctx, 1);
}

/* RtlUnwindEx: undo every frame from the caller's out to `target_frame`,
   running each one's clean-up handler, then continue at `target_ip` in
   that frame with `retval` in rax. */
static __attribute__((used)) void unwind_body(CONTEXT *caller, u64 target_frame, u64 target_ip, EXCEPTION_RECORD *rec,
                                              u64 retval, CONTEXT *ctx, void *history) {
    CONTEXT own, next;
    EXCEPTION_RECORD local;
    if (!ctx) ctx = &own;
    if (!rec) {
        for (unsigned i = 0; i < sizeof local; i++) ((BYTE *)&local)[i] = 0;
        local.code = STATUS_UNWIND;
        local.address = (void *)*rip_of(caller);
        rec = &local;
    }
    rec->flags |= EH_UNWINDING | (target_frame ? 0 : EH_EXIT_UNWIND);
    *ctx = *caller;
    DISPATCHER_CONTEXT d;
    struct bridge **top = bridge_top(), *cursor = top ? *top : 0, mine;
    CONTEXT current;
    for (int frames = 0; frames < 4096; frames++) {
        next = *ctx;
        for (unsigned i = 0; i < sizeof d; i++) ((BYTE *)&d)[i] = 0;
        d.target_ip = target_ip; d.ctx = ctx; d.history = history;
        if (!step(UNW_FLAG_UHANDLER, &next, &d, &cursor)) break;
        if (!d.establisher) { *ctx = next; continue; }   /* (crossed winrun's frames) */
        if (target_frame && d.establisher > target_frame) break;   /* (went past it: something is wrong) */
        if (d.establisher == target_frame) rec->flags |= EH_TARGET_UNWIND;
        if (d.handler) {
            current = *ctx;                            /* (a walk from inside the handler goes on from this frame) */
            bridge_push(&mine, &current);
            ((exception_routine)d.handler)(rec, d.establisher, ctx, &d);
            bridge_pop(&mine);
        }
        if (d.establisher == target_frame) {
            *reg(ctx, 0) = retval;
            *rip_of(ctx) = target_ip;
            resume(ctx);
        }
        *ctx = next;
        if (!stack_ok(*rsp_of(ctx))) break;
    }
    /* The target wasn't found (or it's an exit unwind): nothing to go back to. */
    EXCEPTION_RECORD bad;
    for (unsigned i = 0; i < sizeof bad; i++) ((BYTE *)&bad)[i] = 0;
    bad.code = 0xC0000029;                             /* STATUS_INVALID_UNWIND_TARGET */
    bad.address = (void *)*rip_of(caller);
    crash(&bad, caller, 1);
}

/* ---------- __try / __except / __finally (MSVC and clang programs) ----------
   The function's handler data is a scope table: for each guarded range,
   a filter (or 1: always) and where its __except block is (0: a
   __finally block, run while unwinding). */
struct scope { DWORD begin, end, handler, target; };
static WINAPI int C_specific_handler(EXCEPTION_RECORD *rec, u64 frame, CONTEXT *ctx, DISPATCHER_CONTEXT *d) {
    const DWORD *table = d->handler_data;
    DWORD count = table[0];
    const struct scope *s = (const struct scope *)(table + 1);
    u64 base = d->image_base, pc = d->control_pc;
    if (rec->flags & (EH_UNWINDING | EH_EXIT_UNWIND)) {
        for (DWORD i = d->scope_index; i < count; i++) {
            if (pc < base + s[i].begin || pc >= base + s[i].end || s[i].target) continue;
            if ((rec->flags & EH_TARGET_UNWIND) && d->target_ip >= base + s[i].begin && d->target_ip < base + s[i].end) break;
            d->scope_index = i + 1;
            ((void (WINAPI *)(BOOL, u64))(base + s[i].handler))(1, frame);   /* a __finally block, "abnormally" */
        }
        return ExceptionContinueSearch;
    }
    for (DWORD i = d->scope_index; i < count; i++) {
        if (pc < base + s[i].begin || pc >= base + s[i].end || !s[i].target) continue;
        int f = EXCEPTION_EXECUTE_HANDLER;
        if (s[i].handler != 1) {
            EXCEPTION_POINTERS ptrs = { rec, ctx };
            f = ((int (WINAPI *)(EXCEPTION_POINTERS *, u64))(base + s[i].handler))(&ptrs, frame);
        }
        if (f == EXCEPTION_CONTINUE_EXECUTION) return ExceptionContinueExecution;
        if (f == EXCEPTION_EXECUTE_HANDLER) win_RtlUnwindEx(frame, base + s[i].target, rec, rec->code, d->ctx, d->history);
    }
    return ExceptionContinueSearch;
}

/* ---------- The rest of the API ---------- */
static WINAPI void *AddVectoredExceptionHandler(DWORD first, void *fn) {
    struct veh *v = malloc(sizeof *v);
    if (!v) return 0;
    v->fn = fn;
    lock_take(&veh_lock);
    if (first || !vectored) { v->next = vectored; vectored = v; }
    else { struct veh *t = vectored; while (t->next) t = t->next; v->next = 0; t->next = v; }
    lock_give(&veh_lock);
    return v;
}
static WINAPI DWORD RemoveVectoredExceptionHandler(void *h) {
    lock_take(&veh_lock);
    for (struct veh **at = &vectored; *at; at = &(*at)->next)
        if (*at == h) { *at = ((struct veh *)h)->next; lock_give(&veh_lock); return 1; }   /* (not freed: a dispatch may be using it) */
    lock_give(&veh_lock);
    return 0;
}
static WINAPI void *SetUnhandledExceptionFilter(void *filter) {
    void *old = (void *)unhandled_filter;
    unhandled_filter = filter;
    return old;
}
static WINAPI int UnhandledExceptionFilter(EXCEPTION_POINTERS *p) { (void)p; return EXCEPTION_CONTINUE_SEARCH; }
static WINAPI u64 RtlPcToFileHeader(u64 pc, u64 *base) {
    u64 b = in_img(pc) ? img_lo : 0;
    if (base) *base = b;
    return b;
}
static WINAPI DWORD GetErrorMode(void) { return 0; }
static WINAPI DWORD SetErrorMode(DWORD m) { (void)m; return 0; }

/* FormatMessage: Windows' text for an error code (the common ones; the
   rest "Error N."), or a given string as it is (no %1-style inserts). */
static const char *win_error_text(DWORD e) {
    switch (e) {
        case 0:   return "The operation completed successfully.";
        case 2:   return "The system cannot find the file specified.";
        case 3:   return "The system cannot find the path specified.";
        case 5:   return "Access is denied.";
        case 6:   return "The handle is invalid.";
        case 8:   return "Not enough memory resources are available to process this command.";
        case 32:  return "The process cannot access the file because it is being used by another process.";
        case 80:  return "The file exists.";
        case 87:  return "The parameter is incorrect.";
        case 112: return "There is not enough space on the disk.";
        case 183: return "Cannot create a file when that file already exists.";
    }
    return 0;
}
static DWORD format(DWORD flags, const void *source, DWORD id, char *out, DWORD room) {
    DWORD n = 0;
    if (flags & 0x400) {                             /* FORMAT_MESSAGE_FROM_STRING */
        const char *t = source;
        while (t && t[n] && n + 1 < room) { out[n] = t[n]; n++; }
    } else if (flags & 0x1000) {                     /* FORMAT_MESSAGE_FROM_SYSTEM */
        const char *t = win_error_text(id);
        int k = 0;
        if (t) { while (t[k] && n + 3 < room) out[n++] = t[k++]; }
        else {
            const char *e = "Error "; while (*e && n + 3 < room) out[n++] = *e++;
            char d[12]; int m = 0; DWORD v = id;
            do { d[m++] = (char)('0' + v % 10); v /= 10; } while (v);
            while (m && n + 3 < room) out[n++] = d[--m];
            if (n + 3 < room) out[n++] = '.';
        }
        if (n + 2 < room) { out[n++] = '\r'; out[n++] = '\n'; }
    } else return 0;
    out[n] = 0;
    return n;
}
static WINAPI DWORD FormatMessageA(DWORD flags, const void *source, DWORD id, DWORD lang, char *buf, DWORD size, void *args) {
    (void)lang; (void)args;
    char tmp[512];
    DWORD n = format(flags, source, id, tmp, sizeof tmp);
    if (!n) { k32_set_last_error(317); return 0; }  /* ERROR_MR_MID_NOT_FOUND */
    char *out;
    if (flags & 0x100) {                             /* FORMAT_MESSAGE_ALLOCATE_BUFFER */
        out = win_malloc(n + 1);
        if (!out) { k32_set_last_error(8); return 0; }
        *(char **)buf = out;
    } else {
        if (!buf || size <= n) { k32_set_last_error(122); return 0; }   /* ERROR_INSUFFICIENT_BUFFER */
        out = buf;
    }
    for (DWORD i = 0; i <= n; i++) out[i] = tmp[i];
    return n;
}
static WINAPI DWORD FormatMessageW(DWORD flags, const void *source, DWORD id, DWORD lang, WORD *buf, DWORD size, void *args) {
    (void)lang; (void)args;
    char src[512], tmp[512];
    if ((flags & 0x400) && source) {                 /* (narrow the given wide string) */
        const WORD *w = source; int k = 0;
        while (w[k] && k < 511) { src[k] = (char)(w[k] < 256 ? w[k] : '?'); k++; }
        src[k] = 0;
        source = src;
    }
    DWORD n = format(flags, source, id, tmp, sizeof tmp);
    if (!n) { k32_set_last_error(317); return 0; }
    WORD *out;
    if (flags & 0x100) {
        out = win_malloc(2 * (n + 1));
        if (!out) { k32_set_last_error(8); return 0; }
        *(WORD **)buf = out;
    } else {
        if (!buf || size <= n) { k32_set_last_error(122); return 0; }
        out = buf;
    }
    for (DWORD i = 0; i <= n; i++) out[i] = (BYTE)tmp[i];
    return n;
}

/* (Ed9 V9) Started by main.c. */
void win_exc_start(void) { win_set_exc((void *)fault_entry); }

static const struct win_export exc_list[] = {
    { "kernel32", "AddVectoredExceptionHandler",  (void *)AddVectoredExceptionHandler },
    { "kernel32", "FormatMessageA",               (void *)FormatMessageA },
    { "kernel32", "FormatMessageW",               (void *)FormatMessageW },
    { "kernel32", "GetErrorMode",                 (void *)GetErrorMode },
    { "kernel32", "RaiseException",               (void *)win_RaiseException },
    { "kernel32", "RemoveVectoredExceptionHandler", (void *)RemoveVectoredExceptionHandler },
    { "kernel32", "RtlCaptureContext",            (void *)win_RtlCaptureContext },
    { "kernel32", "RtlLookupFunctionEntry",       (void *)RtlLookupFunctionEntry },
    { "kernel32", "RtlPcToFileHeader",            (void *)RtlPcToFileHeader },
    { "kernel32", "RtlRestoreContext",            (void *)RtlRestoreContext },
    { "kernel32", "RtlUnwind",                    (void *)win_RtlUnwind },
    { "kernel32", "RtlUnwindEx",                  (void *)win_RtlUnwindEx },
    { "kernel32", "RtlVirtualUnwind",             (void *)RtlVirtualUnwind },
    { "kernel32", "SetErrorMode",                 (void *)SetErrorMode },
    { "kernel32", "SetUnhandledExceptionFilter",  (void *)SetUnhandledExceptionFilter },
    { "kernel32", "UnhandledExceptionFilter",     (void *)UnhandledExceptionFilter },
    { "crt",      "__C_specific_handler",         (void *)C_specific_handler },
};
const struct win_module exc_module = { exc_list, sizeof exc_list / sizeof *exc_list };
