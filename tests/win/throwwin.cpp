// throwwin.cpp — (Ed9 V9) checks C++ exceptions on Crimson, built
// unchanged by MinGW-w64's g++ (with its C++ library built in:
// -static-libgcc -static-libstdc++). Each check prints PASS or FAIL.
//   throwwin           run the checks
//   throwwin uncaught  throw something nobody catches
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>
#include <memory>
#include <windows.h>

static int fails;
static void check(bool ok, const char *what) {
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) fails++;
}

static int alive;                       // objects made and not yet destroyed
struct Tracker {
    Tracker() { alive++; }
    ~Tracker() { alive--; }
};

static __attribute__((noinline)) int level3(int x) {
    Tracker t;
    if (x > 0) throw std::runtime_error("boom from level 3");
    return x;
}
static __attribute__((noinline)) int level2(int x) { Tracker t; std::string s(100, 'x'); return level3(x) + (int)s.size(); }
static __attribute__((noinline)) int level1(int x) { Tracker t; std::vector<int> v(1000, 1); return level2(x) + v[0]; }

struct MyError { int code; };
static __attribute__((noinline)) void throws_int(int v) { throw v; }
static __attribute__((noinline)) void throws_mine(int v) { Tracker t; throw MyError{v}; }

static __attribute__((noinline)) int rethrower() {
    try { throws_mine(5); }
    catch (MyError &e) { e.code += 1; throw; }
    return 0;
}

static DWORD WINAPI thread_throws(void *arg) {
    try { level1(1); }
    catch (const std::exception &e) { *(int *)arg = std::strcmp(e.what(), "boom from level 3") == 0 ? 1 : 2; }
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && !std::strcmp(argv[1], "uncaught")) {
        std::printf("Throwing something nobody catches...\n");
        std::fflush(stdout);
        level1(1);
        std::printf("It wasn't stopped!\n");
        return 1;
    }

    std::string what;
    try { level1(1); }
    catch (const std::exception &e) { what = e.what(); }
    check(what == "boom from level 3", "throw through 3 functions, caught in main");
    check(alive == 0, "  ...and the 3 objects on the way were destroyed");

    int got = 0;
    try { throws_int(42); } catch (int v) { got = v; }
    check(got == 42, "throw 42, catch (int)");

    got = 0;
    try { throws_mine(7); } catch (const MyError &e) { got = e.code; }
    check(got == 7 && alive == 0, "throw a struct of its own, catch it by type");

    bool any = false;
    try { throws_int(1); } catch (...) { any = true; }
    check(any, "catch (...)");

    got = 0;
    try { rethrower(); } catch (const MyError &e) { got = e.code; }
    check(got == 6, "catch, change, rethrow; caught again outside");

    got = 0;
    try {
        try { throws_int(1); }
        catch (const std::exception &) { got = -1; }      // the wrong type: passed on
    } catch (int v) { got = v + 10; }
    check(got == 11, "an inner catch of the wrong type lets it through");

    int ok = 0;
    for (int i = 0; i < 1000; i++) {
        try { level1(1); } catch (const std::runtime_error &) { ok++; }
    }
    check(ok == 1000 && alive == 0, "1,000 throws in a row, all caught, nothing left behind");

    try {
        std::vector<int> v(3);
        (void)v.at(10);
    } catch (const std::out_of_range &) { got = 99; }
    check(got == 99, "the C++ library's own: vector::at past the end, out_of_range");

    try {
        std::unique_ptr<int[]> p(new int[16]);
        throw std::logic_error("with a unique_ptr on the way");
    } catch (const std::logic_error &) { got = 100; }
    check(got == 100, "unique_ptr freed on the way out");

    int result = 0;
    HANDLE t = CreateThread(nullptr, 0, thread_throws, &result, 0, nullptr);
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    check(result == 1, "a second thread throws and catches its own");

    if (fails) std::printf("\n%d FAILED.\n", fails);
    else std::printf("\nAll C++ exception checks passed.\n");
    return fails ? 1 : 0;
}
