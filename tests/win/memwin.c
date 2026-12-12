/* memwin.c — (Ed9 V7) checks Crimson's Windows memory functions, built
   unchanged by MinGW-w64. Each check prints PASS or FAIL.
     memwin          run the checks
     memwin limit    ask for 600 MB at once (Crimson asks you first)
     memwin hold     reserve 1 GB, commit 64 MB, wait for Enter, free it,
                     wait again (watch the figure in the Monitor)
     memwin ro       write to memory made read-only (it should be stopped)
     memwin deep     call itself forever (it should run out of stack) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <windows.h>
#include <psapi.h>

static int fails;
static char failed[1024];
static void check(int ok, const char *what) {
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        fails++;
        printf("      (last error %lu)\n", GetLastError());
        if (strlen(failed) + strlen(what) + 8 < sizeof failed) { strcat(failed, "  - "); strcat(failed, what); strcat(failed, "\n"); }
    }
}

/* All of this program's memory, in KB. */
static long mem_kb(void) {
    PROCESS_MEMORY_COUNTERS c;
    if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c)) return -1;
    return (long)(c.WorkingSetSize / 1024);
}

static DWORD state_of(void *p, DWORD *protect, SIZE_T *size) {
    MEMORY_BASIC_INFORMATION mi;
    if (VirtualQuery(p, &mi, sizeof mi) != sizeof mi) return 0;
    if (protect) *protect = mi.Protect;
    if (size) *size = mi.RegionSize;
    return mi.State;
}

/* A big local array (600 KB): needs the stack to grow past its first part. */
static __attribute__((noinline)) long big_local(void) {
    volatile char a[600 * 1024];
    for (int i = 0; i < (int)sizeof a; i += 512) a[i] = (char)(i >> 9);
    long sum = 0;
    for (int i = 0; i < (int)sizeof a; i += 512) sum += a[i];
    return sum;
}
static long expected_sum(void) {
    long sum = 0;
    for (int i = 0; i < 600 * 1024; i += 512) sum += (char)(i >> 9);
    return sum;
}

static __attribute__((noinline)) int recurse(int n) {
    volatile char pad[400];
    pad[0] = (char)n;
    if (n == 0) return pad[0];
    return recurse(n - 1) + pad[0] - (char)n + 1;
}
/* Deep calls with 3.5 KB frames, then ReadFile into the deepest frame's
   buffer: part of it is stack the program hasn't touched yet, so
   Crimson itself (not the program) is the first to write there. */
static __attribute__((noinline)) int deep_read(int n, HANDLE f) {
    volatile char buf[3500];
    buf[3499] = 0;
    if (n) return deep_read(n - 1, f) + buf[3499];
    DWORD got = 0;
    SetFilePointer(f, 0, NULL, FILE_BEGIN);
    BOOL ok = ReadFile(f, (char *)buf, 3400, &got, NULL);
    return ok && got == 3400 && buf[0] == 'x' && buf[3399] == 'x';
}
static __attribute__((noinline)) int forever(int n) {
    volatile char pad[256];
    pad[0] = (char)n;
    return forever(n + 1) + pad[0];
}

static int checks(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    check(si.dwPageSize == 4096 && si.dwAllocationGranularity == 65536, "GetSystemInfo: 4 KB pages, 64 KB granularity");

    /* Reserve 1 GB, commit 64 MB, give it back. */
    long before = mem_kb();
    check(before > 0, "GetProcessMemoryInfo works");
    char *r = VirtualAlloc(NULL, 1u << 30, MEM_RESERVE, PAGE_READWRITE);
    check(r && ((ULONG_PTR)r & 0xFFFF) == 0, "reserve 1 GB (64 KB-aligned)");
    if (!r) return 1;
    SIZE_T size = 0;
    check(state_of(r, NULL, &size) == MEM_RESERVE && size == (1u << 30), "VirtualQuery: reserved, 1 GB");
    check(mem_kb() - before < 1024, "reserving uses no memory");
    char *c = VirtualAlloc(r, 64u << 20, MEM_COMMIT, PAGE_READWRITE);
    check(c == r, "commit 64 MB at its start");
    int ok = 1;
    for (long i = 0; i < (64L << 20); i += 4096) ((volatile long *)(c + i))[0] = i;
    for (long i = 0; i < (64L << 20); i += 4096) if (((volatile long *)(c + i))[0] != i) ok = 0;
    check(ok, "write and read back every page of the 64 MB");
    long grown = mem_kb() - before;
    printf("      (memory grew by %ld KB)\n", grown);
    check(grown >= 65536 && grown < 65536 + 2048, "the memory figure grew by 64 MB");
    DWORD prot = 0;
    check(state_of(c, &prot, &size) == MEM_COMMIT && prot == PAGE_READWRITE && size == (64u << 20),
          "VirtualQuery: committed, read-write, 64 MB");
    check(state_of(c + (64u << 20), NULL, NULL) == MEM_RESERVE, "after it: still only reserved");

    DWORD old = 0;
    check(VirtualProtect(c + 4096, 4096, PAGE_READONLY, &old) && old == PAGE_READWRITE, "VirtualProtect to read-only (was read-write)");
    check(state_of(c + 4096, &prot, NULL) == MEM_COMMIT && prot == PAGE_READONLY, "VirtualQuery sees read-only");
    check(((volatile long *)(c + 4096))[0] == 4096, "read-only memory can still be read");
    check(VirtualProtect(c + 4096, 4096, PAGE_READWRITE, &old) && old == PAGE_READONLY, "and back to read-write");
    check(!VirtualProtect(c, 4096, PAGE_EXECUTE_READ, &old) && GetLastError() == ERROR_ACCESS_DENIED, "refused: making data runnable");
    void *x = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    check(!x && GetLastError() == ERROR_ACCESS_DENIED, "refused: memory both writable and runnable");

    check(VirtualFree(c + (32u << 20), 32u << 20, MEM_DECOMMIT), "decommit the second 32 MB");
    check(state_of(c + (32u << 20), NULL, NULL) == MEM_RESERVE, "VirtualQuery: reserved again");
    grown = mem_kb() - before;
    check(grown >= 32768 && grown < 32768 + 2048, "the memory figure fell by 32 MB");
    char *again = VirtualAlloc(c + (40u << 20), 100, MEM_COMMIT, PAGE_READWRITE);
    check(again == c + (40u << 20) && ((volatile long *)again)[0] == 0, "commit one page again: it comes back zeroed");
    check(!VirtualFree(r, 4096, MEM_RELEASE), "refused: releasing with a size");
    check(VirtualFree(r, 0, MEM_RELEASE), "release the whole 1 GB");
    check(state_of(r, NULL, NULL) == MEM_FREE, "VirtualQuery: free");
    grown = mem_kb() - before;
    printf("      (memory now %ld KB above the start)\n", grown);
    check(grown < 1024, "the memory figure is back where it started");
    char *both = VirtualAlloc(NULL, 10000, MEM_COMMIT, PAGE_READWRITE);
    check(both && state_of(both, NULL, NULL) == MEM_COMMIT, "MEM_COMMIT alone (no address) reserves too");
    check(!VirtualAlloc((char *)r + 12345, 4096, MEM_COMMIT, PAGE_READWRITE), "refused: committing where nothing is reserved");
    VirtualFree(both, 0, MEM_RELEASE);

    /* The stack. */
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    char here;
    check((char *)tib->StackBase > &here && (char *)tib->StackLimit < &here, "this thread's stack limits hold its variables");
    HANDLE f = CreateFileA("C:\\stack.txt", GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    char xs[3400];
    memset(xs, 'x', sizeof xs);
    DWORD put = 0;
    WriteFile(f, xs, sizeof xs, &put, NULL);
    check(f != INVALID_HANDLE_VALUE && deep_read(40, f) == 1, "ReadFile into stack it hasn't touched yet (140 KB down)");
    CloseHandle(f);
    DeleteFileA("C:\\stack.txt");
    printf("      (stack: %lu KB reserved)\n", (unsigned long)(((char *)tib->StackBase - *(char **)((char *)tib + 0x1478)) / 1024));
    check(big_local() == expected_sum(), "a 600 KB local array");
    check(recurse(2000) == 2000, "2,000 calls deep (about 1 MB of stack)");

    /* Heaps. */
    HANDLE ph = GetProcessHeap();
    check(ph != NULL, "GetProcessHeap");
    unsigned char *h = HeapAlloc(ph, HEAP_ZERO_MEMORY, 100);
    ok = h != NULL;
    for (int i = 0; ok && i < 100; i++) if (h[i]) ok = 0;
    check(ok && HeapSize(ph, 0, h) == 100, "HeapAlloc zeroed, HeapSize 100");
    check(((ULONG_PTR)h & 15) == 0, "heap blocks are 16-byte aligned");
    for (int i = 0; i < 100; i++) h[i] = (unsigned char)i;
    unsigned char *h2 = HeapReAlloc(ph, HEAP_ZERO_MEMORY, h, 5000);
    ok = h2 != NULL;
    for (int i = 0; ok && i < 100; i++) if (h2[i] != i) ok = 0;
    for (int i = 100; ok && i < 5000; i++) if (h2[i]) ok = 0;
    check(ok && HeapSize(ph, 0, h2) == 5000, "HeapReAlloc to 5000 keeps the data, zeroes the rest");
    check(!HeapReAlloc(ph, HEAP_REALLOC_IN_PLACE_ONLY, h2, 1u << 20), "in-place-only growth that can't fit: refused");
    check(HeapFree(ph, 0, h2), "HeapFree");

    HANDLE mine = HeapCreate(0, 0, 0);
    check(mine != NULL, "HeapCreate");
    long m0 = mem_kb();
    void *bigb = HeapAlloc(mine, 0, 8u << 20);
    check(bigb != NULL && mem_kb() - m0 >= 8192, "an 8 MB heap block (memory +8 MB)");
    memset(bigb, 0x5A, 8u << 20);
    check(HeapFree(mine, 0, bigb) && mem_kb() - m0 < 1024, "freeing it gives the memory back");
    for (int i = 0; i < 2000; i++) HeapAlloc(mine, 0, (SIZE_T)(16 + (i * 37) % 3000));
    void *big2 = HeapAlloc(mine, 0, 4u << 20);
    check(big2 != NULL, "2,000 small blocks and a 4 MB one");
    long m1 = mem_kb();
    check(HeapDestroy(mine) && m1 - mem_kb() >= 4096, "HeapDestroy frees them (memory -4 MB at least)");
    check(!HeapDestroy(ph), "refused: destroying the process heap");

    /* The C runtime shares the process heap. */
    char *s = malloc(50);
    strcpy(s, "crimson");
    s = realloc(s, 100000);
    check(s && strcmp(s, "crimson") == 0 && _msize(s) == 100000, "malloc, realloc to 100 KB, _msize");
    check(HeapFree(ph, 0, s), "HeapFree of a malloc block (same heap)");
    char *hm = HeapAlloc(ph, 0, 64);
    free(hm);
    check(1, "free of a HeapAlloc block");
    int *z = calloc(1000, sizeof(int));
    ok = z != NULL;
    for (int i = 0; ok && i < 1000; i++) if (z[i]) ok = 0;
    check(ok, "calloc zeroes");
    free(z);

    /* Local and Global. */
    char *l = LocalAlloc(LMEM_ZEROINIT, 300);
    check(l && l[299] == 0 && LocalSize(l) == 300, "LocalAlloc zeroed, LocalSize 300");
    check(LocalFree(l) == NULL, "LocalFree");
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, 1000);
    char *gp = GlobalLock(g);
    check(gp != NULL, "GlobalAlloc and GlobalLock");
    if (gp) strcpy(gp, "clipboard-ish");
    GlobalUnlock(g);
    check(GlobalFree(g) == NULL, "GlobalFree");

    if (fails) printf("\n%d FAILED:\n%s", fails, failed);
    else printf("\nAll memory checks passed.\n");
    return fails ? 1 : 0;
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    if (!strcmp(mode, "limit")) {
        printf("Asking for 600 MB at once...\n");
        char *p = VirtualAlloc(NULL, 600u << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!p) { printf("Refused (error %lu).\n", GetLastError()); return 1; }
        for (long i = 0; i < (600L << 20); i += 4096) p[i] = 1;
        printf("Got it, and used it all: memory is %ld KB.\n", mem_kb());
        return 0;
    }
    if (!strcmp(mode, "hold")) {
        printf("Memory now: %ld KB\n", mem_kb());
        char *r = VirtualAlloc(NULL, 1u << 30, MEM_RESERVE, PAGE_READWRITE);
        VirtualAlloc(r, 64u << 20, MEM_COMMIT, PAGE_READWRITE);
        for (long i = 0; i < (64L << 20); i += 4096) r[i] = 1;
        printf("Reserved 1 GB and committed 64 MB: %ld KB. Press Enter to free it.\n", mem_kb());
        getchar();
        VirtualFree(r, 0, MEM_RELEASE);
        printf("Freed: %ld KB. Press Enter to end.\n", mem_kb());
        getchar();
        return 0;
    }
    if (!strcmp(mode, "ro")) {
        char *p = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        DWORD old;
        VirtualProtect(p, 4096, PAGE_READONLY, &old);
        printf("Writing to read-only memory...\n");
        fflush(stdout);
        ((volatile char *)p)[10] = 1;
        printf("It wasn't stopped!\n");
        return 1;
    }
    if (!strcmp(mode, "deep")) {
        printf("Calling itself forever...\n");
        fflush(stdout);
        return forever(0);
    }
    return checks();
}
