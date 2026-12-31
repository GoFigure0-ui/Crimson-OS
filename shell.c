/* shell.c — reads a line of input, splits it into a command name and its
   arguments, and looks the name up in a table of commands.
   To add a command: write a cmd_ function and add a row to `commands`. */

#include "memcmds.h"
#include "crash.h"
#include "pci.h"
#include "ehci.h"
#include "pcicmds.h"
#include "usbcmds.h"
#include "hotkeys.h"
#include "entropy.h"
#include "rtc.h"
#include "diskcmds.h"
#include "fscmds.h"
#include "memmap.h"
#include <stdint.h>
#include <stddef.h>
#include "shell.h"
#include "console.h"
#include "keyboard.h"
#include "timer.h"
#include "string.h"
#include "io.h"
#include "lineedit.h"
#include "fs.h"
#include "acpi.h"
#include "editor.h"
#include "security.h"
#include "monitor.h"
#include "net.h"
#include "gfx.h"
#include "mouse.h"
#include "thread.h"
#include "heap.h"
#include "wm.h"
#include "aicmds.h"
#include "aitools.h"
#include "scripts.h"
#include "process.h"
#include "programs.h"
#include "soundcmds.h"
#include "version.h"
#include <stdbool.h>

/* ---------- Small parsing helpers ---------- */
static const char *skip_spaces(const char *s) {
    while (*s == ' ') s++;
    return s;
}

/* Parses a decimal number; returns -1 if the text isn't one. */
static int32_t parse_uint(const char *s) {
    if (*s < '0' || *s > '9') return -1;
    int32_t n = 0;
    while (*s >= '0' && *s <= '9') {
        n = n * 10 + (*s - '0');
        if (n > 100000) return -1;  /* keep it sane */
        s++;
    }
    return (*s == '\0' || *s == ' ') ? n : -1;
}

static void print_2digits(uint32_t n) {
    if (n < 10) kputc('0');
    kprint_dec(n);
}

/* ---------- Commands ---------- */
static void cmd_help(const char *args);

   static void cmd_mem(const char *args) {
       (void)args;
       memmap_print();
   }

static void cmd_history(const char *args) {
    (void)args;
    if (history_newest() == 0) { kprint("(no commands yet)\n"); return; }
    /* Oldest first. The numbers stay the same all session: 'rerun 12'
       always means command 12. */
    for (size_t n = history_oldest(); n <= history_newest(); n++) {
        for (size_t w = n; w < 10000; w *= 10) kputc(' ');
        kprint_dec((uint32_t)n);
        kprint("  ");
        kprint(history_get(n));
        kputc('\n');
    }
}

static void cmd_rerun(const char *args);

static void cmd_clear(const char *args) {
    (void)args;
    console_clear();
}

static void cmd_echo(const char *args) {
    kprint(args);
    kputc('\n');
}

static void cmd_teller(const char*args) {
	kprint("This is definetely tuff!\n");
}

static void cmd_uptime(const char *args) {
    (void)args;
    uint32_t t = timer_ticks();
    uint32_t secs = t / TIMER_HZ;
    kprint("Up for ");
    kprint_dec(secs / 3600);     kputc(':');
    print_2digits((secs / 60) % 60); kputc(':');
    print_2digits(secs % 60);
    kprint("  (");
    kprint_dec(t);
    kprint(" ticks)\n");
}

static void cmd_sleep(const char *args) {
    int32_t secs = parse_uint(args);
    if (secs < 0 || secs > 3600) { kprint("usage: sleep <seconds>   (0 to 3600)\n"); return; }
    timer_sleep_ms((uint32_t)secs * 1000);
    kprint("Done.\n");
}

static void cmd_color(const char *args) {
    char c = args[0];
    int value = -1;
    if (c >= '0' && c <= '9') value = c - '0';
    else if (c >= 'a' && c <= 'f') value = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') value = c - 'A' + 10;
    if (value < 1 || args[1] != '\0') {
        kprint("usage: color <1-9 or a-f>   e.g. color a = light green, color f = white\n");
        return;
    }
    console_set_color((uint8_t)value);  /* black background, chosen foreground */
    kprint("Color changed.\n");
}

static void cmd_panic(const char *args) {
    (void)args;
    kprint("Shooting myself in the foot (Dividing by 0)...\n");
        /* Written in assembly on purpose: in C, GCC turns 1/x into a comparison
       with no divide instruction at all, so no exception ever happens. */
    uint32_t eax = 1, edx = 0, zero = 0;
    __asm__ volatile ("divl %2" : "+a"(eax), "+d"(edx) : "c"(zero));  /* divisor in ecx */
    kprint("If you can read this, the kernel failed to commit suicide.\n");
    /* Bars, straight bars */
}

/* Writes any unsaved changes, saying so if that fails. */
static void save_files(void) {
    enum fs_result r = fs_sync();
    if (r != FS_OK && r != FS_ERR_NOT_READY) {
        console_set_color(0x0E);
        kprint("Warning: couldn't save files to the disk: ");
        kprint(fs_error_string(r));
        kputc('\n');
        console_set_color(0x0F);
    }
}

static void cmd_shutdown(const char *args) {
    if (strcmp(args, "now") != 0) {
        kprint("Type 'shutdown now' to save everything and switch off.\n");
        return;
    }
    kprint("Saving files...\n");
    save_files();
    kprint("Switching off.\n");
    acpi_power_off();
    /* Only reached if nothing could switch the machine off. */
    console_set_color(0x0A);
    kprint("Couldn't switch off by myself, but it's now safe to turn off the computer.\n");
    __asm__ volatile ("cli");
    for (;;) __asm__ volatile ("hlt");
}

static void cmd_reboot(const char *args) {
    while (*args == ' ') args++;
    if (strcmp(args, "safe") == 0 && memmap_from_usb()) {     /* (Ed11 V2) nothing would remember it */
        kprint("From a USB stick: type 'reboot', then hold S while Crimson OS starts.\n");
        return;
    }
    if (strcmp(args, "safe") == 0) { security_request_safe(); kprint("The next start will be in safe mode.\n"); }
    else if (*args) { kprint("usage: reboot   or   reboot safe\n"); return; }
    save_files();
    kprint("Rebooting...\n");
    __asm__ volatile ("cli");

    /* (Ed11 V2) This order: on a real PC the keyboard controller may reset only the CPU, and the next
       start then finds the USB and sound controllers still at work.
       1. No device goes on using memory; then the chipset's reset register (port 0xCF9), found on
          most PCs: everything starts afresh. */
    ehci_give_back();
    pci_all_quiet();
    outb(0xCF9, 0x02);
    for (volatile int i = 0; i < 100000; i++) { }
    outb(0xCF9, 0x06);                /* "full reset", now */
    for (volatile int i = 0; i < 50000000; i++) { }

    /* 2. Ask the keyboard controller to pulse the CPU reset line, if there
          is one (reads of 0xFF mean nothing is there). Wait for it to be
          ready, but not forever. */
    if (inb(0x64) != 0xFF) {
        for (int i = 0; i < 100000 && (inb(0x64) & 0x02); i++) { }
        outb(0x64, 0xFE);
        for (volatile int i = 0; i < 1000000; i++) { }  /* give it a moment */
    }

    /* 3. Last resort: load an empty IDT and cause an interrupt. The CPU
          can't find any handler, not even for the resulting double fault,
          and gives up with a "triple fault", which resets the machine. */
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) no_idt = { 0, 0 };
    __asm__ volatile ("lidt %0; int3" : : "m"(no_idt));
    for (;;) __asm__ volatile ("hlt");
}

static void cmd_mouse(const char *args) {
    (void)args;
    if (!mouse_present()) {
        kprint("No mouse found. In UTM, turn on USB support (the pointer is a USB tablet),\n");
        kprint("or leave 'Force PS/2 controller' on for a PS/2 mouse.\n");
        return;
    }
    int x, y; uint8_t b;
    mouse_get(&x, &y, &b);
    kprint(mouse_kind());
    kprint(": pointer at "); kprint_dec((uint32_t)x); kprint(", "); kprint_dec((uint32_t)y);
    kprint("  buttons:");
    if (!b) kprint(" none");
    if (b & MOUSE_LEFT)   kprint(" left");
    if (b & MOUSE_MIDDLE) kprint(" middle");
    if (b & MOUSE_RIGHT)  kprint(" right");
    kprint("  clicks so far: "); kprint_dec(mouse_clicks());
    kprint("\nThe scroll wheel scrolls the terminal.\n");
}

/* ---------- Multitasking ---------- */
static void run_line(const char *line);

/* A background command: runs the line in its own thread, saves whatever
   it changed, says it's finished, and the thread ends. */
struct bg_job { char line[LINE_MAX]; };

/* The threads running 'bg' commands. They share the window's keyboard with
   the prompt, so what they run mustn't read keys (the AI's questions). */
static volatile int bg_ids[THREAD_MAX];
bool shell_in_background(void) {
    int id = thread_id();
    for (int i = 0; i < THREAD_MAX; i++) if (bg_ids[i] == id) return true;
    return false;
}

static void bg_thread(void *arg) {
    struct bg_job *job = arg;
    uint64_t f = irq_save();
    for (int i = 0; i < THREAD_MAX; i++)            /* a free place, or one of a job that was stopped */
        if (!bg_ids[i] || !thread_alive(bg_ids[i])) { bg_ids[i] = thread_id(); break; }
    irq_restore(f);
    run_line(job->line);
    if (fs_has_changes()) fs_sync();
    kprint("[");
    kprint_dec((uint32_t)thread_id());
    kprint("] done: ");
    kprint(job->line);
    kputc('\n');
    kfree(job);
}

static void cmd_bg(const char *args) {
    if (!*args) { kprint("usage: bg <command>   e.g. 'bg fstest', then keep typing\n"); return; }
    /* The editor needs the keyboard and the screen to itself. */
    if (strncmp(args, "edit", 4) == 0 || strncmp(args, "bg", 2) == 0 || strncmp(args, "rerun", 5) == 0 ||
        strncmp(args, "do ", 3) == 0 || strncmp(args, "tool ", 5) == 0) {      /* these may ask you something */
        kprint("That one can't run in the background.\n");
        return;
    }
    struct bg_job *job = kmalloc(sizeof *job);
    if (!job) { kprint("Out of memory.\n"); return; }
    size_t n = strlen(args);
    if (n >= LINE_MAX) n = LINE_MAX - 1;
    memcpy(job->line, args, n);
    job->line[n] = '\0';
    int id = thread_create(job->line, bg_thread, job);
    if (id < 0) { kfree(job); kprint("Couldn't start it: too many threads, or out of memory.\n"); return; }
    kprint("["); kprint_dec((uint32_t)id); kprint("] started: "); kprint(job->line); kputc('\n');
}

static void print_seconds(uint32_t ticks) {   /* e.g. 12.3 s */
    kprint_dec(ticks / TIMER_HZ);
    kputc('.');
    kprint_dec((ticks % TIMER_HZ) * 10 / TIMER_HZ);
    kprint(" s");
}

static void cmd_threads(const char *args) {
    (void)args;
    static const char *const states[] = { "free", "ready", "running", "sleeping", "waiting", "ending" };
    struct thread_info list[THREAD_MAX];
    size_t n = thread_list(list, THREAD_MAX);
    uint32_t now = timer_ticks();
    kprint("  ID  STATE      CPU TIME   NAME\n");
    for (size_t i = 0; i < n; i++) {
        kprint("  ");
        if (list[i].id < 10) kputc(' ');
        kprint_dec((uint32_t)list[i].id);
        kprint("  ");
        const char *st = states[list[i].state];
        kprint(st);
        for (size_t k = strlen(st); k < 11; k++) kputc(' ');
        size_t tl = 0;                             /* digits, to right-align the CPU time */
        uint32_t secs = list[i].cpu_ticks / TIMER_HZ;
        do { tl++; secs /= 10; } while (secs);
        for (size_t k = tl; k < 4; k++) kputc(' ');
        print_seconds(list[i].cpu_ticks);
        kprint("   ");
        kprint(list[i].name);
        if (strcmp(list[i].name, "idle") == 0 && now > 0) {
            kprint("  (CPU resting "); kprint_dec(list[i].cpu_ticks * 100 / now); kprint("% of the time)");
        }
        kputc('\n');
    }
}

static void cmd_kill(const char *args) {
    uint32_t id = 0;
    const char *p = args;
    while (*p >= '0' && *p <= '9') id = id * 10 + (uint32_t)(*p++ - '0');
    if (p == args || *p) { kprint("usage: kill <id>   (see 'threads')\n"); return; }
    if (id <= 1) { kprint("Thread 1 is the shell itself; it can't be stopped.\n"); return; }
    if (thread_kill((int)id)) { kprint("Stopped thread "); kprint_dec(id); kprint(".\n"); }
    else kprint("No such thread (or it can't be stopped).\n");
}

/* Keeps the CPU busy for a while, to see threads taking turns. */
static void cmd_spin(const char *args) {
    uint32_t secs = 0;
    for (const char *p = args; *p >= '0' && *p <= '9'; p++) secs = secs * 10 + (uint32_t)(*p - '0');
    if (secs == 0 || secs > 600) { kprint("usage: spin <seconds>   (1-600)\n"); return; }
    uint32_t end = timer_ticks() + secs * TIMER_HZ;
    volatile uint64_t loops = 0;
    while ((int32_t)(timer_ticks() - end) < 0) loops++;
    kprint("Spun "); kprint_dec((uint32_t)(loops / 1000000)); kprint(" million times in ");
    kprint_dec(secs); kprint(" s.\n");
}

static void cmd_exit(const char *args) {
    (void)args;
    kprint("'exit' closes a terminal window on the desktop; there's nothing to close here.\n");
}

void shell_reboot(void)    { cmd_reboot(""); }
void shell_reboot_safe(void) { cmd_reboot("safe"); }
void shell_power_off(void) { cmd_shutdown("now"); }

static void cmd_about(const char *args) {
    (void)args;
    kprint("Crimson OS Edition " OS_EDITION " " OS_VERSION ": a hobby kernel. 64-bit x86 (x86-64), runs programs in user mode.\n");
    if (security_safe_mode()) { console_set_color(0x0C); kprint("Running in SAFE MODE.\n"); console_set_color(0x0F); }
    kprint("Booted by ");
    kprint(memmap_loader_name());
    kprint(".\n");
    kprint("Features: long mode + paging, GDT, IDT, PIC, timer, PS/2 and USB keyboards,\n");
    kprint("          graphics (or VGA text) + serial console, PS/2 and USB mice,\n");
    kprint("          threads (multitasking), heap, PCI, and MyFS 2: files and folders on\n");
    kprint("          an IDE or SATA disk, saved after every command, checked after a\n");
    kprint("          crash, a full-screen text editor, a desktop with windows and a\n");
    kprint("          sidebar, programs with windows of their own (Editor, Paint,\n");
    kprint("          Files, Calendar), BMP pictures any computer can open, and a bootloader\n");
    kprint("          of its own (GRUB works too). Programs are watched: protected\n");
    kprint("          places, terminals and big appetites need your OK, and any\n");
    kprint("          program can be sandboxed. The Monitor (built in) and the\n");
    kprint("          watchdog keep an eye on what programs do ('monitor'). Memory\n");
    kprint("          is hardened (no-execute data, read-only code, SMEP/SMAP,\n");
    kprint("          stack canaries, random placement), and there's a safe mode.\n");
    kprint("          Networking (Edition 8): an Intel e1000 card, DHCP, DNS, ping,\n");
    kprint("          TCP, and web pages (the Browser: styles, pictures, cookies and\n");
    kprint("          JavaScript, with tabs and search; and 'fetch'; https); a\n");
    kprint("          firewall that lets in only answers to what Crimson OS asked,\n");
    kprint("          and internet permission for programs. Downloaded programs are\n");
    kprint("          checked for the Crimson OS signature, and you choose how far to\n");
    kprint("          trust any that aren't signed. HTTPS uses Mbed TLS\n");
    kprint("          (Apache-2.0); see third_party/.\n");
    kprint("          Windows programs (Edition 9): simple 64-bit .exe files run, in\n");
    kprint("          a terminal or with windows, using Crimson's own Windows\n");
    kprint("          functions (winrun); try 'winhello'.\n");
    kprint("          A built-in AI (Edition 10): 'do' turns plain English into one\n");
    kprint("          action and asks before it changes anything; 'ai' answers\n");
    kprint("          questions, often wrongly. SmolLM2 by Hugging Face (Apache-2.0).\n");
    if (gfx_active()) {
        kprint("Screen:   "); kprint_dec(gfx_width()); kputc('x'); kprint_dec(gfx_height());
        kprint(", "); kprint_dec(gfx_bpp()); kprint("-bit colour, ");
        kprint_dec((uint32_t)console_cols()); kputc('x'); kprint_dec((uint32_t)console_rows());
        kprint(" characters\n");
    } else {
        kprint("Screen:   text mode, 80x25 characters\n");
    }
    kprint("Developed by Nicholas Totev, with a friendly dose of Anthropic's Claude.\n");
}

struct command {
    const char *name;
    const char *help;
    void (*run)(const char *args);
};

static const struct command commands[] = {
	{ "BASE COMMANDS", NULL, NULL},
    { "help",   "list commands",                     cmd_help   },
    { "clear",  "clear the screen",                  cmd_clear  },
    { "history", "recent commands, numbered (Up/Down arrows bring them back)", cmd_history },
    { "rerun",  "rerun <number or name>: run a past command or a preset", cmd_rerun },
    { "run",    "run <script> [words]: run a script from /scripts (or one elsewhere by its path: ./x)", cmd_run },
    { "apps",   "list the programs on the CD (type a program's name to run it)", cmd_apps },
    { "echo",   "echo <text>: print the text back",  cmd_echo   },
    { "uptime", "time since boot",                   cmd_uptime },
    { "sleep",  "sleep <seconds>: wait, using the timer", cmd_sleep },
    { "color",  "color <1-f>: change text color",    cmd_color  },
    { "about",  "about this OS",                     cmd_about  },
    { "panic",  "trigger a crash to test the exception handler", cmd_panic },
    { "reboot", "save files and restart; reboot safe: restart in safe mode", cmd_reboot },
    { "shutdown", "shutdown now: save files and switch off", cmd_shutdown },
    { "Tuff?", "states whether the OS is tuff", cmd_teller},
    { "DATA COMMANDS", NULL, NULL,},
    { "mem",    "show the memory map from the bootloader", cmd_mem },
    { "list",   "list [folder]: show the files and folders here", cmd_fs_list},
    { "read",   "read <file>: print a file out", cmd_fs_show},
    { "edit",   "edit <file>: open the text editor (Ctrl+S save, Ctrl+Q quit)", cmd_edit},
    { "author", "author <filename> <text>: write a new text file", cmd_fs_write},
    { "addon", "addon <file> <text>: add a line to the text file", cmd_fs_append},
    { "delete", "delete <file>: delete a file permanently", cmd_fs_delete},
    { "rename", "rename <old> <new or folder>: rename or move", cmd_fs_rename},
    { "copy",   "copy <file> <new file or folder>: copy a file", cmd_fs_copy},
    { "mkdir",  "mkdir <folder>: make a folder", cmd_fs_mkdir},
    { "cd",     "cd <folder>: go into a folder ('cd ..' goes up, 'cd' to the top)", cmd_fs_cd},
    { "pwd",    "show which folder you're in", cmd_fs_pwd},
    { "rmdir",  "rmdir <folder>: delete an empty folder", cmd_fs_rmdir},
    { "DISK COMMANDS", NULL, NULL},
    { "save", "save changes to disk now (also done after every command)", cmd_fs_save},
    { "format", "format yes: erase the disk and start an empty filesystem", cmd_fs_format},
    { "fscheck", "check the filesystem for damage and repair it", cmd_fs_check},
    { "fstest", "self-test the filesystem with a 6 MB file", cmd_fs_test},
    { "disks", "list IDE and SATA drives", cmd_disk_list},
    { "seccheck", "   seccheck <n> [1|2]: check a disc sector", cmd_disk_read},
    { "secwrite", "   secwrite <n> <text>: overwrite a sector", cmd_disk_write},
    { "meminfo", "page allocator and heap usage", cmd_mem_info},
    { "memtest", "self-test the memory allocators", cmd_mem_test},
    { "THREAD COMMANDS", NULL, NULL},
    { "exit",    "close this terminal window", cmd_exit },
    { "bg",      "bg <command>: run a command in the background", cmd_bg },
    { "threads", "list the running threads", cmd_threads },
    { "kill",    "kill <id>: stop a background thread", cmd_kill },
    { "spin",    "spin <seconds>: keep the CPU busy (to watch threads share it)", cmd_spin },
    { "AI COMMANDS", NULL, NULL},
    { "ai",      "ai <question>: ask the built-in AI (a small model; Ctrl+C stops it)", cmd_ai },
    { "do",      "do <request>: the AI picks a command, and asks before changing files or switching off", cmd_do },
    { "tool",    "the tools an AI may use; tool <name> ...: use one yourself, with the AI's limits", cmd_tool },
    { "SECURITY COMMANDS", NULL, NULL},
    { "monitor", "open the Monitor: what programs are doing, and the watchdog's alerts", cmd_monitor },
    { "programs", "list the running programs: memory, who started them, sandboxed or not", cmd_programs },
    { "crashes",  "programs that crashed lately: what, where and when", cmd_crashes },
    { "stop",    "stop <id|name>: end a program", cmd_stop },
    { "sandbox", "sandbox [off] <id|name>: shut a program in its own folder; sandbox run <program>: start one that way", cmd_sandbox },
    { "install",   "install <file.crimson>: install a downloaded program (you're asked how far to trust it)", cmd_install },
    { "uninstall", "uninstall <name>: remove an installed program", cmd_uninstall },
    { "installed", "installed: list the programs you've installed, and how far each is trusted", cmd_installed },
    { "trust",     "trust <name> full|mild|net|strict: change how far an unsigned program is trusted", cmd_trust },
    { "permissions", "what programs may always do; permissions forget <name|all>", cmd_permissions },
    { "security", "what programs started, and what they were allowed or refused", cmd_security },
    { "NETWORK COMMANDS", NULL, NULL},
    { "net",     "the network: card, address, router, traffic", cmd_net },
    { "sound",   "the sound card, and how to try it",           cmd_sound },
    { "volume",  "volume [0-100]: how loud sound plays",        cmd_volume },
    { "beep",    "beep [Hz] [ms]: play a tone",                 cmd_beep },
    { "ping",    "ping <name or address> [count]: is it there, and how long does an answer take?", cmd_ping },
    { "lookup",  "lookup <name>: the address a name like example.com stands for", cmd_lookup },
    { "dhcp",    "ask for a network address again", cmd_dhcp },
    { "firewall", "what the firewall lets in, and what it has blocked", cmd_firewall },
    { "HARDWARE COMMANDS", NULL, NULL},
    { "pci",    "list the devices on the PCI bus",   cmd_pci_list },
    { "random", "where secret keys come from, and whether there's enough for https", cmd_random },   /* (Ed11 V3) */
    { "date", "the date and time; date 2026-12-31 18:30 sets them", cmd_date },   /* (Ed11 V3) */
    { "keys", "use the desktop without a mouse: the shortcuts", cmd_keys },   /* (Ed11 V2) */
    { "usb",    "list USB controllers and devices",  cmd_usb_list },
    { "mouse",  "show the mouse, where the pointer is and the buttons", cmd_mouse },
};

bool shell_is_command(const char *name) {
    for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++) if (strcmp(commands[i].name, name) == 0) return true;
    return false;
}
#define NUM_COMMANDS (sizeof(commands) / sizeof(commands[0]))

static void cmd_help(const char *args) {
    (void)args;
    for (size_t i = 0; i < NUM_COMMANDS; i++) {
        /* A row with no function is a section heading: print just its name.
           (Its help is NULL, and printing NULL would read memory at address 0.) */
        if (commands[i].run == NULL) {
            kprint("  ");
            kprint(commands[i].name);
            kputc('\n');
            continue;
        }
        kprint("  ");
        kprint(commands[i].name);
        size_t pad = strlen(commands[i].name);
        do kputc(' '); while (++pad < 8);    /* at least one space */
        kprint(commands[i].help);
        kputc('\n');
    }
}

/* ---------- Main loop ---------- */
static void run_line(const char *line) {
    const char *p = skip_spaces(line);
    if (*p == '\0') return;  /* empty line */

    /* The command name ends at the first space; the rest is the arguments. */
    size_t name_len = 0;
    while (p[name_len] && p[name_len] != ' ') name_len++;
    const char *args = skip_spaces(p + name_len);

    for (size_t i = 0; i < NUM_COMMANDS; i++) {
        if (commands[i].run == NULL) continue;  /* section headings aren't commands */
        if (strlen(commands[i].name) == name_len &&
            strncmp(commands[i].name, p, name_len) == 0) {
            commands[i].run(args);
            return;
        }
    }

    /* Not a built-in command: maybe a program. */
    char name[32];
    if (name_len < sizeof name) {
        memcpy(name, p, name_len);
        name[name_len] = '\0';
        if (apps_run(name, args)) return;
    }

    kprint("Unknown command: ");
    for (size_t i = 0; i < name_len; i++) kputc(p[i]);
    kprint("   (type 'help' for a list)\n");
}

void shell_execute(const char *line) { run_line(line); }

/* ---------- Presets for rerun ----------
   Kept in an ordinary file called "presets", one per line:
       name command...
   so they're saved on the disk like any other file, and 'read presets'
   shows them. */
#define PRESET_FILE     "/presets"      /* in the top folder, whatever folder you're in */
#define PRESET_NAME_MAX 24
#define MAX_PRESETS     32

/* Calls fn for each line of the presets file, with the name and command
   split apart (not '\0'-terminated; lengths given). Stops early if fn
   returns false. */

#define PRESET_FILE_MAX 4096
static char preset_text[PRESET_FILE_MAX];

void shell_preset_each(preset_fn fn, void *ctx) {
    size_t size = 0;
    if (fs_read(PRESET_FILE, 0, preset_text, sizeof(preset_text), &size) != FS_OK) return;
    const char *d = preset_text;
    size_t i = 0;
    while (i < size) {
        size_t end = i;
        while (end < size && d[end] != '\n') end++;
        size_t a = i;
        while (a < end && d[a] == ' ') a++;
        size_t b = a;
        while (b < end && d[b] != ' ') b++;
        size_t c = b;
        while (c < end && d[c] == ' ') c++;
        bool plain = true;                 /* (Ed9 V3.1) the sidebar types the name: no key codes */
        for (size_t k = a; k < b; k++) if ((unsigned char)d[k] < 0x21 || (unsigned char)d[k] > 0x7E) plain = false;
        if (b > a && plain && !fn(d + a, b - a, d + c, end - c, ctx)) return;
        i = end + 1;
    }
}

static bool same_name(const char *name, size_t len, const char *wanted) {
    return strlen(wanted) == len && strncmp(name, wanted, len) == 0;
}

struct preset_lookup { const char *name; char *out; bool found; };

static bool lookup_one(const char *name, size_t nl, const char *cmd, size_t cl, void *ctx) {
    struct preset_lookup *q = ctx;
    if (!same_name(name, nl, q->name)) return true;
    if (cl >= LINE_MAX) cl = LINE_MAX - 1;
    memcpy(q->out, cmd, cl);
    q->out[cl] = '\0';
    q->found = true;
    return false;
}

/* Copies the preset's command into out (LINE_MAX bytes). */
static bool preset_get(const char *name, char *out) {
    struct preset_lookup q = { name, out, false };
    shell_preset_each(lookup_one, &q);
    return q.found;
}

/* Builds the new file contents: every line except `name`'s. */
struct preset_rebuild { const char *skip; char *buf; size_t len; bool skipped; };

static bool keep_one(const char *name, size_t nl, const char *cmd, size_t cl, void *ctx) {
    struct preset_rebuild *r = ctx;
    if (same_name(name, nl, r->skip)) { r->skipped = true; return true; }
    if (r->len + nl + 1 + cl + 1 > PRESET_FILE_MAX) return true;   /* can't happen: it fitted before */
    memcpy(r->buf + r->len, name, nl); r->len += nl;
    r->buf[r->len++] = ' ';
    memcpy(r->buf + r->len, cmd, cl);  r->len += cl;
    r->buf[r->len++] = '\n';
    return true;
}

static void print_fs_error(enum fs_result r) {
    kprint("Error: ");
    kprint(fs_error_string(r));
    kputc('\n');
}

/* Adds or replaces a preset. */
static bool preset_set(const char *name, const char *cmd) {
    if (!security_shell_may_change(PRESET_FILE)) return false;     /* (Ed9 V3.1) not from a script */
    static char buf[PRESET_FILE_MAX];
    struct preset_rebuild r = { name, buf, 0, false };
    shell_preset_each(keep_one, &r);
    size_t nl = strlen(name), cl = strlen(cmd);
    if (r.len + nl + 1 + cl + 1 > PRESET_FILE_MAX) {
        kprint("The presets file is full (it holds up to ");
        kprint_dec(PRESET_FILE_MAX);
        kprint(" bytes). Delete a preset first.\n");
        return false;
    }
    memcpy(buf + r.len, name, nl); r.len += nl;
    buf[r.len++] = ' ';
    memcpy(buf + r.len, cmd, cl);  r.len += cl;
    buf[r.len++] = '\n';
    enum fs_result e = fs_write(PRESET_FILE, buf, r.len);
    if (e != FS_OK) { print_fs_error(e); return false; }
    return true;
}

static bool preset_delete(const char *name) {
    if (!security_shell_may_change(PRESET_FILE)) return false;     /* (Ed9 V3.1) */
    static char buf[PRESET_FILE_MAX];
    struct preset_rebuild r = { name, buf, 0, false };
    shell_preset_each(keep_one, &r);
    if (!r.skipped) return false;
    if (r.len == 0) fs_delete(PRESET_FILE);
    else fs_write(PRESET_FILE, buf, r.len);
    return true;
}

/* Preset names, for listing and Tab completion. */
static char preset_names[MAX_PRESETS][PRESET_NAME_MAX];
struct preset_list { size_t count; };

static bool list_one(const char *name, size_t nl, const char *cmd, size_t cl, void *ctx) {
    (void)cmd; (void)cl;
    struct preset_list *pl = ctx;
    if (pl->count >= MAX_PRESETS) return false;
    if (nl >= PRESET_NAME_MAX) nl = PRESET_NAME_MAX - 1;
    memcpy(preset_names[pl->count], name, nl);
    preset_names[pl->count][nl] = '\0';
    pl->count++;
    return true;
}

static size_t preset_load_names(void) {
    struct preset_list pl = { 0 };
    shell_preset_each(list_one, &pl);
    return pl.count;
}

static bool print_preset(const char *name, size_t nl, const char *cmd, size_t cl, void *ctx) {
    size_t *count = ctx;
    kprint("  ");
    for (size_t i = 0; i < nl; i++) kputc(name[i]);
    for (size_t i = nl; i < 14; i++) kputc(' ');
    kputc(' ');
    for (size_t i = 0; i < cl; i++) kputc(cmd[i]);
    kputc('\n');
    (*count)++;
    return true;
}

/* A preset name: starts with a letter; letters, digits, '-' and '_'. */
static bool valid_preset_name(const char *s) {
    size_t n = strlen(s);
    if (n == 0 || n >= PRESET_NAME_MAX) return false;
    if (!((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z'))) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) return false;
    }
    return strcmp(s, "set") != 0 && strcmp(s, "delete") != 0;
}

/* ---------- rerun ---------- */
static const char *current_line = "";   /* the line being run right now */
static int rerun_depth = 0;             /* presets may use rerun themselves */
#define RERUN_DEPTH_MAX 4

/* Copies the first word of s into out (size max); returns what follows it. */
static const char *take_word(const char *s, char *out, size_t max) {
    s = skip_spaces(s);
    size_t n = 0;
    while (s[n] && s[n] != ' ') n++;
    size_t k = n < max - 1 ? n : max - 1;
    memcpy(out, s, k);
    out[k] = '\0';
    return skip_spaces(s + n);
}

static void rerun_usage(void) {
    kprint("  rerun <number>              run that command again (see 'history')\n");
    kprint("  rerun <name>                run a preset\n");
    kprint("  rerun set <name> <command>  make a preset\n");
    kprint("  rerun set <name>            make a preset from the last command\n");
    kprint("  rerun delete <name>         delete a preset\n");
}

static void cmd_rerun(const char *args) {
    if (security_safe_mode()) { kprint("Safe mode: rerun is off (a preset could run anything).\n"); return; }
    char word[LINE_MAX];
    const char *rest = take_word(args, word, sizeof(word));

    if (word[0] == '\0') {
        rerun_usage();
        size_t count = 0;
        kprint("Presets:\n");
        shell_preset_each(print_preset, &count);
        if (count == 0) kprint("  (none yet)\n");
        else kprint("They're kept in the file 'presets'.\n");
        return;
    }

    if (strcmp(word, "set") == 0) {
        char name[LINE_MAX];
        const char *cmd = take_word(rest, name, sizeof(name));
        if (!valid_preset_name(name)) {
            kprint("A preset name starts with a letter and has only letters, digits, - and _\n");
            kprint("(up to 23 of them). 'set' and 'delete' can't be names.\n");
            return;
        }
        if (*cmd == '\0') {
            /* No command given: use the one before this one. */
            size_t n = history_newest();
            if (n > 0 && strcmp(history_get(n), current_line) == 0) n--;
            const char *prev = history_get(n);
            if (!prev) { kprint("There's no earlier command to use.\n"); return; }
            cmd = prev;
        }
        if (strlen(cmd) >= LINE_MAX) { kprint("That command is too long.\n"); return; }
        char copy[LINE_MAX];
        memcpy(copy, cmd, strlen(cmd) + 1);
        if (preset_set(name, copy)) {
            kprint("Preset '"); kprint(name); kprint("' = "); kprint(copy); kputc('\n');
        }
        return;
    }

    if (strcmp(word, "delete") == 0) {
        char name[LINE_MAX];
        take_word(rest, name, sizeof(name));
        if (name[0] == '\0') { kprint("usage: rerun delete <name>\n"); return; }
        if (preset_delete(name)) { kprint("Deleted preset '"); kprint(name); kprint("'.\n"); }
        else { kprint("No preset called '"); kprint(name); kprint("'.\n"); }
        return;
    }

    /* A number from 'history', or a preset name. */
    bool from_preset = false;
    char cmd[LINE_MAX];
    int32_t number = parse_uint(word);
    if (number >= 0) {
        const char *h = history_get((size_t)number);
        if (!h) {
            kprint("Command "); kprint(word);
            if (history_newest() == 0 || (size_t)number > history_newest())
                kprint(" hasn't happened yet.");
            else
                kprint(" is too old: only the last 32 are kept.");
            kprint(" (Type 'history' to see them.)\n");
            return;
        }
        memcpy(cmd, h, strlen(h) + 1);
    } else if (!(from_preset = preset_get(word, cmd))) {
        kprint("No preset called '"); kprint(word);
        kprint("'. (Type 'rerun' to list them.)\n");
        return;
    }

    if (rerun_depth >= RERUN_DEPTH_MAX) {
        kprint("Stopped: too many reruns inside each other (does a preset run itself?)\n");
        return;
    }
    kprint("-> "); kprint(cmd); kputc('\n');
    rerun_depth++;
    /* (Ed9 V3.1) A preset is a stored command a program may have changed
       (with your OK): it runs unattended. One from history you typed. */
    bool was = thread_unattended();
    if (from_preset) thread_set_unattended(true);
    run_line(cmd);
    thread_set_unattended(was);
    rerun_depth--;
}

/* ---------- Tab completion ---------- */
static size_t complete_commands(const char **out, size_t max) {
    size_t n = 0;
    for (size_t i = 0; i < NUM_COMMANDS && n < max; i++)
        if (commands[i].run) out[n++] = commands[i].name;
    return n;
}

/* Completes a path: lists the folder named by everything up to the last
   '/' of the word (or the current folder), and offers each entry with that
   folder part in front. Folders get a '/' on the end, so you can keep
   going with Tab. */
#define MAX_PATH_CHOICES 64
static char path_choices[MAX_PATH_CHOICES][LINE_MAX];

static size_t complete_paths(const char *word, bool folders_only, const char **out, size_t max) {
    size_t dir_len = 0;
    for (size_t i = 0; word[i]; i++) if (word[i] == '/') dir_len = i + 1;
    char dir[LINE_MAX];
    memcpy(dir, word, dir_len);
    dir[dir_len] = '\0';

    size_t n = 0, cursor = 0;
    struct fs_entry e;
    while (n < max && n < MAX_PATH_CHOICES && fs_list(dir_len ? dir : ".", &cursor, &e)) {
        if (folders_only && !e.is_dir) continue;
        size_t nl = strlen(e.name);
        if (dir_len + nl + 2 > LINE_MAX) continue;
        char *c = path_choices[n];
        memcpy(c, dir, dir_len);
        memcpy(c + dir_len, e.name, nl);
        if (e.is_dir) c[dir_len + nl++] = '/';
        c[dir_len + nl] = '\0';
        out[n] = c;
        n++;
    }
    return n;
}

static size_t complete_presets(const char **out, size_t max) {
    size_t count = preset_load_names(), n = 0;
    for (size_t i = 0; i < count && n < max; i++) out[n++] = preset_names[i];
    return n;
}

/* What can go after `before`: a command name first, then paths (only
   folders after cd, rmdir and list), except after 'rerun', where preset
   names (and what follows 'rerun set <name>': another command) fit. */
static size_t shell_complete(const char *before, const char *word, const char **out, size_t max) {
    char words[3][LINE_MAX];
    const char *p = skip_spaces(before);
    size_t count = 0;
    while (*p && count < 3) { p = take_word(p, words[count], LINE_MAX); count++; }
    if (count == 0) return complete_commands(out, max);

    if (strcmp(words[0], "rerun") == 0) {
        if (count == 1) {
            size_t n = complete_presets(out, max);
            if (n < max) out[n++] = "set";
            if (n < max) out[n++] = "delete";
            return n;
        }
        if (count == 2 && strcmp(words[1], "delete") == 0) return complete_presets(out, max);
        if (count == 2 && strcmp(words[1], "set") == 0) return 0;   /* a new name */
        if (strcmp(words[1], "set") == 0) {
            /* After "rerun set <name> " comes an ordinary command line. */
            const char *q = skip_spaces(before);
            for (int w = 0; w < 3; w++) {
                while (*q && *q != ' ') q++;
                q = skip_spaces(q);
            }
            return shell_complete(q, word, out, max);
        }
        return 0;
    }
    if (strcmp(words[0], "run") == 0 && count == 1) {      /* scripts in /scripts; paths only when given as paths */
        size_t n = scripts_complete(out, max);
        bool path = false;
        for (const char *c = word; *c; c++) if (*c == '/') path = true;
        return path ? n + complete_paths(word, false, out + n, max - n) : n;
    }
    bool folders_only = strcmp(words[0], "cd") == 0 || strcmp(words[0], "rmdir") == 0 ||
                        strcmp(words[0], "list") == 0;
    return complete_paths(word, folders_only, out, max);
}

void shell_run(void) {
    char line[LINE_MAX];
    char prompt[FS_PATH_MAX + 3];
    static bool started = false;      /* the first shell runs the startup script */
    if (!started) {
        started = true;
        scripts_startup();
        if (fs_has_changes()) save_files();
    }
    for (;;) {
        /* The prompt shows the current folder, like "/projects> ". */
        fs_cwd(prompt, FS_PATH_MAX);
        size_t pl = strlen(prompt);
        memcpy(prompt + pl, "> ", 3);
        line_read(prompt, line, sizeof(line), shell_complete);
        /* Drop trailing spaces (Tab leaves one), so history stays tidy. */
        for (size_t n = strlen(line); n > 0 && line[n - 1] == ' '; n--) line[n - 1] = '\0';
        if (strcmp(line, "exit") == 0 && wm_running()) return;   /* the window closes */
        if (!thread_unattended()) history_add(line);   /* (Ed9 V3.1) not a program's command: Up+Enter would run it as typed */
        current_line = line;
        run_line(line);
        thread_set_unattended(false);     /* (Ed9 V3.1) after a program's one command, it's you typing */
        /* Automatic saving: whatever the command changed goes to the disk now. */
        if (fs_has_changes()) save_files();
    }
}
