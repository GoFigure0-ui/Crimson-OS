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
extern const struct win_module k32_module, ucrt_module, k32_file_module, crt_io_module, user32_module, gdi_module, mem_module;

/* (Ed9 V7) memory.c: the C runtime's malloc is the process heap's. */
void *win_malloc(u64 n);
void  win_free(void *p);
void *win_realloc(void *p, u64 n);
u64   win_msize(void *p);
HANDLE win_process_heap(void);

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
#define TEB_DEALLOCATION_STACK 0x1478   /* (Ed9 V7) the stack reservation's start */
#define TEB_TLS_SLOTS      0x1480       /* 64 slots for TlsAlloc() */
#define TEB_SIZE           0x2000
#define PEB_IMAGE_BASE     0x10
#define PEB_PROCESS_HEAP   0x30
#define TLS_SLOTS          64
extern BYTE *win_teb, *win_peb;
/* (Ed9 V8) The running thread's own block: gs:[0x30] once the first one
   is set up (win_teb_ready), the main thread's before that. */
extern int win_teb_ready;
static inline BYTE *cur_teb(void) {
    if (!win_teb_ready) return win_teb;
    u64 t;
    __asm__ volatile ("mov %%gs:0x30, %0" : "=r"(t));
    return (BYTE *)t;
}
static inline u64 *teb_u64(int off) { return (u64 *)(cur_teb() + off); }
#define TEB_ERRNO   0x1F00              /* (Ed9 V8) the C runtime's errno, per thread */
#define TEB_WTHREAD 0x1F08              /* (Ed9 V8) its thread object (threads.c) */
int *win_errno_ptr(void);
#define errno_ (*win_errno_ptr())
/* (Ed9 V8) One lock for winrun's own short tables (handles, fds, FILEs). */
extern struct lock win_lock;
/* threads.c */
extern const struct win_module thread_module;
int  win_sync_close(HANDLE h);          /* 1: it was a thread/event/... handle (closed) */
void win_threads_clear_slot(int i);     /* TlsAlloc/TlsFree: that slot is 0 in every thread */
void win_threads_main(void);            /* the main thread's own object (main.c) */
void win_threads_setup(u64 tls_start, u64 tls_end, u64 tls_zero, const u64 *callbacks, int ncallbacks, u64 stack_reserve);
DWORD win_thread_id(void);
extern const struct win_module pthread_module;
/* (Ed9 V9) exc.c: exceptions and crash reports. */
extern const struct win_module exc_module, ucrt_more_module;
extern const struct win_module dialog_module;            /* (Ed9 V10) dialog.c */
void win_rsrc_setup(u64 rva, u64 size);
extern int win_gui;                     /* a Windows GUI program (subsystem 2) */
void win_exc_setup(u64 pdata_rva, u64 pdata_size);
void win_exc_start(void);
const char *win_export_near(u64 addr, const char **dll);   /* the Crimson function an address is in (or just after) */
int  win_message_box(const char *text, const char *caption, unsigned type);
int  win_tls_slot_used(int i);
void win_tls_slot_take(int i);
void win_tls_slot_give(int i);

/* ---------- Shared helpers ---------- */
void k32_set_last_error(DWORD e);
void k32_console_out(const char *s, u64 n);       /* "\r\n" -> "\n", tabs */
void ucrt_exit(int code) __attribute__((noreturn)); /* atexit functions, then end */
void crt_flush_all(void);                         /* (Ed9 V4) stdio.c: write what files still hold */

/* ---------- (Ed9 V4) Files, paths and text ---------- */
#define WPATH   256                      /* longest Crimson path */
#define FS_NAME 64                       /* longest Crimson name, with its '\0' */
#define INVALID_HANDLE ((HANDLE)(i64)-1)
/* Windows error codes (GetLastError) */
#define ERROR_FILE_NOT_FOUND       2
#define ERROR_PATH_NOT_FOUND       3
#define ERROR_ACCESS_DENIED        5
#define ERROR_INVALID_HANDLE       6
#define ERROR_NOT_ENOUGH_MEMORY    8
#define ERROR_NO_MORE_FILES        18
#define ERROR_NOT_READY            21
#define ERROR_SHARING_VIOLATION    32
#define ERROR_HANDLE_EOF           38
#define ERROR_BAD_NETPATH          53
#define ERROR_FILE_EXISTS          80
#define ERROR_INVALID_PARAMETER    87
#define ERROR_DISK_FULL            112
#define ERROR_INSUFFICIENT_BUFFER  122
#define ERROR_INVALID_NAME         123
#define ERROR_NEGATIVE_SEEK        131
#define ERROR_DIR_NOT_EMPTY        145
#define ERROR_ALREADY_EXISTS       183
#define ERROR_ENVVAR_NOT_FOUND     203
#define ERROR_FILENAME_EXCED_RANGE 206
#define ERROR_FILE_TOO_LARGE       223
#define ERROR_DIRECTORY            267
#define ERROR_IO_DEVICE            1117

/* path.c */
extern char win_cdrive[WPATH];          /* the Crimson folder that is C: */
void win_paths_init(const struct win_info *wi);
int  win_to_crimson(const char *wpath, char *out);         /* 0, or a Windows error */
void crimson_to_win(const char *path, char *out, long room);
void win_unmangle(const char *name, char *out, long room); /* a Crimson name as the program sees it */
long win_fs_delete(const char *path);                       /* (these keep path.c's lists of names right) */
long win_fs_mkdir(const char *path);
long win_fs_rename(const char *from, const char *to);
void win_fs_created(const char *path);
int  win_same_nocase(const char *a, const char *b);
void win_get_cwd(char *out, long room);                    /* e.g. "C:\\Temp" */
int  win_set_cwd(const char *wpath);                       /* 0, or a Windows error */
const char *win_getenv(const char *name);
int  win_setenv(const char *name, const char *value);      /* value 0 = remove; 0 or a Windows error */
char **win_environ(void);
long win_utf16_to_utf8(const WORD *w, long wlen, char *out, long room);   /* wlen < 0: with its 0 */
long win_utf8_to_utf16(const char *s, long len, WORD *out, long room);    /* len < 0: with its 0 */
char *win_narrow(const WORD *w);        /* malloc'd UTF-8 copy */
BYTE win_screen_char(DWORD unicode);    /* as the screen's code page 437 */
DWORD win_cp437_to_unicode(BYTE c);
DWORD win_utf8_feed(DWORD *state, BYTE b);                 /* 0xFFFFFFFF = more to come */

/* file.c: the handles behind CreateFile and fopen alike */
#define GENERIC_READ    0x80000000u
#define GENERIC_WRITE   0x40000000u
#define GENERIC_ALL     0x10000000u
#define FILE_READ_DATA  0x0001u
#define FILE_WRITE_DATA 0x0002u
#define FILE_APPEND_DATA 0x0004u
#define CREATE_NEW        1
#define CREATE_ALWAYS     2
#define OPEN_EXISTING     3
#define OPEN_ALWAYS       4
#define TRUNCATE_EXISTING 5
HANDLE k32_open(const char *wpath, DWORD access, DWORD disposition, DWORD flags);   /* INVALID_HANDLE + last error */
int    k32_read(HANDLE h, void *buf, DWORD n, DWORD *got);      /* 1 = done */
int    k32_write(HANDLE h, const void *buf, DWORD n, DWORD *put);
i64    k32_seek(HANDLE h, i64 offset, int whence);              /* 0 start, 1 here, 2 end: the new place, or -1 */
i64    k32_size(HANDLE h);                                      /* -1 if not a file */
int    k32_set_end(HANDLE h);                                   /* SetEndOfFile */
int    k32_close(HANDLE h);
int    k32_is_console(HANDLE h);                                /* 1 in, 2 out */
int    k32_is_file(HANDLE h);
int    k32_path_of(HANDLE h, char *out);                        /* its Crimson path */
DWORD  k32_last_error(void);
DWORD  k32_error_from(long crimson_error);                      /* Crimson's -N -> a Windows error */
extern unsigned k32_output_cp;                                  /* console output code page: 437 or 65001 */
extern int k32_eof_typed;                                       /* Ctrl+Z/Ctrl+D ended the console's input */

/* ---------- (Ed9 V6) gdi32.c, for user32.c ---------- */
/* A picture GDI draws on: a bitmap's, a window's client area, or (Ed9
   V10) a view into a window's picture: one of its controls, drawn in
   place and kept inside its rectangle (px points at its corner, rows are
   `stride` pixels apart). A window's picture notes what was drawn on it
   (`track`); a view notes it on its root. */
struct gpic {
    int w, h; unsigned *px; int bottom_up;               /* bottom_up: rows stored bottom first (DIBs) */
    int stride;                                          /* 0: w */
    struct gpic *root; int rx, ry;                       /* a view: where it is in its root */
    int track, dirty, dx0, dy0, dx1, dy1;                /* a window's: the part drawn since last taken */
};
HANDLE gdi_dc_for(struct gpic *view);                    /* a DC drawing on it (GetDC, BeginPaint) */
void   gdi_dc_free(HANDLE dc);                           /* (ReleaseDC, EndPaint) */
int    gdi_take_dirty(struct gpic *win, int *x, int *y, int *w, int *h);
int    gdi_text(HANDLE dc, int x, int y, const char *s, int n, unsigned rgb);   /* (n < 0: all of it) characters drawn */
void   gdi_frame(HANDLE dc, int l, int t, int r, int b, unsigned rgb);
int    gdi_brush_color(HANDLE brush, unsigned *rgb);      /* 0 = no brush (or a null one) */
int    gdi_fill(HANDLE dc, const LONG *rc, unsigned rgb);

/* printf.c: Windows-style formatting. `ap` is a Windows va_list: a pointer
   to the arguments, 8 bytes each. Output goes to `put`. Returns the
   number of characters. */
typedef void (*win_put_fn)(void *ctx, const char *s, int n);
int win_format(win_put_fn put, void *ctx, const char *fmt, char *ap);

#endif
