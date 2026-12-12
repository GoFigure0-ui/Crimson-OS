/* stdio.c — (Ed9 V4) the C runtime's files: fopen and its family, the
   numbered files underneath (_open, _read...), stat, folders and the
   environment. Written for Crimson from the C standard and Microsoft's
   documentation; the files themselves are file.c's handles.

   Text mode: Windows programs write "\n" and Windows would store "\r\n".
   On Crimson files keep plain "\n" (so Crimson's own programs read them
   as they are), and reading drops the '\r' of any "\r\n", so a file from
   Windows reads right too. */
#include "win.h"

#define EOF_ (-1)
#define ENOENT 2
#define EIO 5
#define EBADF 9
#define ENOMEM 12
#define EACCES 13
#define EEXIST 17
#define ENOTDIR 20
#define EISDIR 21
#define EINVAL 22
#define EMFILE 24
#define ENOSPC 28
#define ENOTEMPTY 41

static int errno_from(DWORD e) {
    switch (e) {
        case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME: case ERROR_BAD_NETPATH: return ENOENT;
        case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: return EACCES;
        case ERROR_INVALID_HANDLE: return EBADF;
        case ERROR_NOT_ENOUGH_MEMORY: return ENOMEM;
        case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS: return EEXIST;
        case ERROR_INVALID_PARAMETER: case ERROR_NEGATIVE_SEEK: return EINVAL;
        case ERROR_DISK_FULL: case ERROR_FILE_TOO_LARGE: return ENOSPC;
        case ERROR_DIR_NOT_EMPTY: return ENOTEMPTY;
        case ERROR_DIRECTORY: return ENOTDIR;
        case 4: return EMFILE;
        default: return EIO;
    }
}
static void set_errno_from_last(void) { errno_ = errno_from(k32_last_error()); }
static long slen(const char *s) { long n = 0; while (s[n]) n++; return n; }

/* ---------- Numbered files (_open, _read, ...) ----------
   0, 1 and 2 are the console; the rest are file.c handles. */
#define MAX_FDS 64
#define FD_TEXT 1
#define FD_APPEND 2
static HANDLE fds[MAX_FDS];
static BYTE fd_flags[MAX_FDS];
static int fds_ready;
static void fds_init(void) {
    if (fds_ready) return;
    fds_ready = 1;
    fds[0] = k32_open("CONIN$", GENERIC_READ, OPEN_EXISTING, 0);
    fds[1] = k32_open("CONOUT$", GENERIC_WRITE, OPEN_EXISTING, 0);
    fds[2] = (HANDLE)0x18;
    fd_flags[0] = fd_flags[1] = fd_flags[2] = FD_TEXT;
}
static HANDLE fd_handle(int fd) {
    fds_init();
    if (fd < 0 || fd >= MAX_FDS || !fds[fd]) { errno_ = EBADF; return 0; }
    return fds[fd];
}
static int new_fd(HANDLE h, int flags) {
    fds_init();
    lock_take(&win_lock);
    for (int i = 3; i < MAX_FDS; i++) if (!fds[i]) { fds[i] = h; fd_flags[i] = (BYTE)flags; lock_give(&win_lock); return i; }
    lock_give(&win_lock);
    errno_ = EMFILE;
    return -1;
}

#define O_RDONLY 0x0000
#define O_WRONLY 0x0001
#define O_RDWR   0x0002
#define O_APPEND 0x0008
#define O_CREAT  0x0100
#define O_TRUNC  0x0200
#define O_EXCL   0x0400
#define O_TEXT   0x4000
#define O_BINARY 0x8000
static int open_fd(const char *name, int oflag) {
    if (!name) { errno_ = EINVAL; return -1; }
    DWORD access = (oflag & 3) == O_WRONLY ? GENERIC_WRITE : (oflag & 3) == O_RDWR ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ;
    DWORD disp;
    if (oflag & O_CREAT) disp = oflag & O_EXCL ? CREATE_NEW : oflag & O_TRUNC ? CREATE_ALWAYS : OPEN_ALWAYS;
    else disp = oflag & O_TRUNC ? TRUNCATE_EXISTING : OPEN_EXISTING;
    HANDLE h = k32_open(name, access, disp, 0);
    if (h == INVALID_HANDLE) { set_errno_from_last(); return -1; }
    int fd = new_fd(h, (oflag & O_BINARY ? 0 : FD_TEXT) | (oflag & O_APPEND ? FD_APPEND : 0));
    if (fd < 0) k32_close(h);
    return fd;
}
static WINAPI int open_(const char *name, int oflag, int pmode) { (void)pmode; return open_fd(name, oflag); }
static WINAPI int sopen_s_(int *fd, const char *name, int oflag, int share, int pmode) {
    (void)share; (void)pmode;
    if (!fd) { errno_ = EINVAL; return EINVAL; }
    *fd = open_fd(name, oflag);
    return *fd < 0 ? errno_ : 0;
}
static WINAPI int close_(int fd) {
    HANDLE h = fd_handle(fd);
    if (!h) return -1;
    if (fd > 2) k32_close(h);
    fds[fd] = 0;
    return 0;
}
static WINAPI int read_(int fd, void *buf, unsigned n) {
    HANDLE h = fd_handle(fd);
    if (!h) return -1;
    DWORD got;
    if (!k32_read(h, buf, n, &got)) { set_errno_from_last(); return -1; }
    if (fd_flags[fd] & FD_TEXT) {                   /* "\r\n" -> "\n" */
        char *b = buf;
        DWORD k = 0;
        for (DWORD i = 0; i < got; i++) if (!(b[i] == '\r' && i + 1 < got && b[i + 1] == '\n')) b[k++] = b[i];
        got = k;
    }
    return (int)got;
}
static WINAPI int write_(int fd, const void *buf, unsigned n) {
    HANDLE h = fd_handle(fd);
    if (!h) return -1;
    if (fd_flags[fd] & FD_APPEND) k32_seek(h, 0, 2);
    DWORD put;
    if (!k32_write(h, buf, n, &put)) { set_errno_from_last(); return -1; }
    return (int)put;
}
static WINAPI i64 lseeki64_(int fd, i64 off, int whence) {
    HANDLE h = fd_handle(fd);
    if (!h) return -1;
    i64 r = k32_seek(h, off, whence);
    if (r < 0) set_errno_from_last();
    return r;
}
static WINAPI LONG lseek_(int fd, LONG off, int whence) { return (LONG)lseeki64_(fd, off, whence); }
static WINAPI int isatty_(int fd) { HANDLE h = fd_handle(fd); return h && k32_is_console(h) ? 1 : 0; }
static WINAPI i64 get_osfhandle_(int fd) { HANDLE h = fd_handle(fd); return h ? (i64)h : -1; }
static WINAPI int open_osfhandle_(i64 h, int flags) { return new_fd((HANDLE)h, flags & O_TEXT ? FD_TEXT : 0); }
static WINAPI int setmode_(int fd, int mode) {
    if (!fd_handle(fd)) return -1;
    int old = fd_flags[fd] & FD_TEXT ? O_TEXT : O_BINARY;
    if (mode == O_BINARY) fd_flags[fd] &= (BYTE)~FD_TEXT;
    else if (mode == O_TEXT || mode == 0x20000 || mode == 0x40000) fd_flags[fd] |= FD_TEXT;   /* (wide text modes: as text) */
    else { errno_ = EINVAL; return -1; }
    return old;
}

/* ---------- FILE ---------- */
#define BUFSZ 16384
struct crt_file {
    int fd, text, can_read, can_write, append;
    int error, eof, ungot;           /* ungot: a byte pushed back, or -1 */
    BYTE *buf; int pos, len;         /* reading: [pos, len) still to give */
    int pending;                     /* writing: buf[0, pending) not yet written */
    int used;
    struct lock lock;                /* (Ed9 V8/V9) _lock_file: one thread at a time */
    DWORD owner; int depth;
};
#define MAX_FILES 64
static struct crt_file files[MAX_FILES];
static int files_ready;
static void files_init(void) {
    if (files_ready) return;
    files_ready = 1;
    for (int i = 0; i < 3; i++) {
        files[i].used = 1; files[i].fd = i; files[i].text = 1; files[i].ungot = -1;
        files[i].can_read = i == 0; files[i].can_write = i != 0;
    }
}
static struct crt_file *file_of(void *p) {
    files_init();
    struct crt_file *f = p;
    if (f < files || f >= files + MAX_FILES || !f->used) return 0;
    return f;
}
static WINAPI struct crt_file *acrt_iob_func(unsigned i) { files_init(); return i < 3 ? &files[i] : 0; }

static int flush_writes(struct crt_file *f) {
    if (!f->pending) return 0;
    int n = f->pending;
    f->pending = 0;
    if (f->append) lseeki64_(f->fd, 0, 2);
    DWORD put;
    if (!k32_write(fd_handle(f->fd), f->buf, (DWORD)n, &put)) { f->error = 1; set_errno_from_last(); return EOF_; }
    return 0;
}
/* Leaves reading: the handle goes back to where the program really is. */
static void drop_reads(struct crt_file *f) {
    int extra = f->len - f->pos + (f->ungot >= 0);
    if (extra && f->fd > 2) lseeki64_(f->fd, -extra, 1);
    f->pos = f->len = 0;
    f->ungot = -1;
}
static int need_buf(struct crt_file *f) {
    if (f->buf) return 1;
    f->buf = malloc(BUFSZ);
    if (!f->buf) { f->error = 1; errno_ = ENOMEM; return 0; }
    return 1;
}

static int raw_getc(struct crt_file *f) {
    if (f->ungot >= 0) { int c = f->ungot; f->ungot = -1; return c; }
    if (f->pos >= f->len) {
        if (!f->can_read) { f->error = 1; errno_ = EBADF; return EOF_; }
        if (f->pending && flush_writes(f)) return EOF_;
        if (!need_buf(f)) return EOF_;
        DWORD got;
        if (!k32_read(fd_handle(f->fd), f->buf, f->fd == 0 ? 1030 : BUFSZ, &got)) { f->error = 1; set_errno_from_last(); return EOF_; }
        f->pos = 0; f->len = (int)got;
        if (!got) { f->eof = 1; return EOF_; }
    }
    return f->buf[f->pos++];
}
static int crt_getc(struct crt_file *f) {
    int c = raw_getc(f);
    if (c == '\r' && f->text) {
        int d = raw_getc(f);
        if (d == '\n') return '\n';
        if (d != EOF_) f->ungot = d;
    }
    return c;
}
static int put_bytes(struct crt_file *f, const char *s, long n) {
    if (!f->can_write) { f->error = 1; errno_ = EBADF; return 0; }
    if (f->fd == 1 || f->fd == 2) { k32_console_out(s, (u64)n); return 1; }
    if (f->len || f->ungot >= 0) drop_reads(f);
    if (!need_buf(f)) return 0;
    while (n > 0) {
        int room = BUFSZ - f->pending;
        int k = n < room ? (int)n : room;
        for (int i = 0; i < k; i++) f->buf[f->pending + i] = (BYTE)s[i];
        f->pending += k; s += k; n -= k;
        if (f->pending == BUFSZ && flush_writes(f)) return 0;
    }
    return 1;
}

static struct crt_file *open_file(const char *name, const char *mode) {
    files_init();
    if (!name || !mode) { errno_ = EINVAL; return 0; }
    int oflag = 0, plus = 0;
    char kind = mode[0];
    for (const char *m = mode + 1; *m && *m != ','; m++) {
        if (*m == '+') plus = 1;
        else if (*m == 'b') oflag |= O_BINARY;
        else if (*m == 't') oflag |= O_TEXT;
        else if (*m == 'x') oflag |= O_EXCL;
    }
    DWORD access, disp;
    if (kind == 'r') { access = plus ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ; disp = OPEN_EXISTING; }
    else if (kind == 'w') { access = plus ? GENERIC_READ | GENERIC_WRITE : GENERIC_WRITE; disp = oflag & O_EXCL ? CREATE_NEW : CREATE_ALWAYS; }
    else if (kind == 'a') { access = plus ? GENERIC_READ | GENERIC_WRITE : GENERIC_WRITE; disp = OPEN_ALWAYS; }
    else { errno_ = EINVAL; return 0; }
    int slotn = -1;
    lock_take(&win_lock);                          /* (Ed9 V8) claimed at once */
    for (int i = 3; i < MAX_FILES; i++) if (!files[i].used) { slotn = i; files[i].used = 1; break; }
    lock_give(&win_lock);
    if (slotn < 0) { errno_ = EMFILE; return 0; }
    HANDLE h = k32_open(name, access, disp, 0);
    if (h == INVALID_HANDLE) { files[slotn].used = 0; set_errno_from_last(); return 0; }
    int fd = new_fd(h, 0);
    if (fd < 0) { files[slotn].used = 0; k32_close(h); return 0; }
    struct crt_file *f = &files[slotn];
    BYTE *b = (BYTE *)f;
    lock_take(&win_lock);
    for (unsigned i = 0; i < sizeof *f; i++) b[i] = 0;
    f->used = 1; f->fd = fd; f->ungot = -1;
    lock_give(&win_lock);
    f->text = !(oflag & O_BINARY);
    f->can_read = kind == 'r' || plus;
    f->can_write = kind != 'r' || plus;
    f->append = kind == 'a';
    return f;
}
static WINAPI struct crt_file *fopen_(const char *name, const char *mode) { return open_file(name, mode); }
static WINAPI int fopen_s_(struct crt_file **out, const char *name, const char *mode) {
    if (!out) return EINVAL;
    *out = open_file(name, mode);
    return *out ? 0 : errno_;
}
static WINAPI struct crt_file *wfopen_(const WORD *name, const WORD *mode) {
    char *n = win_narrow(name), *m = win_narrow(mode);
    struct crt_file *f = n && m ? open_file(n, m) : 0;
    if (n) free(n);
    if (m) free(m);
    return f;
}
static WINAPI int fclose_(void *p) {
    struct crt_file *f = file_of(p);
    if (!f) { errno_ = EINVAL; return EOF_; }
    int r = flush_writes(f);
    if (f->fd > 2) { close_(f->fd); }
    if (f >= files + 3) { if (f->buf) free(f->buf); f->used = 0; }
    return r;
}
static WINAPI int fflush_(void *p) {
    if (!p) {                                       /* all of them */
        files_init();
        int r = 0;
        for (int i = 0; i < MAX_FILES; i++) if (files[i].used && flush_writes(&files[i])) r = EOF_;
        return r;
    }
    struct crt_file *f = file_of(p);
    if (!f) return EOF_;
    return flush_writes(f);
}
void crt_flush_all(void) { fflush_(0); }

static WINAPI int fgetc_(void *p) {
    struct crt_file *f = file_of(p);
    return f ? crt_getc(f) : EOF_;
}
static WINAPI int getchar_(void) { return fgetc_(&files[0]); }
static WINAPI int ungetc_(int c, void *p) {
    struct crt_file *f = file_of(p);
    if (!f || c == EOF_ || f->ungot >= 0) return EOF_;
    f->ungot = (BYTE)c;
    f->eof = 0;
    return (BYTE)c;
}
static WINAPI char *fgets_(char *s, int n, void *p) {
    struct crt_file *f = file_of(p);
    if (!f || !s || n <= 0) return 0;
    int k = 0;
    while (k < n - 1) {
        int c = crt_getc(f);
        if (c == EOF_) break;
        s[k++] = (char)c;
        if (c == '\n') break;
    }
    if (k == 0) return 0;
    s[k] = '\0';
    return s;
}
static WINAPI size_t fread_(void *ptr, size_t size, size_t n, void *p) {
    struct crt_file *f = file_of(p);
    if (!f || !size || !n) return 0;
    BYTE *d = ptr;
    u64 total = size * n, k = 0;
    if (!f->text && f->ungot < 0) {                /* binary: straight from the buffer */
        while (k < total) {
            if (f->pos >= f->len) { int c = raw_getc(f); if (c == EOF_) break; d[k++] = (BYTE)c; continue; }
            u64 have = (u64)(f->len - f->pos), take = total - k < have ? total - k : have;
            for (u64 i = 0; i < take; i++) d[k + i] = f->buf[f->pos + i];
            f->pos += (int)take; k += take;
        }
    } else
        while (k < total) { int c = crt_getc(f); if (c == EOF_) break; d[k++] = (BYTE)c; }
    return k / size;
}
static WINAPI size_t fwrite_(const void *ptr, size_t size, size_t n, void *p) {
    struct crt_file *f = file_of(p);
    if (!f || !size || !n) return 0;
    return put_bytes(f, ptr, (long)(size * n)) ? n : 0;
}
static WINAPI int fputc_(int c, void *p) {
    struct crt_file *f = file_of(p);
    char ch = (char)c;
    return f && put_bytes(f, &ch, 1) ? (BYTE)c : EOF_;
}
static WINAPI int putchar_(int c) { return fputc_(c, &files[1]); }
static WINAPI int fputs_(const char *s, void *p) {
    struct crt_file *f = file_of(p);
    return f && s && put_bytes(f, s, slen(s)) ? 0 : EOF_;
}
static WINAPI int puts_(const char *s) {
    files_init();
    if (!s || !put_bytes(&files[1], s, slen(s))) return EOF_;
    return put_bytes(&files[1], "\n", 1) ? 0 : EOF_;
}
static void put_file(void *ctx, const char *s, int n) { put_bytes(ctx, s, n); }
/* (options, FILE, format, locale, arguments): printf and fprintf. */
static WINAPI int stdio_common_vfprintf(u64 options, void *p, const char *fmt, void *locale, char *ap) {
    (void)options; (void)locale;
    struct crt_file *f = file_of(p);
    if (!f || !f->can_write) { errno_ = EBADF; return -1; }
    int n = win_format(put_file, f, fmt, ap);
    return f->error ? -1 : n;
}

static WINAPI int feof_(void *p) { struct crt_file *f = file_of(p); return f ? f->eof : 0; }
static WINAPI int ferror_(void *p) { struct crt_file *f = file_of(p); return f ? f->error : 0; }
static WINAPI void clearerr_(void *p) { struct crt_file *f = file_of(p); if (f) f->eof = f->error = 0; }
static WINAPI int fileno_(void *p) { struct crt_file *f = file_of(p); return f ? f->fd : -1; }

static WINAPI i64 ftelli64_(void *p) {
    struct crt_file *f = file_of(p);
    if (!f) { errno_ = EBADF; return -1; }
    if (f->fd <= 2) { errno_ = EINVAL; return -1; }
    i64 at = lseeki64_(f->fd, 0, 1);
    if (at < 0) return -1;
    return at + f->pending - (f->len - f->pos) - (f->ungot >= 0);
}
static WINAPI LONG ftell_(void *p) { return (LONG)ftelli64_(p); }
static WINAPI int fseeki64_(void *p, i64 off, int whence) {
    struct crt_file *f = file_of(p);
    if (!f || whence < 0 || whence > 2) { errno_ = EINVAL; return -1; }
    if (flush_writes(f)) return -1;
    if (whence == 1) off += -(i64)(f->len - f->pos) - (f->ungot >= 0);   /* (from where the program is) */
    f->pos = f->len = 0; f->ungot = -1;
    if (lseeki64_(f->fd, off, whence) < 0) return -1;
    f->eof = 0;
    return 0;
}
static WINAPI int fseek_(void *p, LONG off, int whence) { return fseeki64_(p, off, whence); }
static WINAPI void rewind_(void *p) { struct crt_file *f = file_of(p); if (f) { fseeki64_(p, 0, 0); f->error = 0; } }
static WINAPI int fgetpos_(void *p, i64 *pos) { i64 r = ftelli64_(p); if (r < 0 || !pos) return -1; *pos = r; return 0; }
static WINAPI int fsetpos_(void *p, const i64 *pos) { return pos ? fseeki64_(p, *pos, 0) : -1; }
static WINAPI int setvbuf_(void *p, char *buf, int mode, size_t size) { (void)p; (void)buf; (void)mode; (void)size; return 0; }

/* ---------- Files by name ---------- */
static int crimson_path(const char *name, char *out) {
    int e = name ? win_to_crimson(name, out) : ERROR_INVALID_PARAMETER;
    if (e) { errno_ = errno_from((DWORD)e); return 0; }
    return 1;
}
static WINAPI int remove_(const char *name) {
    char p[WPATH];
    if (!crimson_path(name, p)) return -1;
    int i = file_info(p, 0);
    if (i < 0) { errno_ = errno_from(k32_error_from(i)); return -1; }
    if (i == 1) { errno_ = EACCES; return -1; }
    long r = win_fs_delete(p);
    if (r < 0) { errno_ = errno_from(k32_error_from(r)); return -1; }
    return 0;
}
static WINAPI int rename_(const char *from, const char *to) {
    char a[WPATH], b[WPATH];
    if (!crimson_path(from, a) || !crimson_path(to, b)) return -1;
    long r = win_fs_rename(a, b);
    if (r < 0) { errno_ = r == -6 ? EACCES : errno_from(k32_error_from(r)); return -1; }
    return 0;
}
static WINAPI int mkdir_(const char *name) {
    char p[WPATH];
    if (!crimson_path(name, p)) return -1;
    long r = win_fs_mkdir(p);
    if (r < 0) { errno_ = r == -6 ? EEXIST : errno_from(k32_error_from(r)); return -1; }
    return 0;
}
static WINAPI int rmdir_(const char *name) {
    char p[WPATH];
    if (!crimson_path(name, p)) return -1;
    int i = file_info(p, 0);
    if (i == 0) { errno_ = ENOTDIR; return -1; }
    long r = i < 0 ? i : win_fs_delete(p);
    if (r < 0) { errno_ = errno_from(k32_error_from(r)); return -1; }
    return 0;
}
static WINAPI int chdir_(const char *name) {
    int e = name ? win_set_cwd(name) : ERROR_INVALID_PARAMETER;
    if (e) { errno_ = errno_from((DWORD)e); return -1; }
    return 0;
}
static WINAPI char *getcwd_(char *buf, int room) {
    char w[WPATH * 2];
    win_get_cwd(w, sizeof w);
    long n = slen(w);
    if (!buf) {                                      /* (a new block, at least `room` big) */
        long want = n + 1 > room ? n + 1 : room;
        buf = malloc(want);
        if (!buf) { errno_ = ENOMEM; return 0; }
        room = (int)want;
    }
    if (n + 1 > room) { errno_ = 34; return 0; }     /* ERANGE */
    for (long i = 0; i <= n; i++) buf[i] = w[i];
    return buf;
}
/* _access: 0 exists, 2 writable, 4 readable, 6 both (Crimson's checks
   come when the program really reads or writes). */
static WINAPI int access_(const char *name, int mode) {
    char p[WPATH];
    if (!crimson_path(name, p)) return -1;
    if (mode & ~6) { errno_ = EINVAL; return -1; }
    int i = file_info(p, 0);
    if (i < 0) { errno_ = ENOENT; return -1; }
    return 0;
}

/* stat: the parts Crimson knows. Two shapes: _stat64 (56 bytes: size 64-bit
   at 24, times at 32/40/48) and _stat64i32 (48: size 32-bit at 20, times at
   24/32/40). st_mode at 6: 0x4000 folder, 0x8000 file, plus read/write. */
static u64 now_secs(void) {
    struct date_time t;
    if (date_time(&t) < 0) return 0;
    int y = t.year, m = t.month;
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    int yoe = (int)(y - era * 400);
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + t.day - 1;
    long days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    return (u64)(days * 86400 + t.hour * 3600 + t.minute * 60 + t.second);
}
static void fill_stat(BYTE *st, int wide, int is_dir, i64 size, int console) {
    int n = wide ? 56 : 48;
    for (int i = 0; i < n; i++) st[i] = 0;
    *(WORD *)(st + 6) = (WORD)((console ? 0x2000 : is_dir ? 0x4000 | 0x49 : 0x8000) | 0x180);   /* rw (and x for folders) */
    *(short *)(st + 8) = 1;
    u64 t = now_secs();
    if (wide) { *(i64 *)(st + 24) = size; *(u64 *)(st + 32) = t; *(u64 *)(st + 40) = t; *(u64 *)(st + 48) = t; }
    else      { *(LONG *)(st + 20) = (LONG)size; *(u64 *)(st + 24) = t; *(u64 *)(st + 32) = t; *(u64 *)(st + 40) = t; }
}
static int stat_name(const char *name, BYTE *st, int wide) {
    char p[WPATH];
    long size = 0;
    if (!st) { errno_ = EINVAL; return -1; }
    if (!crimson_path(name, p)) return -1;
    int i = file_info(p, &size);
    if (i < 0) { errno_ = ENOENT; return -1; }
    fill_stat(st, wide, i, i ? 0 : size, 0);
    return 0;
}
static int stat_fd(int fd, BYTE *st, int wide) {
    HANDLE h = fd_handle(fd);
    if (!h || !st) { errno_ = EBADF; return -1; }
    if (k32_is_console(h)) { fill_stat(st, wide, 0, 0, 1); return 0; }
    i64 s = k32_size(h);
    fill_stat(st, wide, s < 0, s < 0 ? 0 : s, 0);
    return 0;
}
static WINAPI int stat64_(const char *n, BYTE *st)    { return stat_name(n, st, 1); }
static WINAPI int stat64i32_(const char *n, BYTE *st) { return stat_name(n, st, 0); }
static WINAPI int fstat64_(int fd, BYTE *st)          { return stat_fd(fd, st, 1); }
static WINAPI int fstat64i32_(int fd, BYTE *st)       { return stat_fd(fd, st, 0); }

/* ---------- Errors in words ---------- */
static WINAPI char *strerror_(int e) {
    switch (e) {
        case 0: return "No error";
        case ENOENT: return "No such file or directory";
        case EIO: return "Input/output error";
        case EBADF: return "Bad file descriptor";
        case ENOMEM: return "Not enough space";
        case EACCES: return "Permission denied";
        case EEXIST: return "File exists";
        case ENOTDIR: return "Not a directory";
        case EISDIR: return "Is a directory";
        case EINVAL: return "Invalid argument";
        case EMFILE: return "Too many open files";
        case ENOSPC: return "No space left on device";
        case ENOTEMPTY: return "Directory not empty";
        case 34: return "Result too large";
        default: return "Unknown error";
    }
}
static WINAPI void perror_(const char *s) {
    files_init();
    if (s && *s) { put_bytes(&files[2], s, slen(s)); put_bytes(&files[2], ": ", 2); }
    const char *m = strerror_(errno_);
    put_bytes(&files[2], m, slen(m));
    put_bytes(&files[2], "\n", 1);
}

/* ---------- The environment ---------- */
static WINAPI char *getenv_(const char *name) { return (char *)win_getenv(name); }
static WINAPI int putenv_(const char *s) {
    if (!s) { errno_ = EINVAL; return -1; }
    char name[256];
    long k = 0;
    while (s[k] && s[k] != '=' && k < 255) { name[k] = s[k]; k++; }
    name[k] = '\0';
    if (s[k] != '=') { errno_ = EINVAL; return -1; }
    int e = win_setenv(name, s[k + 1] ? s + k + 1 : 0);    /* "NAME=" removes it */
    if (e) { errno_ = errno_from((DWORD)e); return -1; }
    return 0;
}
static WINAPI int putenv_s_(const char *name, const char *value) {
    int e = win_setenv(name, value && value[0] ? value : 0);
    return e ? errno_from((DWORD)e) : 0;
}
static WINAPI int dupenv_s_(char **out, size_t *len, const char *name) {
    if (!out) return EINVAL;
    *out = 0;
    if (len) *len = 0;
    const char *v = win_getenv(name);
    if (!v) return 0;
    long n = slen(v);
    char *s = malloc(n + 1);
    if (!s) return ENOMEM;
    for (long i = 0; i <= n; i++) s[i] = v[i];
    *out = s;
    if (len) *len = (size_t)(n + 1);
    return 0;
}

/* (Ed9 V9) _lock_file / _unlock_file: C++'s streams keep a FILE to one
   thread at a time with these (the same thread may lock it again). */
static WINAPI void lock_file_(void *p) {
    struct crt_file *f = file_of(p);
    if (!f) return;
    DWORD me = win_thread_id();
    if (f->owner == me) { f->depth++; return; }
    lock_take(&f->lock);
    f->owner = me; f->depth = 1;
}
static WINAPI void unlock_file_(void *p) {
    struct crt_file *f = file_of(p);
    if (!f || f->owner != win_thread_id() || --f->depth) return;
    f->owner = 0;
    lock_give(&f->lock);
}

static const struct win_export list[] = {
    { "crt", "_lock_file",              (void *)lock_file_ },
    { "crt", "_unlock_file",            (void *)unlock_file_ },
    { "crt", "__acrt_iob_func",         (void *)acrt_iob_func },
    { "crt", "__stdio_common_vfprintf", (void *)stdio_common_vfprintf },
    { "crt", "_access",                 (void *)access_ },
    { "crt", "_chdir",                  (void *)chdir_ },
    { "crt", "_close",                  (void *)close_ },
    { "crt", "_dupenv_s",               (void *)dupenv_s_ },
    { "crt", "_fileno",                 (void *)fileno_ },
    { "crt", "_fseeki64",               (void *)fseeki64_ },
    { "crt", "_fstat64",                (void *)fstat64_ },
    { "crt", "_fstat64i32",             (void *)fstat64i32_ },
    { "crt", "_ftelli64",               (void *)ftelli64_ },
    { "crt", "_get_osfhandle",          (void *)get_osfhandle_ },
    { "crt", "_getcwd",                 (void *)getcwd_ },
    { "crt", "_isatty",                 (void *)isatty_ },
    { "crt", "_lseek",                  (void *)lseek_ },
    { "crt", "_lseeki64",               (void *)lseeki64_ },
    { "crt", "_mkdir",                  (void *)mkdir_ },
    { "crt", "_open",                   (void *)open_ },
    { "crt", "_open_osfhandle",         (void *)open_osfhandle_ },
    { "crt", "_putenv",                 (void *)putenv_ },
    { "crt", "_putenv_s",               (void *)putenv_s_ },
    { "crt", "_read",                   (void *)read_ },
    { "crt", "_rmdir",                  (void *)rmdir_ },
    { "crt", "_setmode",                (void *)setmode_ },
    { "crt", "_sopen_s",                (void *)sopen_s_ },
    { "crt", "_stat64",                 (void *)stat64_ },
    { "crt", "_stat64i32",              (void *)stat64i32_ },
    { "crt", "_unlink",                 (void *)remove_ },
    { "crt", "_wfopen",                 (void *)wfopen_ },
    { "crt", "_write",                  (void *)write_ },
    { "crt", "clearerr",                (void *)clearerr_ },
    { "crt", "fclose",                  (void *)fclose_ },
    { "crt", "feof",                    (void *)feof_ },
    { "crt", "ferror",                  (void *)ferror_ },
    { "crt", "fflush",                  (void *)fflush_ },
    { "crt", "fgetc",                   (void *)fgetc_ },
    { "crt", "fgetpos",                 (void *)fgetpos_ },
    { "crt", "fgets",                   (void *)fgets_ },
    { "crt", "fopen",                   (void *)fopen_ },
    { "crt", "fopen_s",                 (void *)fopen_s_ },
    { "crt", "fputc",                   (void *)fputc_ },
    { "crt", "fputs",                   (void *)fputs_ },
    { "crt", "fread",                   (void *)fread_ },
    { "crt", "fseek",                   (void *)fseek_ },
    { "crt", "fsetpos",                 (void *)fsetpos_ },
    { "crt", "ftell",                   (void *)ftell_ },
    { "crt", "fwrite",                  (void *)fwrite_ },
    { "crt", "getc",                    (void *)fgetc_ },
    { "crt", "getchar",                 (void *)getchar_ },
    { "crt", "getenv",                  (void *)getenv_ },
    { "crt", "perror",                  (void *)perror_ },
    { "crt", "strerror",                (void *)strerror_ },
    { "crt", "putc",                    (void *)fputc_ },
    { "crt", "putchar",                 (void *)putchar_ },
    { "crt", "puts",                    (void *)puts_ },
    { "crt", "remove",                  (void *)remove_ },
    { "crt", "rename",                  (void *)rename_ },
    { "crt", "rewind",                  (void *)rewind_ },
    { "crt", "setvbuf",                 (void *)setvbuf_ },
    { "crt", "ungetc",                  (void *)ungetc_ },
};
const struct win_module crt_io_module = { list, sizeof list / sizeof *list };
