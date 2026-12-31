# Crimson OS programs

Every `apps/<name>.c` here becomes a program called `<name>`. `make`
compiles it on the Mac, links it with `libmyos.c`, and bundles all programs
into `apps.bin` on the CD. In Crimson OS, type the name to run it
(`apps` lists them). Ctrl+C or the window's close box stops a program.

A program is ordinary C with no standard library: `myos.h` lists what it
can ask Crimson OS for: printing, keys, time, colours, memory (`malloc`/`free`),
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
0x8000000000), so a buggy program is stopped without harming Crimson OS.
Crimson OS checks every pointer a program hands it: one that points outside the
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

## Resizable windows, pieces and other programs (Edition 7 V4)

`window_open_resizable()` opens a window the user can resize and
maximize. It's made to fit the screen, so read the size from
`pic.width` and `pic.height`. After each resize you get `EVENT_RESIZE`
with the new size in `e.x`, `e.y`: call `window_resize(&pic, e.x, e.y)`
and draw everything again. The mouse wheel comes as `EVENT_WHEEL` (`e.key`
says how far; positive = down), and drags as `EVENT_MOUSE_MOVE` while the
button is held. `window_title()` changes the title.

`libui.c` has pieces in the Crimson OS look: `ui_button()`, a one-line
`struct text_box`, and dialogs that wait for an answer:
`ask_choice("Paint", "Save the changes?", "Save|Don't save|Cancel")`,
`ask_text()` and `tell()`. Set `ui_picture` to your picture and
`ui_redraw` to the function that draws your whole window first.

`launch("paint", "/pictures/cat.bmp")` starts another program, and
`open_terminal("edit /notes")` opens a terminal and types a command into
it. Files uses both. A program with a window has its file changes saved
to the disk straight away.

`bmp.h` reads and writes BMP pictures (`bmp_encode`, `bmp_decode`). It
saves 256-colour pictures compressed (RLE), which is usually much smaller.
`paint.c` and `files.c` are full examples.

## Text, the clipboard and the font (Edition 7 V6)

`clipboard_set(text, len)` and `clipboard_get(buf, room)` share up to
256 KB of text between all programs (`clipboard_get(0, 0)` just says how
long it is). `font_8x16()` gives the 8x16 font itself, for programs that
draw a lot of text quickly. `editor.c` uses all three: a text editor with
mouse selection, undo, find and replace.

## What programs may do (Edition 7 V8)

Crimson OS checks what programs ask for. A file call can now fail with
`-20` ("not allowed"):
- **Protected places:** `/scripts` and `/presets` hold commands that run
  by themselves, so changing them needs the user's OK. Crimson OS asks
  with its own prompt, which programs can't draw or answer. `/system`
  belongs to the kernel, and programs can never change it.
- **Terminal:** `open_terminal()` always asks first, because a terminal can
  run any command.
- **Limits:** a program can use 512 MB of memory before Crimson OS asks,
  and never gets the last 32 MB, which the kernel keeps for itself. It can
  write 256 MB to the disk before Crimson OS asks, and the disk always
  keeps 4 MB spare. A program can have at most 8 programs it started
  running at once.
- **Sandbox:** a sandboxed program (`sandbox <name>`, or started with
  `sandbox run <program>`) sees only its own folder, `/sandbox/<name>`.
  It can't list other folders. For any other file it wants to read or
  change, Crimson OS asks ("Allow once" hands it that file for this run).
  It can't read the clipboard, start programs or open terminals.

`programs`, `stop`, `sandbox`, `permissions` and `security` in the shell
show and manage all of this.

## The Monitor and the watchdog (Edition 7 V9)

The **Monitor** (sidebar, or `monitor` in the shell) is part of Crimson
OS, not a program, and nothing can stop it. It shows every running program
as a tree of who started whom, with its memory, CPU, and files opened and
written. Select one to Quit it, Sandbox it or Trust it. The Activity tab
shows the security log.

The **watchdog** pauses a program and asks you what to do (Quit it,
Sandbox it, or Let it continue) when the program:
- opens 300 files, or looks through 200 folders, within 10 seconds;
- is refused 5 times within 10 seconds;
- reaches for `/system`. Programs can't read or change `/system`, and
  don't even see it in folder listings.

Refusals, alerts and your decisions are saved in `/system/security.log`.

Two harmless test programs let you try all of this yourself:
- `hog memory`, `hog disk` and `hog programs` test the limits.
- `snoop files`, `snoop folders`, `snoop secrets` and `snoop pushy` play a
  spy for the watchdog.

## Hardened memory and safe mode (Edition 7 V10)

- A program's code is read-only, and its data, heap and stack can't be run
  as code. Self-modifying code, and code built in a buffer and jumped to,
  don't work.
- The stack and heap start at random addresses on every run.
- Programs are built with `-fstack-protector-strong`. libmyos sets a fresh
  canary before `main()` runs and stops the program if a stack overflow
  changes it.
- Every program's SHA-256 fingerprint is compiled into the kernel
  (`tools/mksigned.py`, checked by `signing.c`). A program that has changed
  since the build won't run. In safe mode, only these signed programs run.

Safe mode: hold S on the boot screen, use `reboot safe`, or choose
"Restart in safe mode" in the sidebar. In safe mode:
- the startup script doesn't run;
- `run` and `rerun` are off;
- "Always allow" is ignored, so everything is asked;
- the Monitor opens by itself.

Restart normally to leave it.

The test program `attack` tries classic attacks on itself so you can watch
them fail:
- `attack data` and `attack stack` run code they wrote into memory;
- `attack code` rewrites its own code;
- `attack overflow` overflows a stack buffer;
- `attack kernel` reads kernel memory;
- `attack where` shows where its stack and heap landed.

## The internet (Edition 8 V3)

```c
int h = net_connect("example.com", 80);          /* a handle, or a negative error */
net_send(h, "GET / HTTP/1.0\r\nHost: example.com\r\n\r\n", 37);
char buf[1024];
long n = net_recv(h, buf, sizeof buf, 5000);      /* waits up to 5 s; 0 = they closed */
net_close(h);
```

The first time a program connects, Crimson OS asks the user whether it may
use the internet. Sandboxed programs never get a connection. The watchdog
steps in at 30 connections in 10 seconds. A program's connections close
when it ends, and the Monitor shows them. Connections only go out:
nothing can connect in.

The test program `chatty` tries all of this:
- `chatty page <name>` connects and shows the start of the answer;
- `chatty flood` connects 40 times quickly, so the watchdog steps in.

## HTTPS and a small C library (Edition 8 V4)

`fetch` is now a program, and it handles https.

- **Encryption** comes from Mbed TLS 3.6.8 (Apache-2.0, in
  `third_party/mbedtls`), with Crimson OS's settings in
  `apps/tls/crimson_tls_config.h`.
- **Certificate checks** are against Mozilla's list of trusted roots
  (`third_party/certs`, built in).
- **Randomness** comes only from the CPU's hardware generator, through
  `random_bytes()`.
- **A site that can't prove who it is gets refused,** and the reason is
  shown.
- **Other programs can use HTTPS too:** add them to `TLS_APPS` in the
  Makefile so they link `apps/build/libtls.a`.

`apps/libc` is a small standard C library: `string.h`, `stdlib.h`,
`stdio.h` (`snprintf`/`printf`), `time.h`, `inttypes.h` and `assert.h`.
It's built on libmyos, so ordinary C code (like Mbed TLS) builds for
Crimson OS unchanged.

## The Browser (Edition 8 V5)

`browser` (also under "apps" in the sidebar) shows web pages in a window,
as text, with links you can click. `browser <address>` opens a page
straight away.

- **What it shows:** the page's text, its headings and its links. Pictures
  appear as their description, like `[a cat]`. Scripts don't run.
- **Adverts:** parts that are plainly marked as adverts (class or id `ad`,
  `ad-...`, `advert...` or `sponsor...`) are left out. The bottom line
  says how many were removed.
- **Safety:** the bottom line says whether a page is encrypted and who
  vouches for its certificate. Sites that can't prove who they are get
  refused, the same way `fetch` refuses them.
- **Mouse:** click a link to follow it. Pointing at a link shows where it
  goes. The wheel scrolls.
- **Keys:**
  - Arrows, Page Up, Page Down, Space, Home and End scroll.
  - Tab picks the next link, and Enter follows it.
  - Backspace goes back.
  - Ctrl+L types a new address, and Ctrl+R reloads the page.
- `file:/path/page.html` opens a page saved on the disk, for example one
  saved with `fetch <address> <file>`.

Getting pages and reading HTML live in `apps/web`, which `fetch` uses too:

- `web.c` gets pages over http or https and follows moves.
- `html.c` turns HTML into text with links.

**Accented letters:** pages arrive as UTF-8, or as Windows' Western
European encoding on older sites. They're shown in code page 437, the
PC's own character set that Crimson OS's font draws. "ñ", "é", "ü" and
"£" therefore appear as themselves. A letter the font lacks loses its
accent ("ã" becomes "a"), and anything else becomes "?".

The window manager now tells the focused window when the pointer moves
over it with no button held (`EVENT_MOUSE_MOVE` with `key` 0). That's how
the Browser lights up links.


## The Browser, grown up (Edition 8 V6)

**Tabs**
- There's no limit on how many tabs you can have. Ctrl+T opens one and Ctrl+W closes one, or use the "+" and the "x" on each tab.
- Ctrl+click on a link opens it in a new tab, which loads when you switch to it.
- When the tabs don't fit, the strip gets arrows.
- The menu's "All tabs" page lists every tab.

**Sleeping tabs**
- A tab you haven't looked at for 20 minutes lets go of its page. It's dimmed in the strip.
- Coming back to it loads the page again, at the place you'd scrolled to.
- The tab on screen never sleeps, and neither does one with a form you've typed into.
- Settings can change the time (5, 20 or 60 minutes, or never).

**Address bar**
- Clicking selects the whole address, so typing replaces it. Dragging selects part of it, and "x" clears it.
- Ctrl+A, Ctrl+C, Ctrl+X and Ctrl+V work in it, and in every program's text boxes, which now have selections.
- Anything that isn't an address is searched for. DuckDuckGo's plain version is the default; Wikipedia and Mojeek are the other choices.

**Loading**
- The bottom line shows how much of the page has arrived.
- Esc, or the X button that replaces R, stops a slow page and keeps the one you were on.
- A page that's almost all JavaScript (YouTube, say) says so, instead of coming up blank.

**Forms**
- Search boxes and buttons on pages work. Click the box, type, and press Enter.
- Hidden fields, ticked boxes and chosen options are sent along with what you typed.
- Forms are sent either way sites use: in the address (GET) or in the request itself (POST).
- Pages that send you on to another address by themselves (`<meta http-equiv="refresh">`) are followed.

**The menu (top right)**
- Saved sites (Ctrl+D); they also appear on the new-tab page.
- History, and all tabs.
- Downloads: pages saved with Ctrl+S go in `/downloads`.
- Find on page (Ctrl+F), which highlights every match.
- The home page.
- Settings: search engine, advert filter, text size, sleeping tabs and history.
- Settings, saved sites and history are kept in `/browser`.

**Safety**
- The menu's pages are the Browser's own (`about:...`).
- A web page can't open them, can't open files on this computer, and can't send a form to either.

**Kernel:** a click now carries Ctrl (`EVENT_CTRL` in the event's `key`), so programs can tell a Ctrl+click from a plain one.

## Downloading programs (Edition 8 V7)

A program that isn't on the CD comes as a `.crimson` file (`package.h`): a small header saying what it is and who it's from, the program itself, and a **signature**.

**How signing works**
- The signature is Ed25519, written for Crimson OS in `ed25519.c` and checked against Python's `cryptography` library.
- The **Crimson OS key** has two halves:
  - the public half, `keys/crimson-signing.pub`, is built into the kernel;
  - the secret half stays on the Mac at `~/.crimson/signing.key`, never in git.
- A program signed with the secret half is one you vouched for. If even one byte changes afterwards, the signature stops matching.

**Installing**
- When a link leads to a `.crimson` file, the Browser offers to download it to `/downloads` and then install it. In a terminal, `install <file>` does the same.
- Installing is the **kernel's** job, and the kernel asks you in its own window, which programs can't fake or answer:
  - **Signed with the Crimson OS key:** install it or not.
  - **Not signed** (or signed by a key Crimson OS doesn't know), choose how far to trust it:
    - **Trust it:** like Crimson OS's own programs (after an "Are you sure?").
    - **Mild sandbox:** its own folder (`/sandbox/<name>`). It asks before touching anything else, and before using the internet.
    - **Internet only:** its own folder and the internet. Nothing else, and it never asks.
    - **Strict sandbox:** its own folder and nothing else, ever. This is the default.
    - **Don't install.**
  - **Signature that doesn't match** (changed after signing): refused.
- Installed programs and your choices are kept in `/system/programs`, which only the kernel can reach.
- Each program is checked again every time it starts.
- Safe mode runs only signed programs.

**Using them**
- Programs with a window appear under "apps" in the sidebar; the others are listed under "programs".
- Shell commands:
  - `installed` lists them;
  - `trust <name> full|mild|net|strict` changes an unsigned one;
  - `uninstall <name>` removes one (and asks first).
- The Browser's menu has a **Programs** page too.

**Making your own downloadable program**
1. Put its source in `apps/dl/`.
2. Add its name to `DL_SIGNED` or `DL_UNSIGNED` in the Makefile.
3. Run `make packages`. This makes `dist/programs/*.crimson`, signing with `~/.crimson/signing.key` where asked.
4. `make serve` shares that folder for the Browser to download from:
   - `SERVE_ADDR=127.0.0.1:8080` (the default) is for QEMU, which reaches it as `http://10.0.2.2:8080`;
   - `SERVE_ADDR=192.168.64.1:8080` is for UTM's shared network.

`tools/build/crimson-sign check <file> keys/crimson-signing.pub` says whether a package is signed.

There are two examples:
- **stopwatch**, signed;
- **peek**, unsigned. It tries to look at your files, the clipboard, the internet and other programs, and says what it was allowed. It's useful for seeing the four trust levels side by side.

## The Browser shows pages as they're meant to look (Edition 8 V8)

The Browser now has a real page engine in `apps/web`. `fetch` keeps the simple text reader in `html.c`.

**The engine's parts**
- `dom.c`: the page as a tree of elements and text, read from HTML as browsers do, untidy pages included.
- `css.c`:
  - the page's own stylesheets, fetched with it, plus `<style>` and `style=""`;
  - selectors (tag, class, id, attributes, descendant, child, siblings, `:first-child` and others);
  - colours, sizes, margins, padding, borders, backgrounds and alignment;
  - custom properties with `var()`, and `@media` by width.
- `layout.c`:
  - blocks and lines of text;
  - floats (text wraps around them) and simple CSS grid;
  - tables, flex rows, lists, and inline pictures and form controls.
- `paint.c`: draws the result. Text uses Crimson's font at 1, 2 or 3 times size, in bold, italic, underlined or struck through. Pictures are scaled smoothly.
- `image.c`: PNG (with Crimson's own decompressor) and GIF are decoded by Crimson's own code, JPEG by stb_image (`third_party/stb`). Pictures load as they scroll into view, over connections that stay open between them.
- `cookies.c`: cookies, so sites can keep you signed in.
  - **Same site only:** only a page's own site gets them; adverts and trackers from other sites on the page never keep any.
  - **Private storage:** they're kept in `/private/browser`. The kernel lets only the Browser open that folder: `/private/<name>` belongs to the program called `<name>` alone.
  - **Controls:** the Cookies page in the menu lets you forget or block any site.
- `js.c` and `prelude.js`: JavaScript, with QuickJS (`third_party/quickjs`).
  - **Each page gets its own JavaScript world**, with `document` and the usual web API: events, timers, `classList`, `localStorage`, `fetch` and `XMLHttpRequest`.
  - **Network rules:** requests follow the Browser's rules. No `about:` or `file:` pages; cookies only to the page's own site; POST only to the page's own site.
  - **Limits:** a script running more than 4 seconds is stopped, and each page's world has a memory limit.
  - **Script messages:** they're on the console page (Settings, then "What scripts said").

**Settings:** colours (each site's own, or Crimson's dark ones for every site), pictures on or off, JavaScript on or off, cookies on or off.

**C library additions** (`apps/libc`), for QuickJS:
- `math.h` (`libm.c`), using the x87 maths unit, tested against the Mac's maths library;
- `ctype.h`, `fenv.h`, `setjmp.h` and `sys/time.h`.

**Faster for every program:** `malloc` now keeps blocks in size classes. The first allocator searched every block, which made big pages take half a minute to read.

**Not yet:**
- WebP and SVG pictures;
- fonts other than Crimson's own;
- absolute positioning and animations;
- module scripts;
- video;
- `localStorage` that lasts between visits.

## Pictures in their right shape, and busy pages stay responsive (Edition 8 V9)

**Pictures keep their real shape.** When a page's styles set only a picture's width (or only its height), the other side now follows the picture's own shape. Before, it was taken from the page's `width`/`height` hints, which can be wrong (CNN gives 16:9 photos square ones), and the picture was stretched. When a picture arrives with a different shape than the page said, the page is laid out again once the Browser has a moment.

**More CSS for pictures:**
- `aspect-ratio`: a box kept at a set shape (such as 16:9), and pictures filling it;
- `object-fit`: `cover` crops a picture to fill its box, and `contain` fits it inside, instead of stretching.

**Button labels stay inside their buttons.** A label too long for its button is cut to fit.

**Pages that change themselves no longer freeze the Browser.**
- **Background changes:** changes a page's own scripts make on timers are shown when the Browser is idle, no more often than four times what redoing the page costs (at most every third of a second). On a big page like CNN's, redoing the styles takes seconds, and doing it every time a timer changed something stopped the Browser listening to the keyboard.
- **Your own actions:** what you do (clicks, typing) still shows its effect at once.

**Not yet:**
- YouTube: its page is built by an app that needs web components;
- CNN's side-by-side story columns;
- icons on buttons.

## Windows programs, first steps (Edition 9 V1)

Edition 9 is about running Windows programs (64-bit `.exe` files). The plan, version by version, is in `plans/windows-exe-plan.md`.

**How a Windows program runs.**
- You run it by its name, like any program. The kernel sees it's a Windows program and checks only the fixed parts of its headers: 64-bit, a program rather than a library, a terminal program, and movable.
- The kernel then starts **winrun** (`apps/winrun`) under the `.exe`'s own name and trust. The Monitor, the sandbox, safe mode and the security log all see the `.exe`, never winrun.
- winrun lays the program out at a random place and fixes its addresses. It connects each Windows function the program uses to Crimson's own version of it, written for Crimson with no Microsoft code.
- winrun then asks the kernel, once, to lock the program's memory: code read-only and runnable, data writable, nothing both. After that its code can never change, and nothing can become runnable (from V2, data may be made writable or read-only again).
- The `.exe` is untrusted, so the complicated parsing happens in winrun, outside the kernel.

**Windows functions so far** (kernel32): `GetStdHandle`, `WriteFile`, `WriteConsoleA`, `ExitProcess`, `GetLastError` and `SetLastError`. When a program uses functions Crimson doesn't have yet, winrun lists them before starting it. The program stops with a clear message only if it actually calls one.

**Test programs on the CD:**
- `winhello` prints two lines and ends with code 3;
- `winmissing` calls a function Crimson doesn't have.

They're built on the Mac by the same x86_64-elf tools in Windows (PE) mode (`tests/win`).

**Refused, each with a reason:**
- 32-bit and ARM programs;
- DLLs and .NET programs;
- programs that can only run at one fixed address;
- windowed Windows programs (they come in a later version);
- damaged files;
- any part that is both writable and runnable.

**Security fixes for every program:**
- **The kernel no longer writes into a program's code for it.** Before, a program could ask the kernel to fill a buffer (say, by reading a file) that was really its own code, and so change it; `attack kernelwrite` shows this is now refused. The CPU's write protection for the kernel (CR0.WP) is on too, and system calls check that every page of a buffer is really there, and writable if they write to it.
- **No page is both writable and runnable.** A program whose code and data share a page isn't started. Crimson's own programs keep them apart.

**Not yet:** Windows programs from the internet or Files (V3), files (V4), windows (V5), threads, and the C runtime that ordinary Windows programs use (V2).

## Real Windows programs: the C runtime (Edition 9 V2)

**Ordinary Windows programs run.** A "hello world" built unchanged by the standard Windows compiler (MinGW-w64, with Windows' newer C runtime, UCRT) now runs. It uses `printf`, gets its arguments split the Windows way (`"two three"` is one argument), and ends with its full exit code (above 255 too). Try `hellowin one "two three"` and `wintls`.

**What winrun gained:**
- **The thread block.** Windows programs find their thread's details through the CPU's `gs:` register. Each thread now has its own, switched by the kernel with the thread (`SYS_WIN_SET_TEB`), so programs never see each other's. Two copies of `wintls` running at once each keep their own.
- **Thread-local storage.** A Windows program's own thread-local data is copied for its thread, and its thread-local start-up functions ("TLS callbacks") run before `main`. `TlsAlloc`, `TlsGetValue` and `TlsSetValue` work too.
- **The C runtime (UCRT)** (`apps/winrun/ucrt.c`):
  - start-up and ending (`_initterm`, `atexit`, `exit`);
  - arguments and environment;
  - `printf`, `snprintf`, `puts` and friends;
  - `malloc`, `calloc`, `realloc`;
  - strings and conversions.
- **Windows-style `printf`** (`apps/winrun/printf.c`): `%ld` is 32 bits, as on Windows, and `%I64d` works. Floating point is exact: it gives the same digits and rounding as Windows' own runtime, checked against 9,955 cases.
- **More kernel32:** critical sections, `Sleep`, tick counts and timers, the system time, `GetCommandLineA`, `GetModuleHandleA`, and `VirtualQuery`/`VirtualProtect`. A program may make its own data writable or read-only again (`SYS_WIN_PROTECT`), never its code, and nothing ever becomes runnable.

**Also fixed:**
- **Exit codes.** A Windows program's exit code keeps all 32 bits.
- **`Sleep(0)`.** It lets other programs run now, instead of waiting a whole tick.
- **Fast programs.** A very quick program could start before Crimson had noted which program it was, so every system call it made was refused and it crashed as "program". Programs now wait for that first.
- **The boot screen and `about`** say Edition 9.

**Building them:** the test programs `hellowin` and `wintls` (`tests/win`) are built by MinGW-w64 (`brew install mingw-w64`). Without it they're left off the CD with a note. A MinGW that uses the older msvcrt.dll is refused.

**Not yet:**
- MinGW's `_Thread_local` variables: they use a pthreads library that needs threads (V7–V8).
- Files (V4), windows (V5), and wide-character (Unicode) text.

## Windows programs from the internet (Edition 9 V3)

**Getting a .exe onto Crimson.**
- **The Browser** recognises Windows programs:
  - by a link ending in `.exe`;
  - by the type the site gives (`application/x-msdownload`, `application/vnd.microsoft.portable-executable`, `application/x-dosexec`);
  - or, for a plain "file" type, by its first bytes ("MZ").

  It offers to download the program to `/downloads`, and then to install it. The downloads page has an "(install)" link for `.exe` files too.
- **Files** shows `.exe` files as "Windows program" and `.crimson` files as "Program". Opening one installs it, and Crimson OS itself asks you. Files decides by the name, so it never has to read every file, which the watchdog would count.
- **The shell:** `install /downloads/tool.exe`.

**Installing.**
- **The kernel wraps it.** A plain `.exe` has no package header, so the kernel gives it one, marked as a Windows program (`format` in `package.h`).
- **Its name comes from the file's name:** `Hello_World.EXE` becomes `hello_world`. If Crimson already has something by that name, `-win` is added (`hellowin.exe` becomes `hellowin-win`).
- **It checks it first.** The kernel runs the same check it does before running one, so a 32-bit, ARM, DLL or .NET file is refused at once, with the reason, and the security log records it.
- **A Windows program nobody signed always runs in a sandbox.** The question offers Mild, Internet only, Strict (the default) and Don't install, with no "Trust it". `trust <name> full` refuses them too.
- **Signed ones.** `tools/crimson-sign` can now pack and sign a `.exe` as well. A signed one installs like any signed program.
- **Running it:** type its name. The kernel checks it again each time it starts, then runs it with winrun as before.

**The Monitor** says when a program is a Windows program and which sandbox you installed it in. "Let out of sandbox" now asks you first for a program you installed in a sandbox. It asks before taking the Monitor's lock, so nothing else waits on your answer.

**Uninstalling** also forgets that program's "Always allow" answers, so a different program installed later under the same name starts afresh. Its folder in `/sandbox` still stays.

**Not yet:** files (V4), windows (V5).

## Security fixes after a friend's test (Edition 9 V3.1)

A friend tested Ed8 V9 and built a working attack. A program wrote a startup script, with one "Allow?" click. At the next start, that script ran as the shell and forged a "fully trusted" entry in the installed programs list. The program then ran outside its sandbox at every start. Checking the code against the report found the same weaknesses in Ed9 V3, plus a worse route the report didn't mention: on a disk with no `/scripts` folder, a program could make `/scripts/startup` with no click at all. The analysis and plan are in `plans/security-ed9-v3.1.md`.

Two of the report's findings didn't hold:
- "The destination of a rename isn't checked": it is, and has been since Ed7 V8. The one click in the attack *was* that check.
- "A rename hangs forever": no hang was found. Most likely a question was waiting for an answer.

**The startup script.**
- **Programs can never change it**, not even with your OK. Only you can, typing at the shell or saving it in `edit`.
- **It's checked at every start.** Crimson keeps the fingerprint of the version you approved (or changed yourself) in `/system/startup.approved`. If the script is different, it isn't run: you see what it says first, and "Don't run it" is the default.
- **Your first start with V3.1:** any startup script you already have is shown once, because nothing has been approved yet.

**The shell.**
- **`/system` belongs to Crimson OS.** No shell command changes it, even when typed. Installed programs, permissions and the security log live there.
- **Commands nobody typed are "unattended".** That means the lines of a script, the startup script, a preset (also when run from the sidebar), and the command a program asks a terminal to run. They can't change `/scripts` or `/presets`, and they can't use `trust`, `install`, `uninstall`, `sandbox off`, `permissions forget`, `format` or `writesec`. Anything a script starts with `bg` stays unattended.
- **`run name` looks only in `/scripts`.** A file of the same name in the current folder can no longer stand in for your script. To run a script elsewhere, give its path: `run ./name`.
- **History:** a command a program asked for isn't added to your history, so Up and Enter can't run it again as if you'd typed it.

**Programs.**
- **No moves "into" folders.** A rename must name the exact new place: moving into a folder that exists is refused. The folder trick that made `/scripts` no longer works, and Crimson OS now makes `/system` and `/scripts` itself at start.
- **Folders don't move into or out of** `/scripts`, `/presets` or `/system`.
- **File names are plain characters only.** That rules out line breaks, which could have faked the text of a security question. Commands a program asks a terminal to run are one plain line, with no hidden second line or key codes.
- **Installed programs are checked again** every time they start:
  - the file must be the program it was installed as;
  - an unsigned Windows program is never let out of its sandbox, whatever the list says.

  Installing a new program under an old name forgets the old one's "Always allow" answers.

**The security question.**
- **No "Always allow"** for changing scripts and presets, or for a program typing into a terminal: you're asked every time. Old "Always allow" answers for these no longer count, and `permissions` doesn't list them.
- **Keys and clicks wait 0.75 s** after a question appears, so typing that was already going on can't answer it.
- **The arrow keys stop at the ends**, instead of wrapping round from Deny to Allow. Esc always means the last button, which is every question's "no".
- **The question always fits on the screen.** Its buttons can't be pushed off it.
- **The watchdog's question** now has "Sandbox it" as its last button, so Esc sandboxes the program instead of letting it continue.

**Tests:** `attack rename`, `attack startup`, `attack sneaky` and `attack ask` try these ways in and should be refused, or, for `attack ask`, show a question with only "Allow once" and "Deny".

**Not yet:** the programs list itself isn't signed with a key only the kernel holds. Programs and the shell can no longer write it, but a disk changed on another computer could. That's planned for later. Safe mode (hold S at start) skips the startup script and unsigned programs, so it's the way to look at and clean up a system you're unsure about.

## Signed trust files (Edition 9 V3.2)

Crimson OS's own trust files are now signed:
- the list of installed programs (`/system/programs/list`);
- the "Always allow" answers (`/system/permissions`);
- the approved startup script (`/system/startup.approved`).

Each has a signature next to it (`<file>.mac`, HMAC-SHA256), made with a key only this machine has. Programs and the shell already couldn't write these files (V3.1). The signature catches changes made from outside: the disk edited on another computer, or by an older Crimson OS.

**The machine key.**
- **Making it.** It's made at the first start (from the CPU's random generator) and kept in disk sector 10, before the file system starts.
- **Hiding it.** No file command or program can reach that sector, and `seccheck` and `secwrite` refuse it.
- **What it can't do.** A PC like this has no secure chip, so someone who reads the raw disk on another computer could still find the key. It stops tools that change the files, but not a determined attacker with the whole disk.

**When a file doesn't match its signature,** nothing in it adds trust:
- unsigned programs listed as fully trusted go to the mild sandbox (signed ones are checked by their own signature every start anyway);
- every "Always allow" answer is forgotten;
- the startup script is shown at the next start before it runs.

Crimson OS shows a warning at start and logs an ALERT. The files are then signed again, as they now are.

**A new key vouches for nothing older.** Wiping the key gains nothing: the start that makes a new one treats every trust file as unsigned. On your first start with V3.2, programs you'd fully trusted move to the mild sandbox, "Always allow" answers are forgotten, and the startup script is shown once. Say `trust <name> full` again for programs you trust.

## The browser: positions, flex and SVG (Edition 9 V3.3)

**Absolute and fixed positions.**
- **Leaving the flow.** Boxes with `position: absolute` or `fixed` are taken out of the page's flow. An absolute box is placed against its nearest positioned ancestor, using `top`, `right`, `bottom`, `left` and `inset`. Google's "Email or phone" label now sits on its box, and badges sit on their corners.
- **Fixed boxes stay put.** A fixed box is placed against the window and stays there while the page scrolls, drawn over the rest. Clicks on it work where it's drawn.
- **No offsets given.** An absolute box with no `top` or `left` stays where it would have been in the flow.
- **No positioned container at all.** On real pages that almost always means one Crimson didn't recognise, so the box also stays where it would have been, or is left out if nobody knows where that is, rather than covering the page.
- **Exceptions:**
  - Absolute pictures stay in the flow, as before: news sites pin their photos inside boxes of a set shape, which `aspect-ratio` and `object-fit` already handle.
  - `<html>` and `<body>` are never taken out of the flow. Sites fix `<body>` in place while a cookie banner is open, which froze the page here.

**Flex.**
- **`flex: 1` and `flex-grow`** share out the spare width.
- **Text inside a flex box** is measured as text. Before, it was squeezed to nothing and wrapped one letter per line, as in itch.io's filters and menus.
- **`white-space: nowrap`** keeps a line on one line.

**SVG pictures** (`apps/web/svg.c`, Crimson's own).
- **Inline `<svg>`** in a page is drawn like a picture at its laid-out size: icons, logos, QR codes.
- **SVG picture files** (`.svg`, and `data:image/svg+xml`, plain or base64) are drawn too.
- **What it draws:**
  - paths with every command, including curves and arcs;
  - rectangles (rounded too), circles, ellipses, lines, polylines and polygons;
  - groups with transforms;
  - `viewBox`;
  - `<use>` of symbols;
  - fill, stroke, opacity, `fill-rule` and `currentColor`.
- **Edges** are smoothed: four samples per pixel row, with exact coverage.
- **Not yet:** gradients (their first colour stands in), text, masks and filters.

**Also:**
- `<dialog>` boxes show only when opened. CNN's "Download the CNN app" boxes were showing empty.
- `visibility: hidden` now hides a box's background and border too, not just its text.
- A `max-height: 0` box (a folded-away menu or sheet) isn't shown.

**For working on the page engine:** `about:set?layoutlog=1` writes the first screen's big pieces (where, how big, which element) to `about:console` after each layout.

**Not yet:**
- CNN's front page still starts with a large empty space, though smaller than before.
- Background pictures, gradients, transforms and animations.
- On Google's sign-in page, the language menu and the Help/Privacy/Terms links aren't shown: they're placed in a way Crimson can't follow yet, so they're left out rather than drawn over the page.

## Windows programs work with files (Edition 9 V4)

**Two drives.**
- **C:** is the program's own folder, `/sandbox/<name>/c`. It comes with `C:\Windows` and `C:\Temp`. A sandboxed program may do anything there without being asked.
- **Z:** is the whole of Crimson: `Z:\home\notes` is `/home/notes`. Reaching it goes through Crimson's usual checks: a mild sandbox asks you about each file, and strict and internet-only sandboxes are refused.
- **Where it starts.** A program in a strict or internet-only sandbox starts in `C:\`. Any other starts in the folder you ran it from, shown as a `Z:` path.

**Windows names.**
- Backslashes and slashes both work, and `..` never climbs above the top of a drive.
- **Capitals don't matter on C:**, as on Windows: `C:\LINES.TXT` opens `lines.txt`. Crimson's own files keep their exact names, so on Z: type them as they are.
- **Spaces and accented letters** are allowed. Crimson stores them as `%XX` (`my%20notes.txt`), and the program sees the name as it gave it.
- `NUL`, `CON`, `CONIN$` and `CONOUT$` work like on Windows.

**What programs can now do.**
- **kernel32:**
  - `CreateFile` with every way of opening;
  - `ReadFile` and `WriteFile`, `SetFilePointer(Ex)`, `GetFileSize(Ex)`, `SetEndOfFile`;
  - `FindFirstFile`/`FindNextFile` with `*` and `?`;
  - deleting, moving and copying files, and making and removing folders;
  - `GetFileAttributes(Ex)`, `Get`/`SetCurrentDirectory`, `GetFullPathName`, `GetTempPath`/`GetTempFileName`, `GetModuleFileName`;
  - the wide (`…W`) versions of each.
- **The C library:**
  - `fopen` and its family: reading, writing, seeking, `fgets`, `fprintf`, `ungetc`;
  - the numbered files (`_open`, `_read`, ...);
  - `_stat64`, `remove`, `rename`, `_mkdir`, `_getcwd`, `perror`.
- **Text mode.** Files keep plain `\n` line ends, so Crimson's own programs read them as they are. When reading, a `\r\n` from a Windows file becomes `\n`.
- **The environment.** `PATH`, `TEMP`, `SystemRoot` and others are set. `getenv`, `_putenv` and `Get`/`SetEnvironmentVariable` share one list.
- **Typing.** A program can read lines you type, with Backspace. Ctrl+Z (or Ctrl+D) at the start of a line ends the input.
- **The console.**
  - `SetConsoleTextAttribute` colours work.
  - Text goes to the screen in the PC's own characters (code page 437), as a Windows console shows it. A program that switches to UTF-8 (`SetConsoleOutputCP(65001)`) gets its accented letters drawn properly, and so does `WriteConsoleW`.
  - Escape-sequence colours aren't supported: programs that ask are told no, and use plain text.
- **Text conversion.** `MultiByteToWideChar` and `WideCharToMultiByte` handle UTF-8 and code page 437. Narrow text counts as UTF-8.

**In the kernel.**
- **Two new requests:** writing at a place inside a file (`file_write_at`) and cutting a file short or growing it (`file_truncate`).
- **Same checks as any write:** sandbox, protected places and the disk budget.
- **Cutting short** frees the blocks past the new end and clears the rest of the last block, so growing the file again later shows zeros, never what was cut off.

**The watchdog.** Matching names without regard to capitals means looking through the folder. winrun remembers the names of the last few C: folders it looked through, and keeps those lists up to date itself. Making 200 files in a row no longer looks like rummaging through folders.

**Try it** (Windows programs on the CD, built unchanged by MinGW-w64):
- **`filewin`** runs 32 checks of the file functions in `C:\check`. `filewin big <file> <bytes>` writes a test file, and `filewin walk 200` makes 200 files and finds them all.
- **`wcwin <file>`** counts lines, words and characters. Its counts match Crimson's own `wc`.
- **`linewin`** reads lines you type, saves them to `C:\lines.txt` and reads them back.
- **`boxwin`** shows what a program can reach. Installed with the strict sandbox, it writes its C: drive freely, and Crimson's own files are out of reach.

**Not yet:** file times (every file shows when the program started), read-only and hidden marks, and two programs sharing one file safely.

## Sound (Edition 9 V5)

Crimson OS can play sound now. It uses the Intel HD Audio sound card that UTM and QEMU offer (in UTM: Sound, "Intel HD Audio").

**Try it:**
- **`sound`** says which card and codec it found.
- **`beep [Hz] [ms]`** plays a tone. `beep` alone is 880 Hz for 0.2 s.
- **`tune`** plays a short tune. `tune 440` plays one 2-second note, handy for checking.
- **`play <file.wav>`** plays a WAV file: plain PCM, 8 or 16 bits, mono or stereo, any rate. Space pauses, and Esc or q stops. Files opens `.wav` files with it.
- **`volume [0-100]`** says or sets how loud sound plays. It starts at 70 each time Crimson OS starts.
- **Windows programs** can call `Beep(Hz, ms)` (try `beepwin`).

**How it works** (`sound.c`):
- **Talking to the card.** The kernel resets the card and talks to its codec through two rings in memory (commands out, answers back). If a card doesn't answer that way, it falls back to sending one command at a time.
- **Finding the outputs.** It finds each output socket that's really there (line out, speaker, headphones) and traces a path back to a converter. At each step it picks the right input and turns the amplifiers on at 0 dB.
- **Playing.** Sound goes out as one stream at 48 kHz, 16-bit stereo. The card reads a 64 KB ring by DMA, over and over. A kernel thread keeps about 100 ms of that ring filled ahead of where the card is reading. No interrupts are needed: it looks at the card's position every tick.
- **Mixing.** The thread mixes up to four voices and the beep tone at your volume. The volume is squared, so each step sounds about as big as the last. Each program gets up to two voices. A program's samples are converted to 48 kHz as it hands them over, smoothing between samples.
- **Stopping.** When a program ends or is stopped, its sound stops with it.
- **No sound card:** `beep` uses the PC speaker, and programs are told there's no card.

**For programs** (`myos.h`):
- `sound_open(rate, channels, bits)` gives a voice.
- `sound_write` takes what fits, waiting at most 0.1 s, so a program can check for keys in between.
- `sound_finish` waits until it has played, and `sound_close` stops it now.
- `beep(Hz, ms)` plays a tone.

**Tested** by having QEMU record its sound card to a file and measuring it:
- **Pitch and length:** `beep 1000 500` came out at 1000 Hz for 0.5 s, `tune 440` at 440 Hz for 2 s, and a 44.1 kHz WAV of 660 Hz played at 660 Hz for its 1.5 s.
- **Volume:** at 30%, a beep peaks at 0.18 times its level at 70%, as the volume curve says it should.
- **Hardware:** tested on both the ICH6 and ICH9 controllers, with line-out and speaker codecs.

**Not yet:** recording (the microphone), compressed sound (MP3, Ogg), sound in web pages, and remembering the volume across restarts.

## Windows programs with windows (Edition 9 V6)

Windows programs built with windows (`-mwindows`, "Windows GUI" programs) run now too. Crimson gives each one a window: Crimson's one window per program, opened when the program shows its window.

**user32** (`apps/winrun/user32.c`):
- **Window classes** (`RegisterClass(Ex)`) and `CreateWindowEx`, which sends `WM_NCCREATE`, `WM_CREATE`, `WM_SIZE` and `WM_MOVE` as Windows does.
- **The message loop:** `GetMessage`, `PeekMessage`, `TranslateMessage`, `DispatchMessage`, `PostMessage`, `SendMessage` and `PostQuitMessage`.
- **Crimson's events as Windows messages:**
  - clicks (`WM_LBUTTONDOWN`/`UP`, and double clicks for classes that ask);
  - the pointer (`WM_MOUSEMOVE`) and the wheel (`WM_MOUSEWHEEL`);
  - keys: `WM_KEYDOWN`, then `WM_CHAR` from `TranslateMessage`, then `WM_KEYUP`. Arrows, Home, End and similar keys get their usual Windows codes.
  - resizing: `WM_SIZE`, then a repaint;
  - the close box: `WM_CLOSE`. `DefWindowProc` turns that into `WM_DESTROY`.
- **Painting:** `BeginPaint` and `EndPaint`, `InvalidateRect`, `UpdateWindow` and `WM_ERASEBKGND` with the class's background. Whatever the program draws is shown each time it goes back for its next message.
- **Timers:** `SetTimer` and `KillTimer`, with `WM_TIMER` or a timer function.
- **`MessageBox`** in Crimson's own style, with every set of buttons Windows has (OK, Yes/No/Cancel, ...). Error, warning and information boxes beep. A program can ask a question before it has a window, or without ever having one: Crimson opens a small one for it.
- **Also:** window text, `GetWindowLongPtr`/`SetWindowLongPtr` (including the window's own extra bytes), client and window rectangles, `AdjustWindowRect`, `GetSystemMetrics`, `MessageBeep`, `wsprintf`, and the rectangle helpers.

**gdi32** (`apps/winrun/gdi32.c`):
- **Drawing tools:** device contexts, pens, brushes (solid, stock and system colours) and fonts. Fonts are Crimson's 8x16, doubled or tripled for big sizes.
- **Shapes:** `Rectangle`, `Ellipse`, `Polygon`, `MoveToEx`/`LineTo`, `Polyline` and `SetPixel`/`GetPixel`.
- **Text:** `TextOut` and `ExtTextOut`, with alignment, transparent or opaque backgrounds, and accented letters. Also `DrawText` (centred, right-aligned, wrapped), `GetTextExtentPoint32` and `GetTextMetrics`.
- **Bitmaps:** memory DCs, `CreateCompatibleBitmap`, 32-bit `CreateDIBSection`, `BitBlt`/`StretchBlt`/`PatBlt` with the common raster operations, and `StretchDIBits`/`SetDIBitsToDevice` for 32-, 24- and 8-bit pictures. Together these let programs draw off-screen first, as games do.
- **Colours:** Windows keeps colours as blue-green-red. Crimson turns them around everywhere they come in, so red stays red.

**Installing:** a Windows program with windows is listed under apps in the sidebar, like Crimson's own windowed programs.

**Try it** (on the CD, built unchanged by MinGW-w64):
- **`guiwin`** shows a red rectangle, a green circle and a blue line, and a clock that ticks. Clicks are counted, typed keys appear, M asks a question, and the close box ends it.
- **`msgwin`** is just a MessageBox.

**Not yet:**
- **One window per program:** a second window, and Windows' own controls (buttons, text boxes and menus as child windows), are refused, and the program is told so.
- **Mouse:** right and middle mouse buttons aren't passed on.
- **Keys:** `GetKeyState` only knows the left mouse button.
- **Fonts:** only Crimson's 8x16 one, at whole sizes.

## Windows memory (Edition 9 V7)

Windows programs can now use memory the way Windows programs do: reserving addresses first and committing pages later, keeping several heaps, and running on a proper stack.

**In the kernel** (`process.c`):
- **More room.** Each program now has 64 GB of addresses instead of 1 GB. The heap still grows up from below, reserved memory lives in the middle, and the stack is at the top.
- **Reserved memory.** Four new system calls work on it: `SYS_VMEM_ALLOC`, `SYS_VMEM_PROTECT`, `SYS_VMEM_FREE` and `SYS_VMEM_QUERY` (`vm_alloc` and friends in libmyos).
  - A program reserves a range of addresses, on 64 KB boundaries, at a random place.
  - Then it commits pages inside it. Only committed pages use memory.
  - It can decommit pages again, or release the whole range.
  - Each program keeps up to 256 reservations.
- **Protections.** A page can be read-only, read-write or no access at all. Memory from here is **never runnable**: code comes only from the program's sealed image, so nothing a program writes can ever be run.
- **Counting memory.** The Monitor and `programs` now count committed memory too. The 512 MB question ("use more than 512 MB of memory?") covers the heap and committed memory together.
- **Giving memory back.** Pages are now really returned when a program decommits them, releases them, or shrinks its heap.
- **Stacks that grow.** A stack reservation grows a page at a time as it's used, like on Windows. Its lowest page is never given, so a runaway program stops with "it ran out of stack".
- **Clearer crash messages** for reserved memory:
  - "it wrote to memory it had made read-only";
  - "it used memory it had only reserved, not committed";
  - "it ran out of stack".

**In winrun** (`apps/winrun/memory.c`):
- **Reserved memory:** `VirtualAlloc`, `VirtualFree`, `VirtualProtect` and `VirtualQuery`, with their `...Ex` versions for the program itself. Also `GetSystemInfo` and `GetProcessMemoryInfo`, which gives the same figure the Monitor shows.
- **Heaps:** `HeapCreate`, `HeapAlloc`, `HeapReAlloc`, `HeapSize`, `HeapFree` and `HeapDestroy`, plus `GetProcessHeap` and friends.
  - Small blocks come from libmyos's malloc.
  - Blocks of 256 KB and up are reserved memory of their own, so freeing one gives the memory straight back.
  - Destroying a heap frees all its blocks.
- **The C runtime shares the process heap.** `malloc`, `free`, `realloc` and `_msize` use the same heap as `HeapAlloc`, so a program may free a block with either.
- **The old Local and Global functions** (`LocalAlloc`, `GlobalAlloc`, `GlobalLock`, ...) are there too. Crimson's blocks never move, so a handle is simply the block.
- **Its own stack.** A Windows program now runs on a stack as big as it asks for (`SizeOfStackReserve`, usually 1 or 2 MB). Only the top part is used at first, and the rest is given as needed. So big local arrays work.

**Try it:** `memwin` (on the CD) runs 50 checks. It also has modes for watching things happen:
- **`memwin hold`** reserves 1 GB and commits 64 MB, so you can watch the Monitor's figure go up and come back down.
- **`memwin limit`** asks for 600 MB at once, which brings up the 512 MB question.
- **`memwin ro`** writes to read-only memory, and is stopped.
- **`memwin deep`** calls itself forever, and runs out of stack.

**Not yet:**
- **Runnable memory:** asking for it is refused (and the program is told why once), so programs that make their own code as they run (JIT compilers) don't work.
- **Guard pages:** `PAGE_GUARD` is ignored.
- **Threads:** there's still one thread per program (threads are next).

## Threads (Edition 9 V8)

A program can now run several threads at once: Crimson's own programs and Windows programs alike.

**In the kernel** (`process.c`, `thread.c`):
- **A program is now a group of threads.** It may run up to 16 at once, all sharing its memory, name, sandbox and limits. It ends when its last thread ends, or at once when any thread calls `exit`.
- **Everything that stops a program stops all its threads:** Ctrl+C, the close box, `stop`, the Monitor's Quit, a crash, and the watchdog. The Monitor adds up the CPU time of all of a program's threads.
- **New system calls:**
  - `SYS_THREAD_CREATE`: a new thread may only start in the program's own code, never in its data, so W^X still holds.
  - `SYS_THREAD_EXIT`, `SYS_THREAD_WAIT` and `SYS_THREAD_SELF`.
  - `SYS_WAIT_ADDR` and `SYS_WAKE_ADDR`: a thread can sleep until a word in memory changes (a "futex"). All of the locks below are built on this.
- **Memory changes are safe between threads.** Each program has a lock for its memory, and page-table changes are made with interrupts off. If one thread frees memory while Crimson is still using it for another thread's system call, Crimson repairs the page instead of stopping.
- **The kernel can run 64 threads in all** (it was 32).
- **A scheduler fix.** System calls run with interrupts on, so a timer tick could cut into the scheduler at the end of one. That could leave a thread marked "running" that never ran again. This was rare before, but threads made it common: a test program hung about once in 12 runs. Interrupts are now off there, and 64 runs in a row passed.

**In libmyos:**
- `thread_new`, `thread_join`, `thread_end` and `thread_self` for threads.
- `lock_take`/`lock_give` for locks, and `wait_addr`/`wake_addr` for waiting on memory.
- `malloc` and `free` are now safe to use from several threads.

**For Windows programs** (`apps/winrun/threads.c`):
- **Threads:**
  - `CreateThread`, including `CREATE_SUSPENDED` with `ResumeThread`.
  - `ExitThread`, `GetExitCodeThread`, `GetCurrentThreadId` and `GetThreadId`.
  - `_beginthreadex` and `_beginthread`.
  - Each thread gets its own stack (it grows as it's used), its own thread block (last error, `errno` and TLS slots) and its own copy of the program's thread-local variables. Each thread's memory is given back when it ends and its handle is closed.
- **Locks:**
  - Real critical sections (`EnterCriticalSection`, which were only counters before).
  - Slim reader/writer locks (`SRWLOCK`).
  - Condition variables.
  - `InitOnceExecuteOnce`.
- **Waiting:**
  - Events, mutexes and semaphores. They can have names: creating one with a name already in use gives back the same object, with `ERROR_ALREADY_EXISTS`.
  - `WaitForSingleObject` and `WaitForMultipleObjects`, for any one or for all, with time limits.
  - `SignalObjectAndWait` and `DuplicateHandle`.
- **MinGW's thread library.** Common `libwinpthread-1.dll` functions are built in: mutexes, conditions, `pthread_once`, keys, `pthread_create` and `pthread_join`. So MinGW programs that use `__thread` variables or POSIX threads run without that DLL.
- **winrun's own tables** (handles, files, heaps) are protected by locks.

**Try it:**
- **`thrwin`** (Windows) runs 26 checks, including:
  - 4 threads counting to exactly 400,000;
  - 10,000 rounds of event ping-pong;
  - producer and consumer with semaphores;
  - each thread having its own variables;
  - 100 threads coming and going with their memory given back.
- **`thrwin many`** shows the limit of 16 threads.
- **`thrwin exit`** has a second thread end the program.
- **`thrwin forever`** runs threads that never end, to try Ctrl+C or `stop`.
- **`threadtest`** (Crimson's own) does the same kind of checks with libmyos threads. `sandbox run threadtest net` shows the sandbox applying to a second thread too.

**Not yet:**
- **One processor:** threads take turns, so a program doesn't run faster with more of them.
- **Stopping or pausing another thread:** `TerminateThread` and `SuspendThread` are refused.
- **Asynchronous I/O and thread pools:** `QueueUserAPC`, I/O completion ports and the thread-pool functions aren't there yet.

## Crashes explained, and exceptions (Edition 9 V9)

When a Windows program does something the CPU stops (touches memory that isn't there, divides by zero, ...), Windows lets the program handle it: that's how C++ exceptions and `__try`/`__except` work. Crimson now does the same.

**In the kernel** (`process.c`):
- **The program gets the first chance.** For a Windows program, a fault no longer simply ends it. The kernel saves the program's registers on its own stack, laid out exactly as Windows' `CONTEXT`, together with what happened (the Windows code, the address, and whether it was a read, a write or a run). Then it starts winrun's handler there.
- **Only the program's own registers are saved.** Nothing of the kernel's is exposed.
- **Continuing is checked.** winrun carries on with `SYS_WIN_RESUME`. The kernel checks the state first: only the program's own addresses, the program's own privileges, and floating-point settings the CPU accepts.
- **Some crashes still just end the program:**
  - a fault while the handler is still running (a handler that itself crashes);
  - a stack too full to hold the saved state;
  - running out of stack.
- **Crimson's own programs are unchanged:** they get the same messages as before.

**In winrun** (`apps/winrun/exc.c`):
- **Finding a handler, in Windows' order:**
  1. vectored handlers (`AddVectoredExceptionHandler`);
  2. the program's own functions, innermost first. Each function's unwind information (its `.pdata`/`.xdata`, which every x64 compiler writes) says how to undo it and whether it has a handler.
  3. the unhandled-exception filter (`SetUnhandledExceptionFilter`).
- **Unwinding:** `RaiseException`, `RtlCaptureContext`, `RtlLookupFunctionEntry`, `RtlVirtualUnwind`, `RtlUnwindEx`, `RtlUnwind` and `RtlRestoreContext`. Together these make MinGW's C++ exceptions work, with destructors running on the way out.
- **`__C_specific_handler`**, which programs made by MSVC and clang use for `__try`/`__except`/`__finally`.
- **Crossing winrun's own frames.** A handler that unwinds starts inside winrun's dispatcher, whose frames have no unwind information; on Windows, the dispatcher's frames do. So winrun leaves a "bridge" in the thread block whenever it runs a handler, saying where a walk should go on from.
- **Crash reports.** If nothing handles it, the report says what happened and where, for example:
  - "it tried to write to a null pointer (0x0), at hello+0x14CC. Called from +0x2EB2, +0x10DA";
  - "it divided by zero";
  - "it tried to run its data as code";
  - "a C++ exception nobody caught".
  
  A fault inside one of Crimson's own Windows functions names the nearest one. Programs with windows also get the report in a box. The program ends with the exception's code, as on Windows.
- **Also new:**
  - `FormatMessageA/W` (Windows' text for common error codes);
  - more of the C runtime that C++ programs need: `_lock_file`, `localeconv`, `mbrtowc`, `wcrtomb`, `rand_s`, `strnlen` and `wcslen`;
  - `vcruntime140.dll` is now understood as part of the C runtime, for MSVC programs.

**Try it:**
- **`excwin`** runs 18 checks:
  - null writes, bad reads, divide by zero, int3 and running data, each caught at the right instruction and carried on from;
  - `RaiseException`;
  - 100 faults in a row;
  - the unhandled-exception filter;
  - `__try`/`__except`, written in assembly as MSVC would emit it;
  - walking the stack by hand.
  
  `excwin null`, `read`, `div`, `int3`, `nx`, `raise`, `twice` and `deep` each show a crash report.
- **`throwwin`** (C++, built with g++) runs 11 checks:
  - a throw through 3 functions, with destructors run;
  - catching by type, `catch (...)`, and rethrowing;
  - 1,000 throws in a row;
  - the C++ library's own exceptions (`vector::at`);
  - a second thread throwing its own.
  
  `throwwin uncaught` shows C++'s "terminate called after throwing…".
- **In `guiwin`,** Shift+C crashes it on purpose, to show the report box.

**Not yet:**
- **Exceptions passing through winrun's code:** a C++ exception thrown inside a window procedure that Crimson's `DispatchMessage` called stops at winrun's frames.
- **Faults in a function's epilogue:** these are unwound as if they were in its body.
- **Debuggers:** there's no debugger, so a breakpoint is just reported.
- **A saved compatibility log** (the plan's idea) isn't there yet.

## A wider GUI for Windows programs (Edition 9 V10)

Windows programs can now have several windows, dialogs, and Windows' standard controls: buttons, text boxes, labels and lists. That's enough for a small Notepad, a calculator dialog or a settings window.

**In the kernel** (`process.c`, `wm.c`, `keyboard.c`):
- **Several windows per program.** A program may have up to 8 windows, by number. Number 0 is its first, as before: its threads' keys go there.
- **Extra windows** (dialogs, a second window) are real Crimson windows, with their own title, close box and taskbar entry, and their own keyboard focus. They stay until the program closes them, or ends.
- **New system calls:** `SYS_WIN_NEW`, `SYS_WIN_SIZE`, `SYS_WIN_PUT`, `SYS_WIN_RETITLE` and `SYS_WIN_CLOSE` (`window_new`, `window_put` and friends in libmyos).
- **Events say which window they came from** (`EVENT_WINDOW(e)`). For a program with one window nothing changes.
- **Modifier keys.** Both keyboard drivers now track Shift, Ctrl and Alt, and `SYS_KEY_MODS` says which are held.

**In winrun:**
- **user32 is rewritten** (`apps/winrun/user32.c`) for any number of windows:
  - top-level windows, each a Crimson window, and child windows, each drawn in its own rectangle of its top-level window's picture;
  - messages go to the window under the pointer, or to the one that captured the mouse (`SetCapture`);
  - keys go to the control with the keyboard focus (`SetFocus`, `WM_SETFOCUS`/`WM_KILLFOCUS`);
  - `EnableWindow`, `GetWindow`, `EnumChildWindows`, `MapWindowPoints` and the rest of the family;
  - text in the A and W functions is converted when a program talks to a window made the other way;
  - `GetKeyState` answers as of the key being handled, so Shift+8 is `*`.
- **gdi32:** a control draws through a "view" of its window's picture, so it can't draw outside its rectangle. Each window has its own DCs.
- **The standard controls** (`apps/winrun/controls.c`):
  - **BUTTON:** push buttons, the default button, check boxes, radio buttons that clear each other in a group, and group boxes;
  - **STATIC:** text, wrapped, left, centred or right;
  - **EDIT:** one line or many. Typing, the arrow keys, Home/End, Page Up/Down, selecting with the mouse or Shift, and cut, copy and paste through Crimson's clipboard. Also read-only, password and number-only boxes, right-aligned ones, and the usual `EM_` messages.
  - **LISTBOX:** sorted or not, picking with the mouse, the keys or a letter, scrolling with the wheel, and the usual `LB_` messages.
  
  They tell their parent what happened with `WM_COMMAND`, as on Windows, and can be subclassed.
- **Dialogs and resources** (`apps/winrun/dialog.c`):
  - **Resources:** the program's own resources (`.rsrc`): `FindResource`/`LoadResource`, and `LoadString` for string tables.
  - **Dialog templates,** both kinds (`DLGTEMPLATE` and `DLGTEMPLATEEX`), for `DialogBoxParam`, `CreateDialogParam` and their Indirect forms.
  - **The dialog keys:** `EndDialog` and `IsDialogMessage`. Tab and Shift+Tab move between controls, the arrow keys between buttons, Enter presses the default button, and Esc is Cancel.
  - **Helpers:** `GetDlgItem`, `Get/SetDlgItemText`, `Get/SetDlgItemInt`, `CheckDlgButton`, `CheckRadioButton` and their family.
- **MessageBox is a real dialog** now, in a window of its own, with every set of buttons and the default button chosen.
- **The clipboard:** `OpenClipboard`, `SetClipboardData` and `GetClipboardData` for `CF_TEXT` and `CF_UNICODETEXT`, on Crimson's own clipboard.
- **comdlg32's Open and Save As boxes** (`GetOpenFileName`, `GetSaveFileName`):
  - a folder, its folders and the files matching the program's filter, and a name;
  - the default extension added;
  - "replace it?" for Save, and "must exist" for Open.
  
  The box shows only what the program may see. In a sandbox, opening a file elsewhere asks you first, as always.

**Try it** (built unchanged by MinGW-w64):
- **`ctlwin`** has every kind of control, a second window that closes by itself, and an About box.
- **`notewin`** is a small Notepad:
  - Ctrl+S saves (Save As the first time);
  - Ctrl+O opens;
  - Ctrl+N starts again;
  - cut, copy and paste work;
  - closing with unsaved changes asks first.
- **`calcwin`** is a calculator made of a dialog from its own resource file (`calcwin.rc`). Click the buttons, or type: Shift+8 is ×, Shift+= is +, Enter is =, Esc clears.

**Not yet:**
- **Menus:** `CreateMenu`, menu bars and accelerators aren't there yet.
- **Other controls:** combo boxes, scroll bars and the common controls (comctl32: list views, tree views, toolbars) aren't there.
- **Fonts:** Crimson's 8x16 font is used for everything, whatever font a dialog asks for.
- **Window placement:** Crimson places top-level windows itself. A program asking to move or resize one is noted, but the window stays where you put it.
- **Undo** in text boxes.

## The Browser edition, V1: seeing what goes wrong (Edition 10 V1)

Edition 10 is about the Browser: faster styles, more of modern CSS, better layout, newer scripts, more kinds of picture, and in the end each tab in a sandbox of its own (the plan is in `plans/browser-plan.md`). V1 adds no new features. It adds the tools that show what to fix, and a "before" set of numbers.

**Crashes are written down** (`crash.c`):
- When a program crashes, Crimson OS adds a line to `/system/crashes.log`: when, which program, what it did and where. For example: `2026-12-12 21:18:41  crash: it touched memory that isn't its own (address 0x0000000000000000), at instruction 0x00000080000000ED`.
- Windows programs' crash messages go there too: the "Called from" list as well.
- The log is kept to 64 KB. The last 16 crashes are also kept in memory, for when there's no disk.
- **`crashes`** in the shell shows the last 20.
- Programs can add their own line once, with `crash_note()` in libmyos (`SYS_CRASH_NOTE`).

**The Browser's page report** (`about:page`, also linked from the Settings page). For the last web page opened, it shows:
- **Time:** how long the page took to arrive, to read, to run its scripts, to style and to lay out, and how many style rules it had.
- **Elements:** how many there are, and how many parts of the page are hidden and by what (`display: none`, the `hidden` attribute, a dialog that isn't open, `max-height: 0`, or a fixed box 2 pixels or less).
- **Pictures:** how many showed, and why the others couldn't, for example "a WebP picture" or "an AVIF picture".
- **Styles not understood:** how many selectors were dropped, and why. This covers:
  - selectors (`:not()`, `:hover`, `::before`...);
  - at-rules that were skipped (`@font-face`, `@keyframes`...);
  - properties that aren't known (`line-height`, `z-index`...), each counted once per rule.

**Test pages** (`tests/web/`) for what's coming. Each is a list of boxes: green when the Browser gets it right, red when it doesn't.
- **The pages:** selectors, at-rules, hiding, values, positioning, flex, grid, scripts, pictures, and `many.html`, which has 5,000 rules to time styles.
- **Generated files:** `make.py` writes `green.png`, a hand-made lossless `green.webp`, and `many.html`, so no tools are needed.
- **Serving them:** run `python3 -m http.server 8080 --bind 127.0.0.1` in `tests/web`, then open `10.0.2.2:8080` in the Browser under QEMU.

**Before** (QEMU, measured with `about:page`):

| Page | Styles | Rules | Elements | Hidden parts | Selectors dropped |
|---|---|---|---|---|---|
| Wikipedia, Cat | 1820 ms | 1228 | 13,385 | 478 | 888 of 2116 |
| `many.html` | 920 ms | 5007 | 4009 | 0 | 0 |

The test pages, before (what passes and what fails):
- **Selectors:** 5 of 18 pass: the attribute tests and `+`/`~`. These fail: `:is`, `:where`, `:not`, `:has`, `:nth-child`, `:last-of-type`, `:only-child`, `:empty`, `:checked` and the `i` flag.
- **At-rules:** 9 of 14 pass. These fail: `@layer` order, `@supports` of something unsupported, `(hover: hover)`, `not print` and lists of media queries.
- **Hiding:** a closed `<details>` and `opacity: 0` still show.
- **Values:** only `rem` and logical properties pass. These fail: `calc()`, `min()`, `max()`, `clamp()` and `inset` (with `calc(50% - 10px)` capped by `max-width`, test 2 passes only by luck).
- **Positioning:** absolute boxes pass. These fail: `z-index`, `overflow: hidden` clipping and `translate()`.
- **Flex:** 5 of 10 pass. These fail: `flex: 0 0 150px`, wrapping, stretching, `flex-basis` and columns; text overflowing with an ellipsis also fails.
- **Grid:** column sizes pass. These fail: template areas, `grid-row: span` and `grid-column: 2 / span 2`.
- **Scripts:** 10 of 14 pass. These fail: modules, `MutationObserver`, `<template>` content and `TextEncoder`.
- **Pictures:**
  - pass: PNG, SVG, `<picture>`, and `srcset` with `1x`;
  - fail: `srcset` with widths, WebP, and CSS background pictures.

## The Browser edition, V2: styles fast (Edition 10 V2)

Working out every element's style was the slowest part of opening a big page. It took 1.8 s on Wikipedia and 3.7 s on CNN. V2 makes it about ten times faster, and pages look exactly as before.

**What changed** (`apps/web/css.c`):
- **The ancestor filter.** While styles are worked out, the Browser keeps a small table of the tags, ids and classes above the current element. A rule like `.nav li > a` needs a `.nav` and an `li` above the element. If the table has never seen them, the rule isn't tried. This is the same trick real browsers use. On `many.html` it cut the rules tried from 2 million to under 10,000.
- **Custom properties are indexed.** `var(--x)` used to read through every custom property in scope, often hundreds on big sites. Now a list that many elements share gets an index the first time it is read often.
- **Properties by number.** Each declaration's property is looked up once and kept as a number. Properties the Browser doesn't understand are marked once and skipped after that.
- **Smaller savings:**
  - colour names are only looked up for words that could be colour names;
  - `var(` is only checked where a value has a "v";
  - values are copied without padding.
- **A bug fixed on the way:** the V1 report's "not understood" mark wasn't cleared when a declaration was read, so some properties could be left out of `about:page`.

**`about:page` now shows where the styles' time went:** finding the rules, putting them in order, `style=""` attributes, custom properties, applying declarations, and the rest. It also shows how many rules were tried and how many matched.

**Checked:** a test program built for the Mac works out every style on a page and takes a fingerprint of the results. The fingerprints are the same before and after each change, on `many.html` (with and without `test.css`) and on a 13,000-element page shaped like Wikipedia. In QEMU, the test pages look as they did in V1.

**Before and after** (QEMU, Styles time in `about:page`):

| Page | Rules | V1 | V2 |
|---|---|---|---|
| Wikipedia, Cat | 1228 | 1820 ms | 210 ms |
| CNN front page | 11692 | 3720 ms | 220 ms |
| GitHub repository | 10245 | 1350 ms | 120 ms |
| `many.html` | 5007 | 920 ms | 70 ms |

**Not done yet:**
- **Style sharing:** identical brothers still each get their style worked out.
- **Partial restyling:** a script's changes to the page restyle the whole page.

With styles ten times faster, both matter less. They can come back if a page shows they're needed.

## The Browser edition, V3: modern CSS (Edition 10 V3)

Pages now get the CSS written for today's browsers. Before, those rules were thrown away.

**Selectors** (`apps/web/css.c`):
- **Lists of selectors:** `:is()`, `:where()` (which counts for nothing when rules compete), and `:not()`, which can now hold a list too.
- **`:has()`**, for example `:has(> img)` or `:has(+ .x)`. It looks below the element, or at the elements after it.
- **Counting:**
  - `:nth-child(an+b of S)`, `:nth-last-child()`, `:nth-of-type()` and `:nth-last-of-type()`;
  - `:first-of-type`, `:last-of-type` and `:only-of-type`, plus `:only-child`. (`:first-of-type` used to mean "first child".)
- **The page's contents:** `:empty`, `:checked`, `:disabled`/`:enabled`, `:required`/`:optional`, `:read-only`/`:read-write`, `:placeholder-shown`, `:lang()` and `:any-link`.
- **States:** `:hover`, `:focus` and similar are understood as "not now", since nothing is hovered when a page first shows. So `:not(:hover)` matches.
- **Attributes:** the `i` flag, as in `[type="a" i]`.

**At-rules:**
- **`@layer`:** layers are ordered by when they are first named. Rules in no layer win over every layer, and for `!important` the order is reversed.
- **`@supports`:** it now actually tests the condition, with `not`, `and`, `or` and `selector()`. A property the Browser doesn't know counts as not supported. Before, every `@supports` block was applied.
- **`@media` is rewritten:**
  - lists of queries, `not` and `only`;
  - ranges like `(400px <= width <= 900px)`;
  - `hover`, `pointer`, `prefers-color-scheme` (light), `prefers-reduced-motion` (reduce: nothing moves here), `orientation`, `resolution`, `aspect-ratio` and more.

  A feature it doesn't know doesn't match.

**Hiding and values:**
- **A closed `<details>`** shows only its `<summary>`. Clicking the summary opens it, and clicking again closes it.
- **`opacity: 0`** hides an element and everything in it, keeping its space. The exception is an animated element: nothing moves here, so it would stay hidden.
- **Lengths:** `calc()`, `min()`, `max()` and `clamp()`, including mixes like `calc(50% - 10px)`, which layout now handles. Plus `dvh`/`svh`/`lvh`.
- **Logical properties** for left-to-right pages: `margin-inline`, `padding-block`, `inset-inline`, `inline-size` and the rest.

**More stylesheets:** a page can now have up to 48 linked stylesheets, 16 MB in all; before it was 16. GitHub has 16 in its `<head>`, and its header's styles are in the `<body>`, so they were never loaded. That is why GitHub showed its hidden menus.

**Speed:** more rules are kept now, so two new buckets were added:
- rules ending in an attribute test (`[data-x]`) are tried only on elements that have that attribute;
- rules ending in `:is(...)` are filed under each alternative.

**`about:page`** now lists:
- how many stylesheets were loaded, couldn't be loaded, or were left out;
- the biggest hidden parts of the page, each with the rule that hid it.

**Checked:**
- **Test pages:** every box on the selectors (26), at-rules (16) and hiding pages passes on the Mac and in QEMU. On the values page every bar passes except `inset` (layout, V4).
- **GitHub:** it now shows its compact header, the repository tabs and the file list, with the menus hidden. It used 20 stylesheets and 14,653 rules, and styles took 200 ms.

**Not done yet:**
- **CNN** is still nearly empty. Its report shows that CSS hides only header pieces, so something else keeps its news from showing, probably in layout (V4). It couldn't be compared in Chrome from this network: CNN answers "unavailable for legal reasons" there.
- **BBC** spends 18 s on its scripts (V5).
- **`::before` and `::after`** still make no boxes.
- **Styles are a little slower** than in V2 (Wikipedia 210 → 330 ms), because many more rules are kept and matched.

## The Browser edition, V4: crashes traced, flexbox, GitHub's front page (Edition 10 V4)

**Crashes, traced** (`process.c`, `apps/libmyos.c`):
- **"Called from":** when one of Crimson's own programs crashes, the kernel now also writes down where the crashing code was called from, both on screen and in the crash log. For example: `crash: it touched memory that isn't its own (address 0x0...), at instruction 0x80000000ED, called from 0x800000000A`.
  - Those are return addresses found on the program's stack, right after call instructions. With the program's build, `x86_64-elf-addr2line -e apps/build/<program> <address>` names each function.
  - (The kernel may read a program's memory only after opening SMAP's gate. The first try didn't, and hung the crash path; that's fixed.)
- **The Browser's crashes** (all of them since V1: "did something only Crimson OS may do") are one bug. `strcmp` is given a pointer that isn't an address, which is the sign of memory being used after it was freed. Which function passes it isn't known yet. It doesn't happen in QEMU here, even on a test page (`tests/web/clicks.html`) that does what captchas and menus do when clicked.
- **`browser --check-memory [address]`:** a slower mode for catching it.
  - Freed memory is filled with 0xEB and held back from reuse for a while, so using it stops the Browser at once, at the guilty line.
  - The crash log then says where it came from.
  - (`malloc_debug(1)` in libmyos turns this on for any program.)

**GitHub's front page** was blank below its header. Two causes:
- **Scripts' fade-ins.** It arrives as `style="opacity:0"`, and a script fades it in frame by frame. V3 had made `opacity: 0` hide content, so it stayed hidden.
  - **Now:** `opacity: 0` in an element's own `style=""` is taken as a script's fade-in and shown. From a stylesheet, it still hides (unless animated).
- **Grid spans.** `grid-column-end: span N` (and `auto / span N`) weren't understood, so its 12-column grid squeezed the page into one column.

**Flexbox, rewritten** (`apps/web/layout.c`):
- **Items:**
  - each starts from `flex-basis`, else `width`, else its content;
  - they grow (`flex-grow`) or shrink (`flex-shrink`) to fill each line;
  - `flex-wrap` breaks them into lines, and `order` reorders them;
  - `row-reverse` and `column-reverse` work.
- **Placing:**
  - `justify-content` (start, end, center, space-between, space-around, space-evenly);
  - `align-items` and `align-self`: stretch to the line's height, start, end or center;
  - gaps between items and lines.
- **Columns:** items are stacked, as wide as the box or placed across it, and a box with a set height shares it out by `flex-grow`.
- **The CSS:** the `flex` shorthand is now read in full (`flex: 1` is 1 1 0%, `flex: 0 0 150px`), plus `flex-flow`, `flex-basis`, `flex-shrink`, `order`, `justify-content`, `align-items` and `align-self`.
- **Text is never squeezed below its longest word,** because Crimson can't cut text off with "...". An item is never wider than its line.

**Checked in QEMU:**
- **Test pages:** all 10 flex tests pass (5 in V3), and grid test 6 now passes. The selectors, hiding and at-rules pages still pass.
- **GitHub:** the front page shows its heading and sign-up form, centred. The repository page lays out, and its title and tabs read properly.
- **No changes on other sites:** Hacker News, DuckDuckGo's HTML results and Wikipedia look as before.

**Not done yet** (on the list):
- **The Browser's crash itself:** waiting on a crash report from `--check-memory`.
- **Wikipedia's infobox:** some rows overlap (multi-line labels, edit icons), so it ends early and the text below runs under it.
- **Layout:**
  - `z-index`;
  - `overflow: hidden` clipping;
  - `translate()`;
  - grid template areas and row spans;
  - `text-overflow: ellipsis`.
- **GitHub's repository page:** the sidebar sits below the files instead of beside them, and its "Code" button is narrow.
- **CNN** (not checked here) and **BBC** (its scripts: V5).

## The Browser edition, V5: scripts (Edition 10 V5)

**The Browser's crash, found and fixed** (`apps/browser.c`):
- **The cause:** the bottom line of the window describes what's under the mouse ("A button: click it to send the form."). When a click on a button loaded a new page (DuckDuckGo's captcha does), the old page was freed but the Browser still pointed at the button, and the bottom line read it while the next page loaded.
  - It needed the mouse over a button or box at that moment, and the freed memory already reused, so it seemed random.
  - V4's crash lines found it: the report pointed straight at the bottom line's drawing code.
- **The fix:** leaving a page forgets its button, link and text box under the mouse first.
- **`--check-memory` couldn't catch this one:** freed memory filled with 0xEB made a count below zero, so the loop that would have crashed ran no times. The filler is now 0x5A, and it crashes at once.
  - It also holds back at most 64 MB now (it was 8192 blocks, whatever their size, which went past the 512 MB limit).
- `tests/web/hover-crash.html` is the test: the old Browser crashes on it with `--check-memory`, the new one doesn't.

**Scripts run after the page shows** (`apps/browser.c`, `apps/web/js.c`):
- The page is drawn first, then its scripts run one at a time between the things you do: you can scroll and click while they run.
- **Esc stops them**, even in the middle of one: the engine asks every 0.1 s.
- **A script may now run for 30 s** (it was 4). GitHub's main script takes about 8 s in QEMU, and was being cut off.
- Timers wait until the page's scripts are done, as in a browser.
- The console (about:console) says how long each slow script took, and errors show where they happened in full.

**Scripts have their own stack** (`apps/web/js.c`):
- A program's stack is 256 KB, and the script engine could use 160 KB of it: React's deep pages ran out ("stack overflow").
- Scripts now run on a stack of their own, 8 MB reserved and given a page at a time as it's used (Ed9 V7's growing stacks), through a small piece of assembly that switches stacks.

**Module scripts:**
- `<script type="module">`, `import` and `export`, `import()`, `import.meta.url`: fetched as needed, run after the classic scripts (as `defer` would).
- **Import maps** (`<script type="importmap">`): GitHub imports "react" by name.
- `nomodule` scripts are skipped (they're stand-ins for browsers without modules).

**More of the web's API** (`apps/web/prelude.js`):
- **The CSS object model:** `<style>.sheet`, `insertRule`/`deleteRule`/`cssRules`, `document.styleSheets`. CSS-in-JS libraries (styled-components on BBC) put their styles there.
  - Rules added that way are written back into the `<style>`, and when a script changes, adds or removes a `<style>` or stylesheet `<link>`, the Browser reads the page's styles again (keeping the linked sheets it already has).
- **Custom elements:** `class X extends HTMLElement`, `customElements.define`, with `connectedCallback`, `disconnectedCallback` and `attributeChangedCallback`. GitHub builds much of its page from these.
  - Element names can now be 31 letters long (they were cut at 15).
- **Shadow roots:** `attachShadow` gives a root of its own, which isn't drawn (its styles stay in it). It used to give the element itself.
- **`MutationObserver`, for real:** changes to the tree and its attributes are reported.
- **The kinds of element:** `HTMLHeadingElement`, `HTMLInputElement`, `SVGElement` and the rest, about 70. `instanceof` checks the tag; it used to be true for any node, and kinds left out were "not defined".
- **Also new:** `AbortController` and `AbortSignal` (with `timeout` and `any`), `DOMException`, `EventTarget` as a class, `structuredClone`, `crypto.getRandomValues` and `randomUUID` (from Crimson's random numbers), `Blob`, `File`, `FormData`, `MessageChannel`, `window.postMessage`, `TextEncoder`/`TextDecoder`, `<template>.content`, `URL.canParse`/`URL.parse`, `DOMRect`, `PerformanceObserver`, and the missing event kinds (`PromiseRejectionEvent` and others).
- **`el.attributes`** can be asked by name too (`attributes['id']`), as jQuery 1 does.
- **A small `Intl`** (QuickJS has none): English dates, numbers, plurals, relative times and lists.
- `<video>`/`<audio>` refuse to play (as a browser refuses autoplay), and `<canvas>` has no drawing context: sites handle both.
- **Why BBC's scripts were slow:** without `PromiseRejectionEvent`, the core-js library swapped the engine's own Promise for its slower copy.

**Memory** (`apps/libmyos.c`):
- **A leak in the memory allocator:** when it needed a fresh 1 MB piece, it threw away the rest of the old one. With blocks of 64 KB and a header (128 KB, half of it wasted), a big site lost tens of MB each visit, and after a few visits the Browser asked to use more than 512 MB. The rest of the piece is now cut into free blocks, and the style and layout pools fit in 64 KB.
- **Checked:** three GitHub visits in a row now leave 18 MB in use between pages each time (it grew about 36 MB per visit).
- **about:memory** shows where the Browser's memory is, and each page's line on about:console says how much is in use.

**Checked in QEMU:**
- **The scripts test page** (`tests/web/scripts.html`): all 28 boxes are green (in V4, 5 of its 14 were red).
- **GitHub's front page:** its scripts run to the end with no errors (React, its custom elements, modules), in about 10 s.
- **BBC News:** its scripts finish with no errors in about 3.5 s (18 s, 2 errors in V4).
- **No changes elsewhere:** the selectors, hiding, values, flex, grid and at-rules pages pass as in V4; Hacker News, Wikipedia and DuckDuckGo's HTML results look as before.
- **Esc** stops a script that loops forever (`tests/web/endless-script.html`).

**Not done yet** (on the list):
- **GitHub's big heading** wraps inside a word: the animation library measures each word with Crimson's layout.
- **DuckDuckGo's main site** is still blank: jQuery now starts, but its later scripts stop on other errors. (Its captcha page wasn't checked here: it only comes when DuckDuckGo suspects a bot.)
- **The layout work from V4's list:** Wikipedia's infobox, `z-index`, `overflow` clipping, `translate()`, grid areas, ellipsis, GitHub's repository sidebar.
- **CNN** (not checked here).

## The Browser edition, V6: pictures and controls (Edition 10 V6)

**WebP pictures, with Crimson's own decoder** (`apps/web/webp.c`, `apps/web/vp8.c`):
- **Lossless (VP8L):** prefix codes, back-references and the colour cache, then its four transforms (prediction from neighbours, colour decorrelation, green subtracted, palettes).
- **Lossy (VP8):** a key frame of the VP8 codec: the boolean decoder, intra prediction (whole macroblocks and each 4x4 block), the coefficient tokens, the inverse DCT and Walsh-Hadamard transforms, the loop filter, then YUV to RGB with smooth chroma.
- **With transparency** (VP8X with ALPH, raw or lossless-coded, filtered), and the first frame of an animated one.
- Written from the published descriptions: the lossless format's specification and RFC 6386 for VP8. VP8's big constant tables (`apps/web/vp8_tables.h`) were generated from the RFC's text by a script; where they come from, and the BSD-style licence of the RFC's reference decoder, are at the top of that file. No libwebp code.
- **Checked on the Mac against macOS's own WebP reader,** on Google's five WebP samples (lossy, lossless, lossy with alpha):
  - lossy pictures match within 1 in every channel;
  - lossless ones match exactly, apart from nearly-transparent pixels (macOS keeps them premultiplied, which loses their colour);
  - a 1024x772 photo takes 23 ms on the Mac.
- **Broken files can't crash it:** 3,600 cut-short and damaged copies, under AddressSanitizer and UBSan: no memory errors, no undefined behaviour.
- The Browser now asks sites for WebP first, as other browsers do.

**The right picture** (`apps/browser.c`):
- `srcset` with widths (`400w`) or densities (`2x`): the smallest picture at least as wide as it will be shown (from `sizes`, its media queries and lengths), as browsers choose it over `src`.
- `<picture>`: its first `<source>` whose `media` holds and whose `type` the Browser can read (PNG, JPEG, GIF, SVG, WebP).

**Background pictures** (`apps/web/css.c`, `layout.c`, `paint.c`):
- `background-image` and the `background` shorthand's `url()`, with `background-size` (`cover`, `contain`, lengths), `background-position` (keywords, percentages, lengths) and `background-repeat`, kept inside their box.
- A linked stylesheet's `url()`s are made whole from the stylesheet's own address (they're relative to it, not to the page).
- **`mask-image`:** a box's colour shows only where its mask picture is solid. Many sites draw their icons this way (Wikipedia's menu and table of contents).

**Controls as pages make them:**
- **`<button>`** is laid out from what's in it (icons, spans) and the page's CSS, like any box, with a plain grey look only when the page doesn't style it. GitHub's menu, search bar and sign-up button follow its design now.
- **Labels:** clicking anything in a `<label>` (even a picture, with the box itself hidden) ticks its checkbox or picks its radio button, as in DuckDuckGo's captcha squares ("Click to tick or untick it."). The page is styled again after each tick, for `:checked`.
- Ticking a box tells the page's scripts (`input` and `change` events).
- **Borders around pictures** are drawn now (a captcha marks a chosen square that way), and **transparent borders** take their space without being drawn.
- **`min-height`.**

**about:source** shows the page as it is now, with its scripts' changes, as HTML (that's how the captcha's squares were found).

**Checked in QEMU:**
- **The pictures test page:** all 9 boxes green (`srcset`, `<picture>`, WebP, SVG, lazy, `background-size: cover`, `mask-image`).
- **Google's WebP samples:** lossy, lossless and transparent ones all show correctly.
- **The clicks test page:** captcha-style squares turn from red to green when their pictures are clicked.
- **No changes elsewhere:** the selectors, hiding, values, flex, grid, at-rules and scripts pages pass as before; GitHub, BBC, Wikipedia and Hacker News look as before or better.

**Not done yet** (on the list):
- **Decoding pictures on a second thread** (the plan's other V6 item): they're still decoded between the things you do.
- **DuckDuckGo's real captcha:** the way it works is handled, but it didn't come up during testing, so sending one hasn't been tried.
- **GitHub's search icon** inside its button doesn't show yet.
- **From before:** GitHub's big heading, DuckDuckGo's main site, and V4's layout list.

## The Browser edition, V6.1: a crash while a page loads (Edition 10 V6.1)

**The crash** (reported from V6: "it touched memory that isn't its own (address 0x0A)", in `layout_inline_run`):
- **What happened:** while a page's script waited for something from the network (a module, or `XMLHttpRequest`), the Browser kept handling what you did. A window resize laid the page out again, but elements the script had just added had no style worked out yet, and laying them out read a style that wasn't there.
- **The fix** (`apps/browser.c`): before laying a page out again, the Browser works out the styles of any element that has none.
- **The test:** `tests/web/resize-crash.html`. Its script adds 300 elements, then waits 15 seconds on `tests/web/tools/slow.py` (a small server that answers slowly, port 8081) while the window is maximized. In QEMU, V6 crashes on it with the same address and "called from" addresses as the report; V6.1 doesn't.

## The Browser edition, V7: smoother (Edition 10 V7)

**Measured first** (about:page now says where a page's arriving time went, and how long scrolling takes):
- A scroll step took about 41 ms in QEMU: 18 ms to paint the page, 23 ms to put the window on the screen.
- Wikipedia's "Dog" page took 750 ms to arrive (1.6 MB).

**Pages come compressed** (`apps/web/web.c`):
- The Browser now asks for `gzip` or `deflate`, and unpacks what comes (with the deflate decoder PNG pictures already used).
- Wikipedia's page crosses the network as 263 KB instead of 1,589 KB, and arrives in 380 ms instead of 750 ms.
- The unpacked page has a buffer of its own (up to 24 MB), so a page can be bigger than the 4 MB a transfer may be.

**Scrolling moves what's drawn** (`apps/browser.c`):
- A scroll step moves the pixels already on the page and paints only the newly shown strip. (A page with fixed parts is drawn whole, since those stay put.)
- Steps waiting in the queue are done as one move, so a fast spin of the wheel doesn't fall behind.
- **Checked:** a page scrolled up and down in steps is identical, pixel for pixel, to the same page drawn whole.
- A step now takes about 36 ms in QEMU (it was 41): most of it is putting the window on the screen, which the kernel would have to help with.

**Pictures are decoded on a thread of their own** (`apps/browser.c`):
- The Browser fetches a picture (anything you do stops that), hands it to the decoding thread and carries on; when it's done, it's put in place if its page is still in the tab.
- The GIF decoder's tables aren't shared any more (two pictures could be decoded at once now).
- **Checked:** pictures, WebP pictures and Wikipedia's pictures all show, with `--check-memory`, while moving between pages as pictures were being decoded.

**For GitHub's newest scripts:** `Request` and a full `Headers` (the fetch API), and `Response.headers` is a real `Headers`.

**Tried and taken out:** a bigger TCP window (window scaling, the MSS option, keeping packets that came early). The first measurements were taken while the Mac was overloaded, and made the network look slow; measured again on a quiet Mac, the network card's 32-packet receive ring overflowed with the bigger window and pages got slower. Crimson's TCP (in `net.c`) is as it was.

**Not done** (moved to later):
- **Pages appearing while they arrive:** with compression, pages arrive in well under a second here; scripts and styles take longer.
- **Laying out again only what changed.**
- **Several pictures fetched at once:** fetching goes on while the previous picture is decoded, but one fetch at a time.

## The Browser edition, V8: each tab in a sandbox of its own (Edition 10 V8)

A page that crashes the Browser's page engine now takes down only its own tab, and a page that finds a hole in the engine is stuck in a strict sandbox with no files, no windows and nobody else's cookies. The design, with its measurements, is in `plans/browser-v8-design.md`.

**The kernel: tabs and messages** (`process.c`, `wm.c`):
- `SYS_TAB_START`: a program may start a copy of itself as a tab (never another program; never from a sandbox; at most 8). The tab runs at a new sandbox level, `L_TAB`.
- A tab may use only a list of system calls a page needs (`tab_may`): memory, threads, time, random numbers, the internet (as its parent may), its messages and its part of the window. Everything else is refused, including system calls added later until they're put on the list on purpose. So a tab can't read `/private/browser`, where the cookies are, although it's called "browser" too.
- Channels: a queue of messages each way (128 KB, messages up to 64 KB), in pages of their own. A message arriving wakes the other side at once; `SYS_EVENT` says `EVENT_MESSAGE`, and `EVENT_TAB_ENDED` (exited, crashed or stopped) when a tab ends.
- `SYS_TAB_LEND` lends a tab part of a window; the tab draws there with `SYS_TAB_SHOW` (clipped to that part: no more copying than before). `SYS_TAB_STOP` ends a tab, even one stuck in a loop. When a program ends, its tabs end too.
- Up to 32 programs at once (it was 16).
- **Checked:** `tabtest`, 18 checks: a message there and back takes about 60 µs; every escape tried by a tab is refused (files, cookies, starting programs, a terminal, a window, the clipboard, sound, tabs of its own, other channels); drawing stays in the part lent; crashing, stopped and exiting tabs are told apart; the 9th tab is refused; the last tab ends with its parent.

**The Browser, split** (`apps/browser.c`):
- Each tab is `browser --tab`: it loads the page, runs its scripts, decodes its pictures, lays it out and draws it (and the bottom line), and handles the mouse and keys on the page. The Browser draws the bar, the tabs and the menu, and keeps everything with files: settings, history, saved sites, cookies, downloads.
- **Each tab process is kept to one site** (www.cnn.com and news.cnn.com are both cnn.com). Pages on its site it loads itself; another site, a file, or one of the Browser's own pages starts a fresh process (about 50 ms), and so does a page moving to another site. So the Browser gives a tab only its own site's cookies, and a hacked tab can't ask for anyone else's.
- The Browser's own pages are shown by a process kept to them, and only that one may ask for the Browser's actions (settings, installing, deleting downloads). A tab may read the clipboard only just after you press Ctrl+V in it. A page's alert, confirm and prompt are shown by the Browser.
- A tab that crashes shows "This tab stopped working" (R loads it again); the Browser and your other tabs carry on. A tab that doesn't answer for 8 seconds: "This page isn't answering: Wait / Stop it".
- A sleeping tab's process ends, so its memory goes back to Crimson OS; at most 8 tabs are awake (the one you used least recently sleeps). `about:memory` shows each tab's memory: about 6 MB for a tab with nothing in it.
- For testing: `about:crashtab` and `about:hangtab` make the tab on screen crash, or stop answering.
- New test pages: `tests/web/cookies.html`, `tests/web/dialogs.html`.

**Copying faster** (`apps/libmyos.c`): `memcpy` copies 8 bytes at a time for 512 bytes and more (a window's rows: 3 MB in 0.9 ms instead of 7 ms). Small copies stay a plain loop: doing those 8 at a time too made pages arrive 2–3 times slower in QEMU (encryption and unpacking make very many small copies, and that way of copying is slow to start).

**Measured against V7** (Wikipedia's "Dog" page loaded again with Ctrl+R, then 10 wheel scrolls; V8 and V7 one after the other, twice):
- Arriving: 390 and 350 ms (V7: 470 and 390).
- A scroll step: 25 and 20 ms (V7: 34 and 31).

**Checked** (in QEMU):
- The test pages (selectors, at-rules, hiding, values, positioning, flex, grid, many rules): the page is identical, pixel for pixel, to V7's.
- GitHub, BBC News, DuckDuckGo and Hacker News look as they did in V7 (GitHub's big heading still breaks in a word, and BBC's stories start far down the page, under a stacked menu and an empty space: both as in V7, for later).
- Links, Back, Ctrl+click, another site, the menu, cookies kept across a reload, a page's confirm(), downloading a file and opening it from Downloads, the page report and its links, sleeping tabs (loaded again where they were scrolled to), 11 tabs with 8 awake, a crashed tab, a tab that stopped answering.

**Found while testing, already in V7** (for later): example.com's script makes the Browser ask to use more than 512 MB. (Fixed in V8.1.)

## The Browser edition, V8.1: an endless loop (Edition 10 V8.1)

**The bug:** a script that put an element before itself (moving the first thing on a page to the front, say) made it its own next neighbour, so anything that walked the page never ended and took memory until Crimson OS asked about it. example.com does exactly that; any page could.

**Fixed** (`apps/web/dom.c`, `js.c`, `prelude.js`):
- An element put before itself stays where it is.
- `replaceChild(x, x)` and `x.replaceWith(x)` keep the element (they took it out).
- `prepend`, `before` and `after` with several elements put them in the order given, even if some were already there.

**Added:** `performance.mark` and `measure` keep what they're given, with `clearMarks`, `clearMeasures` and `getEntries` (DuckDuckGo's script stopped without them).

**For testing:** `tests/web/moving.html` (13 boxes), and `tests/tools/qemu.py`, the tool that drives Crimson OS in QEMU.

**Checked** (in QEMU): example.com opens; all 13 boxes are green; nine older test pages are identical, pixel for pixel, to V8's.

## The Browser edition, V9: pages that come out wrong (Edition 10 V9)

V9 is about pages that opened but looked wrong or stood still. CNN's front page was the measure: tried in the VM ten times, each time followed by fixes for what it showed. The whole story, round by round, is in `plans/browser-v9-plan.md`.

**Boxes where they belong** (`apps/web/layout.c`, `css.c`):
- `box-sizing`, boxes as wide as their content, `inline-flex`, `margin: auto` and `max-width` in rows, `display: contents`, `aspect-ratio`, `line-height`, negative margins, `-webkit-line-clamp`.
- Grids: named areas, start and end lines, spans, columns sized as CSS says. A word is no longer cut into one letter a line.
- Layers (`z-index`), `overflow: hidden`, `transform: translate()`, see-through colours. Icons can be turned by quarters and mirrored.
- `::before` and `::after`, `@container`, `@property`, `min()`, `max()`, `clamp()` and `round()`; `inherit`, `unset` and `initial` for text (links written as `a { color: inherit }` were blue).
- A rule may have any number of settings (only the first 128 counted: large sites keep hundreds of variables in one).

**Scripts** (`js.c`, `prelude.js`, `third_party/quickjs`):
- Requests to other sites follow the web's rules (CORS): the other site is asked first, and a script sees only what that site allows. `PUT`, `DELETE`, `PATCH` and `HEAD` too.
- Keys and typing reach a page's scripts; `resize` events, `matchMedia`, `ResizeObserver` and `element.animate()` work. (An animation takes its time and ends; nothing moves yet.)
- A script that runs too long gets an error it can catch, so one stuck part of a page doesn't take the others with it.
- Sorting makes far fewer comparisons (899 instead of 7,096 for 900 dates already in order).

**A busy page still answers** (`apps/browser.c`):
- The page scrolls while its scripts run or are read, its styles are worked out and it's laid out. On a copy of CNN's page with 7.7 MB of scripts, the slowest turn of the wheel waited 1,460 ms before, about 50 ms now.
- When a script changes something, only what that can reach is styled again; new stylesheets are read without reading the others again.
- A new window size doesn't wait for the page's scripts, unless you clicked or typed just before it (see below). Clicks don't wait behind the mouse's earlier movements.

**Arriving** (`net.c`, `e1000.c`): 256 KB can be on its way at once (it was 32). On a line with 70 ms of delay, an 8 MB page (1.2 MB packed) takes 1.1 s instead of 6.6.

**`about:page` says what's wrong:** boxes that look wrong, with the rules that made them so; what scripts asked for and didn't get, and their last errors; when the page couldn't answer you, and what kept it.

**Checked:**
- New test pages in `tests/web` (`cors.html` needs `tests/web/tools/cors.py` running).
- Styling only what changed against styling everything: more than two million random changes to random pages, no difference.
- The saved CNN page against a real browser: 96% of its boxes have the same width (65% before).
- BBC News, DuckDuckGo and GitHub.

**Not done:**
- Pages inside pages (iframes): a later version. Until then, the dark sheet behind a pop-up whose box is an iframe is left out.
- Rows of cards that scroll sideways are wrapped into several rows; videos show their poster only.
- While a script runs, only the wheel, Esc and a new window size are heard; clicks, keys and the scroll bar wait. And what comes after a waiting click or key waits with it, the wheel and a new size too: in the last test on CNN, one turn of the wheel waited 48 s and a new window size 32 s.
- In Large text, scripts are told sizes twice as big as the window's units.

## The built-in AI uses tools (Edition 10 V10)

`do <request>` turns plain English into one action. It now has a model of its own, trained on Crimson OS's tools, instead of guessing shell commands. The plan and the measurements are in `plans/ai-plan.md`; how the models are made is in `tools/README-ai.md`.

**16 tools** (`aitools.c`, `aifind.c`, `aitoolrun.c`): finding, reading, writing, copying, renaming and deleting files, making folders and scripts, running a script, facts about the computer, opening programs, switching off, answering in words, and saying that something can't be done. `tool` lists them; `tool <name> ...` uses one by hand.

**You decide** (`aicheck.c`):
- What only looks runs straight away. Anything that changes something shows the real place and the whole text first, then asks "Do it? (y/n)". Only `y` means yes. The question waits until you've stopped typing, and after your `y` it's checked once more.
- `/system` and `/private` are closed to the AI, and it can't change `/scripts` or `/presets` (except to make a new script, which you see first).
- What it did is in the security log, without the texts.
- `do` and `tool` don't run in the background, where the question would share your keyboard.

**How good it is** (300 requests kept out of the training; before, and now):
- The right tool or command: 105, now 282. Everything right: 82, now 278.
- Offered a wrong change: 99 times, now 4. So do read the question before you press `y`.
- Another 150 requests: 143 with the right tool, 139 all right.
- All of these requests were written by an AI. Known mistake: "cancel the shutdown" offers to switch off.

**`ai <question>` is as it was:** the same general model, which often gets things wrong.

**Two models on the CD:** it's 296 MB (it was 175). Both need about 1 GB of memory; with 512 MB only `do` has its model, and `ai` says why it can't answer. With four heavy Browser tabs open on 1 GB, 304 MB were still free. The first `do` takes 7 to 9 seconds in QEMU.

**Security: paths with `..`** (`security.c`, `myfs.c`). `security_absolute` works out where a path leads, and every check on files rests on it. With two `..` in a row it took one folder away, not two, so `docs/old/../old/../../private/x` counted as a place inside `/docs`. The AI's tools could read or change closed places that way; programs' limits use the same check. It's older than this edition, so **use V10 rather than an older version**. Tabs in the Browser have no access to files, so web pages couldn't use it. Also, a folder whose path is too long to show is now refused; it was cut short, and a question could name another file than the one it deleted.

**Checked:**
- Two million random paths against a plain list of names: 0 wrong (263,981 before, 1,306 of them into closed places). The break-ins tried in Crimson OS are refused.
- `tests/ai/run.sh check`: 247 checks. The Browser's 31 sets of test pages are as in V9, and `tabtest` passes all 18.
- In QEMU with 512 MB, 1 GB and 4 GB, also from the GRUB CD, and by the user in UTM. Not on a real PC.

## The right name (Edition 10 V10.1)

The boot screen and `about` said "Edition 9" all through Edition 10. Both now take it from one place, `version.h`, **to be changed for each release**. `about` also gives the version (V10.1), mentions the built-in AI, and no longer calls Windows programs "just begun". Nothing else changed since V10.

## The Sound app (Edition 11 V1)

Edition 11 is the Desktop edition. Its plan and the user's drawings are in `plans/desktop-plan.md` and `plans/desktop-ideas`. First comes the Sound app, for setting the sound precisely.

**Opening it:** click the record beside the clock, or choose Sound in the sidebar (the program is called `mixer`, because `sound` is a command). Closing it changes nothing: the music plays on, as you set it.

- **The dial** is a speaker. Take hold of the inside and move outwards for louder; at 100% the ring and the middle have changed places. Click the number to type one. The wheel and the up and down keys work too.
- **Seven bands** (63, 160 and 400 Hz, 1, 2.5, 6.3 and 16 kHz): each slider goes from -12 to +12 dB, and a double click puts it back in the middle. The blocks beside it show how loud that band is right now.
- **R and L** are set separately with the switch at "Absolute". A click on the switch changes it to "Together": both move by the same amount.
- **The cassette** turns while something plays, with the song's name beside it. The buttons (also on the taskbar) go back, pause or play, and go to the next song.
- Your settings are kept in `/system/sound`, also after a restart. `volume <0-100>` in a terminal sets the same volume.

**`play`** can now play a whole folder (`play /songs`), pauses at once, and takes n and b for the next song and back. Back goes to the start of the song, or to the one before in its first three seconds. When a second song starts, the first one pauses. The songs still have to be `.wav`, and `play` still runs in a terminal: closing that stops the music, also when it was started with `bg` (such a terminal couldn't be closed before). File names can't have spaces in Crimson OS, so a `_` in one is shown as a space.

**Getting songs in:** the Browser and `fetch` still keep only the first 4 MB of a file. That's about 20 seconds of a CD-quality `.wav`, or 3 minutes in mono at 22,050 Hz and 8 bits. Bigger downloads and MP3 come in a later version.

**How it works** (`sound.c`): each band is a filter in whole numbers (`tools/mkeq.py` works them out while building). A new setting comes in gradually, so it doesn't click. When the bands together would be too loud, a limiter turns everything down instead of letting it crackle. The levels are only measured while a program looks at them.

**Security:**
- A program with two threads could close its sound while still writing to it; the kernel then wrote through an empty pointer. It's been there since Edition 9 V5. Now the kernel looks the sound up again after every wait. Eight can play at once (it was four).
- Only the Sound app on the CD can change the settings. Other programs can look at them, and sandboxed ones, web pages' tabs included, can't do that either.

**Checked** in QEMU, with its sound card recorded to a file and measured:
- One band at +12 dB: 12.0 dB louder, on both sides. One side at 49%: 12.4 dB quieter, as intended. A pure tone stays pure (everything else at least 100 dB below it).
- All seven bands at +12 dB at full volume: the limiter holds it at the limit.
- Three threads writing while a fourth opens and closes 277 times; a damaged settings file; a restart; safe mode.
- Two songs at once: the recording has only the second one, until the first is told to go on.
- By ear, by the user in UTM: no crackling, also while moving the sliders fast during `tune`.
- Not on a real PC.

## Crimson OS on a USB stick (Edition 11 V2)

There's now an image for USB sticks (`make usb` makes `crimson-usb.img`), started by Crimson OS's own loader. It's for PCs that start the older way ("BIOS" or "legacy"), with a 64-bit processor.

**The PC's own disks are left alone.** When Crimson OS started from a stick, the kernel refuses every read and write of the disks inside the PC, in the one place they all go through (`ata.c`). `disks` still lists them. `format yes` only erases your files in memory, and a blank disk isn't set up by itself any more. From a CD, nothing has changed.

**Your files are kept in memory**, up to 256 MB (an eighth of the free memory), and are gone when you switch off. That also goes for your settings and installed programs.

**Making the stick** erases everything on it: write `crimson-usb.img` to the whole stick, not to a partition or as a file. Don't use the ISO for this: it starts from a stick too, but if the PC shows the stick as a CD, Crimson OS uses the PC's disk. How it works is in `boot/README.md`.

**The first start on a real PC** (28 December 2026, an Intel Atom N2800 from about 2012) got to the desktop, and showed what was missing. Since then:

- **Skip the AI:** press N while it loads (it took quite a while on that PC), or Q to leave out the sound card.
- **USB devices can come and go.** They were only looked for once, at the start. Now a thread looks twice a second (devices behind a hub: once a second).
- **A mouse plugged into a keyboard** works, and so should receivers for a wireless pair: that's one USB device which is both, and Crimson OS stopped looking after the keyboard. `usb` lists what such a device says it is.
- **The desktop works without a mouse.** `keys` lists the shortcuts: Alt+Tab for the next window, Alt+Space for the menu, Alt+arrows to move the pointer, Alt+Enter to click, Alt+F4, F9 and F10 to close, minimize and maximize.
- **The start screen says what it's busy with**, because the start hung once on that PC, with the sound card switched on in the BIOS. See below for the likely cause. PCI devices are now also told not to interrupt before anything else, and finding out what's on the sound card has a time limit.

**The second try** (test 2, the same day): the mouse, the shortcuts and a start with the sound card on all worked, but nothing was heard. Since then:

- **Every sound chip is used.** A PC can have two, one for its jacks and one for HDMI; Crimson OS took the first that had any output. Now it plays on the jacks and speakers that are really there, on every chip.
- **`sound outputs`** lists them, **`sound test`** plays on each by itself (one beep on the first, two on the second), and **`sound use <number>`** picks one until the next start.
- **Starting after a restart:** the PC sometimes hung at "USB". The likely cause, not proven: until it's told to stop, the BIOS plays a PS/2 keyboard and mouse with the USB ones, behind Crimson OS's back, and USB was taken from it in an order that can freeze the PC. Now the USB 1.1 controllers come first, then the USB 2.0 one, all before anything else looks for a keyboard; and `reboot` gives USB back to the BIOS, stops every device and resets the whole PC. (So the first hang was probably this too, not the sound card's interrupt.)
- **The Intel 82574L network card**, which that PC has. In test 4 it was found but saw no cable: what talks to the cable is a chip of its own on a real card, and has to be started. `net` now says what it sees, and a cable can be plugged in at any time.

**The third try** (test 4, 30 December): the first sound on a real PC, from the green jack at the back; it had indeed been playing to the HDMI chip. Several restarts in a row worked.

**The fourth try** (test 5, the same day): `tune` plays from the green jack. The network saw no cable at first, but that was a dead wall port: on one that works, the PC got an address, reached the internet, and opened **Crimson OS's first web page on a real PC** (`http://example.com`). The firewall kept out what else is said on a real network.

**No sound over HDMI:** the HDMI sound chip is found, but the graphics chip also has to be told to send sound along with the picture, and Crimson OS has no driver for it (it uses the picture the BIOS set up).

**Not yet:** keeping files on the stick; PCs that only start with UEFI; keyboards and mice on USB 3 controllers; Wi-Fi. On processors without a built-in random number generator (RDRAND, from about 2012 on), `https` pages don't load, because Crimson OS doesn't make keys it can't trust.

**Checked** on the real PC above, as told there (test 5 is this version), and in QEMU: a stick on USB 2.0 with a USB 1.1 keyboard, on a machine like a 2010 PC with 4 and 8 GB; IDE and SATA disks that were blank or held files, byte for byte the same afterwards, also after `format yes` and `secwrite`, and when the PC shows the stick as a CD; the CD; the GRUB image on a stick; a 1024 x 768 screen.

## https without a random number generator (Edition 11 V3)

https needs secret keys that nobody can guess. Newer processors have a generator for that (RDRAND, from about 2012 on). Without one, https was off, as on the real PC of V2. Now Crimson OS makes the keys from the person at the computer (`entropy.c`).

**What you do:** move the mouse, quickly and in all directions, for about ten seconds after each start. Much of that happens by itself. If https is needed before there's enough, the Browser says what to do. `random` shows how far it is. On processors with a generator, nothing changes.

**What's counted** is only what steady motion can't explain: movements clearly outside the range of the six before, each different one only once, and keys pressed at an uneven pace (64 at most). Each counts as one bit, and 256 are needed. Drifting sticks, gadgets that go round and round and devices that type by themselves don't get there. A gadget built to look like a person would.

**Timings are mixed in, but count for nothing.** The first version did count how long the memory chips take to answer, and tested that strictly. In its review, a made-up computer without any chance in it passed the test: its regular beats together looked random. No test can tell the two apart.

**Also:**
- No weak stand-ins any more: `crypto.getRandomValues` in a page and `rand_s` in a Windows program fail when there's nothing secure to give. They used to get guessable numbers.
- A processor whose generator doesn't work is noticed at the start, and treated as one without.
- Moving the mouse on a page could bring up the watchdog, as if the Browser were attacking someone; it was seen on Wikipedia's front page. While a slow picture was on its way, every movement threw its connection away and opened another. Now moving the mouse and scrolling don't stop a picture for its first two seconds, the Browser keeps six connections instead of four, and it leaves a server that doesn't answer alone after two tries.
- The Browser keeps count of its connections, and lets pictures wait when it has opened 20 in ten seconds. So it stays under the watchdog's 30 by itself. The kernel has no exception for it: the watchdog treats all programs the same.
- The watchdog's question to a program that's in a sandbox already, like a tab, offers to stop it, not to sandbox it. At most 32 connections can be open at once instead of 16.
- The watchdog's "Quit it" ended only the thread that was caught, so a program with several threads went on. Now the whole program ends.
- The date clock was read without a lock, so two threads at once could get each other's values.

**The clock has to be right too.** A certificate is valid from one date to another. The first real PC's clock was behind, so every site was refused. Now the Browser says when only the dates don't fit, and shows the computer's date. `date` shows the date and time, and `date 2026-12-31 18:30` sets them, in the computer's own clock. Only a person can set it, not a script or a program: with the clock set back, certificates that have run out would look good again. Certificates go by UTC, so if the clock keeps local time, one that's only hours old can be refused. There's still no "continue anyway".

**Checked** in QEMU, on a processor without a generator: refused with an explanation at first; steady movements and 200 evenly typed keys added at most 10, perfect circles stopped at 197; a model of a lively hand got there, and then https pages opened. On the real PC (Intel Atom N2800), a few seconds of mouse were enough, and once its clock was set, https pages opened: Wikipedia, and the BBC's news. Moving the mouse and scrolling while they loaded brought up no warning. Four reviews; what they found is fixed.
