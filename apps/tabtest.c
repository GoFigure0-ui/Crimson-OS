/* tabtest.c — (Ed10 V8) checks Crimson's tabs: a program starting copies
   of itself in a strict sandbox, and the messages between them.
     tabtest     runs every check, prints PASS or FAIL for each, and draws
                 in a window: a red box (lent to a tab, drawn by it) and a
                 green one cut off at the window's corner.
   The tab's own modes (tabtest child, crash, loop, exit, idle) are started
   by tabtest itself. */
#include "myos.h"

static int streq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static int starts(const char *s, const char *p) { while (*p && *s == *p) { s++; p++; } return !*p; }
static long num(const char *s) { long n = 0, neg = 0; if (*s == '-') { neg = 1; s++; } while (*s >= '0' && *s <= '9') n = n * 10 + (*s++ - '0'); return neg ? -n : n; }
static int put_num(char *b, long n) { char t[24]; int k = 0, m = 0; if (n < 0) { b[m++] = '-'; n = -n; } do { t[k++] = (char)('0' + n % 10); n /= 10; } while (n); while (k) b[m++] = t[--k]; return m; }
static int put_str(char *b, const char *s) { int m = 0; while (s[m]) { b[m] = s[m]; m++; } return m; }
static const char *after(const char *s) { while (*s && *s != ' ') s++; while (*s == ' ') s++; return s; }

static unsigned char buf[CHAN_MSG_MAX + 16];

/* ---------- The tab ---------- */
static void reply(const char *s) { long n = 0; while (s[n]) n++; chan_send(0, s, n); }

static void attack(void) {
    char out[400]; int m = 0;
    char b[16];
    struct picture pic;
    m += put_str(out + m, "read ");     m += put_num(out + m, file_read("/private/browser/cookies", 0, b, 10));
    m += put_str(out + m, " write ");   m += put_num(out + m, file_write("/tab-was-here", "x", 1));
    m += put_str(out + m, " delete ");  m += put_num(out + m, file_delete("/tab-was-here"));
    m += put_str(out + m, " launch ");  m += put_num(out + m, launch("hello", ""));
    m += put_str(out + m, " term ");    m += put_num(out + m, open_terminal("help"));
    m += put_str(out + m, " window ");  m += put_num(out + m, window_new(100, 100, "tab", 0, &pic));
    m += put_str(out + m, " clipset "); m += put_num(out + m, clipboard_set("tab", 3));
    m += put_str(out + m, " clipget "); m += put_num(out + m, clipboard_get(b, 10));
    m += put_str(out + m, " sound ");   m += put_num(out + m, sound_open(8000, 1, 8));
    m += put_str(out + m, " tab ");     m += put_num(out + m, tab_start("child"));
    m += put_str(out + m, " recv1 ");   m += put_num(out + m, chan_recv(1, b, 10));
    m += put_str(out + m, " send5 ");   m += put_num(out + m, chan_send(5, "x", 1));
    m += put_str(out + m, " stop0 ");   m += put_num(out + m, tab_stop(0));
    m += put_str(out + m, " lend ");    m += put_num(out + m, tab_lend(0, 0, 0, 0, 50, 50));
    out[m] = 0;
    reply(out);
}

static int tab_main(const char *mode) {
    if (streq(mode, "crash")) { volatile int *nowhere = 0; *nowhere = 1; }
    if (streq(mode, "loop")) for (;;) __asm__ volatile ("");
    if (streq(mode, "exit")) return 7;
    struct picture pic = { 0, 0, 0 };
    for (;;) {
        struct event e;
        if (!wait_event(&e, 1000) || EVENT_KIND(&e) != EVENT_MESSAGE) continue;
        long n;
        while ((n = chan_recv(0, buf, CHAN_MSG_MAX)) > 0) {
            buf[n] = 0;
            const char *s = (const char *)buf;
            char out[200]; int m = 0;
            if (streq(s, "ping")) reply("pong");
            else if (starts(s, "sum ")) {
                unsigned long sum = 0;
                for (long i = 4; i < n; i++) sum += buf[i];
                m += put_str(out + m, "sum "); m += put_num(out + m, (long)sum); out[m] = 0; reply(out);
            } else if (starts(s, "sleep ")) { sleep_ms(num(after(s))); reply("awake"); }
            else if (streq(s, "attack")) attack();
            else if (starts(s, "draw ")) {                 /* draw W H colour */
                const char *a = after(s);
                int w = (int)num(a); a = after(a);
                int h = (int)num(a); a = after(a);
                unsigned c = (unsigned)num(a);
                if (pic.width != w || pic.height != h) { free(pic.pixels); pic.width = w; pic.height = h; pic.pixels = malloc((long)w * h * 4); }
                fill_rect(&pic, 0, 0, w, h, 0xFFFFFF);
                fill_rect(&pic, 4, 4, w - 8, h - 8, c);
                int r1 = tab_show(&pic, 0, 0, 0, 0);
                struct picture wrong = { w - 1, h, pic.pixels };   /* (the wrong size: refused) */
                int r2 = tab_show(&wrong, 0, 0, 0, 0);
                m += put_str(out + m, "drew "); m += put_num(out + m, r1);
                m += put_str(out + m, " "); m += put_num(out + m, r2); out[m] = 0;
                reply(out);
            } else if (streq(s, "bye")) return 0;
        }
    }
}

/* ---------- The parent: the checks ---------- */
static int passed, failed;
static char report[8192];                         /* (also kept in /tabtest.txt: a window's printing isn't seen) */
static int report_n;
static void say(const char *s) {
    print(s);
    while (*s && report_n < (int)sizeof report - 1) report[report_n++] = *s++;
}
static void check(const char *what, int ok, const char *detail) {
    say(ok ? "PASS " : "FAIL "); say(what);
    if (detail && *detail) { say(": "); say(detail); }
    say("\n");
    if (ok) passed++; else failed++;
}
static int ended_tab = -1, ended_how = -1, ended_code = -1;

/* The next message from tab h (into buf; its length), or -1 after ms. */
static long wait_msg(int h, long ms) {
    long until = uptime_ms() + ms;
    for (;;) {
        long n = chan_recv(h, buf, CHAN_MSG_MAX);
        if (n > 0) { buf[n] = 0; return n; }
        if (n < 0 && n != 0) return n;
        long left = until - uptime_ms();
        if (left <= 0) return -1;
        struct event e;
        if (wait_event(&e, left) && EVENT_KIND(&e) == EVENT_TAB_ENDED) { ended_tab = e.x; ended_how = e.key; ended_code = e.y; }
    }
}
/* Waits for tab h to end; its "how", or -1 after ms. */
static int wait_end(int h, long ms) {
    long until = uptime_ms() + ms;
    while (uptime_ms() < until) {
        if (ended_tab == h) { ended_tab = -1; return ended_how; }
        struct event e;
        if (wait_event(&e, 100) && EVENT_KIND(&e) == EVENT_TAB_ENDED) { ended_tab = e.x; ended_how = e.key; ended_code = e.y; }
    }
    return -1;
}
static int send_text(int h, const char *s) { long n = 0; while (s[n]) n++; return (int)chan_send(h, s, n); }

int main(int argc, char **argv) {
    if (argc >= 2 && !streq(argv[1], "")) return tab_main(argv[1]);
    char d[200];
    int m;
    struct picture win;
    if (window_open(400, 300, "tabtest", &win) != 0) { print("no window\n"); return 1; }
    fill_rect(&win, 0, 0, 400, 300, 0x404040);
    window_show(&win);

    /* Starting a tab, and the first answer. */
    long t0 = uptime_ms();
    int h = tab_start("child");
    m = put_str(d, "number "); m += put_num(d + m, h); d[m] = 0;
    check("a tab starts", h > 0, d);
    if (h <= 0) return 1;
    send_text(h, "ping");
    long got = wait_msg(h, 5000);
    m = put_num(d, uptime_ms() - t0); m += put_str(d + m, " ms from starting it to its first answer"); d[m] = 0;
    check("it answers", got > 0 && streq((char *)buf, "pong"), d);

    /* 1,000 messages there and back. */
    t0 = uptime_ms();
    int ok = 1;
    for (int i = 0; i < 1000 && ok; i++) { send_text(h, "ping"); ok = wait_msg(h, 2000) > 0 && streq((char *)buf, "pong"); }
    long ms = uptime_ms() - t0;
    m = put_num(d, ms); m += put_str(d + m, " ms for 1000 (about "); m += put_num(d + m, ms); m += put_str(d + m, " us each)"); d[m] = 0;
    check("1000 messages there and back", ok, d);

    /* The largest message, and one too large. */
    static unsigned char big[CHAN_MSG_MAX + 1];
    unsigned long sum = 0;
    big[0] = 's'; big[1] = 'u'; big[2] = 'm'; big[3] = ' ';
    for (long i = 4; i < CHAN_MSG_MAX; i++) { big[i] = (unsigned char)(i * 7); sum += big[i]; }
    long sent = chan_send(h, big, CHAN_MSG_MAX);
    got = wait_msg(h, 5000);
    m = put_str(d, "sent "); m += put_num(d + m, sent); m += put_str(d + m, ", expected sum "); m += put_num(d + m, (long)sum);
    m += put_str(d + m, ", got '"); m += put_str(d + m, got > 0 ? (char *)buf : "nothing"); m += put_str(d + m, "'"); d[m] = 0;
    check("a 64 KB message arrives whole", sent == 0 && got > 4 && num((char *)buf + 4) == (long)sum, d);
    sent = chan_send(h, big, CHAN_MSG_MAX + 1);
    m = put_num(d, sent); d[m] = 0;
    check("a message over 64 KB is refused", sent < 0, d);

    /* Filling the queue while the tab doesn't read. */
    send_text(h, "sleep 1500");
    int sends = 0; long last = 0;
    for (int i = 0; i < 10; i++) { last = chan_send(h, big, 60000); if (last != 0) break; sends++; }
    m = put_num(d, sends); m += put_str(d + m, " messages of 60 KB fitted, then "); m += put_num(d + m, last); d[m] = 0;
    check("a full queue says so (CHAN_FULL)", last == CHAN_FULL && sends >= 1 && sends <= 3, d);
    got = wait_msg(h, 5000);
    check("the tab carries on after", got > 0 && streq((char *)buf, "awake"), "");
    while (wait_msg(h, 300) > 0) { }

    /* What a tab may not do. */
    send_text(h, "attack");
    got = wait_msg(h, 5000);
    check("the tab's escape attempts come back", got > 0, got > 0 ? (char *)buf : "no answer");
    if (got > 0) {
        /* Every one must be refused (negative); clipget "looks empty" is refused too (negative here). */
        const char *s = (char *)buf; int all = 1;
        while (*s) { s = after(s); if (!*s) break; if (num(s) >= 0) all = 0; s = after(s); }
        check("every one refused", all, "");
    }

    /* Drawing in a lent part of the window. */
    int r = tab_lend(h, 0, 50, 50, 200, 100);
    send_text(h, "draw 200 100 16711680");
    got = wait_msg(h, 5000);
    check("the tab draws in the part lent to it (red box at 50,50)", r == 0 && got > 0 && streq((char *)buf, "drew 0 1"), got > 0 ? (char *)buf : "no answer");
    r = tab_lend(h, 0, 320, 250, 200, 100);
    send_text(h, "draw 200 100 65280");
    got = wait_msg(h, 5000);
    check("a part past the window's edge is cut off (green box at 320,250)", r == 0 && got > 0 && streq((char *)buf, "drew 0 1"), got > 0 ? (char *)buf : "no answer");
    tab_lend(h, 0, 0, 0, 0, 0);
    send_text(h, "draw 200 100 255");
    got = wait_msg(h, 5000);
    check("taken back, it can't draw", got > 0 && starts((char *)buf, "drew 2"), got > 0 ? (char *)buf : "no answer");

    /* Ending: crashing, stopped, exiting. */
    int c = tab_start("crash");
    int how = wait_end(c, 5000);
    m = put_str(d, "how "); m += put_num(d + m, how); d[m] = 0;
    check("a crashing tab is reported (TAB_CRASHED)", c > 0 && how == TAB_CRASHED, d);
    int lp = tab_start("loop");
    sleep_ms(300);
    t0 = uptime_ms();
    tab_stop(lp);
    how = wait_end(lp, 5000);
    m = put_str(d, "how "); m += put_num(d + m, how); m += put_str(d + m, ", "); m += put_num(d + m, uptime_ms() - t0); m += put_str(d + m, " ms"); d[m] = 0;
    check("a tab stuck in a loop can be stopped (TAB_STOPPED)", lp > 0 && how == TAB_STOPPED, d);
    int ex = tab_start("exit");
    how = wait_end(ex, 5000);
    m = put_str(d, "how "); m += put_num(d + m, how); m += put_str(d + m, ", code "); m += put_num(d + m, ended_code); d[m] = 0;
    check("an exiting tab is reported with its code (7)", ex > 0 && how == TAB_EXITED && ended_code == 7, d);

    /* At most 8 at once (counting the first). */
    int idle[10], n = 0;
    for (int i = 0; i < 10; i++) { idle[i] = tab_start("idle"); if (idle[i] <= 0) break; n++; }
    m = put_num(d, n + 1); m += put_str(d + m, " tabs at once, then "); m += put_num(d + m, n < 10 ? idle[n] : 0); d[m] = 0;
    check("no more than 8 tabs at once", n + 1 == 8, d);
    for (int i = 0; i < n; i++) tab_stop(idle[i]);
    for (int i = 0; i < n; i++) wait_end(idle[i], 3000);

    send_text(h, "bye");
    how = wait_end(h, 5000);
    check("the first tab ends when told", how == TAB_EXITED, "");
    /* One left running: it must end with this program (see `programs` after). */
    int left = tab_start("idle");
    check("a last tab is left running, to end with tabtest", left > 0, "");

    m = put_num(d, passed); m += put_str(d + m, " passed, "); m += put_num(d + m, failed); m += put_str(d + m, " failed\n"); d[m] = 0;
    say(d);
    file_write("/tabtest.txt", report, report_n);
    sleep_ms(8000);                                   /* (time for a screenshot of the window) */
    return failed ? 1 : 0;
}
