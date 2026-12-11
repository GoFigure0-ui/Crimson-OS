/* filewin.c — (Ed9 V4) checks Crimson's Windows file functions, built
   unchanged by MinGW-w64. Each check prints PASS or FAIL.
     filewin             run the checks (in C:\check)
     filewin big <file> <bytes>   write a text file that size (for wc)
     filewin walk <count>         make <count> files in C:\walk and find them all */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <windows.h>

static int fails;
static char failed[1024];
static void check(int ok, const char *what) {
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        fails++;
        printf("      (last error %lu)\n", GetLastError());
        if (strlen(failed) + strlen(what) + 8 < sizeof failed) { strcat(failed, "  - "); strcat(failed, what); strcat(failed, "\n"); }
    }
}

static int big(const char *name, long bytes) {
    FILE *f = fopen(name, "wb");
    if (!f) { perror(name); return 1; }
    static const char *words[] = { "crimson", "window", "file", "a", "of", "the", "program", "disk", "seek", "drive" };
    unsigned x = 12345;
    long n = 0;
    while (n < bytes) {
        x = x * 1103515245 + 12345;
        const char *w = words[(x >> 16) % 10];
        char sep = (x >> 8) % 9 == 0 ? '\n' : ' ';
        long len = (long)strlen(w);
        if (n + len + 1 > bytes) { while (n < bytes) { fputc('x', f); n++; } break; }
        fputs(w, f); fputc(sep, f);
        n += len + 1;
    }
    fclose(f);
    printf("Wrote %ld bytes to %s\n", n, name);
    return 0;
}

static int walk(int count) {
    CreateDirectoryA("C:\\walk", NULL);
    char name[64];
    for (int i = 0; i < count; i++) {
        sprintf(name, "C:\\walk\\f%04d.txt", i);
        FILE *f = fopen(name, "w");
        if (!f) { printf("couldn't make %s\n", name); return 1; }
        fprintf(f, "%d\n", i);
        fclose(f);
    }
    WIN32_FIND_DATAA d;
    HANDLE h = FindFirstFileA("C:\\walk\\*.txt", &d);
    int found = 0;
    long total = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do { found++; total += d.nFileSizeLow; } while (FindNextFileA(h, &d));
        FindClose(h);
    }
    printf("Made %d files, found %d (%ld bytes)\n", count, found, total);
    return found == count ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "big")) return big(argv[2], atol(argv[3]));
    if (argc == 3 && !strcmp(argv[1], "walk")) return walk(atoi(argv[2]));

    char buf[300];
    DWORD n;
    CreateDirectoryA("C:\\check", NULL);
    check(SetCurrentDirectoryA("C:\\check"), "SetCurrentDirectory C:\\check");
    GetCurrentDirectoryA(sizeof buf, buf);
    check(!strcmp(buf, "C:\\check"), "GetCurrentDirectory says C:\\check");

    /* Writing, seeking, writing in the middle, cutting short. */
    HANDLE h = CreateFileA("data.bin", GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    check(h != INVALID_HANDLE_VALUE, "CreateFile data.bin (CREATE_ALWAYS)");
    char block[100];
    for (int i = 0; i < 100; i++) block[i] = (char)('a' + i % 26);
    check(WriteFile(h, block, 100, &n, NULL) && n == 100, "WriteFile 100 bytes");
    check(SetFilePointer(h, 50, NULL, FILE_BEGIN) == 50, "SetFilePointer to 50");
    check(WriteFile(h, "XYZ", 3, &n, NULL) && n == 3, "WriteFile XYZ at 50");
    LARGE_INTEGER to, at;
    to.QuadPart = 60;
    check(SetFilePointerEx(h, to, &at, FILE_BEGIN) && at.QuadPart == 60, "SetFilePointerEx to 60");
    check(SetEndOfFile(h), "SetEndOfFile at 60");
    check(GetFileSize(h, NULL) == 60, "GetFileSize is 60");
    SetFilePointer(h, 48, NULL, FILE_BEGIN);
    char got[16] = { 0 };
    check(ReadFile(h, got, 10, &n, NULL) && n == 10 && !memcmp(got, "wxXYZbcdef", 10), "ReadFile around the change");
    check(ReadFile(h, got, 10, &n, NULL) && n == 2, "ReadFile stops at the end");
    to.QuadPart = 200;
    SetFilePointerEx(h, to, NULL, FILE_BEGIN);
    check(WriteFile(h, "!", 1, &n, NULL), "WriteFile past the end");
    SetFilePointer(h, 60, NULL, FILE_BEGIN);
    memset(got, 1, sizeof got);
    check(ReadFile(h, got, 4, &n, NULL) && n == 4 && !got[0] && !got[3], "the gap reads as zeros");
    CloseHandle(h);

    /* Dispositions. */
    h = CreateFileA("data.bin", GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    check(h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_EXISTS, "CREATE_NEW on a file there: ERROR_FILE_EXISTS");
    h = CreateFileA("nothere.txt", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    check(h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_NOT_FOUND, "OPEN_EXISTING on no file: ERROR_FILE_NOT_FOUND");
    h = CreateFileA("DATA.BIN", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    check(h != INVALID_HANDLE_VALUE && GetFileSize(h, NULL) == 201, "opens DATA.BIN (any case), 201 bytes");
    CloseHandle(h);
    h = CreateFileA("data.bin", GENERIC_WRITE, 0, NULL, TRUNCATE_EXISTING, 0, NULL);
    check(h != INVALID_HANDLE_VALUE && GetFileSize(h, NULL) == 0, "TRUNCATE_EXISTING empties it");
    CloseHandle(h);

    /* Names with spaces and accents, wide names. */
    FILE *f = fopen("C:\\check\\my notes.txt", "w");
    check(f != NULL, "fopen \"my notes.txt\" (a space)");
    if (f) { fprintf(f, "line one\nline two\n"); fclose(f); }
    f = fopen("my notes.txt", "r");
    check(f && fgets(buf, sizeof buf, f) && !strcmp(buf, "line one\n"), "fgets reads it back");
    if (f) fclose(f);
    h = CreateFileW(L"caf\u00e9.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    check(h != INVALID_HANDLE_VALUE, "CreateFileW caf\xc3\xa9.txt (an accent)");
    CloseHandle(h);

    /* Finding files. */
    WIN32_FIND_DATAA d;
    int dots = 0, spaced = 0, accent = 0, files = 0;
    h = FindFirstFileA("C:\\check\\*", &d);
    check(h != INVALID_HANDLE_VALUE, "FindFirstFile C:\\check\\*");
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(d.cFileName, ".") || !strcmp(d.cFileName, "..")) dots++;
            else files++;
            if (!strcmp(d.cFileName, "my notes.txt")) spaced = 1;
            if (!strcmp(d.cFileName, "caf\xc3\xa9.txt")) accent = 1;
        } while (FindNextFileA(h, &d));
        check(GetLastError() == ERROR_NO_MORE_FILES, "FindNextFile ends with ERROR_NO_MORE_FILES");
        FindClose(h);
    }
    check(dots == 2 && files == 3, "finds . and .. and 3 files");
    check(spaced && accent, "names come back with their space and accent");
    h = FindFirstFileA("C:\\check\\*.TXT", &d);
    int txt = 0;
    if (h != INVALID_HANDLE_VALUE) { do txt++; while (FindNextFileA(h, &d)); FindClose(h); }
    check(txt == 2, "*.TXT finds the 2 .txt files");

    /* Moving, copying, attributes, deleting. */
    check(CopyFileA("my notes.txt", "copy.txt", TRUE), "CopyFile");
    check(!CopyFileA("my notes.txt", "copy.txt", TRUE) && GetLastError() == ERROR_FILE_EXISTS, "CopyFile won't overwrite when told not to");
    check(MoveFileA("copy.txt", "moved.txt"), "MoveFile");
    check(GetFileAttributesA("moved.txt") == FILE_ATTRIBUTE_ARCHIVE, "GetFileAttributes: a file");
    check(GetFileAttributesA("C:\\check") & FILE_ATTRIBUTE_DIRECTORY, "GetFileAttributes: a folder");
    check(GetFileAttributesA("copy.txt") == INVALID_FILE_ATTRIBUTES, "copy.txt is gone");
    struct _stat64 st;
    check(_stat64("moved.txt", &st) == 0 && st.st_size == 18 && (st.st_mode & _S_IFREG), "_stat64: 18 bytes, a file");
    check(DeleteFileA("moved.txt"), "DeleteFile");
    check(CreateDirectoryA("sub", NULL) && !CreateDirectoryA("sub", NULL) && GetLastError() == ERROR_ALREADY_EXISTS, "CreateDirectory (and again: ERROR_ALREADY_EXISTS)");
    check(RemoveDirectoryA("sub"), "RemoveDirectory");

    /* Paths and the environment. */
    n = GetFullPathNameA("..\\check\\.\\data.bin", sizeof buf, buf, NULL);
    check(n && !strcmp(buf, "C:\\check\\data.bin"), "GetFullPathName ..\\check\\.\\data.bin");
    n = GetTempPathA(sizeof buf, buf);
    check(n && !strcmp(buf, "C:\\Temp\\"), "GetTempPath is C:\\Temp\\");
    check(GetEnvironmentVariableA("SystemRoot", buf, sizeof buf) && !strcmp(buf, "C:\\Windows"), "SystemRoot is C:\\Windows");
    check(SetEnvironmentVariableA("CRIMSON_TEST", "yes") && getenv("CRIMSON_TEST") && !strcmp(getenv("CRIMSON_TEST"), "yes"), "SetEnvironmentVariable, then getenv");
    WCHAR w[16];
    int wn = MultiByteToWideChar(CP_UTF8, 0, "caf\xc3\xa9", -1, w, 16);
    check(wn == 5 && w[3] == 0xE9, "MultiByteToWideChar (UTF-8)");
    int bn = WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, sizeof buf, NULL, NULL);
    check(bn == 6 && !strcmp(buf, "caf\xc3\xa9"), "WideCharToMultiByte back");

    /* Leave the files where the user can look: C:\check. */
    printf("\n%s: %d check%s failed.\n%s", fails ? "Some FAILED" : "All passed", fails, fails == 1 ? "" : "s", failed);
    return fails ? 1 : 0;
}
