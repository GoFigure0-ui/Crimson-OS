/* chatty.c — a test program for Crimson OS's internet protections
   (Edition 8 V3). Harmless: it only asks web servers for their front page.

     chatty page <name>   connects to a web server and shows the start of
                          its answer (the first time, Crimson OS asks you
                          whether chatty may use the internet)
     chatty flood         connects 40 times in a row, fast: the watchdog
                          should step in at 30
   Try 'sandbox run chatty page example.com' too: no internet at all. */
#include "myos.h"

static char buf[1600];

static void usage(void) {
    print("chatty: a test program for Crimson OS's internet protections.\n"
          "  chatty page <name>   show the start of a web server's answer\n"
          "  chatty flood         connect 40 times fast (the watchdog steps in)\n");
}

static int page(const char *host, int quiet) {
    int h = net_connect(host, 80);
    if (h < 0) { if (!quiet) { print("Can't connect: "); print(error_text(h)); print("\n"); } return h; }
    char req[300];
    int n = 0;
    const char *parts[] = { "GET / HTTP/1.0\r\nHost: ", host, "\r\nUser-Agent: chatty\r\nConnection: close\r\n\r\n" };
    for (int i = 0; i < 3; i++) for (const char *p = parts[i]; *p && n < 290; p++) req[n++] = *p;
    net_send(h, req, n);
    if (!quiet) {
        long got = net_recv(h, buf, sizeof buf - 1, 10000);
        if (got > 0) {
            int k = 0;
            for (long i = 0; i < got; i++) if (buf[i] != '\r') buf[k++] = buf[i];   /* (line ends: \r\n -> \n) */
            buf[k] = 0;
            print("The server said (first "); print_num(got); print(" bytes):\n"); print(buf); print("\n");
        }
        else if (got < 0) { print("No answer: "); print(error_text(got)); print("\n"); }
    }
    net_close(h);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) { usage(); return 0; }
    if (str_eq(argv[1], "page") && argc > 2) return page(argv[2], 0) < 0;
    if (str_eq(argv[1], "flood")) {
        print("Connecting 40 times to example.com...\n");
        int ok = 0;
        for (int i = 0; i < 40; i++) {
            int r = page("example.com", 1);
            if (r == 0) ok++;
            else { print("Stopped at "); print_num(i + 1); print(": "); print(error_text(r)); print("\n"); break; }
        }
        print("Made "); print_num(ok); print(" connections.\n");
        return 0;
    }
    usage();
    return 0;
}
