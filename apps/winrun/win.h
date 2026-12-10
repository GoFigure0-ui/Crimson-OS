/* win.h — winrun's own pieces (Ed9). winrun runs Windows programs on
   Crimson OS: main.c lays out the .exe and connects it to Crimson's own
   versions of the Windows functions (kernel32.c, ucrt.c, ...), each module
   listing its own. No Microsoft code: everything here is written for
   Crimson from what the functions are documented to do.

   Windows functions use Microsoft's way of passing arguments (ms_abi),
   and Windows' sizes: DWORD, LONG and BOOL are 32 bits, HANDLE 64. */
#ifndef WIN_H
#define WIN_H
#include "myos.h"

#define WINAPI __attribute__((ms_abi))
typedef unsigned int   DWORD;
typedef int            LONG;
typedef int            BOOL;
typedef unsigned char  BYTE;
typedef unsigned short WORD;
typedef void          *HANDLE;
typedef unsigned long long u64;
typedef long long      i64;
typedef unsigned long  size_t;

/* One Windows function Crimson has: the DLL it belongs to (as main.c's
   dll_is() understands it), its name, and where it is. */
struct win_export { const char *dll, *name; void *fn; };
struct win_module { const struct win_export *list; int count; };
extern const struct win_module k32_module, ucrt_module;

/* Called when a program calls a function Crimson doesn't have (missing.s):
   names it and ends the program. */
void win_missing(int index) __attribute__((noreturn));

/* ---------- The program (main.c) ---------- */
extern const char *win_program;         /* its name (the .exe's), for messages */
extern char *win_command_line;          /* "name arguments", as Windows gives it */
extern BYTE *win_image;                 /* its laid-out image */
extern u64 win_image_size;
/* Each page's protection now (1 read, 2 write, 4 run), for VirtualQuery
   and VirtualProtect. */
extern BYTE *win_page_prot;

/* ---------- The thread block (TEB) that gs: points at ----------
   Windows programs find their thread's details through gs:. Only the
   fields programs actually read are filled in. */
#define TEB_EXCEPTION_LIST 0x00
#define TEB_STACK_BASE     0x08
#define TEB_STACK_LIMIT    0x10
#define TEB_SELF           0x30
#define TEB_PROCESS_ID     0x40
#define TEB_THREAD_ID      0x48
#define TEB_TLS_POINTER    0x58         /* the program's own thread-local variables */
#define TEB_PEB            0x60
#define TEB_LAST_ERROR     0x68
#define TEB_TLS_SLOTS      0x1480       /* 64 slots for TlsAlloc() */
#define TEB_SIZE           0x2000
#define PEB_IMAGE_BASE     0x10
#define PEB_PROCESS_HEAP   0x30
#define TLS_SLOTS          64
extern BYTE *win_teb, *win_peb;
static inline u64 *teb_u64(int off) { return (u64 *)(win_teb + off); }

/* ---------- Shared helpers ---------- */
void k32_set_last_error(DWORD e);
void k32_console_out(const char *s, u64 n);       /* "\r\n" -> "\n", tabs */
void ucrt_exit(int code) __attribute__((noreturn)); /* atexit functions, then end */

/* printf.c: Windows-style formatting. `ap` is a Windows va_list: a pointer
   to the arguments, 8 bytes each. Output goes to `put`. Returns the
   number of characters. */
typedef void (*win_put_fn)(void *ctx, const char *s, int n);
int win_format(win_put_fn put, void *ctx, const char *fmt, char *ap);

#endif
