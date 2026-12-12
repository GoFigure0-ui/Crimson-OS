/* file.c — (Ed9 V4) Crimson's own versions of kernel32's file, folder,
   console and text functions. Written for Crimson from what the functions
   are documented to do.

   A handle is a slot here holding the file's Crimson path and the place
   the program is at; each read or write asks Crimson for that part of the
   file by name (Crimson has no "open files"). So every read and write
   goes through Crimson's own checks, as any program's do. */
#include "win.h"

#define STD_INPUT_HANDLE   ((DWORD)-10)
#define STD_OUTPUT_HANDLE  ((DWORD)-11)
#define STD_ERROR_HANDLE   ((DWORD)-12)
#define FILE_FLAG_BACKUP_SEMANTICS   0x02000000u   /* (needed to open a folder) */
#define FILE_FLAG_DELETE_ON_CLOSE    0x04000000u
#define FILE_ATTRIBUTE_DIRECTORY     0x10u
#define FILE_ATTRIBUTE_ARCHIVE       0x20u
#define INVALID_FILE_ATTRIBUTES      0xFFFFFFFFu
#define CHUNK (1L << 20)                            /* (Crimson takes up to 16 MB a call) */

/* The console handles: small made-up numbers (as in V1). */
#define H_IN  ((HANDLE)0x10)
#define H_OUT ((HANDLE)0x14)
#define H_ERR ((HANDLE)0x18)

static long slen(const char *s) { long n = 0; while (s[n]) n++; return n; }
static void scopy(char *d, const char *s, long room) {
    long i = 0;
    for (; s[i] && i < room - 1; i++) d[i] = s[i];
    if (room > 0) d[i] = '\0';
}
static int fail(DWORD e) { k32_set_last_error(e); return 0; }

DWORD k32_last_error(void) { BYTE *t = cur_teb(); return t ? *(DWORD *)(t + TEB_LAST_ERROR) : 0; }

DWORD k32_error_from(long e) {
    switch (e) {
        case -1:  return ERROR_INVALID_NAME;
        case -2:  case -3: return ERROR_DISK_FULL;
        case -4:  return ERROR_FILE_TOO_LARGE;
        case -5:  return ERROR_FILE_NOT_FOUND;
        case -6:  return ERROR_ALREADY_EXISTS;
        case -7:  return ERROR_IO_DEVICE;
        case -8:  return ERROR_NOT_READY;
        case -9:  return ERROR_PATH_NOT_FOUND;
        case -11: return ERROR_DIR_NOT_EMPTY;
        case -12: return ERROR_SHARING_VIOLATION;
        default:  return ERROR_ACCESS_DENIED;          /* (-10 a folder, -13, -20 refused) */
    }
}

/* ---------- The handles ---------- */
enum { HK_FREE, HK_FILE, HK_DIR, HK_NUL };
struct whandle {
    BYTE kind, can_read, can_write, append, delete_on_close;
    char path[WPATH];
    i64 pos;
};
#define MAX_HANDLES 64
#define HANDLE_BASE 0x100
static struct whandle handles[MAX_HANDLES];

static struct whandle *slot(HANDLE h) {
    u64 v = (u64)h;
    if (v < HANDLE_BASE || (v - HANDLE_BASE) % 4) return 0;
    u64 i = (v - HANDLE_BASE) / 4;
    return i < MAX_HANDLES && handles[i].kind != HK_FREE ? &handles[i] : 0;
}
static HANDLE new_handle(struct whandle **out) {
    lock_take(&win_lock);                          /* (Ed9 V8) two threads mustn't get one slot */
    for (int i = 0; i < MAX_HANDLES; i++)
        if (handles[i].kind == HK_FREE) {
            struct whandle *w = &handles[i];
            BYTE *b = (BYTE *)w;
            for (unsigned j = 0; j < sizeof *w; j++) b[j] = 0;
            w->kind = HK_NUL;                      /* (taken; the caller says what it is) */
            lock_give(&win_lock);
            *out = w;
            return (HANDLE)(u64)(HANDLE_BASE + 4 * i);
        }
    lock_give(&win_lock);
    k32_set_last_error(4);                         /* ERROR_TOO_MANY_OPEN_FILES */
    return INVALID_HANDLE;
}

int k32_is_console(HANDLE h) { return h == H_IN ? 1 : h == H_OUT || h == H_ERR ? 2 : 0; }
int k32_is_file(HANDLE h) { struct whandle *w = slot(h); return w && w->kind == HK_FILE; }
int k32_path_of(HANDLE h, char *out) {
    struct whandle *w = slot(h);
    if (!w || w->kind == HK_NUL) return 0;
    scopy(out, w->path, WPATH);
    return 1;
}

/* Windows' special names: NUL, CON, CONIN$, CONOUT$ (in any folder, with
   any extension for NUL and CON). 0 = not one. */
static int device_name(const char *p) {
    const char *base = p;
    for (const char *s = p; *s; s++) if (*s == '\\' || *s == '/' || *s == ':') base = s + 1;
    char b[16];
    int n = 0;
    while (base[n] && base[n] != '.' && n < 15) { b[n] = base[n]; n++; }
    b[n] = '\0';
    if (base[n] && base[n] != '.') return 0;
    if (win_same_nocase(b, "NUL")) return 1;
    if (win_same_nocase(b, "CON")) return 2;
    if (win_same_nocase(base, "CONIN$")) return 3;
    if (win_same_nocase(base, "CONOUT$")) return 4;
    return 0;
}

static int in_cdrive(const char *p) {
    long n = slen(win_cdrive);
    if (!n) return 0;
    for (long i = 0; i < n; i++) if (p[i] != win_cdrive[i]) return 0;
    return p[n] == '\0' || p[n] == '/';
}

HANDLE k32_open(const char *wpath, DWORD access, DWORD disp, DWORD flags) {
    if (!wpath) { k32_set_last_error(ERROR_INVALID_PARAMETER); return INVALID_HANDLE; }
    int dev = device_name(wpath);
    int wants_write = (access & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0;
    if (dev == 3 || (dev == 2 && !wants_write)) { k32_set_last_error(0); return H_IN; }
    if (dev == 4 || dev == 2) { k32_set_last_error(0); return H_OUT; }
    if (disp < CREATE_NEW || disp > TRUNCATE_EXISTING) { k32_set_last_error(ERROR_INVALID_PARAMETER); return INVALID_HANDLE; }
    struct whandle *w;
    if (dev == 1) {
        HANDLE h = new_handle(&w);
        if (h != INVALID_HANDLE) { w->kind = HK_NUL; w->can_read = w->can_write = 1; k32_set_last_error(0); }
        return h;
    }
    char path[WPATH];
    int e = win_to_crimson(wpath, path);
    if (e) { k32_set_last_error((DWORD)e); return INVALID_HANDLE; }

    /* Does it exist? Asking is a "read" to Crimson, so outside C: a
       sandboxed program would be asked about it before the real change:
       the dispositions that create a file skip the question there. */
    int creates = disp == CREATE_ALWAYS || disp == OPEN_ALWAYS;
    int known = !creates || in_cdrive(path);
    long size = 0;
    int info = known ? file_info(path, &size) : -5;
    if (known && info < 0 && info != -5) { k32_set_last_error(k32_error_from(info)); return INVALID_HANDLE; }
    int existed = known && info >= 0;
    if (existed && info == 1) {                     /* a folder */
        if (!(flags & FILE_FLAG_BACKUP_SEMANTICS) || disp == CREATE_NEW) {
            k32_set_last_error(disp == CREATE_NEW ? ERROR_FILE_EXISTS : ERROR_ACCESS_DENIED);
            return INVALID_HANDLE;
        }
        HANDLE h = new_handle(&w);
        if (h == INVALID_HANDLE) return h;
        w->kind = HK_DIR;
        scopy(w->path, path, WPATH);
        k32_set_last_error(0);
        return h;
    }
    long r = 0;
    char none = 0;
    switch (disp) {
        case CREATE_NEW:
            if (existed) { k32_set_last_error(ERROR_FILE_EXISTS); return INVALID_HANDLE; }
            r = file_write(path, &none, 0);
            break;
        case CREATE_ALWAYS:     r = file_write(path, &none, 0); break;
        case OPEN_ALWAYS:       if (!existed) r = file_write_at(path, 0, &none, 0); break;
        case OPEN_EXISTING:     if (!existed) { k32_set_last_error(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE; } break;
        case TRUNCATE_EXISTING:
            if (!existed) { k32_set_last_error(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE; }
            r = file_truncate(path, 0);
            break;
    }
    if (r < 0) {
        DWORD we = k32_error_from(r);
        if (r == -5) we = ERROR_PATH_NOT_FOUND;    /* (making it failed: its folder isn't there) */
        k32_set_last_error(we);
        return INVALID_HANDLE;
    }
    if (!existed) win_fs_created(path);
    HANDLE h = new_handle(&w);
    if (h == INVALID_HANDLE) return h;
    w->kind = HK_FILE;
    scopy(w->path, path, WPATH);
    w->can_read = (access & (GENERIC_READ | GENERIC_ALL | FILE_READ_DATA)) != 0;
    w->can_write = wants_write;
    w->append = (access & FILE_APPEND_DATA) && !(access & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA));
    w->delete_on_close = (flags & FILE_FLAG_DELETE_ON_CLOSE) != 0;
    k32_set_last_error(existed && creates ? ERROR_ALREADY_EXISTS : 0);
    return h;
}

/* ---------- The console ---------- */
unsigned k32_output_cp = 437;
static unsigned input_cp = 437;
static DWORD utf8_state;
static int column;

/* Windows text ends lines with "\r\n"; Crimson's screen wants "\n". A
   lone '\r' is dropped, and tabs become spaces up to the next multiple
   of 8. With the UTF-8 code page (65001), bytes are decoded first. */
void k32_console_out(const char *s, u64 n) {
    char buf[512];
    int used = 0;
    for (u64 i = 0; i < n; i++) {
        BYTE c = (BYTE)s[i];
        if (k32_output_cp == 65001) {
            DWORD u = win_utf8_feed(&utf8_state, c);
            if (u == 0xFFFFFFFF) continue;
            c = win_screen_char(u);
        }
        if (used > (int)sizeof buf - 9) { print_text(buf, used); used = 0; }
        if (c == '\r') continue;
        if (c == '\t') {
            do { buf[used++] = ' '; column++; } while (column % 8);
            continue;
        }
        buf[used++] = (char)c;
        column = c == '\n' ? 0 : column + 1;
    }
    if (used) print_text(buf, used);
}

/* Typed lines, Windows-style ("...\r\n"). Ctrl+Z or Ctrl+D at the start
   of a line ends the input (Windows needs Enter after Ctrl+Z; here it's
   at once). */
int k32_eof_typed;
static char in_line[1030];
static int in_len, in_pos;
static int console_fill(void) {
    if (k32_eof_typed) return 0;
    int n = 0;
    for (;;) {
        int c = getkey();
        if (c == '\n' || c == '\r') { print_char('\n'); column = 0; break; }
        if (c == '\b' || c == 127) { if (n > 0) { n--; print_char('\b'); } continue; }
        if ((c == KEY_CTRL('z') || c == KEY_CTRL('d')) && n == 0) {
            print("^Z\n"); column = 0;
            k32_eof_typed = 1;
            return 0;
        }
        if (c >= ' ' && c <= '~' && n < 1024) { in_line[n++] = (char)c; print_char((char)c); }
    }
    in_line[n++] = '\r';
    in_line[n++] = '\n';
    in_len = n; in_pos = 0;
    return 1;
}
static DWORD console_read(char *buf, DWORD n) {
    if (in_pos >= in_len && !console_fill()) return 0;
    DWORD k = 0;
    while (k < n && in_pos < in_len) buf[k++] = in_line[in_pos++];
    return k;
}

/* ---------- Reading, writing, moving about ---------- */
int k32_read(HANDLE h, void *buf, DWORD n, DWORD *got) {
    if (got) *got = 0;
    if (n && !buf) return fail(ERROR_INVALID_PARAMETER);
    if (h == H_IN) { DWORD k = console_read(buf, n); if (got) *got = k; return 1; }
    struct whandle *w = slot(h);
    if (!w || h == H_OUT || h == H_ERR) return fail(ERROR_INVALID_HANDLE);
    if (w->kind == HK_NUL) return 1;
    if (w->kind != HK_FILE || !w->can_read) return fail(ERROR_ACCESS_DENIED);
    DWORD done = 0;
    while (done < n) {
        long want = (long)(n - done) < CHUNK ? (long)(n - done) : CHUNK;
        long r = file_read(w->path, w->pos, (char *)buf + done, want);
        if (r < 0) { if (got) *got = done; return fail(k32_error_from(r)); }
        done += (DWORD)r;
        w->pos += r;
        if (r < want) break;                         /* the end */
    }
    if (got) *got = done;
    return 1;
}

int k32_write(HANDLE h, const void *buf, DWORD n, DWORD *put) {
    if (put) *put = 0;
    if (n && !buf) return fail(ERROR_INVALID_PARAMETER);
    if (h == H_OUT || h == H_ERR) { k32_console_out(buf, n); if (put) *put = n; return 1; }
    struct whandle *w = slot(h);
    if (!w || h == H_IN) return fail(ERROR_INVALID_HANDLE);
    if (w->kind == HK_NUL) { if (put) *put = n; return 1; }
    if (w->kind != HK_FILE || !w->can_write) return fail(ERROR_ACCESS_DENIED);
    if (w->append) { long s = file_size(w->path); if (s >= 0) w->pos = s; }
    DWORD done = 0;
    while (done < n) {
        long want = (long)(n - done) < CHUNK ? (long)(n - done) : CHUNK;
        long r = file_write_at(w->path, w->pos, (const char *)buf + done, want);
        if (r < 0) { if (put) *put = done; return fail(k32_error_from(r)); }
        done += (DWORD)want;
        w->pos += want;
    }
    if (put) *put = done;
    return 1;
}

i64 k32_size(HANDLE h) {
    struct whandle *w = slot(h);
    if (!w || w->kind != HK_FILE) { k32_set_last_error(ERROR_INVALID_HANDLE); return -1; }
    long s = file_size(w->path);
    if (s < 0) { k32_set_last_error(k32_error_from(s)); return -1; }
    return s;
}

i64 k32_seek(HANDLE h, i64 off, int whence) {
    struct whandle *w = slot(h);
    if (k32_is_console(h)) { k32_set_last_error(ERROR_INVALID_HANDLE); return -1; }
    if (!w) { k32_set_last_error(ERROR_INVALID_HANDLE); return -1; }
    if (w->kind == HK_NUL) return 0;
    if (w->kind != HK_FILE || whence < 0 || whence > 2) { k32_set_last_error(ERROR_INVALID_PARAMETER); return -1; }
    i64 base = 0;
    if (whence == 1) base = w->pos;
    if (whence == 2) { base = k32_size(h); if (base < 0) return -1; }
    i64 to = base + off;
    if (to < 0) { k32_set_last_error(ERROR_NEGATIVE_SEEK); return -1; }
    w->pos = to;
    return to;
}

int k32_set_end(HANDLE h) {
    struct whandle *w = slot(h);
    if (!w) return fail(ERROR_INVALID_HANDLE);
    if (w->kind == HK_NUL) return 1;
    if (w->kind != HK_FILE || !w->can_write) return fail(ERROR_ACCESS_DENIED);
    long r = file_truncate(w->path, w->pos);
    return r < 0 ? fail(k32_error_from(r)) : 1;
}

int k32_close(HANDLE h) {
    if (k32_is_console(h)) return 1;
    struct whandle *w = slot(h);
    if (!w) return fail(ERROR_INVALID_HANDLE);
    if (w->kind == HK_FILE && w->delete_on_close) win_fs_delete(w->path);
    w->kind = HK_FREE;
    return 1;
}

/* ---------- kernel32: handles and files ---------- */
static WINAPI HANDLE GetStdHandle(DWORD which) {
    if (which == STD_INPUT_HANDLE)  return H_IN;
    if (which == STD_OUTPUT_HANDLE) return H_OUT;
    if (which == STD_ERROR_HANDLE)  return H_ERR;
    k32_set_last_error(ERROR_INVALID_HANDLE);
    return INVALID_HANDLE;
}
static WINAPI HANDLE CreateFileA(const char *name, DWORD access, DWORD share, void *sec, DWORD disp, DWORD flags, HANDLE tmpl) {
    (void)share; (void)sec; (void)tmpl;
    return k32_open(name, access, disp, flags);
}
static WINAPI HANDLE CreateFileW(const WORD *name, DWORD access, DWORD share, void *sec, DWORD disp, DWORD flags, HANDLE tmpl) {
    (void)share; (void)sec; (void)tmpl;
    char *n = win_narrow(name);
    if (!n) { k32_set_last_error(name ? ERROR_NOT_ENOUGH_MEMORY : ERROR_INVALID_PARAMETER); return INVALID_HANDLE; }
    HANDLE h = k32_open(n, access, disp, flags);
    DWORD e = k32_last_error();
    free(n);
    k32_set_last_error(e);
    return h;
}
static WINAPI BOOL ReadFile(HANDLE h, void *buf, DWORD n, DWORD *got, void *ov) { (void)ov; return k32_read(h, buf, n, got); }
static WINAPI BOOL WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *put, void *ov) { (void)ov; return k32_write(h, buf, n, put); }
static WINAPI BOOL CloseHandle(HANDLE h) {
    int r = win_sync_close(h);                     /* (Ed9 V8) threads, events, mutexes, semaphores */
    return r ? r > 0 : k32_close(h);
}
static WINAPI BOOL FlushFileBuffers(HANDLE h) { return slot(h) || k32_is_console(h) ? 1 : fail(ERROR_INVALID_HANDLE); }
static WINAPI BOOL SetEndOfFile(HANDLE h) { return k32_set_end(h); }

static WINAPI DWORD SetFilePointer(HANDLE h, LONG lo, LONG *hi, DWORD how) {
    i64 off = hi ? ((i64)*hi << 32) | (DWORD)lo : (i64)lo;
    i64 to = k32_seek(h, off, (int)how);
    if (to < 0) return 0xFFFFFFFFu;                  /* INVALID_SET_FILE_POINTER */
    if (hi) *hi = (LONG)(to >> 32);
    k32_set_last_error(0);
    return (DWORD)to;
}
static WINAPI BOOL SetFilePointerEx(HANDLE h, i64 off, i64 *to, DWORD how) {
    i64 r = k32_seek(h, off, (int)how);
    if (r < 0) return 0;
    if (to) *to = r;
    return 1;
}
static WINAPI DWORD GetFileSize(HANDLE h, DWORD *hi) {
    i64 s = k32_size(h);
    if (s < 0) return 0xFFFFFFFFu;
    if (hi) *hi = (DWORD)(s >> 32);
    k32_set_last_error(0);
    return (DWORD)s;
}
static WINAPI BOOL GetFileSizeEx(HANDLE h, i64 *size) {
    i64 s = k32_size(h);
    if (s < 0) return 0;
    if (size) *size = s;
    return 1;
}
static WINAPI DWORD GetFileType(HANDLE h) {
    if (k32_is_console(h)) return 2;                 /* FILE_TYPE_CHAR */
    struct whandle *w = slot(h);
    if (!w) { k32_set_last_error(ERROR_INVALID_HANDLE); return 0; }
    return w->kind == HK_NUL ? 2 : 1;                /* FILE_TYPE_DISK */
}

/* Every file shows the time winrun started (Crimson keeps no file times). */
static u64 file_time;
static void get_file_time(DWORD *ft) {
    if (!file_time) {
        struct date_time t;
        if (date_time(&t) == 0) {
            int y = t.year, m = t.month;
            y -= m <= 2;
            long era = (y >= 0 ? y : y - 399) / 400;
            int yoe = (int)(y - era * 400);
            int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + t.day - 1;
            long days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
            i64 secs = days * 86400 + t.hour * 3600 + t.minute * 60 + t.second;
            file_time = (u64)(secs + 11644473600LL) * 10000000ULL;
        } else file_time = 116444736000000000ULL;    /* 1970 */
    }
    ft[0] = (DWORD)file_time; ft[1] = (DWORD)(file_time >> 32);
}

/* WIN32_FILE_ATTRIBUTE_DATA: attributes, three times, size (36 bytes). */
static void fill_attr_data(DWORD *d, int is_dir, long size) {
    d[0] = is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
    get_file_time(d + 1); get_file_time(d + 3); get_file_time(d + 5);
    d[7] = (DWORD)((u64)size >> 32); d[8] = (DWORD)size;
}

/* The Crimson path for a Windows one, or 0 with the error set. */
static int to_crimson(const char *name, char *out) {
    int e = win_to_crimson(name, out);
    if (e) { k32_set_last_error((DWORD)e); return 0; }
    return 1;
}

/* Runs fn(narrow name, ...) for a wide-named version. */
#define NARROW(w, n, failv) char *n = win_narrow(w); if (!n) { k32_set_last_error(w ? ERROR_NOT_ENOUGH_MEMORY : ERROR_INVALID_PARAMETER); return failv; }
#define DONE(n, r) do { DWORD e_ = k32_last_error(); free(n); k32_set_last_error(e_); return r; } while (0)

static WINAPI DWORD GetFileAttributesA(const char *name) {
    char p[WPATH];
    if (!name) { k32_set_last_error(ERROR_INVALID_PARAMETER); return INVALID_FILE_ATTRIBUTES; }
    if (!to_crimson(name, p)) return INVALID_FILE_ATTRIBUTES;
    int i = file_info(p, 0);
    if (i < 0) { k32_set_last_error(i == -9 ? ERROR_PATH_NOT_FOUND : k32_error_from(i)); return INVALID_FILE_ATTRIBUTES; }
    return i ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
}
static WINAPI DWORD GetFileAttributesW(const WORD *name) { NARROW(name, n, INVALID_FILE_ATTRIBUTES); DWORD r = GetFileAttributesA(n); DONE(n, r); }
static WINAPI BOOL GetFileAttributesExA(const char *name, int level, DWORD *data) {
    char p[WPATH];
    long size = 0;
    if (!name || !data || level != 0) return fail(ERROR_INVALID_PARAMETER);
    if (!to_crimson(name, p)) return 0;
    int i = file_info(p, &size);
    if (i < 0) return fail(k32_error_from(i));
    fill_attr_data(data, i, i ? 0 : size);
    return 1;
}
static WINAPI BOOL GetFileAttributesExW(const WORD *name, int level, DWORD *data) { NARROW(name, n, 0); BOOL r = GetFileAttributesExA(n, level, data); DONE(n, r); }
static WINAPI BOOL SetFileAttributesA(const char *name, DWORD attr) {
    (void)attr;                                       /* (Crimson has no read-only or hidden marks) */
    char p[WPATH];
    if (!name) return fail(ERROR_INVALID_PARAMETER);
    if (!to_crimson(name, p)) return 0;
    int i = file_info(p, 0);
    return i < 0 ? fail(k32_error_from(i)) : 1;
}
static WINAPI BOOL SetFileAttributesW(const WORD *name, DWORD attr) { NARROW(name, n, 0); BOOL r = SetFileAttributesA(n, attr); DONE(n, r); }

static WINAPI BOOL DeleteFileA(const char *name) {
    char p[WPATH];
    if (!name) return fail(ERROR_INVALID_PARAMETER);
    if (!to_crimson(name, p)) return 0;
    int i = file_info(p, 0);
    if (i < 0) return fail(k32_error_from(i));
    if (i == 1) return fail(ERROR_ACCESS_DENIED);    /* (a folder: RemoveDirectory) */
    long r = win_fs_delete(p);
    return r < 0 ? fail(k32_error_from(r)) : 1;
}
static WINAPI BOOL DeleteFileW(const WORD *name) { NARROW(name, n, 0); BOOL r = DeleteFileA(n); DONE(n, r); }
static WINAPI BOOL RemoveDirectoryA(const char *name) {
    char p[WPATH];
    if (!name) return fail(ERROR_INVALID_PARAMETER);
    if (!to_crimson(name, p)) return 0;
    int i = file_info(p, 0);
    if (i < 0) return fail(k32_error_from(i));
    if (i == 0) return fail(ERROR_DIRECTORY);
    long r = win_fs_delete(p);
    return r < 0 ? fail(k32_error_from(r)) : 1;
}
static WINAPI BOOL RemoveDirectoryW(const WORD *name) { NARROW(name, n, 0); BOOL r = RemoveDirectoryA(n); DONE(n, r); }
static WINAPI BOOL CreateDirectoryA(const char *name, void *sec) {
    (void)sec;
    char p[WPATH];
    if (!name) return fail(ERROR_INVALID_PARAMETER);
    if (!to_crimson(name, p)) return 0;
    long r = win_fs_mkdir(p);
    if (r == -5) return fail(ERROR_PATH_NOT_FOUND);
    return r < 0 ? fail(k32_error_from(r)) : 1;
}
static WINAPI BOOL CreateDirectoryW(const WORD *name, void *sec) { NARROW(name, n, 0); BOOL r = CreateDirectoryA(n, sec); DONE(n, r); }

#define MOVEFILE_REPLACE_EXISTING 1
static WINAPI BOOL MoveFileExA(const char *from, const char *to, DWORD flags) {
    char a[WPATH], b[WPATH];
    if (!from || !to) return fail(ERROR_INVALID_PARAMETER);
    if (!to_crimson(from, a) || !to_crimson(to, b)) return 0;
    int i = file_info(b, 0);
    if (i >= 0) {
        if (!(flags & MOVEFILE_REPLACE_EXISTING) || i == 1) return fail(ERROR_ALREADY_EXISTS);
        long r = win_fs_delete(b);
        if (r < 0) return fail(k32_error_from(r));
    }
    long r = win_fs_rename(a, b);
    return r < 0 ? fail(k32_error_from(r)) : 1;
}
static WINAPI BOOL MoveFileA(const char *from, const char *to) { return MoveFileExA(from, to, 0); }
static WINAPI BOOL MoveFileExW(const WORD *from, const WORD *to, DWORD flags) {
    NARROW(from, a, 0);
    char *b = win_narrow(to);
    if (!b) { free(a); return fail(ERROR_INVALID_PARAMETER); }
    BOOL r = MoveFileExA(a, b, flags);
    DWORD e = k32_last_error();
    free(a); free(b);
    k32_set_last_error(e);
    return r;
}
static WINAPI BOOL MoveFileW(const WORD *from, const WORD *to) { return MoveFileExW(from, to, 0); }

static WINAPI BOOL CopyFileA(const char *from, const char *to, BOOL fail_if_there) {
    char a[WPATH], b[WPATH];
    if (!from || !to) return fail(ERROR_INVALID_PARAMETER);
    if (!to_crimson(from, a) || !to_crimson(to, b)) return 0;
    long size = 0;
    int i = file_info(a, &size);
    if (i < 0) return fail(k32_error_from(i));
    if (i == 1) return fail(ERROR_ACCESS_DENIED);
    if (fail_if_there && file_info(b, 0) >= 0) return fail(ERROR_FILE_EXISTS);
    long chunk = size < 65536 ? (size ? size : 1) : 65536;
    char *buf = malloc(chunk);
    if (!buf) return fail(ERROR_NOT_ENOUGH_MEMORY);
    long r = file_write(b, buf, 0);
    if (r >= 0) win_fs_created(b);
    for (long at = 0; r >= 0 && at < size; ) {
        long got = file_read(a, at, buf, chunk);
        if (got <= 0) { r = got; break; }
        r = file_write_at(b, at, buf, got);
        at += got;
    }
    free(buf);
    return r < 0 ? fail(k32_error_from(r)) : 1;
}
static WINAPI BOOL CopyFileW(const WORD *from, const WORD *to, BOOL f) {
    NARROW(from, a, 0);
    char *b = win_narrow(to);
    if (!b) { free(a); return fail(ERROR_INVALID_PARAMETER); }
    BOOL r = CopyFileA(a, b, f);
    DWORD e = k32_last_error();
    free(a); free(b);
    k32_set_last_error(e);
    return r;
}

/* ---------- Finding files: FindFirstFile and friends ---------- */
struct finder {
    int used, dots, single, done;      /* dots: "." and ".." still to give; single: no wildcards */
    char dir[WPATH], pat[FS_NAME * 2];
    long cursor;
};
#define MAX_FINDERS 8
#define FIND_BASE 0x8000
static struct finder finders[MAX_FINDERS];

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
/* Windows wildcards: * any run, ? one character; no case. "*.*" is everything. */
static int wild(const char *p, const char *s) {
    if (p[0] == '*' && p[1] == '.' && p[2] == '*' && !p[3]) return 1;
    const char *star = 0, *back = 0;
    while (*s) {
        if (*p == '*') { star = p++; back = s; continue; }
        if (*p == '?' || (*p && lower(*p) == lower(*s))) { p++; s++; continue; }
        if (star) { p = star + 1; s = ++back; continue; }
        return 0;
    }
    while (*p == '*') p++;
    return !*p;
}

/* WIN32_FIND_DATAA: attributes, 3 times, size, 2 reserved, name[260], short name[14] (320 bytes). */
struct find_a { DWORD attr, t[6], size_hi, size_lo, r0, r1; char name[260], alt[14]; WORD pad; };
struct find_w { DWORD attr, t[6], size_hi, size_lo, r0, r1; WORD name[260], alt[14]; };

static void fill_find(struct find_a *d, const char *name, int is_dir, long size) {
    BYTE *b = (BYTE *)d;
    for (unsigned i = 0; i < sizeof *d; i++) b[i] = 0;
    d->attr = is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
    get_file_time(d->t); get_file_time(d->t + 2); get_file_time(d->t + 4);
    d->size_hi = (DWORD)((u64)size >> 32); d->size_lo = (DWORD)size;
    win_unmangle(name, d->name, sizeof d->name);
}

/* The next match: 1, or 0 at the end. */
static int find_next(struct finder *f, struct find_a *d) {
    if (f->done) return 0;
    if (f->single) {                                /* one name, no wildcards: just look */
        f->done = 1;
        char p[WPATH];
        long size = 0;
        long n = slen(f->dir);
        scopy(p, f->dir, WPATH);
        if (n > 1 || p[0] != '/') { p[n++] = '/'; p[n] = '\0'; }
        scopy(p + n, f->pat, WPATH - n);
        int i = file_info(p, &size);
        if (i < 0) return 0;
        fill_find(d, f->pat, i, i ? 0 : size);
        return 1;
    }
    while (f->dots) {
        const char *dn = f->dots == 2 ? "." : "..";
        f->dots--;
        if (wild(f->pat, dn)) { fill_find(d, dn, 1, 0); return 1; }
    }
    struct entry e;
    while (list_folder(f->dir, &f->cursor, &e) == 1) {
        char shown[FS_NAME * 2];
        e.name[63] = '\0';
        win_unmangle(e.name, shown, sizeof shown);
        if (wild(f->pat, shown)) { fill_find(d, e.name, e.is_dir, e.is_dir ? 0 : e.size); return 1; }
    }
    f->done = 1;
    return 0;
}

static WINAPI HANDLE FindFirstFileA(const char *pattern, struct find_a *d) {
    if (!pattern || !d) { k32_set_last_error(ERROR_INVALID_PARAMETER); return INVALID_HANDLE; }
    int slotn = -1;
    for (int i = 0; i < MAX_FINDERS; i++) if (!finders[i].used) { slotn = i; break; }
    if (slotn < 0) { k32_set_last_error(4); return INVALID_HANDLE; }
    struct finder *f = &finders[slotn];
    BYTE *b = (BYTE *)f;
    for (unsigned i = 0; i < sizeof *f; i++) b[i] = 0;
    /* Split it: the folder, and the name pattern at the end. */
    long n = slen(pattern), cut = -1;
    for (long i = 0; i < n; i++) if (pattern[i] == '\\' || pattern[i] == '/' || (i == 1 && pattern[1] == ':')) cut = i;
    char dirw[WPATH * 2];
    if (cut < 0) scopy(dirw, ".", sizeof dirw);
    else {
        long k = cut + 1 < (long)sizeof dirw - 1 ? cut + 1 : (long)sizeof dirw - 2;
        for (long i = 0; i < k; i++) dirw[i] = pattern[i];
        dirw[k] = '\0';
        if (k == 2 && dirw[1] == ':') { dirw[2] = '.'; dirw[3] = '\0'; }
    }
    const char *pat = pattern + cut + 1;
    if (!*pat) { k32_set_last_error(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE; }
    if (!to_crimson(dirw, f->dir)) return INVALID_HANDLE;
    int wildcards = 0;
    for (const char *s = pat; *s; s++) if (*s == '*' || *s == '?') wildcards = 1;
    if (!wildcards) {
        /* (The name as Crimson stores it, matched for case on C:.) */
        char full[WPATH];
        if (!to_crimson(pattern, full)) return INVALID_HANDLE;
        long k = slen(full);
        while (k > 0 && full[k - 1] != '/') k--;
        scopy(f->pat, full + k, sizeof f->pat);
        f->single = 1;
    } else {
        scopy(f->pat, pat, sizeof f->pat);
        if (file_info(f->dir, 0) != 1) { k32_set_last_error(ERROR_PATH_NOT_FOUND); return INVALID_HANDLE; }
        int top = (f->dir[0] == '/' && !f->dir[1]);     /* (a drive's top has no "." or "..") */
        if (win_cdrive[0]) { const char *a = f->dir, *b = win_cdrive; while (*a && *a == *b) { a++; b++; } if (!*a && !*b) top = 1; }
        f->dots = top ? 0 : 2;
    }
    f->used = 1;
    if (!find_next(f, d)) { f->used = 0; k32_set_last_error(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE; }
    k32_set_last_error(0);
    return (HANDLE)(u64)(FIND_BASE + 4 * slotn);
}
static struct finder *finder_of(HANDLE h) {
    u64 v = (u64)h;
    if (v < FIND_BASE || (v - FIND_BASE) % 4 || (v - FIND_BASE) / 4 >= MAX_FINDERS) return 0;
    struct finder *f = &finders[(v - FIND_BASE) / 4];
    return f->used ? f : 0;
}
static WINAPI BOOL FindNextFileA(HANDLE h, struct find_a *d) {
    struct finder *f = finder_of(h);
    if (!f || !d) return fail(ERROR_INVALID_HANDLE);
    return find_next(f, d) ? 1 : fail(ERROR_NO_MORE_FILES);
}
static void to_wide_find(const struct find_a *a, struct find_w *w) {
    w->attr = a->attr;
    for (int i = 0; i < 6; i++) w->t[i] = a->t[i];
    w->size_hi = a->size_hi; w->size_lo = a->size_lo; w->r0 = w->r1 = 0;
    if (win_utf8_to_utf16(a->name, -1, w->name, 260) < 0) w->name[0] = 0;
    w->alt[0] = 0;
}
static WINAPI HANDLE FindFirstFileW(const WORD *pattern, struct find_w *d) {
    NARROW(pattern, n, INVALID_HANDLE);
    static struct find_a a;
    HANDLE h = FindFirstFileA(n, &a);
    if (h != INVALID_HANDLE && d) to_wide_find(&a, d);
    DONE(n, h);
}
static WINAPI BOOL FindNextFileW(HANDLE h, struct find_w *d) {
    static struct find_a a;
    if (!FindNextFileA(h, &a)) return 0;
    if (d) to_wide_find(&a, d);
    return 1;
}
static WINAPI BOOL FindClose(HANDLE h) {
    struct finder *f = finder_of(h);
    if (!f) return fail(ERROR_INVALID_HANDLE);
    f->used = 0;
    return 1;
}

/* ---------- Folders and names ---------- */
/* Windows' rule for returning text: if it fits (with its '\0'), its
   length; if not, the room it needs (with the '\0'). */
static DWORD give(const char *s, char *buf, DWORD room) {
    DWORD n = (DWORD)slen(s);
    if (!buf || n + 1 > room) return n + 1;
    for (DWORD i = 0; i <= n; i++) buf[i] = s[i];
    return n;
}
static DWORD give_w(const char *s, WORD *buf, DWORD room) {
    long n = win_utf8_to_utf16(s, -1, 0, 0);          /* (with the 0) */
    if (!buf || (DWORD)n > room) return (DWORD)n;
    win_utf8_to_utf16(s, -1, buf, room);
    return (DWORD)(n - 1);
}

static WINAPI DWORD GetCurrentDirectoryA(DWORD room, char *buf) {
    char w[WPATH * 2];
    win_get_cwd(w, sizeof w);
    return give(w, buf, room);
}
static WINAPI DWORD GetCurrentDirectoryW(DWORD room, WORD *buf) {
    char w[WPATH * 2];
    win_get_cwd(w, sizeof w);
    return give_w(w, buf, room);
}
static WINAPI BOOL SetCurrentDirectoryA(const char *name) {
    if (!name) return fail(ERROR_INVALID_PARAMETER);
    int e = win_set_cwd(name);
    return e ? fail((DWORD)e) : 1;
}
static WINAPI BOOL SetCurrentDirectoryW(const WORD *name) { NARROW(name, n, 0); BOOL r = SetCurrentDirectoryA(n); DONE(n, r); }

static int full_path(const char *name, char *out, long room) {
    char p[WPATH];
    int e = win_to_crimson(name, p);
    if (e) return e;
    crimson_to_win(p, out, room);
    long n = slen(name);
    long k = slen(out);
    if (n && (name[n - 1] == '\\' || name[n - 1] == '/') && k && out[k - 1] != '\\' && k < room - 1) { out[k] = '\\'; out[k + 1] = '\0'; }
    return 0;
}
static WINAPI DWORD GetFullPathNameA(const char *name, DWORD room, char *buf, char **part) {
    char w[WPATH * 2];
    if (!name) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    int e = full_path(name, w, sizeof w);
    if (e) { k32_set_last_error((DWORD)e); return 0; }
    DWORD r = give(w, buf, room);
    if (part && buf && r < room) {
        long k = slen(buf);
        *part = k && buf[k - 1] != '\\' ? buf + k : 0;
        while (*part && *part > buf && (*part)[-1] != '\\') (*part)--;
    }
    return r;
}
static WINAPI DWORD GetFullPathNameW(const WORD *name, DWORD room, WORD *buf, WORD **part) {
    NARROW(name, n, 0);
    char w[WPATH * 2];
    int e = full_path(n, w, sizeof w);
    free(n);
    if (e) { k32_set_last_error((DWORD)e); return 0; }
    DWORD r = give_w(w, buf, room);
    if (part && buf && r < room) {
        DWORD k = r;
        *part = k && buf[k - 1] != '\\' ? buf + k : 0;
        while (*part && *part > buf && (*part)[-1] != '\\') (*part)--;
    }
    return r;
}
static WINAPI DWORD GetTempPathA(DWORD room, char *buf) { return give("C:\\Temp\\", buf, room); }
static WINAPI DWORD GetTempPathW(DWORD room, WORD *buf) { return give_w("C:\\Temp\\", buf, room); }

/* GetTempFileName: dir\<prefix><hex>.tmp; with unique 0, a new empty file. */
static WINAPI unsigned GetTempFileNameA(const char *dir, const char *prefix, unsigned unique, char *out) {
    if (!dir || !out) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    unsigned n = unique ? unique : (unsigned)uptime_ms() & 0xFFFF;
    for (int tries = 0; tries < 65536; tries++, n = (n + 1) & 0xFFFF) {
        if (!n) continue;
        char name[WPATH];
        long k = 0;
        for (const char *s = dir; *s && k < WPATH - 16; s++) name[k++] = *s;
        if (k && name[k - 1] != '\\' && name[k - 1] != '/') name[k++] = '\\';
        for (int i = 0; prefix && prefix[i] && i < 3; i++) name[k++] = prefix[i];
        static const char hx[] = "0123456789ABCDEF";
        for (int sh = 12; sh >= 0; sh -= 4) name[k++] = hx[(n >> sh) & 15];
        scopy(name + k, ".tmp", WPATH - k);
        if (unique) { scopy(out, name, 260); return unique; }
        HANDLE h = k32_open(name, GENERIC_WRITE, CREATE_NEW, 0);
        if (h != INVALID_HANDLE) { k32_close(h); scopy(out, name, 260); return n; }
        if (k32_last_error() != ERROR_FILE_EXISTS) return 0;
    }
    return 0;
}

/* Where the program is: C:\<name>.exe (files it keeps beside itself go there). */
static void module_name(char *out, long room) {
    scopy(out, "C:\\", room);
    long k = slen(out);
    scopy(out + k, win_program, room - k);
    k = slen(out);
    if (k < 4 || !win_same_nocase(out + k - 4, ".exe")) scopy(out + k, ".exe", room - k);
}
static WINAPI DWORD GetModuleFileNameA(HANDLE mod, char *buf, DWORD room) {
    if (mod && mod != win_image) { k32_set_last_error(126); return 0; }
    char m[WPATH];
    module_name(m, sizeof m);
    DWORD n = (DWORD)slen(m);
    if (!buf || !room) { k32_set_last_error(ERROR_INSUFFICIENT_BUFFER); return 0; }
    if (n + 1 > room) {                                /* cut short, as Windows does */
        for (DWORD i = 0; i < room - 1; i++) buf[i] = m[i];
        buf[room - 1] = '\0';
        k32_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return room;
    }
    for (DWORD i = 0; i <= n; i++) buf[i] = m[i];
    return n;
}
static WINAPI DWORD GetModuleFileNameW(HANDLE mod, WORD *buf, DWORD room) {
    if (mod && mod != win_image) { k32_set_last_error(126); return 0; }
    char m[WPATH];
    module_name(m, sizeof m);
    long n = win_utf8_to_utf16(m, -1, 0, 0);
    if (!buf || (DWORD)n > room) { k32_set_last_error(ERROR_INSUFFICIENT_BUFFER); if (buf && room) buf[0] = 0; return room; }
    win_utf8_to_utf16(m, -1, buf, room);
    return (DWORD)(n - 1);
}

/* ---------- The console ---------- */
static WINAPI BOOL WriteConsoleA(HANDLE h, const void *data, DWORD n, DWORD *written, void *reserved) {
    (void)reserved;
    if (!k32_is_console(h) || h == H_IN) return fail(ERROR_INVALID_HANDLE);
    return k32_write(h, data, n, written);
}
/* Wide text goes straight to the screen's characters. */
static WINAPI BOOL WriteConsoleW(HANDLE h, const WORD *data, DWORD n, DWORD *written, void *reserved) {
    (void)reserved;
    if (written) *written = 0;
    if (!k32_is_console(h) || h == H_IN) return fail(ERROR_INVALID_HANDLE);
    if (n && !data) return fail(ERROR_INVALID_PARAMETER);
    unsigned cp = k32_output_cp;
    k32_output_cp = 437;                           /* (already decoded) */
    char buf[256];
    int k = 0;
    for (DWORD i = 0; i < n; i++) {
        DWORD c = data[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n) { i++; c = 0xFFFD; }
        buf[k++] = (char)win_screen_char(c);
        if (k == sizeof buf) { k32_console_out(buf, (u64)k); k = 0; }
    }
    if (k) k32_console_out(buf, (u64)k);
    k32_output_cp = cp;
    if (written) *written = n;
    return 1;
}
static WINAPI BOOL ReadConsoleA(HANDLE h, void *buf, DWORD n, DWORD *got, void *ctl) {
    (void)ctl;
    if (h != H_IN) return fail(ERROR_INVALID_HANDLE);
    return k32_read(h, buf, n, got);
}
static WINAPI BOOL ReadConsoleW(HANDLE h, WORD *buf, DWORD n, DWORD *got, void *ctl) {
    (void)ctl;
    if (got) *got = 0;
    if (h != H_IN) return fail(ERROR_INVALID_HANDLE);
    char tmp[256];
    DWORD want = n < sizeof tmp ? n : sizeof tmp, k = 0;
    if (!k32_read(h, tmp, want, &k)) return 0;
    for (DWORD i = 0; i < k; i++) buf[i] = (BYTE)tmp[i];   /* (typed text is plain ASCII) */
    if (got) *got = k;
    return 1;
}
static WINAPI BOOL GetConsoleMode(HANDLE h, DWORD *mode) {
    if (!k32_is_console(h)) return fail(ERROR_INVALID_HANDLE);
    if (mode) *mode = h == H_IN ? 0x7 : 0x3;       /* line input, echo; processed output, wrap */
    return 1;
}
/* No escape sequences ("virtual terminal") on Crimson's screen: a program
   that asks gets "no", and keeps to plain text and colours. */
static WINAPI BOOL SetConsoleMode(HANDLE h, DWORD mode) {
    if (!k32_is_console(h)) return fail(ERROR_INVALID_HANDLE);
    if (h != H_IN && (mode & 0x4)) return fail(ERROR_INVALID_PARAMETER);
    return 1;
}
/* Windows' console colours are the PC's (blue 1, green 2, red 4, bright 8;
   background in the next four bits), as Crimson's are. Grey on black, the
   colour every program "puts back", means Crimson's own normal colour. */
static WORD text_attr = 7;
static WINAPI BOOL SetConsoleTextAttribute(HANDLE h, WORD attr) {
    if (!k32_is_console(h) || h == H_IN) return fail(ERROR_INVALID_HANDLE);
    text_attr = attr & 0xFF;
    set_color(text_attr == 7 || text_attr == 0 ? 0 : text_attr);
    return 1;
}
struct screen_info { short w, h, cx, cy; WORD attr; short left, top, right, bottom, maxw, maxh; };
static WINAPI BOOL GetConsoleScreenBufferInfo(HANDLE h, struct screen_info *si) {
    if (!k32_is_console(h) || h == H_IN) return fail(ERROR_INVALID_HANDLE);
    if (!si) return fail(ERROR_INVALID_PARAMETER);
    si->w = 80; si->h = 25; si->cx = (short)column; si->cy = 24; si->attr = text_attr;
    si->left = 0; si->top = 0; si->right = 79; si->bottom = 24; si->maxw = 80; si->maxh = 25;
    return 1;
}
static WINAPI unsigned GetConsoleCP(void) { return input_cp; }
static WINAPI unsigned GetConsoleOutputCP(void) { return k32_output_cp; }
static WINAPI BOOL SetConsoleCP(unsigned cp) { if (cp != 437 && cp != 65001) return fail(ERROR_INVALID_PARAMETER); input_cp = cp; return 1; }
static WINAPI BOOL SetConsoleOutputCP(unsigned cp) {
    if (cp != 437 && cp != 65001) return fail(ERROR_INVALID_PARAMETER);
    k32_output_cp = cp; utf8_state = 0;
    return 1;
}
static WINAPI BOOL FlushConsoleInputBuffer(HANDLE h) { if (h != H_IN) return fail(ERROR_INVALID_HANDLE); in_len = in_pos = 0; return 1; }
/* Narrow ("ANSI") text is taken as UTF-8, as Windows does when set to. */
static WINAPI unsigned GetACP(void) { return 65001; }
static WINAPI unsigned GetOEMCP(void) { return 437; }

/* ---------- Text: MultiByteToWideChar and back ---------- */
#define CP_ACP 0
#define CP_OEMCP 1
#define CP_UTF8 65001
static WINAPI int MultiByteToWideChar(unsigned cp, DWORD flags, const char *s, int len, WORD *out, int room) {
    (void)flags;
    if (!s || room < 0 || (out == 0) != (room == 0)) return fail(ERROR_INVALID_PARAMETER);
    long n = len < 0 ? slen(s) + 1 : len;
    if (cp == 437 || cp == CP_OEMCP || cp == 1252 || cp == 28591) {   /* one byte, one character */
        if (!room) return (int)n;
        if (n > room) return fail(ERROR_INSUFFICIENT_BUFFER);
        for (long i = 0; i < n; i++) {
            BYTE c = (BYTE)s[i];
            out[i] = (WORD)(cp == 437 || cp == CP_OEMCP ? win_cp437_to_unicode(c) : c);
        }
        return (int)n;
    }
    if (cp != CP_ACP && cp != CP_UTF8 && cp != 3 /* CP_THREAD_ACP */) return fail(ERROR_INVALID_PARAMETER);
    long need = win_utf8_to_utf16(s, n, 0, 0);
    if (!room) return (int)need;
    if (need > room) return fail(ERROR_INSUFFICIENT_BUFFER);
    return (int)win_utf8_to_utf16(s, n, out, room);
}
static WINAPI int WideCharToMultiByte(unsigned cp, DWORD flags, const WORD *w, int len, char *out, int room,
                                      const char *def, BOOL *used_def) {
    (void)flags;
    if (used_def) *used_def = 0;
    if (!w || room < 0 || (out == 0) != (room == 0)) return fail(ERROR_INVALID_PARAMETER);
    long n = len;
    if (n < 0) { n = 0; while (w[n]) n++; n++; }
    if (cp == 437 || cp == CP_OEMCP || cp == 1252 || cp == 28591) {
        if (!room) return (int)n;
        if (n > room) return fail(ERROR_INSUFFICIENT_BUFFER);
        for (long i = 0; i < n; i++) {
            DWORD c = w[i];
            BYTE b = cp == 437 || cp == CP_OEMCP ? win_screen_char(c) : (BYTE)(c < 256 ? c : '?');
            if ((b == '?' && c != '?') || (cp != 437 && cp != CP_OEMCP && c >= 256)) {
                if (def) b = (BYTE)*def;
                if (used_def) *used_def = 1;
            }
            out[i] = (char)b;
        }
        return (int)n;
    }
    if (cp != CP_ACP && cp != CP_UTF8 && cp != 3) return fail(ERROR_INVALID_PARAMETER);
    long need = win_utf16_to_utf8(w, n, 0, 0);
    if (!room) return (int)need;
    if (need > room) return fail(ERROR_INSUFFICIENT_BUFFER);
    return (int)win_utf16_to_utf8(w, n, out, room);
}

/* ---------- The environment and command line ---------- */
static WINAPI DWORD GetEnvironmentVariableA(const char *name, char *buf, DWORD room) {
    const char *v = win_getenv(name);
    if (!v) { k32_set_last_error(ERROR_ENVVAR_NOT_FOUND); return 0; }
    return give(v, buf, room);
}
static WINAPI DWORD GetEnvironmentVariableW(const WORD *name, WORD *buf, DWORD room) {
    NARROW(name, n, 0);
    const char *v = win_getenv(n);
    free(n);
    if (!v) { k32_set_last_error(ERROR_ENVVAR_NOT_FOUND); return 0; }
    return give_w(v, buf, room);
}
static WINAPI BOOL SetEnvironmentVariableA(const char *name, const char *value) {
    int e = win_setenv(name, value);
    return e ? fail((DWORD)e) : 1;
}
static WINAPI BOOL SetEnvironmentVariableW(const WORD *name, const WORD *value) {
    NARROW(name, n, 0);
    char *v = value ? win_narrow(value) : 0;
    int e = value && !v ? ERROR_NOT_ENOUGH_MEMORY : win_setenv(n, v);
    free(n); if (v) free(v);
    return e ? fail((DWORD)e) : 1;
}
/* "A=1\0B=2\0\0", a copy the program frees. */
static WINAPI char *GetEnvironmentStringsA(void) {
    char **e = win_environ();
    long total = 1;
    for (int i = 0; e[i]; i++) total += slen(e[i]) + 1;
    char *s = malloc(total + 1), *o = s;
    if (!s) return 0;
    for (int i = 0; e[i]; i++) { long n = slen(e[i]); for (long j = 0; j <= n; j++) *o++ = e[i][j]; }
    *o++ = '\0';
    return s;
}
static WINAPI WORD *GetEnvironmentStringsW(void) {
    char **e = win_environ();
    long total = 1;
    for (int i = 0; e[i]; i++) total += win_utf8_to_utf16(e[i], -1, 0, 0);
    WORD *s = malloc(total * 2 + 2), *o = s;
    if (!s) return 0;
    for (int i = 0; e[i]; i++) o += win_utf8_to_utf16(e[i], -1, o, total - (o - s));
    *o = 0;
    return s;
}
static WINAPI BOOL FreeEnvironmentStringsA(char *s) { free(s); return 1; }
static WINAPI BOOL FreeEnvironmentStringsW(WORD *s) { free(s); return 1; }
static WINAPI DWORD ExpandEnvironmentStringsA(const char *src, char *out, DWORD room) {
    char buf[2048];
    long k = 0;
    if (!src) { k32_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    for (const char *s = src; *s && k < (long)sizeof buf - 1; ) {
        if (*s == '%') {
            const char *e = s + 1;
            while (*e && *e != '%') e++;
            if (*e == '%' && e > s + 1) {
                char name[128];
                long n = e - s - 1 < 127 ? e - s - 1 : 127;
                for (long i = 0; i < n; i++) name[i] = s[1 + i];
                name[n] = '\0';
                const char *v = win_getenv(name);
                if (v) { while (*v && k < (long)sizeof buf - 1) buf[k++] = *v++; s = e + 1; continue; }
            }
        }
        buf[k++] = *s++;
    }
    buf[k] = '\0';
    DWORD r = give(buf, out, room);
    return r < room && out ? r + 1 : r;               /* (this one counts the '\0' either way) */
}
static WORD *command_line_w;
static WINAPI WORD *GetCommandLineW(void) {
    if (!command_line_w) {
        long n = win_utf8_to_utf16(win_command_line, -1, 0, 0);
        command_line_w = malloc(n * 2);
        if (command_line_w) win_utf8_to_utf16(win_command_line, -1, command_line_w, n);
    }
    return command_line_w;
}

static const struct win_export list[] = {
    { "kernel32", "CloseHandle",                (void *)CloseHandle },
    { "kernel32", "CopyFileA",                  (void *)CopyFileA },
    { "kernel32", "CopyFileW",                  (void *)CopyFileW },
    { "kernel32", "CreateDirectoryA",           (void *)CreateDirectoryA },
    { "kernel32", "CreateDirectoryW",           (void *)CreateDirectoryW },
    { "kernel32", "CreateFileA",                (void *)CreateFileA },
    { "kernel32", "CreateFileW",                (void *)CreateFileW },
    { "kernel32", "DeleteFileA",                (void *)DeleteFileA },
    { "kernel32", "DeleteFileW",                (void *)DeleteFileW },
    { "kernel32", "ExpandEnvironmentStringsA",  (void *)ExpandEnvironmentStringsA },
    { "kernel32", "FindClose",                  (void *)FindClose },
    { "kernel32", "FindFirstFileA",             (void *)FindFirstFileA },
    { "kernel32", "FindFirstFileW",             (void *)FindFirstFileW },
    { "kernel32", "FindNextFileA",              (void *)FindNextFileA },
    { "kernel32", "FindNextFileW",              (void *)FindNextFileW },
    { "kernel32", "FlushConsoleInputBuffer",    (void *)FlushConsoleInputBuffer },
    { "kernel32", "FlushFileBuffers",           (void *)FlushFileBuffers },
    { "kernel32", "FreeEnvironmentStringsA",    (void *)FreeEnvironmentStringsA },
    { "kernel32", "FreeEnvironmentStringsW",    (void *)FreeEnvironmentStringsW },
    { "kernel32", "GetACP",                     (void *)GetACP },
    { "kernel32", "GetCommandLineW",            (void *)GetCommandLineW },
    { "kernel32", "GetConsoleCP",               (void *)GetConsoleCP },
    { "kernel32", "GetConsoleMode",             (void *)GetConsoleMode },
    { "kernel32", "GetConsoleOutputCP",         (void *)GetConsoleOutputCP },
    { "kernel32", "GetConsoleScreenBufferInfo", (void *)GetConsoleScreenBufferInfo },
    { "kernel32", "GetCurrentDirectoryA",       (void *)GetCurrentDirectoryA },
    { "kernel32", "GetCurrentDirectoryW",       (void *)GetCurrentDirectoryW },
    { "kernel32", "GetEnvironmentStringsA",     (void *)GetEnvironmentStringsA },
    { "kernel32", "GetEnvironmentStrings",      (void *)GetEnvironmentStringsA },
    { "kernel32", "GetEnvironmentStringsW",     (void *)GetEnvironmentStringsW },
    { "kernel32", "GetEnvironmentVariableA",    (void *)GetEnvironmentVariableA },
    { "kernel32", "GetEnvironmentVariableW",    (void *)GetEnvironmentVariableW },
    { "kernel32", "GetFileAttributesA",         (void *)GetFileAttributesA },
    { "kernel32", "GetFileAttributesExA",       (void *)GetFileAttributesExA },
    { "kernel32", "GetFileAttributesExW",       (void *)GetFileAttributesExW },
    { "kernel32", "GetFileAttributesW",         (void *)GetFileAttributesW },
    { "kernel32", "GetFileSize",                (void *)GetFileSize },
    { "kernel32", "GetFileSizeEx",              (void *)GetFileSizeEx },
    { "kernel32", "GetFileType",                (void *)GetFileType },
    { "kernel32", "GetFullPathNameA",           (void *)GetFullPathNameA },
    { "kernel32", "GetFullPathNameW",           (void *)GetFullPathNameW },
    { "kernel32", "GetModuleFileNameA",         (void *)GetModuleFileNameA },
    { "kernel32", "GetModuleFileNameW",         (void *)GetModuleFileNameW },
    { "kernel32", "GetOEMCP",                   (void *)GetOEMCP },
    { "kernel32", "GetStdHandle",               (void *)GetStdHandle },
    { "kernel32", "GetTempFileNameA",           (void *)GetTempFileNameA },
    { "kernel32", "GetTempPathA",               (void *)GetTempPathA },
    { "kernel32", "GetTempPathW",               (void *)GetTempPathW },
    { "kernel32", "MoveFileA",                  (void *)MoveFileA },
    { "kernel32", "MoveFileExA",                (void *)MoveFileExA },
    { "kernel32", "MoveFileExW",                (void *)MoveFileExW },
    { "kernel32", "MoveFileW",                  (void *)MoveFileW },
    { "kernel32", "MultiByteToWideChar",        (void *)MultiByteToWideChar },
    { "kernel32", "ReadConsoleA",               (void *)ReadConsoleA },
    { "kernel32", "ReadConsoleW",               (void *)ReadConsoleW },
    { "kernel32", "ReadFile",                   (void *)ReadFile },
    { "kernel32", "RemoveDirectoryA",           (void *)RemoveDirectoryA },
    { "kernel32", "RemoveDirectoryW",           (void *)RemoveDirectoryW },
    { "kernel32", "SetConsoleCP",               (void *)SetConsoleCP },
    { "kernel32", "SetConsoleMode",             (void *)SetConsoleMode },
    { "kernel32", "SetConsoleOutputCP",         (void *)SetConsoleOutputCP },
    { "kernel32", "SetConsoleTextAttribute",    (void *)SetConsoleTextAttribute },
    { "kernel32", "SetCurrentDirectoryA",       (void *)SetCurrentDirectoryA },
    { "kernel32", "SetCurrentDirectoryW",       (void *)SetCurrentDirectoryW },
    { "kernel32", "SetEndOfFile",               (void *)SetEndOfFile },
    { "kernel32", "SetEnvironmentVariableA",    (void *)SetEnvironmentVariableA },
    { "kernel32", "SetEnvironmentVariableW",    (void *)SetEnvironmentVariableW },
    { "kernel32", "SetFileAttributesA",         (void *)SetFileAttributesA },
    { "kernel32", "SetFileAttributesW",         (void *)SetFileAttributesW },
    { "kernel32", "SetFilePointer",             (void *)SetFilePointer },
    { "kernel32", "SetFilePointerEx",           (void *)SetFilePointerEx },
    { "kernel32", "WideCharToMultiByte",        (void *)WideCharToMultiByte },
    { "kernel32", "WriteConsoleA",              (void *)WriteConsoleA },
    { "kernel32", "WriteConsoleW",              (void *)WriteConsoleW },
    { "kernel32", "WriteFile",                  (void *)WriteFile },
};
const struct win_module k32_file_module = { list, sizeof list / sizeof *list };
