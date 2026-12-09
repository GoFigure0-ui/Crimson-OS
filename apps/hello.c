/* hello.c — the first MyOS program. Try: hello, or hello there MyOS */
#include "myos.h"

int main(int argc, char **argv) {
    set_color(10);
    print("Hello from a program!\n");
    set_color(0);
    print("I'm running in user mode, in memory of my own.\n");
    if (argc > 1) {
        print("You gave me ");
        print_num(argc - 1);
        print(argc == 2 ? " word:" : " words:");
        for (int i = 1; i < argc; i++) { print(" "); print(argv[i]); }
        print("\n");
    }
    print("Crimson OS has been up for ");
    print_num(uptime_ms() / 1000);
    print(" seconds.\n");
    return 0;
}
