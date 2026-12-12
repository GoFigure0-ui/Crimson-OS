/* thrwin.c — (Ed9 V8) checks Crimson's Windows threads and waits, built
   unchanged by MinGW-w64. Each check prints PASS or FAIL.
     thrwin           run the checks
     thrwin many      start threads until refused (the limit is 16 a program)
     thrwin exit      a second thread calls ExitProcess(5)
     thrwin forever   4 threads that never end (stop it with Ctrl+C) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <process.h>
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
static long mem_kb(void) {
    PROCESS_MEMORY_COUNTERS c;
    return K32GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c) ? (long)(c.WorkingSetSize / 1024) : -1;
}

/* 1. A thread, its exit code, and waiting for it. */
static HANDLE hold;
static DWORD WINAPI answer(void *arg) { WaitForSingleObject(hold, INFINITE); return (DWORD)(ULONG_PTR)arg; }

/* 2. A counter under a critical section. */
static CRITICAL_SECTION cs;
static volatile long counter;
static DWORD WINAPI adder(void *arg) {
    (void)arg;
    for (int i = 0; i < 100000; i++) { EnterCriticalSection(&cs); counter++; LeaveCriticalSection(&cs); }
    return 0;
}

/* 3. Ping-pong with two events. */
static HANDLE ping, pong;
static DWORD WINAPI ponger(void *arg) {
    (void)arg;
    for (int i = 0; i < 10000; i++) {
        if (WaitForSingleObject(ping, 5000) != WAIT_OBJECT_0) { printf("      (ponger: no ping in 5 s, round %d)\n", i); return 1; }
        SetEvent(pong);
    }
    return 0;
}

/* 4. Producer and consumer: 1,000 numbers through 8 places. */
static HANDLE slots_free, slots_used;
static int ring[8], ring_in, ring_out;
static long consumed_sum;
static DWORD WINAPI producer(void *arg) {
    (void)arg;
    for (int i = 1; i <= 1000; i++) {
        WaitForSingleObject(slots_free, INFINITE);
        ring[ring_in++ % 8] = i;
        ReleaseSemaphore(slots_used, 1, NULL);
    }
    return 0;
}
static DWORD WINAPI consumer(void *arg) {
    (void)arg;
    for (int i = 0; i < 1000; i++) {
        WaitForSingleObject(slots_used, INFINITE);
        consumed_sum += ring[ring_out++ % 8];
        ReleaseSemaphore(slots_free, 1, NULL);
    }
    return 0;
}

/* 5. Each thread's own: TLS slot, __thread variable, last error, errno. */
static DWORD slot;
static __thread int mine = 5;
static volatile int own_ok, own_bits[4];
static DWORD WINAPI own(void *arg) {
    int n = (int)(ULONG_PTR)arg;
    TlsSetValue(slot, (void *)(ULONG_PTR)(100 + n));
    mine = n;
    SetLastError(1000 + n);
    errno = 30 + n;
    Sleep(50);
    DWORD err = GetLastError();                  /* (first: TlsGetValue sets it to 0, as on Windows) */
    int bits = (TlsGetValue(slot) == (void *)(ULONG_PTR)(100 + n)) | (mine == n) << 1 |
               (err == (DWORD)(1000 + n)) << 2 | (errno == 30 + n) << 3;
    own_bits[n] = bits;
    if (bits == 15) InterlockedIncrement((volatile LONG *)&own_ok);
    return 0;
}

/* 6. A queue under an SRW lock and a condition variable. */
static SRWLOCK qlock = SRWLOCK_INIT;
static CONDITION_VARIABLE qcv = CONDITION_VARIABLE_INIT;
static int queue_items, queue_taken;
static DWORD WINAPI taker(void *arg) {
    (void)arg;
    for (;;) {
        AcquireSRWLockExclusive(&qlock);
        while (queue_items == 0 && queue_taken < 500) SleepConditionVariableSRW(&qcv, &qlock, INFINITE, 0);
        if (queue_taken >= 500) { ReleaseSRWLockExclusive(&qlock); return 0; }
        queue_items--; queue_taken++;
        if (queue_taken == 500) WakeAllConditionVariable(&qcv);
        ReleaseSRWLockExclusive(&qlock);
    }
}

/* 7. Run once, from four threads. */
static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
static volatile LONG once_runs;
static BOOL CALLBACK once_fn(PINIT_ONCE o, void *p, void **c) { (void)o; (void)p; (void)c; InterlockedIncrement(&once_runs); Sleep(30); return TRUE; }
static DWORD WINAPI oncer(void *arg) { (void)arg; InitOnceExecuteOnce(&once, once_fn, NULL, NULL); return 0; }

static volatile int ran;
static DWORD WINAPI quick(void *arg) { (void)arg; ran++; return 7; }
static unsigned __stdcall crt_thread(void *arg) { (void)arg; return 99; }
static DWORD WINAPI owner_then_end(void *arg) { WaitForSingleObject((HANDLE)arg, INFINITE); return 0; }
static DWORD WINAPI blocked(void *arg) { WaitForSingleObject((HANDLE)arg, INFINITE); return 0; }
static DWORD WINAPI exiter(void *arg) { (void)arg; Sleep(300); printf("The second thread calls ExitProcess(5).\n"); fflush(stdout); ExitProcess(5); }
static DWORD WINAPI spin(void *arg) { (void)arg; for (;;) Sleep(100); return 0; }

static int checks(void) {
    hold = CreateEventA(NULL, TRUE, FALSE, NULL);
    DWORD id = 0, code = 0;
    HANDLE t = CreateThread(NULL, 0, answer, (void *)42, 0, &id);
    check(t != NULL && id != 0 && id != GetCurrentThreadId(), "CreateThread gives a handle and a new thread id");
    check(GetExitCodeThread(t, &code) && code == STILL_ACTIVE, "GetExitCodeThread: still running");
    check(WaitForSingleObject(t, 200) == WAIT_TIMEOUT, "waiting 200 ms for it: time runs out");
    SetEvent(hold);
    check(WaitForSingleObject(t, INFINITE) == WAIT_OBJECT_0, "WaitForSingleObject: it ended");
    check(GetExitCodeThread(t, &code) && code == 42, "its exit code is 42");
    CloseHandle(t);

    InitializeCriticalSection(&cs);
    HANDLE ts[4];
    DWORD t0 = GetTickCount();
    for (int i = 0; i < 4; i++) ts[i] = CreateThread(NULL, 0, adder, NULL, 0, NULL);
    check(WaitForMultipleObjects(4, ts, TRUE, INFINITE) == WAIT_OBJECT_0, "WaitForMultipleObjects: all 4 ended");
    printf("      (count %ld, %lu ms)\n", counter, GetTickCount() - t0);
    check(counter == 400000, "4 threads x 100,000 under a critical section: exactly 400,000");
    for (int i = 0; i < 4; i++) CloseHandle(ts[i]);

    ping = CreateEventA(NULL, FALSE, FALSE, NULL);
    pong = CreateEventA(NULL, FALSE, FALSE, NULL);
    t0 = GetTickCount();
    t = CreateThread(NULL, 0, ponger, NULL, 0, NULL);
    int rounds = 0;
    for (int i = 0; i < 10000; i++) {
        SetEvent(ping);
        if (WaitForSingleObject(pong, 5000) == WAIT_OBJECT_0) rounds++;
        else { printf("      (main: no pong in 5 s, round %d)\n", i); break; }
    }
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    printf("      (%lu ms)\n", GetTickCount() - t0);
    check(rounds == 10000, "event ping-pong: 10,000 rounds");

    slots_free = CreateSemaphoreA(NULL, 8, 8, NULL);
    slots_used = CreateSemaphoreA(NULL, 0, 8, NULL);
    ts[0] = CreateThread(NULL, 0, producer, NULL, 0, NULL);
    ts[1] = CreateThread(NULL, 0, consumer, NULL, 0, NULL);
    WaitForMultipleObjects(2, ts, TRUE, INFINITE);
    check(consumed_sum == 500500, "producer and consumer with semaphores: sum 500,500");
    check(!ReleaseSemaphore(slots_free, 1, NULL) && GetLastError() == ERROR_TOO_MANY_POSTS, "refused: a semaphore past its maximum");
    CloseHandle(ts[0]); CloseHandle(ts[1]);

    slot = TlsAlloc();
    TlsSetValue(slot, (void *)1);
    mine = 77;
    SetLastError(55);
    errno = 3;
    for (int i = 0; i < 3; i++) ts[i] = CreateThread(NULL, 0, own, (void *)(ULONG_PTR)(i + 1), 0, NULL);
    WaitForMultipleObjects(3, ts, TRUE, INFINITE);
    if (own_ok != 3) printf("      (per thread: TLS 1, __thread 2, last error 4, errno 8: %d %d %d)\n", own_bits[1], own_bits[2], own_bits[3]);
    check(own_ok == 3, "each thread has its own TLS slot, __thread variable, last error and errno");
    check(TlsGetValue(slot) == (void *)1 && mine == 77 && errno == 3, "and the main thread's are untouched");
    for (int i = 0; i < 3; i++) CloseHandle(ts[i]);

    for (int i = 0; i < 2; i++) ts[i] = CreateThread(NULL, 0, taker, NULL, 0, NULL);
    for (int i = 0; i < 500; i++) {
        AcquireSRWLockExclusive(&qlock);
        queue_items++;
        WakeConditionVariable(&qcv);
        ReleaseSRWLockExclusive(&qlock);
        if (i % 50 == 0) Sleep(1);
    }
    check(WaitForMultipleObjects(2, ts, TRUE, 10000) == WAIT_OBJECT_0 && queue_taken == 500, "SRW lock and condition variable: 500 items taken");
    for (int i = 0; i < 2; i++) CloseHandle(ts[i]);

    for (int i = 0; i < 4; i++) ts[i] = CreateThread(NULL, 0, oncer, NULL, 0, NULL);
    WaitForMultipleObjects(4, ts, TRUE, INFINITE);
    check(once_runs == 1, "InitOnceExecuteOnce from 4 threads runs it once");
    for (int i = 0; i < 4; i++) CloseHandle(ts[i]);

    HANDLE mx = CreateMutexA(NULL, TRUE, "crimson-test-mutex");
    check(mx && WaitForSingleObject(mx, 0) == WAIT_OBJECT_0, "a mutex can be taken again by its owner");
    HANDLE mx2 = CreateMutexA(NULL, FALSE, "crimson-test-mutex");
    check(mx2 && GetLastError() == ERROR_ALREADY_EXISTS, "the same name again: ERROR_ALREADY_EXISTS");
    t = CreateThread(NULL, 0, owner_then_end, hold, 0, NULL);
    check(ReleaseMutex(mx) && ReleaseMutex(mx) && !ReleaseMutex(mx) && GetLastError() == ERROR_NOT_OWNER, "ReleaseMutex twice, then: not the owner");
    WaitForSingleObject(t, INFINITE); CloseHandle(t);
    CloseHandle(mx); CloseHandle(mx2);

    HANDLE e1 = CreateEventA(NULL, TRUE, FALSE, NULL), e2 = CreateEventA(NULL, TRUE, FALSE, NULL), both[2] = { e1, e2 };
    SetEvent(e2);
    check(WaitForMultipleObjects(2, both, FALSE, 0) == WAIT_OBJECT_0 + 1, "WaitForMultipleObjects (any): the second one");
    check(WaitForMultipleObjects(2, both, TRUE, 0) == WAIT_TIMEOUT, "WaitForMultipleObjects (all): not yet");
    SetEvent(e1);
    check(WaitForMultipleObjects(2, both, TRUE, 0) == WAIT_OBJECT_0, "WaitForMultipleObjects (all): now");
    CloseHandle(e1); CloseHandle(e2);

    ran = 0;
    t = CreateThread(NULL, 0, quick, NULL, CREATE_SUSPENDED, NULL);
    Sleep(100);
    int before = ran;
    check(ResumeThread(t) == 1, "ResumeThread on a suspended thread");
    WaitForSingleObject(t, INFINITE);
    check(before == 0 && ran == 1, "CREATE_SUSPENDED: it ran only after ResumeThread");
    CloseHandle(t);

    HANDLE ct = (HANDLE)_beginthreadex(NULL, 0, crt_thread, NULL, 0, NULL);
    WaitForSingleObject(ct, INFINITE);
    check(ct && GetExitCodeThread(ct, &code) && code == 99, "_beginthreadex: exit code 99");
    CloseHandle(ct);

    long m0 = mem_kb();
    int okc = 0;
    for (int i = 0; i < 100; i++) {
        HANDLE q = CreateThread(NULL, 0, quick, NULL, 0, NULL);
        if (q && WaitForSingleObject(q, INFINITE) == WAIT_OBJECT_0) okc++;
        CloseHandle(q);
    }
    Sleep(50);
    long grew = mem_kb() - m0;
    printf("      (memory after 100 threads came and went: %+ld KB)\n", grew);
    check(okc == 100 && grew < 512, "100 threads one after another: memory given back");

    DeleteCriticalSection(&cs);
    if (fails) printf("\n%d FAILED:\n%s", fails, failed);
    else printf("\nAll thread checks passed.\n");
    return fails ? 1 : 0;
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    if (!strcmp(mode, "many")) {
        HANDLE gate = CreateEventA(NULL, TRUE, FALSE, NULL);
        int n = 0;
        for (int i = 0; i < 20; i++) {
            if (!CreateThread(NULL, 0, blocked, gate, 0, NULL)) { printf("Thread %d refused: error %lu\n", i + 1, GetLastError()); break; }
            n++;
        }
        printf("Started %d threads besides this one.\n", n);
        SetEvent(gate);
        return n == 15 ? 0 : 1;
    }
    if (!strcmp(mode, "exit")) {
        CreateThread(NULL, 0, exiter, NULL, 0, NULL);
        Sleep(5000);
        printf("It should have ended before this!\n");
        return 1;
    }
    if (!strcmp(mode, "forever")) {
        for (int i = 0; i < 4; i++) CreateThread(NULL, 0, spin, NULL, 0, NULL);
        printf("4 threads running forever, plus this one. Press Ctrl+C.\n");
        for (;;) Sleep(1000);
    }
    return checks();
}
