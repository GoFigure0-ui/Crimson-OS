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
#include "ps2mouse.h"
#include "thread.h"
#include "wm.h"

/* magic and info_addr come from the bootloader (MyOS's own or GRUB), via boot.s. */
void kernel_main(uint32_t magic, uint32_t info_addr) {
    gfx_init(magic, info_addr);  /* the graphics screen the bootloader set up, if any */
    ui_init();        /* where everything goes on it */
    console_init();

    gdt_init();       /* our own memory segments */
    idt_init();       /* where to go on each interrupt */
    pic_remap();      /* move hardware IRQs out of the exception range */
    timer_init();     /* IRQ 0: 100 ticks per second */
    bool have_keyboard = keyboard_init();  /* IRQ 1: key presses */
    bool have_serial = serial_input_init(); /* IRQ 4: typing over the serial port */
    if (have_keyboard) ps2mouse_init();     /* IRQ 12: a PS/2 mouse, if there is one */
    __asm__ volatile ("sti");  /* interrupts on */
    ui_boot_start();  /* graphics: the boot screen's logo */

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

    memory_init();    /* page allocator + kmalloc heap */
    thread_init();    /* from here on, several threads can take turns */
    pci_init();       /* find the devices on the PCI bus */
    usb_init();       /* USB controllers, hubs and keyboards */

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

    fs_init();        /* the disk and its files */
    kprint("\nType 'help' to see the available commands.\n\n");
    ui_boot_finish(); /* graphics: from the boot screen to the desktop */

    if (wm_running()) wm_run();   /* this thread becomes the desktop; shells run in the windows */
    shell_run();
}
