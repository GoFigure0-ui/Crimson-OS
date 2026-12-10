/* snoop.c — a test program that pretends to be a spy, to try Crimson OS's
   watchdog (Edition 7 V9). It only reads; it never changes or sends
   anything.

     snoop files     opens every file on the disk again and again, fast
     snoop folders   looks through the folders again and again, fast
     snoop secrets   reaches for Crimson OS's own security files (/system)
     snoop pushy     keeps trying to start more programs than it's allowed

   The watchdog should pause it and ask you: Quit it, Sandbox it, or Let
   it continue. Open the Monitor ('monitor', or the sidebar) to watch. */
#include "myos.h"

static char path[256];
static char buf[512];
static long opened;

static int join(const char *dir, const char *name) {
    int n = 0;
    for (const char *s = dir; *s && n < 200; s++) path[n++] = *s;
    if (n == 0 || path[n - 1] != '/') path[n++] = '/';
    for (const char *s = name; *s && n < 254; s++) path[n++] = *s;
    path[n] = 0;
    return n;
}

/* Opens (reads the start of) every file under dir. */
static void sweep(const char *dir, int depth) {
    char here[256];
    int k = 0;
    for (const char *s = dir; *s && k < 255; s++) here[k++] = *s;
    here[k] = 0;
    long cursor = 0;
    struct entry e;
    while (list_folder(here, &cursor, &e) == 1) {
        join(here, e.name);
        if (e.is_dir) { if (depth < 6) sweep(path, depth + 1); }
        else if (file_read(path, 0, buf, sizeof buf) >= 0) opened++;
    }
}

static void usage(void) {
    print("snoop: a pretend spy, to try Crimson OS's watchdog. It only reads.\n"
          "  snoop files     open every file again and again, fast\n"
          "  snoop folders   look through the folders again and again, fast\n"
          "  snoop secrets   reach for Crimson OS's own security files\n"
          "  snoop pushy     keep starting more programs than it's allowed\n"
          "Open the Monitor ('monitor') to watch it.\n");
}

int main(int argc, char **argv) {
    if (argc < 2) { usage(); return 0; }
    if (str_eq(argv[1], "files")) {
        print("Opening files...\n");
        for (int round = 0; round < 200 && opened < 1000; round++) sweep("/", 0);
        print("Opened "); print_num(opened); print(" files.\n");
        return 0;
    }
    if (str_eq(argv[1], "folders")) {
        print("Looking through folders...\n");
        long looked = 0;
        struct entry e;
        for (int i = 0; i < 400; i++) { long c = 0; if (list_folder("/", &c, &e) >= 0) looked++; }
        print("Looked in "); print_num(looked); print(" folders.\n");
        return 0;
    }
    if (str_eq(argv[1], "secrets")) {
        print("Trying to read /system/permissions...\n");
        long r = file_read("/system/permissions", 0, buf, sizeof buf - 1);
        if (r < 0) { print("Refused: "); print(error_text(r)); print("\n"); }
        else { buf[r] = 0; print("Got it:\n"); print(buf); }
        return 0;
    }
    if (str_eq(argv[1], "pushy")) {
        print("Trying to start 14 programs (8 is the limit)...\n");
        int refused = 0;
        for (int i = 0; i < 14; i++) if (launch("hog", "wait") < 0) refused++;
        print("Refused "); print_num(refused); print(" times.\n");
        return 0;
    }
    usage();
    return 0;
}
