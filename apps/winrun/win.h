/* win.h — winrun's own pieces (Ed9 V1). winrun runs Windows programs on
   Crimson OS: main.c lays out the .exe and connects it to Crimson's own
   versions of the Windows functions (kernel32.c, ...), listed in one table.
   No Microsoft code: everything here is written for Crimson.

   Windows functions use Microsoft's way of passing arguments (ms_abi),
   and Windows' sizes: DWORD and BOOL are 32 bits, HANDLE 64. */
#ifndef WIN_H
#define WIN_H
#include "myos.h"

#define WINAPI __attribute__((ms_abi))
typedef unsigned int  DWORD;
typedef int           BOOL;
typedef unsigned char BYTE;
typedef unsigned short WORD;
typedef void         *HANDLE;
typedef unsigned long long u64;

/* One Windows function Crimson has: which DLL it belongs to, its name,
   and where it is. */
struct win_export { const char *dll, *name; void *fn; };
extern const struct win_export win_exports[];
extern const int win_export_count;

/* Called when a program calls a function Crimson doesn't have (missing.s):
   names it and ends the program. */
void win_missing(int index) __attribute__((noreturn));

/* The program's name (the .exe's), for messages. */
extern const char *win_program;

/* kernel32.c */
void k32_set_last_error(DWORD e);

#endif
