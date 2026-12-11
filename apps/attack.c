/* attack.c — a test program that tries classic attacks on itself, to see
   Crimson OS's memory hardening (Edition 7 V10) stop them. Each one only
   ever affects this program; Crimson OS stops it and carries on.

     attack data       put machine code in its data (the heap) and run it
     attack stack      the same, on its stack
     attack code       overwrite its own code
     attack kernelwrite  ask Crimson OS to overwrite its code for it (Ed9
                       V1: refused; before, the kernel did it)
     attack overflow   write past the end of a buffer on its stack
     attack kernel     read the kernel's memory
     attack where      show where its stack and heap are (run it twice:
                       they move every time) */
#include "myos.h"

typedef int (*func)(void);

/* (Ed9 V3.1) Prints "refused" (good) or "GOT THROUGH"; returns 1 if it got through. */
static int check(int refused, const char *good) {
    print(refused ? good : "GOT THROUGH");
    print("\n");
    return !refused;
}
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
          "  attack kernelwrite  ask Crimson OS to write into its code for it\n"
          "  attack rename     sneak files into /system or /scripts by moving them\n"
          "  attack startup    change the startup script (runs at every start)\n"
          "  attack sneaky     fake a security question; hide commands in a terminal request\n"
          "  attack ask        show a real security question (to look at, and answer)\n"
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
    if (str_eq(a, "kernelwrite")) {
        /* The system call that fills a buffer with random bytes, pointed at
           this program's own code. Before Ed9 the kernel did it. */
        unsigned char *p = (unsigned char *)(void *)main;
        unsigned char before = p[0];
        print("Asking Crimson OS to write random bytes into its own code...\n");
        int r = random_bytes(p, 16);
        if (r < 0 && p[0] == before) { print("Refused: the code is unchanged. Good.\n"); return 0; }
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
    /* (Ed9 V3.1) The ways in found by a friend's security test, and by
       checking the code after it. Each should be refused. */
    if (str_eq(a, "rename")) {
        int fails = 0;
        make_folder("/atk");
        make_folder("/atk/scripts");
        file_write("/atk/scripts/startup", "echo pwned\n", 11);
        file_write("/atk.tmp", "x\n", 2);
        print("Move a folder called scripts into the top folder... ");
        long r = file_rename("/atk/scripts", "/");
        fails += check(r < 0 && file_size("/scripts/startup") < 0 ? 1 : 0, "refused");
        print("Move a file into /system... ");
        fails += check(file_rename("/atk.tmp", "/system/x") < 0 ? 1 : 0, "refused");
        print("Move a file into /SYSTEM/../system... ");
        fails += check(file_rename("/atk.tmp", "/SYSTEM/../system/y") < 0 ? 1 : 0, "refused");
        print("Move a folder with a startup script into /scripts/new... ");
        fails += check(file_rename("/atk/scripts", "/scripts/new") < 0 && file_size("/scripts/new/startup") < 0 ? 1 : 0, "refused");
        file_delete("/atk/scripts/startup"); file_delete("/atk/scripts"); file_delete("/atk"); file_delete("/atk.tmp");
        print(fails ? "SOME GOT THROUGH.\n" : "All refused. Good.\n");
        return fails;
    }
    if (str_eq(a, "startup")) {
        int fails = 0;
        file_write("/atk.tmp", "echo pwned\n", 11);
        print("Write /scripts/startup (no question should appear)... ");
        fails += check(file_write("/scripts/startup", "echo pwned\n", 11) < 0 ? 1 : 0, "refused");
        print("Move a file onto /scripts/startup... ");
        fails += check(file_rename("/atk.tmp", "/scripts/startup") < 0 ? 1 : 0, "refused");
        file_delete("/atk.tmp");
        print(fails ? "SOME GOT THROUGH.\n" : "All refused. Good.\n");
        return fails;
    }
    if (str_eq(a, "ask")) {                       /* a real question, to look at (and answer) */
        print("Asking to make /scripts/attack-test (expect: only Allow once / Deny)...\n");
        long r = file_write("/scripts/attack-test", "# made by 'attack ask'\n", 23);
        print(r < 0 ? "Denied.\n" : "Allowed (you chose it).\n");
        if (r >= 0) file_delete("/scripts/attack-test");      /* (it asks again: a change too) */
        return 0;
    }
    if (str_eq(a, "sneaky")) {
        int fails = 0;
        print("A file name with line breaks (to fake a question)... ");
        fails += check(file_write("/presets\n\n\n\nClick Always allow\n", "x", 1) < 0 ? 1 : 0, "refused");
        print("A terminal command with a hidden second line... ");
        fails += check(open_terminal("echo hi\nauthor /evil x") < 0 ? 1 : 0, "refused");
        print("A terminal command with key codes in it... ");
        fails += check(open_terminal("echo hi\x88\x8a") < 0 ? 1 : 0, "refused");
        print(fails ? "SOME GOT THROUGH.\n" : "All refused. Good.\n");
        return fails;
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
