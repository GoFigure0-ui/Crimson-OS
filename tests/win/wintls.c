/* wintls.c — (Ed9 V2) tests what V2 added for Windows programs, built
   unchanged by MinGW-w64:
   - a TLS callback that runs before main;
   - its thread-local storage block, found through gs: as Windows does
     (MinGW's _Thread_local variables use a pthreads library instead,
     which needs threads: a later version);
   - gs: pointing at this program's own thread block (NtCurrentTeb), and
     staying so while other threads run (it sleeps 50 times, or as many as asked: "wintls 400");
   - TlsAlloc/TlsSetValue/TlsGetValue;
   - Windows-style printf: %5.2f, %-4d, %x, %I64d, %ld (32-bit), %p,
     snprintf, and an exit code above 255. */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

static int callback_ran;
static void NTAPI on_start(PVOID module, DWORD reason, PVOID reserved) {
    (void)module; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) callback_ran = 1;
}
/* MinGW collects TLS callbacks from the .CRT$XL* sections. */
__attribute__((section(".CRT$XLB"), used)) PIMAGE_TLS_CALLBACK wintls_callback = on_start;

extern ULONG _tls_index;            /* MinGW's start-up code has one */

int main(int argc, char **argv) {
    int sleeps = argc > 1 ? atoi(argv[1]) : 50;
    if (sleeps < 1) sleeps = 50;
    int ok = 1;
    printf("TLS callback ran before main: %s\n", callback_ran ? "yes" : "NO");
    ok &= callback_ran;

    void **tls = *(void ***)((BYTE *)NtCurrentTeb() + 0x58);
    int tls_ok = tls && tls[_tls_index];
    printf("its thread-local storage block (gs:[0x58][%lu]): %s\n", (unsigned long)_tls_index, tls_ok ? "there" : "MISSING");
    ok &= tls_ok;

    BYTE *teb = (BYTE *)NtCurrentTeb();
    int self_ok = *(BYTE **)(teb + 0x30) == teb;
    int stayed = 1;
    for (int i = 0; i < sleeps; i++) {
        Sleep(i % 2 ? 0 : 20);                       /* other threads run meanwhile */
        if ((BYTE *)NtCurrentTeb() != teb) stayed = 0;
    }
    printf("gs: points at its own thread block: %s; kept through %d sleeps: %s\n",
           self_ok ? "yes" : "NO", sleeps, stayed ? "yes" : "NO");
    ok &= self_ok && stayed;

    DWORD slot = TlsAlloc();
    TlsSetValue(slot, (void *)1234);
    printf("TlsGetValue: %d (expected 1234)\n", (int)(INT_PTR)TlsGetValue(slot));
    ok &= (INT_PTR)TlsGetValue(slot) == 1234;

    char buf[96];
    /* (A variable, so GCC doesn't check it as a GNU format: %I64d is
       Windows' own spelling.) */
    const char *format = "[%5.2f|%-4d|%x|%I64d|%ld|%e|%g]";
    int n = snprintf(buf, sizeof buf, format, 3.14159, 7, 255, (long long)1 << 40, -5L, 12345.678, 0.0001);
    printf("%s (%d characters)\n", buf, n);
    const char *want = "[ 3.14|7   |ff|1099511627776|-5|1.234568e+04|0.0001]";
    ok &= strcmp(buf, want) == 0;
    printf("pointer: %p\n", (void *)teb);

    printf(ok ? "All checks passed; ending with code 300.\n" : "SOME CHECKS FAILED.\n");
    return ok ? 300 : 1;
}
