/* shell.c — reads a line of input, splits it into a command name and its
   arguments, and looks the name up in a table of commands.
   To add a command: write a cmd_ function and add a row to `commands`. */

#include "memcmds.h"
#include "pcicmds.h"
#include "usbcmds.h"
#include "diskcmds.h"
#include "fspersist.h"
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

#define LINE_MAX 128

/* ---------- Line input ---------- */
static void read_line(char *buf, size_t max) {
    size_t len = 0;
    for (;;) {
        char c = kbd_getchar();
        if (c == '\n') {
            kputc('\n');
            buf[len] = '\0';
            return;
        } else if (c == '\b') {
            if (len > 0) { len--; kputc('\b'); }
        } else if (len < max - 1) {   /* leave room for the '\0' */
            buf[len++] = c;
            kputc(c);
        }
    }
}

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
}

static void cmd_reboot(const char *args) {
    (void)args;
    kprint("Rebooting...\n");
    __asm__ volatile ("cli");

    /* 1. Ask the keyboard controller to pulse the CPU reset line, if there
          is one (reads of 0xFF mean nothing is there). Wait for it to be
          ready, but not forever. */
    if (inb(0x64) != 0xFF) {
        for (int i = 0; i < 100000 && (inb(0x64) & 0x02); i++) { }
        outb(0x64, 0xFE);
        for (volatile int i = 0; i < 1000000; i++) { }  /* give it a moment */
    }

    /* 2. The chipset's reset register (port 0xCF9), found on most PCs. */
    outb(0xCF9, 0x02);
    outb(0xCF9, 0x06);                /* "full reset", now */
    for (volatile int i = 0; i < 1000000; i++) { }

    /* 3. Last resort: load an empty IDT and cause an interrupt. The CPU
          can't find any handler, not even for the resulting double fault,
          and gives up with a "triple fault", which resets the machine. */
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) no_idt = { 0, 0 };
    __asm__ volatile ("lidt %0; int3" : : "m"(no_idt));
    for (;;) __asm__ volatile ("hlt");
}

static void cmd_about(const char *args) {
    (void)args;
    kprint("MyOS: a hobby kernel. 64-bit x86 (x86-64), booted by GRUB.\n");
    kprint("Features: long mode + paging, GDT, IDT, PIC, timer, PS/2 and USB keyboards,\n");
    kprint("          VGA + serial console, heap, PCI, RAM files saved to an IDE disk.\n");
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
    { "echo",   "echo <text>: print the text back",  cmd_echo   },
    { "uptime", "time since boot",                   cmd_uptime },
    { "sleep",  "sleep <seconds>: wait, using the timer", cmd_sleep },
    { "color",  "color <1-f>: change text color",    cmd_color  },
    { "about",  "about this OS",                     cmd_about  },
    { "panic",  "trigger a crash to test the exception handler", cmd_panic },
    { "reboot", "restart the machine",               cmd_reboot },
    { "Tuff?", "states whether the OS is tuff", cmd_teller},
    { "DATA COMMANDS", NULL, NULL,},
    { "mem",    "show the memory map from GRUB",     cmd_mem    },
    { "list", "List all files in directory", cmd_fs_list},
    { "read", "read <file>: print a file out", cmd_fs_show},
    { "author", "author <filename> <text>: write a new text file", cmd_fs_write},
    { "addon", "addon <file> <text>: add a line to the text file", cmd_fs_append},
    { "delete", "delete <file>: delete a file permanently", cmd_fs_delete},
    { "rename", "rename <oldname> <newname>: rename a file", cmd_fs_rename},
    { "DISK COMMANDS", NULL, NULL},
    { "save", "save files from RAM to disk. ITS NOT AUTOMATIC!!!", cmd_fs_save},
    { "load", "load files from disk into RAM. Overwrites files in RAM.", cmd_fs_load},
    { "disks", "list IDE drives", cmd_disk_list},
    { "seccheck", "   seccheck <n> [1|2]: check a disc sector", cmd_disk_read},
    { "secwrite", "   secwrite <n> <text>: overwrite a sector", cmd_disk_write},
    { "meminfo", "page allocator and heap usage", cmd_mem_info},
    { "memtest", "self-test the memory allocators", cmd_mem_test},
    { "HARDWARE COMMANDS", NULL, NULL},
    { "pci",    "list the devices on the PCI bus",   cmd_pci_list },
    { "usb",    "list USB controllers and devices",  cmd_usb_list },
};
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
        for (size_t pad = strlen(commands[i].name); pad < 8; pad++) kputc(' ');
        kprint(commands[i].help);
        kputc('\n');
    }
}

/* ---------- Main loop ---------- */
static void run_line(char *line) {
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

    kprint("Unknown command: ");
    for (size_t i = 0; i < name_len; i++) kputc(p[i]);
    kprint("   (type 'help' for a list)\n");
}

void shell_run(void) {
    char line[LINE_MAX];
    for (;;) {
        kprint("> ");
        read_line(line, sizeof(line));
        run_line(line);
    }
}
