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

## Windows (Edition 7 V3)

A program can open a window of its own on the desktop and draw in it.
It draws into a `struct picture` in its own memory (pixels are
`0xRRGGBB`), then `window_show()` puts it on screen. Clicks, drags, keys
and the close box come back as events from `wait_event()`:

```c
struct picture pic;
if (window_open(300, 200, "Hello", &pic) != 0) return 1;
fill_rect(&pic, 20, 20, 100, 60, 0xFF004D);
draw_text(&pic, 20, 100, "Hi!", 0xFFFFFF, 2);     /* 2 = twice as big */
window_show(&pic);
for (;;) {
    struct event e;
    if (!wait_event(&e, 1000)) continue;         /* nothing in the last second */
    if (e.type == EVENT_CLOSE) return 0;
    if (e.type == EVENT_MOUSE_DOWN) { /* e.x, e.y: where in the picture */ }
}
```

Once a program has a window, the terminal that started it carries on
without it. A program that opens a window belongs in `WINDOW_APPS` in the
Makefile: the sidebar then lists it under Apps instead of Programs, and
starts it without a terminal. `calendar.c` is a full example.
