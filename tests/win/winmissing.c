/* winmissing.c — (Ed9 V1) a Windows test program that needs a function
   Crimson doesn't have (CrimsonNoSuchFunction, from the stub kernel32).
   Expected: winrun lists it before starting, the program prints its line,
   then stops with "...isn't supported yet" when it calls it. */
#define API __attribute__((ms_abi))
API void *GetStdHandle(unsigned n);
API int WriteConsoleA(void *h, const void *b, unsigned n, unsigned *w, void *r);
API void ExitProcess(unsigned c) __attribute__((noreturn));
API int CrimsonNoSuchFunction(void);

__attribute__((ms_abi, noreturn)) void start(void) {
    static const char msg[] = "About to call a function Crimson doesn't have...\r\n";
    unsigned wrote;
    WriteConsoleA(GetStdHandle((unsigned)-11), msg, sizeof msg - 1, &wrote, 0);
    CrimsonNoSuchFunction();
    ExitProcess(0);
}
