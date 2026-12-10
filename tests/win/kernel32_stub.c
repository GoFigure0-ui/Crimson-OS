/* kernel32_stub.c — (Ed9 V1) a stand-in for Windows' kernel32.dll, used
   ONLY when linking the test programs in tests/win, so the linker knows
   which functions come from which DLL. It is never run: on Crimson OS
   those functions come from winrun (apps/winrun). No Microsoft code. */
#define API __attribute__((ms_abi))
API void *GetStdHandle(unsigned n) { (void)n; return 0; }
API int WriteFile(void *h, const void *b, unsigned n, unsigned *w, void *o) { (void)h; (void)b; (void)n; (void)w; (void)o; return 0; }
API int WriteConsoleA(void *h, const void *b, unsigned n, unsigned *w, void *r) { (void)h; (void)b; (void)n; (void)w; (void)r; return 0; }
API void ExitProcess(unsigned c) { (void)c; for (;;) {} }
API unsigned GetLastError(void) { return 0; }
API void SetLastError(unsigned e) { (void)e; }
API int CrimsonNoSuchFunction(void) { return 0; }   /* winrun doesn't have it: tests the "missing" path */
