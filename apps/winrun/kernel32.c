/* kernel32.c — Crimson's own versions of Windows' kernel32.dll functions
   (Ed9 V1: the console and ending; V2: what every MinGW program's start-up
   code needs: critical sections, thread-local slots, memory queries, time).
   Written for Crimson from what the functions are documented to do.
   Crimson's Windows programs have one thread for now (threads: V8), so
   locks only need to keep count. */
#include "win.h"

#define STD_INPUT_HANDLE   ((DWORD)-10)
#define STD_OUTPUT_HANDLE  ((DWORD)-11)
#define STD_ERROR_HANDLE   ((DWORD)-12)
#define ERROR_ACCESS_DENIED     5
#define ERROR_INVALID_HANDLE    6
#define ERROR_INVALID_PARAMETER 87
#define ERROR_NO_MORE_ITEMS     259

/* The three console handles: small made-up numbers. Windows programs
   only compare them and hand them back. */
#define H_IN  ((HANDLE)0x10)
#define H_OUT ((HANDLE)0x14)
#define H_ERR ((HANDLE)0x18)
#define PROCESS_ID 0x1004                /* made up, but steady */

/* ---------- Errors: kept in the thread block, like Windows ---------- */
void k32_set_last_error(DWORD e) { BYTE *t = cur_teb(); if (t) *(DWORD *)(t + TEB_LAST_ERROR) = e; }
static WINAPI DWORD GetLastError(void) { BYTE *t = cur_teb(); return t ? *(DWORD *)(t + TEB_LAST_ERROR) : 0; }
static WINAPI void SetLastError(DWORD e) { k32_set_last_error(e); }

static WINAPI __attribute__((noreturn)) void ExitProcess(DWORD code) { ucrt_exit((int)code); }

/* ---------- The program and its thread ---------- */
/* (Ed9 V6) STARTUPINFO (104 bytes): nothing special asked for, so a GUI
   program shows its window the default way. */
static WINAPI void GetStartupInfoA(BYTE *si) {
    if (!si) return;
    for (int i = 0; i < 104; i++) si[i] = 0;
    *(DWORD *)si = 104;
}
static WINAPI BOOL IsDBCSLeadByte(BYTE c) { (void)c; return 0; }      /* (no double-byte code pages) */
static WINAPI char *GetCommandLineA(void) { return win_command_line; }
static WINAPI HANDLE GetModuleHandleA(const char *name) {
    if (!name) return win_image;              /* the program itself */
    k32_set_last_error(126);                  /* ERROR_MOD_NOT_FOUND: no DLLs yet */
    return 0;
}
static WINAPI HANDLE GetCurrentProcess(void) { return (HANDLE)-1; }
static WINAPI DWORD GetCurrentProcessId(void) { return PROCESS_ID; }
static WINAPI BOOL IsDebuggerPresent(void) { return 0; }

static void *unhandled_filter;
static WINAPI void *SetUnhandledExceptionFilter(void *filter) {
    void *old = unhandled_filter;               /* (crashes are explained in V9) */
    unhandled_filter = filter;
    return old;
}

/* (Ed9 V8) Locks and threads are in threads.c. */

/* ---------- Thread-local slots (TlsAlloc and friends) ---------- */
static BYTE tls_used[TLS_SLOTS];
/* (Ed9 V8) pthread keys (threads.c) share the slots. */
int  win_tls_slot_used(int i) { return tls_used[i]; }
void win_tls_slot_take(int i) { tls_used[i] = 1; }
void win_tls_slot_give(int i) { tls_used[i] = 0; win_threads_clear_slot(i); }
static WINAPI DWORD TlsAlloc(void) {
    for (int i = 0; i < TLS_SLOTS; i++)
        if (!tls_used[i]) { tls_used[i] = 1; win_threads_clear_slot(i); return (DWORD)i; }
    k32_set_last_error(ERROR_NO_MORE_ITEMS);
    return 0xFFFFFFFFu;                          /* TLS_OUT_OF_INDEXES */
}
static WINAPI BOOL TlsFree(DWORD i) {
    if (i >= TLS_SLOTS || !tls_used[i]) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    tls_used[i] = 0;
    win_threads_clear_slot((int)i);
    return 1;
}
static WINAPI void *TlsGetValue(DWORD i) {
    if (i >= TLS_SLOTS) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    k32_set_last_error(0);                       /* (Windows does this: 0 may be a real value) */
    return (void *)*teb_u64(TEB_TLS_SLOTS + 8 * i);
}
static WINAPI BOOL TlsSetValue(DWORD i, void *v) {
    if (i >= TLS_SLOTS) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    *teb_u64(TEB_TLS_SLOTS + 8 * i) = (u64)v;
    return 1;
}

/* (Ed9 V7) Memory (VirtualAlloc, VirtualProtect, heaps...) is in memory.c. */

/* ---------- Time ---------- */
static WINAPI void Sleep(DWORD ms) { sleep_ms(ms); }
static WINAPI DWORD GetTickCount(void) { return (DWORD)uptime_ms(); }
static WINAPI u64 GetTickCount64(void) { return (u64)uptime_ms(); }
/* (Ed9 V5) A tone through Crimson's sound card (or the PC speaker). */
static WINAPI BOOL Beep(DWORD hz, DWORD ms) {
    if (hz < 37 || hz > 32767) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    beep((int)hz, (int)(ms > 10000 ? 10000 : ms));
    return 1;
}
static WINAPI BOOL QueryPerformanceFrequency(i64 *f) { if (f) *f = 1000000; return 1; }
static WINAPI BOOL QueryPerformanceCounter(i64 *c) { if (c) *c = (i64)uptime_ms() * 1000; return 1; }

/* FILETIME: 100-nanosecond steps since 1 January 1601 (UTC). */
static i64 days_from_civil(int y, int m, int d) {       /* days since 1970-01-01 */
    y -= m <= 2;
    i64 era = (y >= 0 ? y : y - 399) / 400;
    int yoe = (int)(y - era * 400);
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
static WINAPI void GetSystemTimeAsFileTime(u64 *ft) {
    struct date_time t;
    if (date_time(&t) < 0) { if (ft) *ft = 0; return; }
    i64 secs = days_from_civil(t.year, t.month, t.day) * 86400 + t.hour * 3600 + t.minute * 60 + t.second;
    if (ft) *ft = (u64)(secs + 11644473600LL) * 10000000ULL;
}

static const struct win_export k32_list[] = {
    { "kernel32", "Beep",                      (void *)Beep },
    { "kernel32", "ExitProcess",               (void *)ExitProcess },
    { "kernel32", "GetCommandLineA",           (void *)GetCommandLineA },
    { "kernel32", "GetCurrentProcess",         (void *)GetCurrentProcess },
    { "kernel32", "GetCurrentProcessId",       (void *)GetCurrentProcessId },
    { "kernel32", "GetLastError",              (void *)GetLastError },
    { "kernel32", "GetModuleHandleA",          (void *)GetModuleHandleA },
    { "kernel32", "GetStartupInfoA",           (void *)GetStartupInfoA },
    { "kernel32", "GetStartupInfoW",           (void *)GetStartupInfoA },
    { "kernel32", "IsDBCSLeadByte",            (void *)IsDBCSLeadByte },
    { "kernel32", "GetSystemTimeAsFileTime",   (void *)GetSystemTimeAsFileTime },
    { "kernel32", "GetTickCount",              (void *)GetTickCount },
    { "kernel32", "GetTickCount64",            (void *)GetTickCount64 },
    { "kernel32", "IsDebuggerPresent",         (void *)IsDebuggerPresent },
    { "kernel32", "QueryPerformanceCounter",   (void *)QueryPerformanceCounter },
    { "kernel32", "QueryPerformanceFrequency", (void *)QueryPerformanceFrequency },
    { "kernel32", "SetLastError",              (void *)SetLastError },
    { "kernel32", "SetUnhandledExceptionFilter", (void *)SetUnhandledExceptionFilter },
    { "kernel32", "Sleep",                     (void *)Sleep },
    { "kernel32", "TlsAlloc",                  (void *)TlsAlloc },
    { "kernel32", "TlsFree",                   (void *)TlsFree },
    { "kernel32", "TlsGetValue",               (void *)TlsGetValue },
    { "kernel32", "TlsSetValue",               (void *)TlsSetValue },
};
const struct win_module k32_module = { k32_list, sizeof k32_list / sizeof *k32_list };
