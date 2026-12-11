/* path.c — (Ed9 V4) Windows paths on Crimson, the current folder, the
   environment, and text conversions.

   Two drives, as Wine does it:
     C:\  is the program's own folder, /sandbox/<name>/c (with C:\Windows
          and C:\Temp). Sandboxed programs may do anything there.
     Z:\  is the whole of Crimson: Z:\home\notes is /home/notes. Reaching
          it goes through Crimson's usual checks (a sandboxed program is
          asked about each file, or refused).
   Inside a path, backslashes and slashes both separate names. On C:,
   names are matched without regard to case, as on Windows (Crimson's own
   files keep their exact names, so on Z: they must be typed as they are).
   Crimson names are plain visible characters: anything else (a space, an
   accented letter) is stored as %XX, its byte in hex, and shown to the
   program as it was. */
#include "win.h"

char win_cdrive[WPATH];                 /* the Crimson folder that is C: */
static char cwd_drive = 'Z';            /* the current folder: its drive... */
static char cwd_rel[WPATH];             /* ...and where inside it, Crimson-style ("a/b", "" = the top) */

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int upper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static long slen(const char *s) { long n = 0; while (s[n]) n++; return n; }
static void scopy(char *d, const char *s, long room) {
    long i = 0;
    for (; s[i] && i < room - 1; i++) d[i] = s[i];
    if (room > 0) d[i] = '\0';
}
int win_same_nocase(const char *a, const char *b) {
    while (*a && lower(*a) == lower(*b)) { a++; b++; }
    return lower(*a) == lower(*b);
}

/* Is Crimson path `p` inside (or at) folder `dir`? */
static int inside(const char *p, const char *dir) {
    long n = slen(dir);
    for (long i = 0; i < n; i++) if (p[i] != dir[i]) return 0;
    return p[n] == '\0' || p[n] == '/';
}

/* ---------- Names: Windows <-> Crimson ---------- */
static const char hex[] = "0123456789ABCDEF";
static int hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

/* One name as Crimson stores it. 0, or a Windows error. */
static int mangle(const char *name, long len, char *out, long room) {
    long k = 0;
    for (long i = 0; i < len; i++) {
        BYTE c = (BYTE)name[i];
        if (c == '*' || c == '?' || c == '<' || c == '>' || c == '|' || c == '"' || c == ':' || c < 0x20)
            return ERROR_INVALID_NAME;
        if (c < 0x21 || c > 0x7E) {
            if (k + 3 >= room) return ERROR_FILENAME_EXCED_RANGE;
            out[k++] = '%'; out[k++] = hex[c >> 4]; out[k++] = hex[c & 15];
        } else {
            if (k + 1 >= room) return ERROR_FILENAME_EXCED_RANGE;
            out[k++] = (char)c;
        }
    }
    out[k] = '\0';
    return 0;
}

/* A Crimson name as the program sees it: %XX back to its byte, when that
   byte is one Crimson can't store (so a real "%41" stays as it is). */
void win_unmangle(const char *name, char *out, long room) {
    long k = 0;
    for (long i = 0; name[i] && k < room - 1; i++) {
        int a, b;
        if (name[i] == '%' && (a = hexval(name[i + 1])) >= 0 && (b = hexval(name[i + 2])) >= 0) {
            int c = a * 16 + b;
            if (c < 0x21 || c > 0x7E) { out[k++] = (char)c; i += 2; continue; }
        }
        out[k++] = name[i];
    }
    out[k] = '\0';
}

/* Matching names without regard to case means looking through the
   folder. Doing that for every new file would look, to Crimson's
   watchdog, like a program rummaging through folders, so the names of
   the last few C: folders looked through are kept here, and kept up to
   date as the program makes, moves and deletes things itself. */
#define NAME_DIRS 8
struct names { char dir[WPATH]; char (*name)[FS_NAME]; int n, cap; };
static struct names named[NAME_DIRS];
static int next_named;

static int same(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static struct names *names_of(const char *dir) {
    for (int i = 0; i < NAME_DIRS; i++) if (named[i].name && same(named[i].dir, dir)) return &named[i];
    return 0;
}
static void names_add_to(struct names *d, const char *name) {
    for (int i = 0; i < d->n; i++) if (same(d->name[i], name)) return;
    if (d->n == d->cap) {
        int cap = d->cap ? d->cap * 2 : 64;
        char (*more)[FS_NAME] = malloc((long)cap * FS_NAME);
        if (!more) return;
        for (int i = 0; i < d->n; i++) scopy(more[i], d->name[i], FS_NAME);
        if (d->name) free(d->name);
        d->name = more; d->cap = cap;
    }
    scopy(d->name[d->n++], name, FS_NAME);
}
static struct names *names_load(const char *dir) {
    struct names *d = names_of(dir);
    if (d) return d;
    d = &named[next_named];
    next_named = (next_named + 1) % NAME_DIRS;
    if (d->name) free(d->name);
    d->name = 0; d->n = d->cap = 0;
    scopy(d->dir, dir, WPATH);
    long cursor = 0;
    struct entry e;
    while (list_folder(dir[0] ? dir : "/", &cursor, &e) == 1) {
        e.name[63] = '\0';
        names_add_to(d, e.name);
        if (!d->name) break;
    }
    if (!d->name) names_add_to(d, ".");             /* (an empty folder still counts as looked through) */
    return d;
}
/* Splits a path into its folder and last name. */
static void split(const char *p, char *dir, char *name) {
    long n = slen(p), k = n;
    while (k > 0 && p[k - 1] != '/') k--;
    long dl = k > 1 ? k - 1 : k;
    for (long i = 0; i < dl && i < WPATH - 1; i++) dir[i] = p[i];
    dir[dl < WPATH ? dl : WPATH - 1] = '\0';
    if (dl == 1 && p[0] == '/') { dir[0] = '/'; dir[1] = '\0'; }
    scopy(name, p + k, FS_NAME);
}
static void names_added(const char *p) {
    char dir[WPATH], name[FS_NAME];
    split(p, dir, name);
    struct names *d = names_of(dir);
    if (d) names_add_to(d, name);
}
static void names_removed(const char *p) {
    char dir[WPATH], name[FS_NAME];
    split(p, dir, name);
    struct names *d = names_of(dir);
    if (d)
        for (int i = 0; i < d->n; i++)
            if (same(d->name[i], name)) { scopy(d->name[i], d->name[--d->n], FS_NAME); break; }
    for (int i = 0; i < NAME_DIRS; i++)             /* a folder that went: forget what was in it */
        if (named[i].name && inside(named[i].dir, p)) { free(named[i].name); named[i].name = 0; named[i].n = named[i].cap = 0; }
}

/* In folder `dir`, the name that matches `name` but for case, if there's
   one (and no exact match). 1 = found (copied to out). */
static int find_nocase(const char *dir, const char *name, char *out, long room) {
    struct names *d = names_load(dir);
    for (int i = 0; i < d->n; i++)
        if (win_same_nocase(d->name[i], name)) { scopy(out, d->name[i], room); return 1; }
    return 0;
}

/* Changes to names go through these, so the lists above stay right. */
long win_fs_delete(const char *p) { long r = file_delete(p); if (r >= 0) names_removed(p); return r; }
long win_fs_mkdir(const char *p)  { long r = make_folder(p); if (r >= 0) names_added(p); return r; }
long win_fs_rename(const char *a, const char *b) {
    long r = file_rename(a, b);
    if (r >= 0) { names_removed(a); names_added(b); }
    return r;
}
void win_fs_created(const char *p) { names_added(p); }

static int exists(const char *p) { return file_size(p[0] ? p : "/") >= 0; }

/* The Crimson folder at the top of a drive ("" for Z:, the root). */
static const char *drive_root(int d) { return d == 'C' ? win_cdrive : ""; }

/* Windows path -> Crimson path. 0, or a Windows error code. */
int win_to_crimson(const char *wpath, char *out) {
    char tmp[WPATH * 2];
    if (!wpath) return ERROR_INVALID_PARAMETER;
    long n = 0;
    for (; wpath[n]; n++) {
        if (n >= (long)sizeof tmp - 1) return ERROR_FILENAME_EXCED_RANGE;
        tmp[n] = wpath[n] == '\\' ? '/' : wpath[n];
    }
    tmp[n] = '\0';
    if (n == 0) return ERROR_PATH_NOT_FOUND;
    const char *s = tmp;
    if (s[0] == '/' && s[1] == '/' && (s[2] == '?' || s[2] == '.') && s[3] == '/') s += 4;   /* \\?\C:\... */
    else if (s[0] == '/' && s[1] == '/') return ERROR_BAD_NETPATH;                        /* \\server\share */

    int drive = cwd_drive, relative = 1;
    if (((s[0] | 32) >= 'a' && (s[0] | 32) <= 'z') && s[1] == ':') {
        drive = upper(s[0]);
        s += 2;
        if (drive != cwd_drive) relative = 0;       /* ("D:name" is relative to D:'s own folder: its top, here) */
    }
    if ((drive != 'C' && drive != 'Z') || (drive == 'C' && !win_cdrive[0])) return ERROR_PATH_NOT_FOUND;
    if (s[0] == '/') relative = 0;

    /* The folders, as Crimson names. */
    char path[WPATH * 2];
    long k = 0;
    const char *root = drive_root(drive);
    scopy(path, root, sizeof path);
    k = slen(path);
    long root_len = k;
    if (relative && cwd_rel[0]) {
        if (k + 1 + slen(cwd_rel) >= (long)sizeof path) return ERROR_FILENAME_EXCED_RANGE;
        path[k++] = '/';
        scopy(path + k, cwd_rel, sizeof path - k);
        k += slen(cwd_rel);
    }
    int checking = drive == 'C';                    /* (case only matters on C:) */
    while (*s) {
        while (*s == '/') s++;
        if (!*s) break;
        long len = 0;
        while (s[len] && s[len] != '/') len++;
        const char *name = s;
        s += len;
        if (len == 1 && name[0] == '.') continue;
        if (len == 2 && name[0] == '.' && name[1] == '.') {          /* up one, never above the drive's top */
            while (k > root_len && path[k - 1] != '/') k--;
            if (k > root_len) k--;
            path[k] = '\0';
            continue;
        }
        while (len > 0 && (name[len - 1] == '.' || name[len - 1] == ' ')) len--;   /* Windows ignores these at the end */
        if (len == 0) return ERROR_INVALID_NAME;
        char m[FS_NAME];
        int e = mangle(name, len, m, sizeof m);
        if (e) return e;
        if (k + 1 + slen(m) >= WPATH) return ERROR_FILENAME_EXCED_RANGE;
        path[k] = '\0';
        if (checking) {
            char dir[WPATH];
            scopy(dir, path, sizeof dir);
            path[k] = '/';
            scopy(path + k + 1, m, sizeof path - k - 1);
            if (!exists(path)) {
                char real[FS_NAME];
                if (find_nocase(dir, m, real, sizeof real)) scopy(m, real, sizeof m);
                else checking = 0;                  /* (nothing further in can exist) */
            }
        }
        path[k++] = '/';
        scopy(path + k, m, sizeof path - k);
        k += slen(m);
    }
    if (k == 0) { path[0] = '/'; k = 1; }
    path[k] = '\0';
    if (k >= WPATH) return ERROR_FILENAME_EXCED_RANGE;
    scopy(out, path, WPATH);
    return 0;
}

/* Crimson path -> the Windows path the program sees. */
void crimson_to_win(const char *p, char *out, long room) {
    long k = 0;
    const char *rest;
    if (win_cdrive[0] && inside(p, win_cdrive)) { rest = p + slen(win_cdrive); scopy(out, "C:", room); }
    else { rest = p; scopy(out, "Z:", room); }
    k = slen(out);
    if (!*rest || (rest[0] == '/' && !rest[1])) { if (k < room - 1) { out[k++] = '\\'; out[k] = '\0'; } return; }
    while (*rest && k < room - 1) {
        if (*rest == '/') { out[k++] = '\\'; rest++; continue; }
        char name[FS_NAME], shown[FS_NAME];
        long n = 0;
        while (rest[n] && rest[n] != '/' && n < FS_NAME - 1) { name[n] = rest[n]; n++; }
        name[n] = '\0';
        rest += n;
        while (rest[0] && rest[0] != '/') rest++;
        win_unmangle(name, shown, sizeof shown);
        for (long i = 0; shown[i] && k < room - 1; i++) out[k++] = shown[i];
    }
    out[k] = '\0';
}

/* ---------- The current folder ---------- */
void win_get_cwd(char *out, long room) {
    char p[WPATH];
    const char *root = drive_root(cwd_drive);
    scopy(p, root, sizeof p);
    long k = slen(p);
    if (cwd_rel[0]) { p[k++] = '/'; scopy(p + k, cwd_rel, sizeof p - k); }
    else if (!k) { p[0] = '/'; p[1] = '\0'; }
    crimson_to_win(p, out, room);
}

/* 0, or a Windows error. */
int win_set_cwd_crimson(const char *p) {
    if (!is_folder(p)) return exists(p) ? ERROR_DIRECTORY : ERROR_PATH_NOT_FOUND;
    if (win_cdrive[0] && inside(p, win_cdrive)) {
        cwd_drive = 'C';
        const char *r = p + slen(win_cdrive);
        scopy(cwd_rel, r[0] == '/' ? r + 1 : r, sizeof cwd_rel);
    } else {
        cwd_drive = 'Z';
        scopy(cwd_rel, p[0] == '/' ? p + 1 : p, sizeof cwd_rel);
    }
    long n = slen(cwd_rel);
    if (n && cwd_rel[n - 1] == '/') cwd_rel[n - 1] = '\0';
    return 0;
}
int win_set_cwd(const char *wpath) {
    char p[WPATH];
    int e = win_to_crimson(wpath, p);
    return e ? e : win_set_cwd_crimson(p);
}

/* ---------- The environment ----------
   One list of "NAME=value" strings, shared by GetEnvironmentVariable and
   the C runtime's getenv (Windows keeps two; one is simpler and agrees).
   Names compare without regard to case. */
#define ENV_MAX 64
static char *env[ENV_MAX + 1];
static int nenv;

static int env_find(const char *name, long len) {
    for (int i = 0; i < nenv; i++) {
        long j = 0;
        while (j < len && env[i][j] && lower(env[i][j]) == lower(name[j])) j++;
        if (j == len && env[i][j] == '=') return i;
    }
    return -1;
}

const char *win_getenv(const char *name) {
    if (!name) return 0;
    long len = slen(name);
    int i = env_find(name, len);
    return i < 0 ? 0 : env[i] + len + 1;
}

/* value 0 = remove it. 0, or a Windows error. */
int win_setenv(const char *name, const char *value) {
    if (!name || !name[0]) return ERROR_INVALID_PARAMETER;
    long len = slen(name);
    for (long j = 1; j < len; j++) if (name[j] == '=') return ERROR_INVALID_PARAMETER;
    int i = env_find(name, len);
    if (!value) {
        if (i >= 0) { free(env[i]); env[i] = env[--nenv]; env[nenv] = 0; }
        return 0;
    }
    long vl = slen(value);
    char *s = malloc(len + vl + 2);
    if (!s) return ERROR_NOT_ENOUGH_MEMORY;
    for (long j = 0; j < len; j++) s[j] = name[j];
    s[len] = '=';
    for (long j = 0; j <= vl; j++) s[len + 1 + j] = value[j];
    if (i >= 0) { free(env[i]); env[i] = s; return 0; }
    if (nenv == ENV_MAX) { free(s); return ERROR_NOT_ENOUGH_MEMORY; }
    env[nenv++] = s;
    env[nenv] = 0;
    return 0;
}

char **win_environ(void) { return env; }

void win_paths_init(const struct win_info *wi) {
    scopy(win_cdrive, wi->cdrive, sizeof win_cdrive);
    if (win_set_cwd_crimson(wi->cwd[0] ? wi->cwd : "/")) { cwd_drive = 'C'; cwd_rel[0] = '\0'; }
    static const char *const start[][2] = {
        { "ComSpec", "C:\\Windows\\cmd.exe" }, { "COMPUTERNAME", "CRIMSON" },
        { "HOMEDRIVE", "C:" }, { "HOMEPATH", "\\" }, { "NUMBER_OF_PROCESSORS", "1" },
        { "OS", "Windows_NT" }, { "PATH", "C:\\Windows" }, { "PATHEXT", ".EXE" },
        { "PROCESSOR_ARCHITECTURE", "AMD64" }, { "SystemDrive", "C:" }, { "SystemRoot", "C:\\Windows" },
        { "TEMP", "C:\\Temp" }, { "TMP", "C:\\Temp" }, { "USERNAME", "crimson" },
        { "USERPROFILE", "C:\\" }, { "windir", "C:\\Windows" },
    };
    for (unsigned i = 0; i < sizeof start / sizeof *start; i++) win_setenv(start[i][0], start[i][1]);
}

/* ---------- Text: UTF-8 <-> UTF-16, and the screen's characters ----------
   Windows' wide functions use UTF-16; inside winrun everything is UTF-8. */

/* Next character of UTF-8 text (bad bytes come out as themselves). */
static DWORD utf8_next(const BYTE **p, const BYTE *end) {
    const BYTE *s = *p;
    DWORD c = *s++;
    int more = c >= 0xF0 && c < 0xF8 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (c >= 0x80 && c < 0xC0) more = 0;
    if (more && s + more <= end) {
        DWORD v = c & (0x3F >> more);
        int ok = 1;
        for (int i = 0; i < more; i++) { if ((s[i] & 0xC0) != 0x80) { ok = 0; break; } v = v << 6 | (s[i] & 0x3F); }
        if (ok) { *p = s + more; return v; }
    }
    *p = s;
    return c >= 0x80 ? 0xFFFD : c;
}

/* UTF-16 (wlen units, or up to and with its 0 if wlen < 0) -> UTF-8.
   Returns the bytes written (or needed, if out is 0). */
long win_utf16_to_utf8(const WORD *w, long wlen, char *out, long room) {
    if (wlen < 0) { wlen = 0; while (w[wlen]) wlen++; wlen++; }
    long k = 0;
    for (long i = 0; i < wlen; i++) {
        DWORD c = w[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < wlen && w[i + 1] >= 0xDC00 && w[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (w[++i] - 0xDC00);
        else if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
        BYTE b[4]; int n;
        if (c < 0x80) { b[0] = (BYTE)c; n = 1; }
        else if (c < 0x800) { b[0] = (BYTE)(0xC0 | c >> 6); b[1] = (BYTE)(0x80 | (c & 0x3F)); n = 2; }
        else if (c < 0x10000) { b[0] = (BYTE)(0xE0 | c >> 12); b[1] = (BYTE)(0x80 | (c >> 6 & 0x3F)); b[2] = (BYTE)(0x80 | (c & 0x3F)); n = 3; }
        else { b[0] = (BYTE)(0xF0 | c >> 18); b[1] = (BYTE)(0x80 | (c >> 12 & 0x3F)); b[2] = (BYTE)(0x80 | (c >> 6 & 0x3F)); b[3] = (BYTE)(0x80 | (c & 0x3F)); n = 4; }
        if (out) { if (k + n > room) return -1; for (int j = 0; j < n; j++) out[k + j] = (char)b[j]; }
        k += n;
    }
    return k;
}

/* UTF-8 (len bytes, or up to and with its 0 if len < 0) -> UTF-16.
   Returns the units written (or needed, if out is 0). */
long win_utf8_to_utf16(const char *s, long len, WORD *out, long room) {
    if (len < 0) len = slen(s) + 1;
    const BYTE *p = (const BYTE *)s, *end = p + len;
    long k = 0;
    while (p < end) {
        DWORD c = utf8_next(&p, end);
        if (c >= 0x10000) {
            if (out) { if (k + 2 > room) return -1; out[k] = (WORD)(0xD800 + ((c - 0x10000) >> 10)); out[k + 1] = (WORD)(0xDC00 + ((c - 0x10000) & 0x3FF)); }
            k += 2;
        } else {
            if (out) { if (k + 1 > room) return -1; out[k] = (WORD)c; }
            k++;
        }
    }
    return k;
}

/* A UTF-16 string as UTF-8, in memory from malloc (0 if none). */
char *win_narrow(const WORD *w) {
    if (!w) return 0;
    long n = win_utf16_to_utf8(w, -1, 0, 0);
    char *s = malloc(n + 1);
    if (s) win_utf16_to_utf8(w, -1, s, n + 1);
    return s;
}

/* The screen's characters are the PC's (code page 437): the upper half,
   as Unicode. */
static const WORD cp437_high[128] = {
    0x00C7,0x00FC,0x00E9,0x00E2,0x00E4,0x00E0,0x00E5,0x00E7,0x00EA,0x00EB,0x00E8,0x00EF,0x00EE,0x00EC,0x00C4,0x00C5,
    0x00C9,0x00E6,0x00C6,0x00F4,0x00F6,0x00F2,0x00FB,0x00F9,0x00FF,0x00D6,0x00DC,0x00A2,0x00A3,0x00A5,0x20A7,0x0192,
    0x00E1,0x00ED,0x00F3,0x00FA,0x00F1,0x00D1,0x00AA,0x00BA,0x00BF,0x2310,0x00AC,0x00BD,0x00BC,0x00A1,0x00AB,0x00BB,
    0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,0x2555,0x2563,0x2551,0x2557,0x255D,0x255C,0x255B,0x2510,
    0x2514,0x2534,0x252C,0x251C,0x2500,0x253C,0x255E,0x255F,0x255A,0x2554,0x2569,0x2566,0x2560,0x2550,0x256C,0x2567,
    0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256B,0x256A,0x2518,0x250C,0x2588,0x2584,0x258C,0x2590,0x2580,
    0x03B1,0x00DF,0x0393,0x03C0,0x03A3,0x03C3,0x00B5,0x03C4,0x03A6,0x0398,0x03A9,0x03B4,0x221E,0x03C6,0x03B5,0x2229,
    0x2261,0x00B1,0x2265,0x2264,0x2320,0x2321,0x00F7,0x2248,0x00B0,0x2219,0x00B7,0x221A,0x207F,0x00B2,0x25A0,0x00A0,
};
/* A Unicode character as one the screen can show ('?' if it has none). */
BYTE win_screen_char(DWORD c) {
    if (c < 0x80) return (BYTE)c;
    for (int i = 0; i < 128; i++) if (cp437_high[i] == c) return (BYTE)(0x80 + i);
    return '?';
}
DWORD win_cp437_to_unicode(BYTE c) { return c < 0x80 ? c : cp437_high[c - 0x80]; }

/* Feeds UTF-8 bytes one at a time; returns a whole character, or
   0xFFFFFFFF while one is still coming. */
DWORD win_utf8_feed(DWORD *state, BYTE b) {
    DWORD need = *state >> 24, val = *state & 0xFFFFFF;
    if (need) {
        if ((b & 0xC0) == 0x80) {
            val = val << 6 | (b & 0x3F);
            if (--need) { *state = need << 24 | val; return 0xFFFFFFFF; }
            *state = 0;
            return val;
        }
        *state = 0;                                 /* broken off: start again with this byte */
    }
    if (b < 0x80) return b;
    if (b >= 0xC0 && b < 0xE0) { *state = 1u << 24 | (b & 0x1F); return 0xFFFFFFFF; }
    if (b >= 0xE0 && b < 0xF0) { *state = 2u << 24 | (b & 0x0F); return 0xFFFFFFFF; }
    if (b >= 0xF0 && b < 0xF8) { *state = 3u << 24 | (b & 0x07); return 0xFFFFFFFF; }
    return 0xFFFD;
}
