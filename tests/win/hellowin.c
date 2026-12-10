/* hello.c — (Ed9 V2) an ordinary Windows "hello world", built unchanged by
   the standard MinGW-w64 compiler (x86_64-w64-mingw32-gcc). It needs the
   C runtime: printf, its arguments, and its exit code. */
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    printf("Hello, world! (from a real Windows program)\n");
    printf("I got %d argument%s:\n", argc - 1, argc == 2 ? "" : "s");
    for (int i = 0; i < argc; i++) printf("  argv[%d] = \"%s\"\n", i, argv[i]);
    if (argc > 1 && atoi(argv[1]) > 0) return atoi(argv[1]);   /* "hello 300" ends with code 300 */
    return 0;
}
