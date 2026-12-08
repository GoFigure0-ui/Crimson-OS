/* wc.c — counts the lines, words and characters in files. Try: wc notes */
#include "myos.h"

int main(int argc, char **argv) {
    if (argc < 2) { print("usage: wc <file> [more files]\n"); return 1; }
    static char buf[4096];
    for (int f = 1; f < argc; f++) {
        long lines = 0, words = 0, chars = 0, offset = 0;
        int in_word = 0;
        for (;;) {
            long n = file_read(argv[f], offset, buf, sizeof buf);
            if (n < 0) { print(argv[f]); print(": "); print(error_text(n)); print("\n"); break; }
            if (n == 0) {
                print_num(lines); print(" lines, "); print_num(words); print(" words, ");
                print_num(chars); print(" characters  "); print(argv[f]); print("\n");
                break;
            }
            for (long i = 0; i < n; i++) {
                char c = buf[i];
                chars++;
                if (c == '\n') lines++;
                int space = c == ' ' || c == '\n' || c == '\t' || c == '\r';
                if (!space && !in_word) words++;
                in_word = !space;
            }
            offset += n;
        }
    }
    return 0;
}
