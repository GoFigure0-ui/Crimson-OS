/* threadtest.c — (Ed9 V8) checks that a Crimson program can run several
   threads, and that Crimson keeps them in line.
     threadtest            4 threads add 100,000 each under a lock (400,000)
     threadtest many       tries to start 20 threads (the limit is 16)
     threadtest badstart   tries to start a thread in its data (refused)
     threadtest pingpong   two threads take turns 10,000 times
     threadtest forever    3 threads that never end (stop it: Ctrl+C,
                           the Monitor or `stop`; all of them must go)
     threadtest exit       a second thread ends the program (code 7)
     threadtest net        a second thread asks for the internet (try it
                           with `sandbox run threadtest net`) */
#include "myos.h"

static void say_num(const char *what, long n) {
    char b[24]; int k = 0, neg = n < 0;
    if (neg) n = -n;
    do { b[k++] = (char)('0' + n % 10); n /= 10; } while (n);
    print(what);
    if (neg) print_char('-');
    while (k) print_char(b[--k]);
    print("\n");
}
static int streq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }

static struct lock count_lock = LOCK_INIT;
static volatile long counter;
static void adder(void *arg) {
    (void)arg;
    for (int i = 0; i < 100000; i++) {
        lock_take(&count_lock);
        counter++;
        lock_give(&count_lock);
    }
}

static volatile unsigned turn, rounds_done;
static void ponger(void *arg) {
    (void)arg;
    for (int i = 0; i < 10000; i++) {
        while (turn != 1) wait_addr(&turn, 0, 1000);
        turn = 0;
        wake_addr(&turn);
    }
}

static volatile unsigned gate;
static void waiter(void *arg) { (void)arg; while (!gate) wait_addr(&gate, 0, 0xFFFFFFFFul); }
static void spinner(void *arg) { (void)arg; for (;;) sleep_ms(100); }
static void ender(void *arg) { (void)arg; sleep_ms(300); print("The second thread calls exit(7).\n"); exit(7); }
static void netter(void *arg) {
    (void)arg;
    int h = net_connect("example.com", 80);
    say_num(h >= 0 ? "Second thread: connected, handle " : "Second thread: the internet was refused, ", h);
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    if (streq(mode, "many")) {
        int started = 0;
        long last = 0;
        for (int i = 0; i < 20; i++) {
            long id = thread_new(waiter, 0);
            if (id < 0) { last = id; break; }
            started++;
        }
        say_num("Threads started besides this one: ", started);
        say_num("The next one was refused with ", last);
        gate = 1;
        wake_addr(&gate);
        return started == 15 && last == -3 ? 0 : 1;
    }
    if (streq(mode, "badstart")) {
        char *data = malloc(64);
        data[0] = (char)0xC3;                      /* "ret" */
        long id = thread_create_raw(data, 0, 0);
        say_num(id < 0 ? "Starting a thread in its data: refused, " : "Starting a thread in its data: ALLOWED, id ", id);
        return id < 0 ? 0 : 1;
    }
    if (streq(mode, "pingpong")) {
        long t0 = uptime_ms();
        long id = thread_new(ponger, 0);
        for (int i = 0; i < 10000; i++) {
            turn = 1;
            wake_addr(&turn);
            while (turn != 0) wait_addr(&turn, 1, 1000);
        }
        thread_join(id, 0xFFFFFFFFul);
        say_num("10,000 rounds of ping-pong done, in ms: ", uptime_ms() - t0);
        return 0;
    }
    if (streq(mode, "forever")) {
        for (int i = 0; i < 3; i++) thread_new(spinner, 0);
        print("3 threads running forever, plus this one. Stop it however you like.\n");
        for (;;) sleep_ms(1000);
    }
    if (streq(mode, "exit")) {
        thread_new(ender, 0);
        sleep_ms(5000);
        print("The program should have ended before this!\n");
        return 1;
    }
    if (streq(mode, "net")) {
        long id = thread_new(netter, 0);
        thread_join(id, 0xFFFFFFFFul);
        return 0;
    }
    long t0 = uptime_ms();
    long ids[4];
    for (int i = 0; i < 4; i++) ids[i] = thread_new(adder, 0);
    for (int i = 0; i < 4; i++) say_num("Started thread ", ids[i]);
    for (int i = 0; i < 4; i++) thread_join(ids[i], 0xFFFFFFFFul);
    say_num("Count: ", counter);
    say_num("Time in ms: ", uptime_ms() - t0);
    print(counter == 400000 ? "PASS: exactly 400,000\n" : "FAIL: not 400,000\n");
    return counter == 400000 ? 0 : 1;
}
