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
#define ERROR_INVALID_ADDRESS   487
#define ERROR_NO_MORE_ITEMS     259

/* The three console handles: small made-up numbers. Windows programs
   only compare them and hand them back. */
#define H_IN  ((HANDLE)0x10)
#define H_OUT ((HANDLE)0x14)
#define H_ERR ((HANDLE)0x18)
#define PROCESS_ID 0x1004                /* made up, but steady */
#define THREAD_ID  0x1008

/* ---------- Errors: kept in the thread block, like Windows ---------- */
void k32_set_last_error(DWORD e) { if (win_teb) *(DWORD *)(win_teb + TEB_LAST_ERROR) = e; }
static WINAPI DWORD GetLastError(void) { return win_teb ? *(DWORD *)(win_teb + TEB_LAST_ERROR) : 0; }
static WINAPI void SetLastError(DWORD e) { k32_set_last_error(e); }

/* ---------- The console ---------- */
static WINAPI HANDLE GetStdHandle(DWORD which) {
    if (which == STD_INPUT_HANDLE)  return H_IN;
    if (which == STD_OUTPUT_HANDLE) return H_OUT;
    if (which == STD_ERROR_HANDLE)  return H_ERR;
    k32_set_last_error(ERROR_INVALID_HANDLE);
    return (HANDLE)-1;                        /* INVALID_HANDLE_VALUE */
}

/* Windows text ends lines with "\r\n"; Crimson's screen wants "\n". A
   lone '\r' is dropped, and tabs become spaces up to the next multiple
   of 8, which the screen doesn't do itself. */
static int column;
void k32_console_out(const char *s, u64 n) {
    char buf[512];
    int used = 0;
    for (u64 i = 0; i < n; i++) {
        char c = s[i];
        if (used > (int)sizeof buf - 9) { print_text(buf, used); used = 0; }
        if (c == '\r') continue;
        if (c == '\t') {
            do { buf[used++] = ' '; column++; } while (column % 8);
            continue;
        }
        buf[used++] = c;
        column = c == '\n' ? 0 : column + 1;
    }
    if (used) print_text(buf, used);
}

static WINAPI BOOL WriteFile(HANDLE h, const void *data, DWORD n, DWORD *written, void *overlapped) {
    (void)overlapped;
    if (written) *written = 0;
    if (h != H_OUT && h != H_ERR) { k32_set_last_error(ERROR_INVALID_HANDLE); return 0; }   /* (files come in V4) */
    if (n && !data) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    k32_console_out(data, n);
    if (written) *written = n;
    return 1;
}

static WINAPI BOOL WriteConsoleA(HANDLE h, const void *data, DWORD n, DWORD *written, void *reserved) {
    (void)reserved;
    return WriteFile(h, data, n, written, 0);
}

static WINAPI __attribute__((noreturn)) void ExitProcess(DWORD code) { ucrt_exit((int)code); }

/* ---------- The program and its thread ---------- */
static WINAPI char *GetCommandLineA(void) { return win_command_line; }
static WINAPI HANDLE GetModuleHandleA(const char *name) {
    if (!name) return win_image;              /* the program itself */
    k32_set_last_error(126);                  /* ERROR_MOD_NOT_FOUND: no DLLs yet */
    return 0;
}
static WINAPI HANDLE GetCurrentProcess(void) { return (HANDLE)-1; }
static WINAPI HANDLE GetCurrentThread(void)  { return (HANDLE)-2; }
static WINAPI DWORD GetCurrentProcessId(void) { return PROCESS_ID; }
static WINAPI DWORD GetCurrentThreadId(void)  { return THREAD_ID; }
static WINAPI BOOL IsDebuggerPresent(void) { return 0; }

static void *unhandled_filter;
static WINAPI void *SetUnhandledExceptionFilter(void *filter) {
    void *old = unhandled_filter;               /* (crashes are explained in V9) */
    unhandled_filter = filter;
    return old;
}

/* ---------- Locks (one thread: they keep count) ---------- */
struct critical_section {                       /* Windows' CRITICAL_SECTION, 40 bytes */
    void *debug; LONG lock_count, recursion; HANDLE owner, sem; u64 spin;
};
static WINAPI void InitializeCriticalSection(struct critical_section *cs) {
    BYTE *b = (BYTE *)cs;
    for (unsigned i = 0; i < sizeof *cs; i++) b[i] = 0;
    cs->lock_count = -1;
}
static WINAPI BOOL InitializeCriticalSectionAndSpinCount(struct critical_section *cs, DWORD spin) {
    (void)spin; InitializeCriticalSection(cs); return 1;
}
static WINAPI void EnterCriticalSection(struct critical_section *cs) {
    cs->lock_count++; cs->recursion++; cs->owner = (HANDLE)(u64)THREAD_ID;
}
static WINAPI BOOL TryEnterCriticalSection(struct critical_section *cs) { EnterCriticalSection(cs); return 1; }
static WINAPI void LeaveCriticalSection(struct critical_section *cs) {
    if (cs->recursion > 0 && --cs->recursion == 0) cs->owner = 0;
    cs->lock_count--;
}
static WINAPI void DeleteCriticalSection(struct critical_section *cs) { (void)cs; }

/* ---------- Thread-local slots (TlsAlloc and friends) ---------- */
static BYTE tls_used[TLS_SLOTS];
static WINAPI DWORD TlsAlloc(void) {
    for (int i = 0; i < TLS_SLOTS; i++)
        if (!tls_used[i]) { tls_used[i] = 1; *teb_u64(TEB_TLS_SLOTS + 8 * i) = 0; return (DWORD)i; }
    k32_set_last_error(ERROR_NO_MORE_ITEMS);
    return 0xFFFFFFFFu;                          /* TLS_OUT_OF_INDEXES */
}
static WINAPI BOOL TlsFree(DWORD i) {
    if (i >= TLS_SLOTS || !tls_used[i]) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    tls_used[i] = 0;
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

/* ---------- Memory: the program's image ----------
   Windows' page protections, as Crimson's 1 read / 2 write / 4 run. */
#define PAGE_NOACCESS 0x01
#define PAGE_READONLY 0x02
#define PAGE_READWRITE 0x04
#define PAGE_WRITECOPY 0x08
#define PAGE_EXECUTE 0x10
#define PAGE_EXECUTE_READ 0x20
#define PAGE_EXECUTE_READWRITE 0x40
#define PAGE_EXECUTE_WRITECOPY 0x80
static DWORD to_page_flags(int prot) {
    if (prot & 4) return prot & 2 ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    if (prot & 2) return PAGE_READWRITE;
    return prot & 1 ? PAGE_READONLY : PAGE_NOACCESS;
}
static int wants_write(DWORD flags) {
    return (flags & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}

struct memory_info {                             /* MEMORY_BASIC_INFORMATION (64-bit), 48 bytes */
    void *base, *allocation_base;
    DWORD allocation_protect; WORD partition, pad1;
    u64 region_size;
    DWORD state, protect, type, pad2;
};

static WINAPI u64 VirtualQuery(const void *addr, struct memory_info *mi, u64 len) {
    u64 a = (u64)addr, img = (u64)win_image;
    if (!mi || len < sizeof *mi) { k32_set_last_error(24); return 0; }        /* ERROR_BAD_LENGTH */
    if (a < img || a >= img + win_image_size) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    u64 page = (a - img) / 4096, pages = win_image_size / 4096, end = page;
    int prot = win_page_prot[page];
    while (end < pages && win_page_prot[end] == prot) end++;
    mi->base = (void *)(img + page * 4096);
    mi->allocation_base = win_image;
    mi->allocation_protect = PAGE_EXECUTE_WRITECOPY;
    mi->partition = 0; mi->pad1 = 0;
    mi->region_size = (end - page) * 4096;
    mi->state = 0x1000;                          /* MEM_COMMIT */
    mi->protect = to_page_flags(prot);
    mi->type = 0x1000000;                        /* MEM_IMAGE */
    mi->pad2 = 0;
    return sizeof *mi;
}

/* MinGW's start-up code makes a part writable for a moment to fix
   addresses in it, then puts it back. Crimson lets data pages do that;
   code never changes, and nothing becomes runnable (a request for
   "runnable and writable" on data is treated as just "writable"). */
static WINAPI BOOL VirtualProtect(void *addr, u64 size, DWORD flags, DWORD *old) {
    u64 a = (u64)addr, img = (u64)win_image;
    if (!size || a < img || a >= img + win_image_size || size > img + win_image_size - a) {
        k32_set_last_error(ERROR_INVALID_ADDRESS);
        return 0;
    }
    u64 first = (a - img) / 4096, last = (a + size - 1 - img) / 4096;
    if (old) *old = to_page_flags(win_page_prot[first]);
    int code = 0;
    for (u64 p = first; p <= last; p++) if (win_page_prot[p] & 4) code = 1;
    if (code) {
        /* Asking code to stay as it is (read and run) is fine; anything else isn't. */
        if (flags == PAGE_EXECUTE_READ || flags == PAGE_EXECUTE) return 1;
        k32_set_last_error(ERROR_ACCESS_DENIED);
        return 0;
    }
    int w = wants_write(flags);
    if (win_protect(addr, (long)size, w) < 0) { k32_set_last_error(ERROR_ACCESS_DENIED); return 0; }
    for (u64 p = first; p <= last; p++) win_page_prot[p] = (BYTE)(1 | (w ? 2 : 0));
    return 1;
}

/* ---------- Time ---------- */
static WINAPI void Sleep(DWORD ms) { sleep_ms(ms); }
static WINAPI DWORD GetTickCount(void) { return (DWORD)uptime_ms(); }
static WINAPI u64 GetTickCount64(void) { return (u64)uptime_ms(); }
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
    { "kernel32", "DeleteCriticalSection",     (void *)DeleteCriticalSection },
    { "kernel32", "EnterCriticalSection",      (void *)EnterCriticalSection },
    { "kernel32", "ExitProcess",               (void *)ExitProcess },
    { "kernel32", "GetCommandLineA",           (void *)GetCommandLineA },
    { "kernel32", "GetCurrentProcess",         (void *)GetCurrentProcess },
    { "kernel32", "GetCurrentProcessId",       (void *)GetCurrentProcessId },
    { "kernel32", "GetCurrentThread",          (void *)GetCurrentThread },
    { "kernel32", "GetCurrentThreadId",        (void *)GetCurrentThreadId },
    { "kernel32", "GetLastError",              (void *)GetLastError },
    { "kernel32", "GetModuleHandleA",          (void *)GetModuleHandleA },
    { "kernel32", "GetStdHandle",              (void *)GetStdHandle },
    { "kernel32", "GetSystemTimeAsFileTime",   (void *)GetSystemTimeAsFileTime },
    { "kernel32", "GetTickCount",              (void *)GetTickCount },
    { "kernel32", "GetTickCount64",            (void *)GetTickCount64 },
    { "kernel32", "InitializeCriticalSection", (void *)InitializeCriticalSection },
    { "kernel32", "InitializeCriticalSectionAndSpinCount", (void *)InitializeCriticalSectionAndSpinCount },
    { "kernel32", "IsDebuggerPresent",         (void *)IsDebuggerPresent },
    { "kernel32", "LeaveCriticalSection",      (void *)LeaveCriticalSection },
    { "kernel32", "QueryPerformanceCounter",   (void *)QueryPerformanceCounter },
    { "kernel32", "QueryPerformanceFrequency", (void *)QueryPerformanceFrequency },
    { "kernel32", "SetLastError",              (void *)SetLastError },
    { "kernel32", "SetUnhandledExceptionFilter", (void *)SetUnhandledExceptionFilter },
    { "kernel32", "Sleep",                     (void *)Sleep },
    { "kernel32", "TlsAlloc",                  (void *)TlsAlloc },
    { "kernel32", "TlsFree",                   (void *)TlsFree },
    { "kernel32", "TlsGetValue",               (void *)TlsGetValue },
    { "kernel32", "TlsSetValue",               (void *)TlsSetValue },
    { "kernel32", "TryEnterCriticalSection",   (void *)TryEnterCriticalSection },
    { "kernel32", "VirtualProtect",            (void *)VirtualProtect },
    { "kernel32", "VirtualQuery",              (void *)VirtualQuery },
    { "kernel32", "WriteConsoleA",             (void *)WriteConsoleA },
    { "kernel32", "WriteFile",                 (void *)WriteFile },
};
const struct win_module k32_module = { k32_list, sizeof k32_list / sizeof *k32_list };
