/* hog.c — a test program: it's greedy on purpose, to try Crimson OS's
   limits (Edition 7 V8). Harmless: it gives everything back when it ends.

     hog memory     takes memory 32 MB at a time until Crimson OS says no
                    (it asks you at 512 MB, and always keeps some for itself)
     hog disk       writes /hog.bin 8 MB at a time until it's refused
                    (Crimson OS keeps 4 MB of the disk free; asks at 256 MB),
                    then deletes it
     hog programs   tries to start 10 programs at once (the limit is 8)
     hog wait       just waits 20 seconds (what `hog programs` starts) */
#include "myos.h"

static void usage(void) {
    print("hog: a greedy test program, to try Crimson OS's limits.\n"
          "  hog memory     take memory until Crimson OS says no\n"
          "  hog disk       fill the disk until it's refused (then tidies up)\n"
          "  hog programs   try to start 10 programs at once (the limit is 8)\n");
}

int main(int argc, char **argv) {
    if (argc < 2) { usage(); return 0; }
    if (str_eq(argv[1], "wait")) { sleep_ms(20000); return 0; }
    if (str_eq(argv[1], "programs")) {
        int ok = 0, refused = 0;
        for (int i = 0; i < 10; i++) { if (launch("hog", "wait") == 0) ok++; else refused++; }
        print("Started "); print_num(ok); print(", refused "); print_num(refused); print(".\n");
        print("(They end by themselves in 20 seconds; 'programs' shows them.)\n");
        return 0;
    }
    if (str_eq(argv[1], "disk")) {
        static char chunk[8 << 20];
        long total = 0;
        print("Writing /hog.bin...\n");
        for (int i = 0; i < 128; i++) {
            long r = i == 0 ? file_write("/hog.bin", chunk, sizeof chunk) : file_append("/hog.bin", chunk, sizeof chunk);
            if (r < 0) { print("Refused after "); print_num(total >> 20); print(" MB: "); print(error_text(r)); print(".\n"); break; }
            total += sizeof chunk;
        }
        file_delete("/hog.bin");
        print("Deleted /hog.bin again.\n");
        return 0;
    }
    if (str_eq(argv[1], "memory") || str_eq(argv[1], "mem")) {
        long total = 0;
        print("Taking memory...\n");
        for (;;) {
            char *p = malloc(32L << 20);
            if (!p) break;
            p[0] = 1;
            total += 32;
        }
        print("Crimson OS said no after "); print_num(total); print(" MB. (All given back now.)\n");
        return 0;
    }
    usage();
    return 0;
}
