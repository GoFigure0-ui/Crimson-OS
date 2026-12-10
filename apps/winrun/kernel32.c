/* kernel32.c — (Ed9 V1) Crimson's own versions of the first few functions
   of Windows' kernel32.dll: the console and ending the program. Written
   for Crimson from what the functions are documented to do. */
#include "win.h"

#define STD_INPUT_HANDLE   ((DWORD)-10)
#define STD_OUTPUT_HANDLE  ((DWORD)-11)
#define STD_ERROR_HANDLE   ((DWORD)-12)
#define ERROR_INVALID_HANDLE    6
#define ERROR_INVALID_PARAMETER 87

/* The three console handles: small made-up numbers. Windows programs
   only compare them and hand them back. */
#define H_IN  ((HANDLE)0x10)
#define H_OUT ((HANDLE)0x14)
#define H_ERR ((HANDLE)0x18)

static DWORD last_error;
void k32_set_last_error(DWORD e) { last_error = e; }

static WINAPI DWORD GetLastError(void) { return last_error; }
static WINAPI void SetLastError(DWORD e) { last_error = e; }

static WINAPI HANDLE GetStdHandle(DWORD which) {
    if (which == STD_INPUT_HANDLE)  return H_IN;
    if (which == STD_OUTPUT_HANDLE) return H_OUT;
    if (which == STD_ERROR_HANDLE)  return H_ERR;
    last_error = ERROR_INVALID_HANDLE;
    return (HANDLE)-1;                        /* INVALID_HANDLE_VALUE */
}

/* Windows text ends lines with "\r\n"; Crimson's screen wants "\n". A
   lone '\r' is dropped, and tabs become spaces up to the next multiple
   of 8, which the screen doesn't do itself. */
static int column;
static void console_out(const char *s, DWORD n) {
    char buf[512];
    int used = 0;
    for (DWORD i = 0; i < n; i++) {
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
    if (h != H_OUT && h != H_ERR) { last_error = ERROR_INVALID_HANDLE; return 0; }   /* (files come in V4) */
    if (n && !data) { last_error = ERROR_INVALID_PARAMETER; return 0; }
    console_out(data, n);
    if (written) *written = n;
    return 1;
}

static WINAPI BOOL WriteConsoleA(HANDLE h, const void *data, DWORD n, DWORD *written, void *reserved) {
    (void)reserved;
    return WriteFile(h, data, n, written, 0);
}

static WINAPI __attribute__((noreturn)) void ExitProcess(DWORD code) { exit((int)code); }

const struct win_export win_exports[] = {
    { "kernel32.dll", "ExitProcess",   (void *)ExitProcess },
    { "kernel32.dll", "GetLastError",  (void *)GetLastError },
    { "kernel32.dll", "GetStdHandle",  (void *)GetStdHandle },
    { "kernel32.dll", "SetLastError",  (void *)SetLastError },
    { "kernel32.dll", "WriteConsoleA", (void *)WriteConsoleA },
    { "kernel32.dll", "WriteFile",     (void *)WriteFile },
};
const int win_export_count = sizeof win_exports / sizeof *win_exports;
