/* wcwin.c — (Ed9 V4) an ordinary Windows "wc", built unchanged by
   MinGW-w64: counts lines, words and characters with fopen/fread, in the
   same words as Crimson's own wc, so the two can be compared. With no
   files it counts what you type (end with Ctrl+Z). */
#include <stdio.h>

static int count(FILE *f, const char *name) {
    static char buf[8192];
    long lines = 0, words = 0, chars = 0;
    int in_word = 0;
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        for (size_t i = 0; i < n; i++) {
            char c = buf[i];
            chars++;
            if (c == '\n') lines++;
            int space = c == ' ' || c == '\n' || c == '\t' || c == '\r';
            if (!space && !in_word) words++;
            in_word = !space;
        }
    if (ferror(f)) { printf("%s: couldn't read it all\n", name); return 1; }
    printf("%ld lines, %ld words, %ld characters  %s\n", lines, words, chars, name);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) return count(stdin, "(typed)");
    int bad = 0;
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        if (!f) { perror(argv[i]); bad = 1; continue; }
        bad |= count(f, argv[i]);
        fclose(f);
    }
    return bad;
}
