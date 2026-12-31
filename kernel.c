/* kernel.c — sets up the CPU tables, interrupts and drivers, then starts the shell. */

#include "heap.h"
#include "fs.h"
#include <stdint.h>
#include <stdbool.h>
#include "console.h"
#include "memmap.h"
#include "gdt.h"
#include "idt.h"
#include "pic.h"
#include "timer.h"
#include "keyboard.h"
#include "shell.h"
#include "pci.h"
#include "usb.h"
#include "usbkbd.h"
#include "gfx.h"
#include "ui.h"
#include "entropy.h"
#include "mouse.h"
#include "ps2mouse.h"
#include "thread.h"
#include "wm.h"
#include "hardening.h"
#include "security.h"
#include "programs.h"
#include "monitor.h"
#include "net.h"
#include "keyboard.h"
#include "sound.h"

/* magic and info_addr come from the bootloader (MyOS's own or GRUB), via boot.s. */
void kernel_main(uint32_t magic, uint32_t info_addr) {
    hardening_init(); /* (Ed7 V10) the CPU's protections, and the stack canary */
    gfx_init(magic, info_addr);  /* the graphics screen the bootloader set up, if any */
    ui_init();        /* where everything goes on it */
    console_init();

    gdt_init();       /* our own memory segments */
    idt_init();       /* where to go on each interrupt */
    pic_remap();      /* move hardware IRQs out of the exception range */
    timer_init();     /* IRQ 0: 100 ticks per second */
    /* (Ed11 V2) The devices on the PCI bus, before interrupts are on: a real PC's BIOS may have left one
       that interrupts, and nobody would answer it. */
    pci_init();
    pci_no_interrupts();
    __asm__ volatile ("sti");  /* interrupts on */
    ui_boot_start();  /* graphics: the boot screen's logo */
    /* (Ed11 V2) USB is taken from the BIOS before the keyboard is looked for: until then, the BIOS may be
       playing a PS/2 keyboard and mouse with USB ones. */
    ui_boot_step("USB from the BIOS");
    usb_take_from_bios();
    ui_boot_step("Keyboard");
    __asm__ volatile ("cli");  /* (the keyboard's interrupt would take the answers meant for ps2mouse_init) */
    bool have_keyboard = keyboard_init();  /* IRQ 1: key presses */
    bool have_serial = serial_input_init(); /* IRQ 4: typing over the serial port */
    if (have_keyboard) ps2mouse_init();     /* IRQ 12: a PS/2 mouse, if there is one */
    __asm__ volatile ("sti");

    kprint("Hello from my kernel!\n");
    console_set_color(0x0A);  /* light green */
    kprint("If you can read this, it booted.\n");
    console_set_color(0x0B);  /* light cyan: change to whatever color you used */
    kprint("Pretty sweet, huh?\n\n");

    console_set_color(0x0F);
    if (!memmap_init(magic, info_addr)) {
        console_set_color(0x0E);  /* yellow */
        kprint("Warning: no valid memory map from the bootloader.\n");
        console_set_color(0x0F);
    }

    ui_boot_step("Memory");
    memory_init();    /* page allocator + kmalloc heap */
    thread_init();    /* from here on, several threads can take turns */
    if (!cpu_has_rdrand()) entropy_start();   /* (Ed11 V3) random numbers for keys, on processors without a generator */
    ui_boot_step("USB");
    usb_init();       /* USB controllers, hubs and keyboards */
    usb_watch();      /* (Ed11 V2) and what's plugged in later */
    ui_boot_step("Network card");
    net_init();       /* (Edition 8) the network card, if there is one */
    ui_boot_step("Sound card");
    if (memmap_option("nosound")) kprint("Started without the sound card (Q).\n");   /* (Ed11 V2) */
    else if (sound_init()) /* (Ed9 V5) the sound card, if there is one */
        kprint("Sound card ready (Intel HD Audio).\n");

    if (usbkbd_count() > 0) {
        kprint("USB keyboard ready.\n\n");
    } else if (!have_keyboard) {
        console_set_color(0x0E);  /* yellow */
        kprint("No keyboard found: no PS/2 controller, and no USB keyboard Crimson OS can use.\n");
        kprint("  In UTM: turn on 'Force PS/2 controller', or turn on USB support.\n");
        kprint(have_serial ? "  You can still type over the serial port.\n"
                           : "  There's no serial port either, so there's no way to type.\n");
        kputc('\n');
        console_set_color(0x0F);
    }

    ui_boot_step("Files");
    fs_init();        /* the disk and its files */
    sound_load();     /* (Ed11 V1) the volume and equalizer you left */
    {
        /* (Ed9 V3.1) Crimson OS's own folders exist from the start, so no
           program can be the one that makes them (and what's in them). */
        struct fs_stat st;
        if (fs_stat("/system", &st) != FS_OK) fs_mkdir("/system");
        if (fs_stat("/scripts", &st) != FS_OK) fs_mkdir("/scripts");
        /* (Ed9 V3.2) Crimson OS's trust files, checked against their
           signatures before anything can use them. */
        programs_boot_check();
        security_boot_check();
        security_key_settle();
        if (fs_has_changes()) fs_sync();
    }

    /* (Ed7 V10) Safe mode: asked for by the last 'reboot safe', or by S
       held during the boot screen. Decided before anything can start. */
    bool safe = security_safe_requested();
    ui_boot_step("");
    ui_boot_wait();
    while (kbd_key_waiting()) {                  /* S keys typed meanwhile (others are left for the shell) */
        char k = console_peek_key();
        if (k != 's' && k != 'S') break;
        kbd_getkey();
        safe = true;
    }
    if (safe) {
        security_set_safe_mode(true);
        console_set_color(0x0C);
        kprint("\nSAFE MODE: only programs signed by Crimson OS run, nothing starts by itself,\n"
               "and every permission is asked. Look around ('monitor', 'security', 'permissions'),\n"
               "tidy up, then restart normally with 'reboot', And no more viruses please.\n");
        console_set_color(0x0F);
    }
    if (!mouse_present())                        /* (Ed11 V2) */
        kprint("\nNo mouse found. Alt+Space opens the menu, Alt+Tab goes to the next window,\n"
               "Alt+arrows move the pointer and Alt+Enter clicks. 'keys' lists them all.\n");
    kprint("\nType 'help' to see the available commands.\n\n");
    ui_boot_finish(); /* graphics: from the boot screen to the desktop */
    if (safe && wm_running()) monitor_open();   /* straight to the Monitor */

    if (wm_running()) wm_run();   /* this thread becomes the desktop; shells run in the windows */
    shell_run();
}
