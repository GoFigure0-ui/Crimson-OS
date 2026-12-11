/* boxwin.c — (Ed9 V4) what a sandboxed Windows program can reach. Built
   unchanged by MinGW-w64; install it (strict) and run it: it writes its
   own C: drive freely, and finds the rest of Crimson out of reach. */
#include <stdio.h>
#include <string.h>
#include <windows.h>

int main(void) {
    char cwd[MAX_PATH];
    GetCurrentDirectoryA(sizeof cwd, cwd);
    printf("Starts in %s\n", cwd);

    FILE *f = fopen("C:\\out.txt", "w");
    printf("Write C:\\out.txt: %s\n", f && fprintf(f, "written by boxwin\n") > 0 ? "done" : "FAILED");
    if (f) fclose(f);
    f = fopen("C:\\out.txt", "r");
    char line[64] = "";
    if (f) { fgets(line, sizeof line, f); fclose(f); }
    printf("Read it back: %s", line[0] ? line : "FAILED\n");

    HANDLE h = CreateFileA("Z:\\big.txt", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    printf("Open Z:\\big.txt (Crimson's own files): %s (error %lu)\n",
           h == INVALID_HANDLE_VALUE ? "refused" : "OPENED", h == INVALID_HANDLE_VALUE ? GetLastError() : 0);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    WIN32_FIND_DATAA d;
    h = FindFirstFileA("Z:\\*", &d);
    printf("List Z:\\ : %s\n", h == INVALID_HANDLE_VALUE ? "refused" : "LISTED");
    if (h != INVALID_HANDLE_VALUE) FindClose(h);
    f = fopen("..\\..\\escape.txt", "w");          /* (".." stops at the top of C:) */
    printf("Write ..\\..\\escape.txt: %s\n", f ? "landed in C:\\ (can't climb out)" : "refused");
    if (f) fclose(f);
    return 0;
}
