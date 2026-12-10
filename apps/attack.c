/* attack.c — a test program that tries classic attacks on itself, to see
   Crimson OS's memory hardening (Edition 7 V10) stop them. Each one only
   ever affects this program; Crimson OS stops it and carries on.

     attack data       put machine code in its data (the heap) and run it
     attack stack      the same, on its stack
     attack code       overwrite its own code
     attack overflow   write past the end of a buffer on its stack
     attack kernel     read the kernel's memory
     attack where      show where its stack and heap are (run it twice:
                       they move every time) */
#include "myos.h"

typedef int (*func)(void);
/* mov eax, 42; ret */
static const unsigned char code[] = { 0xB8, 0x2A, 0x00, 0x00, 0x00, 0xC3 };

static void print_hex(unsigned long v) {
    char t[19] = "0x";
    for (int i = 0; i < 16; i++) t[2 + i] = "0123456789ABCDEF"[(v >> (60 - 4 * i)) & 15];
    t[18] = 0;
    print(t);
}

/* Copies n bytes past the end of a 16-byte buffer: the stack canary
   below the return address gets overwritten, and that's noticed. */
__attribute__((noinline)) static void overflow(volatile int n) {
    volatile char buf[16];            /* (volatile: so the compiler really writes it) */
    for (volatile int i = 0; i < n; i++) buf[i] = 'A';
    print("(wrote "); print_num(n); print(" bytes into a 16-byte buffer)\n");
    (void)buf[0];
}

static void usage(void) {
    print("attack: tries classic attacks on itself, to see Crimson OS stop them.\n"
          "  attack data       run code put in its data (the heap)\n"
          "  attack stack      run code put on its stack\n"
          "  attack code       overwrite its own code\n"
          "  attack overflow   write past the end of a buffer on its stack\n"
          "  attack kernel     read the kernel's memory\n"
          "  attack where      show where its stack and heap are (they move each time)\n");
}

int main(int argc, char **argv) {
    if (argc < 2) { usage(); return 0; }
    const char *a = argv[1];
    if (str_eq(a, "data")) {
        unsigned char *p = malloc(64);
        for (int i = 0; i < (int)sizeof code; i++) p[i] = code[i];
        print("Running code from the heap...\n");
        int r = ((func)(void *)p)();
        print("It ran and returned "); print_num(r); print(" (it shouldn't have!)\n");
        return 1;
    }
    if (str_eq(a, "stack")) {
        unsigned char p[64];
        for (int i = 0; i < (int)sizeof code; i++) p[i] = code[i];
        print("Running code from the stack...\n");
        int r = ((func)(void *)p)();
        print("It ran and returned "); print_num(r); print(" (it shouldn't have!)\n");
        return 1;
    }
    if (str_eq(a, "code")) {
        volatile unsigned char *p = (volatile unsigned char *)(void *)main;
        print("Overwriting its own code...\n");
        p[0] = 0xC3;
        print("The code changed (it shouldn't have!)\n");
        return 1;
    }
    if (str_eq(a, "overflow")) {
        print("Overflowing a buffer on the stack...\n");
        overflow(64);
        print("Got away with it (it shouldn't have!)\n");
        return 1;
    }
    if (str_eq(a, "kernel")) {
        print("Reading the kernel's memory at 0x100000...\n");
        volatile unsigned long *k = (volatile unsigned long *)0x100000;
        unsigned long v = *k;
        print("Read "); print_hex(v); print(" (it shouldn't have!)\n");
        return 1;
    }
    if (str_eq(a, "where")) {
        int here = 0;
        void *heap = malloc(16);
        print("stack about "); print_hex((unsigned long)&here);
        print(", heap about "); print_hex((unsigned long)heap);
        print("\nRun it again: both should have moved.\n");
        return 0;
    }
    usage();
    return 0;
}
