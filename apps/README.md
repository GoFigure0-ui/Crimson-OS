# MyOS programs

Every `apps/<name>.c` here becomes a program called `<name>`. `make`
compiles it on the Mac, links it with `libmyos.c`, and bundles all programs
into `apps.bin` on the CD. In MyOS, type the name to run it
(`apps` lists them). Ctrl+C or the window's close box stops a program.

A program is ordinary C with no standard library: `myos.h` lists what it
can ask MyOS for: printing, keys, time, colours, memory (`malloc`/`free`),
and files and folders (read, write, append, list, delete, rename, make
folders). File functions return a negative number on failure, which
`error_text()` explains. For example:

```c
#include "myos.h"

int main(int argc, char **argv) {
    print("Hello, ");
    print(argc > 1 ? argv[1] : "world");
    print("!\n");
    return 0;
}
```

Programs run in user mode in memory of their own (1 GiB from
0x8000000000), so a buggy program is stopped without harming MyOS.
MyOS checks every pointer a program hands it: one that points outside the
program's own memory is refused (try `crash pointer`). How it works: `process.c` (loading, page tables, system calls),
`apps/libmyos.c` (the program's side of the system calls).
