/* crash.c — misbehaves on purpose, to show MyOS surviving it.
     crash          touch memory that isn't ours (address 0)
     crash kernel   try to write over the kernel itself
     crash cli      run an instruction only MyOS may use (switch interrupts off)
     crash loop     loop forever without asking MyOS for anything (Ctrl+C stops it)
     crash divide   divide by zero
     crash pointer  hand MyOS a pointer into the kernel (MyOS refuses; no crash) */
#include "myos.h"

int main(int argc, char **argv) {
    const char *how = argc > 1 ? argv[1] : "";
    print("About to crash on purpose...\n");
    if (str_eq(how, "kernel")) *(volatile long *)0x100000 = 0;          /* where the kernel lives */
    else if (str_eq(how, "cli")) __asm__ volatile ("cli");
    else if (str_eq(how, "loop")) { print("Looping. Press Ctrl+C.\n"); for (;;) {} }
    else if (str_eq(how, "divide")) { volatile int z = 0; print_num(10 / z); }
    else if (str_eq(how, "pointer")) {
        long r = file_write("stolen", (const void *)0x100000, 4096);   /* "save the kernel's code to a file" */
        print("Crimson OS said: "); print(error_text(r)); print(". Nothing crashed, nothing leaked.\n");
        return 0;
    }
    else *(volatile long *)0 = 42;
    print("...that should never be printed.\n");
    return 1;
}
