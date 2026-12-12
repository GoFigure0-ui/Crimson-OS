/* excwin.c — (Ed9 V9) checks Crimson's Windows exceptions, built
   unchanged by MinGW-w64. Each check prints PASS or FAIL.
     excwin           run the checks (faults caught and recovered from)
     excwin null      write through a null pointer (a crash report)
     excwin read      read from an address it doesn't have
     excwin div       divide by zero
     excwin int3      a breakpoint
     excwin nx        run code in its data
     excwin raise     RaiseException nobody handles
     excwin twice     a handler that itself crashes
     excwin deep      call itself forever (out of stack) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static int fails;
static char failed[1024];
static void check(int ok, const char *what) {
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        fails++;
        if (strlen(failed) + strlen(what) + 8 < sizeof failed) { strcat(failed, "  - "); strcat(failed, what); strcat(failed, "\n"); }
    }
}
static ULONG_PTR off(void *p) { return (ULONG_PTR)p - (ULONG_PTR)GetModuleHandleA(NULL); }

/* Each risky instruction has a label before it (where it is) and after
   (where to carry on); the handler moves Rip to the second. */
static volatile ULONG_PTR fault_at, resume_at;
static volatile DWORD seen_code, seen_flags;
static volatile ULONG_PTR seen_addr, seen_info0, seen_info1, seen_params;
static void note(EXCEPTION_POINTERS *e) {
    seen_code = e->ExceptionRecord->ExceptionCode;
    seen_flags = e->ExceptionRecord->ExceptionFlags;
    seen_addr = (ULONG_PTR)e->ExceptionRecord->ExceptionAddress;
    seen_params = e->ExceptionRecord->NumberParameters;
    seen_info0 = e->ExceptionRecord->ExceptionInformation[0];
    seen_info1 = e->ExceptionRecord->ExceptionInformation[1];
}
static LONG CALLBACK vectored(EXCEPTION_POINTERS *e) {
    note(e);
    if (e->ExceptionRecord->ExceptionCode == 0xE0001234) return EXCEPTION_CONTINUE_EXECUTION;   /* a raised one: just go on */
    if (e->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && e->ExceptionRecord->ExceptionInformation[0] == 8) {
        e->ContextRecord->Rip = *(DWORD64 *)e->ContextRecord->Rsp;   /* ran into data: return to the caller */
        e->ContextRecord->Rsp += 8;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    e->ContextRecord->Rip = resume_at;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static int write_to(volatile int *p) {
    int r;
    __asm__ volatile ("leaq 0f(%%rip), %%rdx\n movq %%rdx, fault_at(%%rip)\n leaq 1f(%%rip), %%rdx\n movq %%rdx, resume_at(%%rip)\n"
                      "0: movl $5, (%1)\n movl $0, %0\n jmp 2f\n1: movl $1, %0\n2:" : "=r"(r) : "r"(p) : "rdx", "memory");
    return r;
}
static int read_from(volatile int *p) {
    int r;
    __asm__ volatile ("leaq 0f(%%rip), %%rdx\n movq %%rdx, fault_at(%%rip)\n leaq 1f(%%rip), %%rdx\n movq %%rdx, resume_at(%%rip)\n"
                      "0: movl (%1), %%edx\n movl $0, %0\n jmp 2f\n1: movl $1, %0\n2:" : "=r"(r) : "r"(p) : "rdx", "memory");
    return r;
}
static int divide(int a, int b) {
    int r;
    __asm__ volatile ("leaq 0f(%%rip), %%r8\n movq %%r8, fault_at(%%rip)\n leaq 1f(%%rip), %%r8\n movq %%r8, resume_at(%%rip)\n"
                      "movl %1, %%eax\n cltd\n0: idivl %2\n movl $0, %0\n jmp 2f\n1: movl $1, %0\n2:" : "=r"(r) : "r"(a), "r"(b) : "rax", "rdx", "r8", "memory");
    return r;
}
static int breakpoint(void) {
    int r;
    __asm__ volatile ("leaq 0f(%%rip), %%rdx\n movq %%rdx, fault_at(%%rip)\n leaq 1f(%%rip), %%rdx\n movq %%rdx, resume_at(%%rip)\n"
                      "0: int3\n movl $0, %0\n jmp 2f\n1: movl $1, %0\n2:" : "=r"(r) :: "rdx", "memory");
    return r;
}

/* __try / __except, as MSVC would emit it: a guarded range, a "1"
   filter (always handle) and where the __except block is, in the
   function's handler data, for __C_specific_handler. */
int guarded_write(int *p);
__asm__(
    ".text\n.globl guarded_write\n.def guarded_write; .scl 2; .type 32; .endef\n"
    ".seh_proc guarded_write\nguarded_write:\n"
    "  subq $40, %rsp\n  .seh_stackalloc 40\n  .seh_endprologue\n"
    "  .seh_handler __C_specific_handler, @except\n"
    "  .seh_handlerdata\n  .long 1\n  .rva .Lg_begin, .Lg_end\n  .long 1\n  .rva .Lg_target\n"
    "  .text\n"
    ".Lg_begin:\n  movl $7, (%rcx)\n  nop\n.Lg_end:\n"
    "  xorl %eax, %eax\n  addq $40, %rsp\n  ret\n"
    ".Lg_target:\n  movl $1, %eax\n  addq $40, %rsp\n  ret\n"
    "  .seh_endproc\n");

/* Walking the stack by hand: three functions deep, unwind one frame. */
static volatile ULONG_PTR caller_of_c;
static __attribute__((noinline)) int walk_c(void) {
    CONTEXT ctx;
    RtlCaptureContext(&ctx);
    ULONG64 base = 0;
    PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &base, NULL);
    if (!fn || base != (ULONG64)GetModuleHandleA(NULL)) return 0;
    void *data; ULONG64 frame;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fn, &ctx, &data, &frame, NULL);
    return ctx.Rip == (DWORD64)__builtin_return_address(0);
}
static __attribute__((noinline)) int walk_b(void) { int r = walk_c(); __asm__ volatile (""); return r; }
static __attribute__((noinline)) int walk_a(void) { int r = walk_b(); __asm__ volatile (""); return r; }

static LONG WINAPI filter_recover(EXCEPTION_POINTERS *e) { note(e); e->ContextRecord->Rip = resume_at; return EXCEPTION_CONTINUE_EXECUTION; }
static LONG CALLBACK crashing_handler(EXCEPTION_POINTERS *e) { (void)e; *(volatile int *)8 = 1; return EXCEPTION_CONTINUE_EXECUTION; }
static __attribute__((noinline)) int forever(int n) { volatile char pad[256]; pad[0] = (char)n; return forever(n + 1) + pad[0]; }

static int checks(void) {
    void *h = AddVectoredExceptionHandler(1, vectored);
    check(h != NULL, "AddVectoredExceptionHandler");

    check(write_to(NULL) == 1, "write through a null pointer: caught, and carried on");
    check(seen_code == EXCEPTION_ACCESS_VIOLATION && seen_params == 2 && seen_info0 == 1 && seen_info1 == 0,
          "  ...an access violation, writing, at address 0");
    check(seen_addr == fault_at, "  ...at the right instruction");

    check(read_from((int *)0x1234) == 1, "read from 0x1234: caught");
    check(seen_code == EXCEPTION_ACCESS_VIOLATION && seen_info0 == 0 && seen_info1 == 0x1234, "  ...reading, at 0x1234");

    check(divide(7, 0) == 1, "divide by zero: caught");
    check(seen_code == EXCEPTION_INT_DIVIDE_BY_ZERO && seen_addr == fault_at, "  ...EXCEPTION_INT_DIVIDE_BY_ZERO, at the idiv");

    check(breakpoint() == 1 && seen_code == EXCEPTION_BREAKPOINT && seen_addr == fault_at, "int3: EXCEPTION_BREAKPOINT, at the int3");

    unsigned char *data = malloc(16);
    data[0] = 0xC3;                                   /* "ret", in data: never runnable */
    seen_code = 0;
    ((void (*)(void))data)();
    check(seen_code == EXCEPTION_ACCESS_VIOLATION && seen_info0 == 8 && seen_info1 == (ULONG_PTR)data,
          "running code in its data: an access violation (run), and back");
    free(data);

    ULONG_PTR args[2] = { 11, 22 };
    seen_code = 0;
    RaiseException(0xE0001234, 0, 2, args);
    check(seen_code == 0xE0001234 && seen_params == 2 && seen_info0 == 11 && seen_info1 == 22, "RaiseException: seen with its 2 values, and returned");

    int ok = 1;
    for (int i = 0; i < 100; i++) if (write_to(NULL) != 1) ok = 0;
    check(ok, "100 faults in a row, each caught");

    check(RemoveVectoredExceptionHandler(h), "RemoveVectoredExceptionHandler");
    SetUnhandledExceptionFilter(filter_recover);
    check(write_to(NULL) == 1 && seen_code == EXCEPTION_ACCESS_VIOLATION, "the unhandled-exception filter catches one too");
    SetUnhandledExceptionFilter(NULL);

    int target = 0;
    check(guarded_write(&target) == 0 && target == 7, "__try block (assembly): no fault, the normal way out");
    check(guarded_write(NULL) == 1, "__try/__except: a null write lands in the __except block");

    check(walk_a(), "RtlCaptureContext + RtlLookupFunctionEntry + RtlVirtualUnwind: one frame up is the caller");

    char *msg = NULL;
    DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, ERROR_FILE_NOT_FOUND, 0, (char *)&msg, 0, NULL);
    check(n > 0 && msg && strstr(msg, "cannot find the file"), "FormatMessageA: ERROR_FILE_NOT_FOUND's text");
    LocalFree(msg);

    if (fails) printf("\n%d FAILED:\n%s", fails, failed);
    else printf("\nAll exception checks passed.\n");
    return fails ? 1 : 0;
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    printf("(excwin is at %p; main is at +0x%llx)\n", (void *)GetModuleHandleA(NULL), (unsigned long long)off((void *)main));
    fflush(stdout);
    if (!strcmp(mode, "null"))  { printf("write_to is at +0x%llx\n", (unsigned long long)off((void *)write_to)); fflush(stdout); write_to(NULL); }
    if (!strcmp(mode, "read"))  { read_from((int *)0x50000000); }
    if (!strcmp(mode, "div"))   { divide(1, 0); }
    if (!strcmp(mode, "int3"))  { breakpoint(); }
    if (!strcmp(mode, "nx"))    { unsigned char *d = malloc(16); d[0] = 0xC3; ((void (*)(void))d)(); }
    if (!strcmp(mode, "raise")) { RaiseException(0xE0000001, 0, 0, NULL); printf("It returned!\n"); }
    if (!strcmp(mode, "twice")) { AddVectoredExceptionHandler(1, crashing_handler); write_to(NULL); }
    if (!strcmp(mode, "deep"))  { forever(0); }
    if (mode[0]) { printf("It wasn't stopped!\n"); return 1; }
    return checks();
}
