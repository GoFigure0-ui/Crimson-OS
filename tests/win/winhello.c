/* winhello.c — (Ed9 V1) the first Windows program for Crimson OS: a
   64-bit .exe (PE32+) that uses only kernel32, with no C runtime. Built on
   the Mac with the x86_64-elf tools in PE mode (see the Makefile), and run
   on Crimson by winrun. Expected: two lines, then exit code 3. */
#define API __attribute__((ms_abi))
API void *GetStdHandle(unsigned n);
API int WriteFile(void *h, const void *b, unsigned n, unsigned *w, void *o);
API void ExitProcess(unsigned c) __attribute__((noreturn));

/* A table of pointers: the linker has to record where they are, so the
   program has relocations (Crimson moves it to a random place). */
const char *lines[] = {             /* not static: kept as data */
    "Hello from a Windows program!\r\n",
    "\tIt runs on Crimson OS.\r\n",
};

static unsigned len(const char *s) { unsigned n = 0; while (s[n]) n++; return n; }

__attribute__((ms_abi, noreturn)) void start(void) {
    void *out = GetStdHandle((unsigned)-11);           /* STD_OUTPUT_HANDLE */
    for (unsigned i = 0; i < sizeof lines / sizeof *lines; i++) {
        unsigned wrote;
        WriteFile(out, lines[i], len(lines[i]), &wrote, 0);
    }
    ExitProcess(3);
}
