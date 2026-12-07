/* kernel.c — sets up the CPU tables, interrupts and drivers, then starts the shell. */

#include "heap.h"
#include "fspersist.h"
#include <stdint.h>
#include "console.h"
#include "memmap.h"
#include "gdt.h"
#include "idt.h"
#include "pic.h"
#include "timer.h"
#include "keyboard.h"
#include "shell.h"

/* magic and info_addr come from GRUB, via boot.s. */
void kernel_main(uint32_t magic, uint32_t info_addr) {
    console_init();

    gdt_init();       /* our own memory segments */
    idt_init();       /* where to go on each interrupt */
    pic_remap();      /* move hardware IRQs out of the exception range */
    timer_init();     /* IRQ 0: 100 ticks per second */
    keyboard_init();  /* IRQ 1: key presses */
    __asm__ volatile ("sti");  /* interrupts on */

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

    kprint("Type 'help' to see the available commands.\n\n");
        fs_autoload();    /* bring back files saved with 'save', if any */

    shell_run();
}
