/* linewin.c — (Ed9 V4) an ordinary Windows line reader, built unchanged by
   MinGW-w64: reads lines you type (fgets on stdin) until an empty line or
   Ctrl+Z, numbers them, and saves them to C:\lines.txt. Also shows where
   it is, part of its environment, and a coloured line. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <direct.h>
#include <windows.h>

int main(void) {
    char cwd[260];
    printf("Folder: %s\n", _getcwd(cwd, sizeof cwd) ? cwd : "?");
    printf("TEMP=%s  USERNAME=%s\n", getenv("TEMP"), getenv("USERNAME"));
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    SetConsoleTextAttribute(out, FOREGROUND_GREEN | FOREGROUND_INTENSITY);
    printf("Type some lines (an empty line or Ctrl+Z ends):\n");
    SetConsoleTextAttribute(out, FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE);
    FILE *f = fopen("C:\\lines.txt", "w");
    if (!f) { perror("C:\\lines.txt"); return 1; }
    char line[256];
    int n = 0;
    while (fgets(line, sizeof line, stdin)) {
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (!len) break;
        fprintf(f, "%d: %s\n", ++n, line);
    }
    fclose(f);
    printf("Saved %d line%s to C:\\lines.txt:\n", n, n == 1 ? "" : "s");
    f = fopen("c:\\LINES.TXT", "r");                /* (Windows names: any case) */
    if (!f) { perror("reading it back"); return 1; }
    while (fgets(line, sizeof line, f)) fputs(line, stdout);
    fclose(f);
    return 0;
}
