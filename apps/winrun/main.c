/* winrun — runs a Windows program (a 64-bit .exe) on Crimson OS (Ed9).

   You don't start winrun yourself: when you run a .exe, Crimson starts
   winrun under the .exe's own name and trust, with the .exe's bytes
   (read-only) and empty room for its image. winrun then
     1. copies the headers and each section to where they belong,
     2. fixes the addresses inside it (the image never sits where the
        .exe expected: Crimson picks a random place),
     3. points each Windows function it uses at Crimson's own version
        (kernel32.c, ucrt.c), or at a stub that names it if Crimson has none,
     4. (V2) sets up the thread block gs: points at, the command line, and
        the program's own thread-local variables,
     5. asks Crimson once to lock each part (code read-only and runnable,
        data writable, nothing both), and
     6. runs its thread-local start-up functions, then starts it.
   The .exe is untrusted: every number in it is checked before use. */
#include "win.h"

const char *win_program = "program";
char *win_command_line = "";
BYTE *win_image;
u64 win_image_size;
BYTE *win_page_prot;
BYTE *win_teb, *win_peb;
int win_teb_ready;
int win_gui;                                       /* (Ed9 V9) subsystem 2: crash reports also in a box */                                 /* (Ed9 V8) gs: now points at the running thread's block */

static const BYTE *raw;           /* the .exe file */
static u64 raw_size;
static BYTE *image;               /* its laid-out image */
static u64 image_size;

/* ---------- Small helpers ---------- */
static WORD  rd16(const BYTE *b) { return (WORD)(b[0] | b[1] << 8); }
static DWORD rd32(const BYTE *b) { return b[0] | (DWORD)b[1] << 8 | (DWORD)b[2] << 16 | (DWORD)b[3] << 24; }
static void copy(void *d, const void *s, u64 n) { BYTE *a = d; const BYTE *b = s; while (n--) *a++ = *b++; }

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int same_nocase(const char *a, const char *b) {
    while (*a && lower(*a) == lower(*b)) { a++; b++; }
    return lower(*a) == lower(*b);
}
static int same(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
static int starts_nocase(const char *s, const char *prefix) {
    while (*prefix && lower(*s) == lower(*prefix)) { s++; prefix++; }
    return !*prefix;
}

/* Is [rva, rva+len) inside the image? */
static int in_image(u64 rva, u64 len) { return rva <= image_size && len <= image_size - rva; }

/* A '\0'-ended string at rva inside the image, or NULL if it runs off the end. */
static const char *image_string(u64 rva) {
    if (rva >= image_size) return 0;
    for (u64 i = rva; i < image_size; i++) if (!image[i]) return (const char *)image + rva;
    return 0;
}

static int fail(const char *why) {
    print("Can't run "); print(win_program); print(": "); print(why); print(".\n");
    return 1;
}

/* ---------- Where each Windows function comes from ----------
   A module's "kernel32" is kernel32.dll; its "crt" is the C runtime under
   any of its names: ucrtbase.dll, the api-ms-win-crt-*.dll names
   programs import it by, and the older msvcrt.dll. */
static int dll_is(const char *group, const char *dll) {
    if (same(group, "kernel32")) return same_nocase(dll, "kernel32.dll") || same_nocase(dll, "kernel32");
    if (same(group, "user32")) return same_nocase(dll, "user32.dll") || same_nocase(dll, "user32");    /* (Ed9 V6) */
    if (same(group, "gdi32")) return same_nocase(dll, "gdi32.dll") || same_nocase(dll, "gdi32");
    if (same(group, "psapi")) return same_nocase(dll, "psapi.dll") || same_nocase(dll, "psapi");     /* (Ed9 V7) */
    if (same(group, "winpthread")) return same_nocase(dll, "libwinpthread-1.dll");                    /* (Ed9 V8) */
    if (same(group, "comdlg32")) return same_nocase(dll, "comdlg32.dll") || same_nocase(dll, "comdlg32");   /* (Ed9 V10) */
    if (same(group, "crt"))
        return same_nocase(dll, "ucrtbase.dll") || same_nocase(dll, "msvcrt.dll") || starts_nocase(dll, "api-ms-win-crt-") ||
               starts_nocase(dll, "vcruntime140");    /* (Ed9 V9) MSVC programs' half of it */
    return 0;
}
static const struct win_module *const modules[] = { &k32_module, &k32_file_module, &mem_module, &thread_module, &pthread_module, &exc_module, &ucrt_module, &ucrt_more_module, &dialog_module, &crt_io_module, &user32_module, &gdi_module };

#define MISSING_MAX 256
extern const BYTE win_missing_stubs[];
static char missing[MISSING_MAX][80];    /* "KERNEL32.dll!Name", for messages (long ones cut short) */
static const char *missing_dll[MISSING_MAX], *missing_name[MISSING_MAX];   /* the whole names, in the image */
static int nmissing;

void win_missing(int index) {
    print("\n["); print(win_program); print(" stopped: it called ");
    print(index >= 0 && index < nmissing ? missing[index] : "?");
    print(", which Crimson doesn't have yet.]\n");
    exit(255);
}

static void add_text(char *out, int *n, int room, const char *s) {
    while (*s && *n < room - 1) out[(*n)++] = *s++;
    out[*n] = '\0';
}

/* Where import `name` of `dll` comes from: Crimson's version, or a stub. */
static void *resolve(const char *dll, const char *name, int ordinal) {
    if (name)
        for (unsigned m = 0; m < sizeof modules / sizeof *modules; m++)
            for (int i = 0; i < modules[m]->count; i++) {
                const struct win_export *e = &modules[m]->list[i];
                if (same(e->name, name) && dll_is(e->dll, dll)) return e->fn;
            }
    if (name)                                      /* already listed (whole names compared) */
        for (int i = 0; i < nmissing; i++)
            if (missing_name[i] && same(missing_name[i], name) && same_nocase(missing_dll[i], dll))
                return (void *)(win_missing_stubs + 16 * i);
    if (nmissing == MISSING_MAX) return 0;
    missing_dll[nmissing] = dll;
    missing_name[nmissing] = name;
    char *m = missing[nmissing];
    int n = 0;
    add_text(m, &n, 80, dll); add_text(m, &n, 80, "!");
    if (name) add_text(m, &n, 80, name);
    else {                                         /* by number: "#12" */
        char num[12]; int k = 0;
        do { num[k++] = (char)('0' + ordinal % 10); ordinal /= 10; } while (ordinal && k < 11);
        add_text(m, &n, 80, "#");
        while (k) { char c[2] = { num[--k], 0 }; add_text(m, &n, 80, c); }
    }
    return (void *)(win_missing_stubs + 16 * nmissing++);
}

/* (Ed9 V9) For crash reports: the Crimson function with the highest
   address at or below `addr` (winrun has no symbols, so "or near it"). */
const char *win_export_near(u64 addr, const char **dll) {
    const struct win_export *best = 0;
    for (unsigned m = 0; m < sizeof modules / sizeof *modules; m++)
        for (int i = 0; i < modules[m]->count; i++) {
            const struct win_export *e = &modules[m]->list[i];
            u64 f = (u64)e->fn;
            if (f <= addr && addr - f < 0x4000 && (!best || f > (u64)best->fn)) best = e;
        }
    if (!best) return 0;
    if (dll) *dll = best->dll;
    return best->name;
}

/* ---------- The thread and process blocks (V2) ---------- */
static BYTE *zeroed(long n, long align) {
    BYTE *p = malloc(n + align);
    if (!p) return 0;
    p = (BYTE *)(((u64)p + (u64)align - 1) & ~((u64)align - 1));
    for (long i = 0; i < n; i++) p[i] = 0;
    return p;
}

static int set_up_thread(const struct win_info *wi) {
    win_teb = zeroed(TEB_SIZE, 4096);
    win_peb = zeroed(4096, 16);
    long nl = str_len(win_program), al = str_len(wi->args);
    win_command_line = malloc(nl + al + 2);
    if (!win_teb || !win_peb || !win_command_line) return 0;
    /* The command line Windows gives it: "name arguments". */
    copy(win_command_line, win_program, (u64)nl);
    long k = nl;
    if (al) { win_command_line[k++] = ' '; copy(win_command_line + k, wi->args, (u64)al); k += al; }
    win_command_line[k] = '\0';

    *teb_u64(TEB_EXCEPTION_LIST) = (u64)-1;
    *teb_u64(TEB_STACK_BASE)  = wi->stack_hi;
    *teb_u64(TEB_STACK_LIMIT) = wi->stack_lo;
    *teb_u64(TEB_SELF)        = (u64)win_teb;
    *teb_u64(TEB_PROCESS_ID)  = 0x1004;
    *teb_u64(TEB_PEB)         = (u64)win_peb;
    *(u64 *)(win_peb + PEB_IMAGE_BASE)   = (u64)image;
    *(u64 *)(win_peb + PEB_PROCESS_HEAP) = (u64)win_process_heap();   /* (Ed9 V7) a real one */
    if (win_set_teb(win_teb) != 0) return 0;
    win_teb_ready = 1;
    win_threads_main();                            /* (Ed9 V8) its thread id and object */
    return 1;
}

/* ---------- Starting it (V7: on its own stack) ---------- */
#define CALLBACKS_MAX 32
static u64 callbacks[CALLBACKS_MAX];
static int ncallbacks;
static u64 start_at;
static u64 tls_tmpl_start, tls_tmpl_end, tls_tmpl_zero;

/* Runs fn on the stack whose top is `top`; never comes back. */
void win_run_on_stack(void (*fn)(void), u64 top) __attribute__((noreturn));
__asm__(".text\n.globl win_run_on_stack\nwin_run_on_stack:\n"
        "  mov %rsi, %rsp\n  and $-16, %rsp\n  call *%rdi\n  ud2\n");

/* Its thread-local start-up functions, told the program is starting
   (DLL_PROCESS_ATTACH = 1); then its starting point, which takes nothing
   and usually ends by calling exit or ExitProcess. If it returns, that's
   its exit code. */
static void run_program(void) {
    typedef void (WINAPI *tls_fn)(void *module, DWORD reason, void *reserved);
    for (int i = 0; i < ncallbacks; i++) ((tls_fn)callbacks[i])(image, 1, 0);
    typedef DWORD (WINAPI *start_fn)(void);
    ucrt_exit((int)((start_fn)start_at)());
}

/* ---------- Laying it out ---------- */
#define SCN_EXECUTE 0x20000000u
#define SCN_READ    0x40000000u
#define SCN_WRITE   0x80000000u
#define SEAL_MAX    96

int main(int argc, char **argv) {
    (void)argc;
    static struct win_info wi;
    if (win_info(&wi) < 0) {
        print("winrun runs Windows programs (.exe files) on Crimson OS.\n"
              "You don't need to start it: run the Windows program itself, by its name.\n");
        return 0;
    }
    if (argv && argv[0]) win_program = argv[0];
    raw = (const BYTE *)wi.raw; raw_size = wi.raw_size;
    image = (BYTE *)wi.image;   image_size = wi.image_size;
    win_image = image; win_image_size = image_size;
    wi.args[sizeof wi.args - 1] = '\0';
    wi.cdrive[sizeof wi.cdrive - 1] = wi.cwd[sizeof wi.cwd - 1] = '\0';
    win_paths_init(&wi);                           /* (Ed9 V4) C:, the current folder, the environment */
    win_exc_start();                               /* (Ed9 V9) faults come to winrun from now on */

    /* Headers (the kernel checked the fixed parts; check again anyway). */
    if (raw_size < 0x40) return fail("the file is damaged");
    DWORD nt = rd32(raw + 0x3C);
    if (nt > raw_size || raw_size - nt < 24) return fail("the file is damaged");
    const BYTE *coff = raw + nt + 4;
    WORD nsec = rd16(coff + 2), opt_size = rd16(coff + 16);
    if (opt_size < 112 || (u64)nt + 24 + opt_size > raw_size) return fail("the file is damaged");
    const BYTE *opt = coff + 20;
    DWORD entry = rd32(opt + 16), headers = rd32(opt + 60);
    u64 base = (u64)rd32(opt + 24) | (u64)rd32(opt + 28) << 32;
    DWORD ndirs = rd32(opt + 108);
    if (ndirs > 16) ndirs = 16;
    if (112 + ndirs * 8 > opt_size) ndirs = (DWORD)(opt_size - 112) / 8;
    const BYTE *dirs = opt + 112;
    const BYTE *sec = opt + opt_size;
    if (nsec == 0 || nsec >= SEAL_MAX || (u64)(sec - raw) + (u64)nsec * 40 > raw_size) return fail("the file is damaged");
    if (headers > raw_size || headers > image_size || entry >= image_size) return fail("the file is damaged");

    /* 1. Headers, then each section (the rest of the image stays zero). */
    copy(image, raw, headers);
    for (int i = 0; i < nsec; i++) {
        const BYTE *s = sec + i * 40;
        DWORD vsize = rd32(s + 8), va = rd32(s + 12), rsize = rd32(s + 16), rptr = rd32(s + 20);
        u64 size = vsize ? vsize : rsize;
        if (!in_image(va, size)) return fail("a part of it lies outside it (the file is damaged)");
        u64 n = rsize < size ? rsize : size;
        if (n && (rptr > raw_size || n > raw_size - rptr)) return fail("the file is damaged");
        if (n) copy(image + va, raw + rptr, n);
    }

    /* 2. Its addresses: everything is moved by `delta`. Each block covers
       one page: type 0 entries are padding, type 10 (DIR64) a 64-bit
       address; Windows x64 programs use nothing else. (With no list, it
       must not use its own addresses directly; the kernel already refused
       files marked "can't be moved".) */
    u64 delta = (u64)image - base;
    if (ndirs > 5 && rd32(dirs + 5 * 8 + 4)) {
        DWORD at = rd32(dirs + 5 * 8), len = rd32(dirs + 5 * 8 + 4);
        if (!in_image(at, len)) return fail("its address list is damaged");
        DWORD end = at + len;
        while (at + 8 <= end) {
            DWORD page = rd32(image + at), block = rd32(image + at + 4);
            if (block < 8 || block > end - at) return fail("its address list is damaged");
            for (DWORD k = 8; k + 2 <= block; k += 2) {
                WORD e = rd16(image + at + k);
                int type = e >> 12;
                u64 where = (u64)page + (e & 0xFFF);
                if (type == 0) continue;
                if (type != 10) return fail("it uses a kind of address fix-up Crimson doesn't know");
                if (!in_image(where, 8)) return fail("its address list is damaged");
                u64 *a = (u64 *)(image + where);
                *a += delta;
            }
            at += block;
        }
    }

    /* 3. Its Windows functions. */
    if (ndirs > 1 && rd32(dirs + 8 + 4)) {
        DWORD at = rd32(dirs + 8);
        for (;; at += 20) {
            if (!in_image(at, 20)) return fail("its list of Windows functions is damaged");
            const BYTE *d = image + at;
            DWORD lookup = rd32(d), name_rva = rd32(d + 12), iat = rd32(d + 16);
            if (!lookup && !name_rva && !iat) break;
            const char *dll = image_string(name_rva);
            if (!dll || !iat) return fail("its list of Windows functions is damaged");
            if (!lookup) lookup = iat;                 /* (old linkers) */
            for (u64 k = 0;; k++) {
                if (!in_image(lookup + 8 * k, 8) || !in_image(iat + 8 * k, 8)) return fail("its list of Windows functions is damaged");
                u64 t = *(const u64 *)(image + lookup + 8 * k);
                if (!t) break;
                void *fn;
                if (t >> 63) fn = resolve(dll, 0, (int)(t & 0xFFFF));            /* by number */
                else {
                    const char *name = image_string((t & 0x7FFFFFFF) + 2);       /* (after a 2-byte hint) */
                    if (!name) return fail("its list of Windows functions is damaged");
                    fn = resolve(dll, name, 0);
                }
                if (!fn) return fail("it uses too many Windows functions Crimson doesn't have");
                *(u64 *)(image + iat + 8 * k) = (u64)fn;
            }
        }
    }
    if (nmissing) {
        print(win_program); print(" uses Windows functions Crimson doesn't have yet:\n");
        for (int i = 0; i < nmissing; i++) { print("  "); print(missing[i]); print("\n"); }
        print("It runs anyway, and stops if it calls one of them.\n");
    }

    /* 4. Its thread block (gs:), process block, command line, and its own
       thread-local variables (the TLS directory): a copy of their starting
       values for this thread, found through gs:[0x58]. The directory holds
       addresses, already moved in step 2. */
    if (!set_up_thread(&wi)) return fail("there isn't enough memory");
    /* (Ed9 V9) Its functions' unwind information (.pdata, directory 3), for exceptions. */
    if (ndirs > 3) win_exc_setup(rd32(dirs + 3 * 8), rd32(dirs + 3 * 8 + 4));
    else win_exc_setup(0, 0);
    win_gui = rd16(opt + 68) == 2;
    if (ndirs > 2) win_rsrc_setup(rd32(dirs + 2 * 8), rd32(dirs + 2 * 8 + 4));   /* (Ed9 V10) its resources */
    u64 tls_callbacks = 0, img = (u64)image;
    if (ndirs > 9 && rd32(dirs + 9 * 8 + 4)) {
        DWORD at = rd32(dirs + 9 * 8);
        if (!in_image(at, 40)) return fail("its thread-local data is damaged");
        const u64 *t = (const u64 *)(image + at);
        u64 start = t[0], end = t[1], index_at = t[2], zero_fill = (DWORD)t[4];
        if (start > end || (start ? (start < img || end > img + image_size) : end != 0) ||
            index_at < img || index_at > img + image_size - 4 ||
            zero_fill > (16u << 20) || end - start > (16u << 20))
            return fail("its thread-local data is damaged");
        tls_callbacks = t[3];
        if (tls_callbacks && (tls_callbacks < img || tls_callbacks >= img + image_size))
            return fail("its thread-local data is damaged");
        BYTE *block = malloc((long)(end - start + zero_fill + 16));
        u64 *array = malloc(8 * 8);
        if (!block || !array) return fail("there isn't enough memory");
        copy(block, (const void *)start, end - start);
        for (u64 i = 0; i < zero_fill; i++) block[end - start + i] = 0;
        for (int i = 0; i < 8; i++) array[i] = 0;
        array[0] = (u64)block;
        *(DWORD *)index_at = 0;                         /* its slot: the first */
        *teb_u64(TEB_TLS_POINTER) = (u64)array;
        tls_tmpl_start = start; tls_tmpl_end = end; tls_tmpl_zero = zero_fill;   /* (Ed9 V8) for other threads */
    }

    /* 5. Lock each part: the headers read-only, sections as they say. */
    struct win_seal parts[SEAL_MAX];
    int n = 0;
    parts[n].rva = 0; parts[n].len = headers ? headers : 1; parts[n].prot = 1; n++;
    for (int i = 0; i < nsec; i++) {
        const BYTE *s = sec + i * 40;
        DWORD vsize = rd32(s + 8), va = rd32(s + 12), rsize = rd32(s + 16), ch = rd32(s + 36);
        DWORD size = vsize ? vsize : rsize;
        if (!size) continue;
        if ((ch & SCN_WRITE) && (ch & SCN_EXECUTE))
            return fail("part of it is both writable and runnable, which Crimson doesn't allow");
        parts[n].rva = va; parts[n].len = size;
        parts[n].prot = (ch & SCN_READ ? 1 : 0) | (ch & SCN_WRITE ? 2 : 0) | (ch & SCN_EXECUTE ? 4 : 0);
        n++;
    }
    if (win_seal(parts, n) < 0) return fail("Crimson wouldn't lock its memory safely (code and data share a page?)");
    u64 pages = image_size / 4096;
    win_page_prot = malloc((long)pages + 1);
    if (!win_page_prot) return fail("there isn't enough memory");
    for (u64 i = 0; i < pages; i++) win_page_prot[i] = 0;
    for (int i = 0; i < n; i++)
        for (u64 pg = parts[i].rva / 4096; pg <= (parts[i].rva + (u64)parts[i].len - 1) / 4096 && pg < pages; pg++)
            win_page_prot[pg] = (BYTE)parts[i].prot;

    /* Its thread-local start-up functions ("TLS callbacks"): each must be
       code inside it. */
    if (tls_callbacks)
        for (u64 at = tls_callbacks; at + 8 <= img + image_size; at += 8) {
            u64 fn = *(const u64 *)at;
            if (!fn) break;
            if (fn < img || fn >= img + image_size || !(win_page_prot[(fn - img) / 4096] & 4))
                return fail("its thread-local start-up is damaged");
            if (ncallbacks == CALLBACKS_MAX) return fail("it has too many thread-local start-up functions");
            callbacks[ncallbacks++] = fn;
        }
    start_at = (u64)image + entry;

    /* 6. (Ed9 V7) Its own stack, as big as it asks for (SizeOfStackReserve):
       reserved memory whose top part is committed now; the rest is given
       a page at a time as it's used, and its lowest page is never given, so
       a runaway program stops with "out of stack". */
    u64 reserve = *(const u64 *)(opt + 72), commit = *(const u64 *)(opt + 80);
    if (reserve < (64u << 10)) reserve = 64u << 10;
    if (reserve > (1ull << 30)) reserve = 1ull << 30;
    reserve = (reserve + 0xFFFF) & ~(u64)0xFFFF;
    commit = (commit + 4095) & ~(u64)4095;
    if (commit < (64u << 10)) commit = 64u << 10;
    if (commit > reserve - 4096) commit = reserve - 4096;
    long stack_base = vm_alloc(0, reserve, VM_RESERVE | VM_STACK_REGION, VM_READ_WRITE);
    if (stack_base < 0 || vm_alloc((unsigned long)stack_base + reserve - commit, commit, VM_COMMIT, VM_READ_WRITE) < 0)
        return fail("there isn't enough memory for its stack");
    *teb_u64(TEB_STACK_BASE)  = (u64)stack_base + reserve;
    *teb_u64(TEB_STACK_LIMIT) = (u64)stack_base + reserve - commit;
    *teb_u64(TEB_DEALLOCATION_STACK) = (u64)stack_base;
    win_threads_setup(tls_tmpl_start, tls_tmpl_end, tls_tmpl_zero, callbacks, ncallbacks, reserve);   /* (Ed9 V8) */
    win_run_on_stack(run_program, (u64)stack_base + reserve);
}
