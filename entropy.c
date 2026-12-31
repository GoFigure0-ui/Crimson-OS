/* entropy.c — (Ed11 V3) random numbers for secret keys, from the person at the computer.

   Newer processors have a generator (RDRAND, see hardening.c). Without one, https was off.

   What's counted is only what comes from outside: where the mouse goes, and when a key is
   pressed. Nobody can work that out from knowing the computer, however well. But things that
   move and type by themselves look like a person at first: a worn stick that drifts, a gadget
   that keeps a PC awake, a barcode scanner. So a movement counts only if steady motion can't
   explain it (it's clearly outside the range of the six before it), and each different one
   counts only once: what goes round and round runs out of new ones. A key counts only if it
   comes at another pace than the ones before. Each is one bit (it's more), and 256 have to be
   there before the first key is given: some ten seconds of lively moving. Keys give 64 of
   those at most. (A gadget built to move like a person would pass. Nothing here can tell.)

   Timings are mixed in too: of memory accesses, the timer, packets, and the date clock, which
   has a crystal of its own. But they count for nothing. The first version of this file did
   count them, and checked them carefully; then a made-up computer without any chance in it
   passed the check, because its regular beats together looked like chance. No test can tell.

   It all goes through SHA-256 into a pool. What was given out can't be worked out later from the
   pool, which changes each time, and one program's numbers say nothing about another's. */
#include "entropy.h"
#include "thread.h"
#include "timer.h"
#include "string.h"
#include "console.h"
#include "signing.h"
#include "rtc.h"

#define NEED 256                       /* counted, before the first key */
#define FROM_KEYS 64                   /* of these, at most so many from the keyboard */

static uint8_t pool[32];
static uint64_t given;                 /* how many times numbers were given out */
static volatile uint32_t counted;      /* what has reached the pool */
static volatile bool ready, on;

static inline uint64_t tsc(void) {
    uint32_t lo, hi;
    __asm__ volatile ("lfence; rdtsc; lfence" : "=a"(lo), "=d"(hi) :: "memory");
    return (uint64_t)hi << 32 | lo;
}

/* ---------- What happens, waiting to be mixed in ---------- */
#define EVENTS 128
struct event { uint64_t when, what; };
static struct event events[EVENTS];
static uint32_t event_n, event_counts;     /* how many wait, and how many of them count */

static void note(uint64_t what, bool counts) {
    if (!on) return;
    uint64_t f = irq_save();
    if (event_n < (counts ? EVENTS : EVENTS / 4)) {      /* (no room: it's forgotten, and not counted. A busy network can't fill it up.) */
        events[event_n].when = tsc();
        events[event_n++].what = what;
        if (counts) event_counts++;
    }
    irq_restore(f);
}
void entropy_event(uint32_t what) { note(what, false); }

void entropy_key(uint32_t what) {
    static uint32_t last, gap1, gap2, from_keys;         /* in ticks of 10 ms */
    uint32_t now = timer_ticks(), gap = now - last;
    uint32_t d1 = gap > gap1 ? gap - gap1 : gap1 - gap, d2 = gap > gap2 ? gap - gap2 : gap2 - gap;
    bool person = gap >= 5 && d1 > 1 && d2 > 1 && from_keys < FROM_KEYS;
    last = now; gap2 = gap1; gap1 = gap;
    if (person) from_keys++;
    note(1ull << 32 | what, person);
}

void entropy_mouse(int32_t x, int32_t y) {
    static struct { int32_t x, y; } before[6], counted_ones[NEED];
    static uint32_t n, c;
    if (!x && !y) return;
    int32_t x0 = before[0].x, x1 = x0, y0 = before[0].y, y1 = y0;
    for (int i = 1; i < 6; i++) {
        if (before[i].x < x0) x0 = before[i].x;
        if (before[i].x > x1) x1 = before[i].x;
        if (before[i].y < y0) y0 = before[i].y;
        if (before[i].y > y1) y1 = before[i].y;
    }
    bool person = n >= 6 && (x < x0 - 1 || x > x1 + 1 || y < y0 - 1 || y > y1 + 1);
    for (uint32_t i = 0; i < NEED && i < c && person; i++) if (counted_ones[i].x == x && counted_ones[i].y == y) person = false;
    before[n++ % 6].x = x; before[(n - 1) % 6].y = y;
    if (person) { counted_ones[c % NEED].x = x; counted_ones[c++ % NEED].y = y; }
    note((uint64_t)(uint32_t)x << 32 | (uint32_t)y, person);
}

/* ---------- The pool ---------- */
/* pool = SHA-256(pool, data) */
static void stir(const void *data, size_t len) {
    struct { char label[8]; uint8_t pool[32], data[32]; uint64_t now; } in;
    memcpy(in.label, "stir\0\0\0", 8);
    sha256(data, len, in.data);
    uint64_t f = irq_save();
    memcpy(in.pool, pool, 32);
    in.now = tsc();
    sha256(&in, sizeof in, pool);
    irq_restore(f);
    memset(&in, 0, sizeof in);
    __asm__ volatile ("" :: "r"(&in) : "memory");
}

/* How long the memory chips take to answer, 1024 times: thrown out of the caches first. */
static void stir_timings(void) {
    static uint8_t place[64 * 48] __attribute__((aligned(64)));
    static uint32_t t[1024];
    uint64_t before = tsc();
    for (int i = 0; i < 1024; i++) {
        for (int k = 0; k < 48; k++) {
            volatile uint8_t *p = place + 64 * k;
            __asm__ volatile ("clflush (%0); mfence" :: "r"(p) : "memory");
            *p = (uint8_t)(*p + 1);
        }
        uint64_t now = tsc();
        t[i] = (uint32_t)(now - before);
        before = now;
    }
    stir(t, sizeof t);
    memset(t, 0, sizeof t);
}

static void entropy_thread(void *arg) {
    (void)arg;
    static struct event taken[EVENTS];
    thread_protect();
    for (int i = 0; i < 8; i++) { stir_timings(); thread_sleep_ticks(1); }
    /* The date clock's flag goes up 1024 times a second. */
    uint32_t until = timer_ticks() + TIMER_HZ / 5;
    for (int edges = 0; edges < 64 && (int32_t)(timer_ticks() - until) < 0; )
        if (cmos_read(0x0C) & 0x40) { entropy_event(1); edges++; }
    for (uint32_t round = 1; ; round++) {
        thread_sleep_ticks(TIMER_HZ / 10);
        uint64_t f = irq_save();
        uint32_t n = event_n, count = event_counts;
        memcpy(taken, events, n * sizeof taken[0]);
        memset(events, 0, n * sizeof events[0]);
        event_n = event_counts = 0;
        irq_restore(f);
        if (n) stir(taken, n * sizeof taken[0]);
        memset(taken, 0, sizeof taken);
        if (counted < 1000000) counted += count;             /* (only now: they're in the pool) */
        if (counted >= NEED) ready = true;
        if (round % 600 == 0) stir_timings();
    }
}

static void tick(void) { if (timer_ticks() % 10 == 0) entropy_event(2); }

void entropy_start(void) {
    struct { uint64_t now; struct rtc_time time; struct rtc_date date; } seed;
    memset(&seed, 0, sizeof seed);
    seed.now = tsc();
    rtc_read(&seed.time); rtc_read_date(&seed.date);
    stir(&seed, sizeof seed);
    on = true;
    timer_on_tick(tick);
    thread_create("randomness", entropy_thread, NULL);
}

bool entropy_ready(void) { return ready; }

/* A key for this one time; and the pool goes on to another state, from which the key can't be
   worked out. */
static void give(void *out, size_t len) {
    struct { char label[8]; uint8_t pool[32]; uint64_t n, now; } in;
    struct { uint8_t key[32]; uint64_t block; } gen;
    uint64_t f = irq_save();
    memcpy(in.pool, pool, 32); in.n = given++; in.now = tsc();
    memcpy(in.label, "give\0\0\0", 8);
    sha256(&in, sizeof in, gen.key);
    memcpy(in.label, "next\0\0\0", 8);
    sha256(&in, sizeof in, pool);
    irq_restore(f);
    uint8_t *o = out, b[32];
    for (gen.block = 0; len; gen.block++) {
        sha256(&gen, sizeof gen, b);
        size_t n = len < 32 ? len : 32;
        memcpy(o, b, n);
        o += n; len -= n;
    }
    memset(&in, 0, sizeof in); memset(&gen, 0, sizeof gen); memset(b, 0, sizeof b);
    __asm__ volatile ("" :: "r"(&in), "r"(&gen), "r"(b) : "memory");
}
bool entropy_get(void *out, size_t len) {
    if (!ready) return false;
    give(out, len);
    return true;
}
void entropy_best(uint8_t out[32]) { give(out, 32); }

void cmd_random(const char *args) {
    (void)args;
    if (!on) { kprint("Secret keys come from this processor's own random number generator (RDRAND).\n"); return; }
    kprint("This processor has no random number generator, so secret keys come from how you\nmove the mouse and when you press keys. ");
    if (ready) { kprint("There's enough: https works ("); kprint_dec(counted); kprint(" collected, "); kprint_dec(NEED); kprint(" needed).\n"); return; }
    kprint("Not enough yet: "); kprint_dec(counted); kprint(" of "); kprint_dec(NEED); kprint(".\nMove the mouse around, quickly and in all directions, for about ten seconds; then https works.\n");
}
