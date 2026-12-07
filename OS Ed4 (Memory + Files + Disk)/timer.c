/* timer.c — the PIT counts down from a number we choose at 1,193,182 Hz and
   fires IRQ 0 each time it reaches zero. Dividing by 11932 gives ~100 Hz. */

#include "timer.h"
#include "isr.h"
#include "io.h"

#define PIT_CHANNEL0 0x40
#define PIT_COMMAND  0x43
#define PIT_BASE_HZ  1193182

static volatile uint32_t ticks = 0;

static void timer_irq(struct registers *regs) {
    (void)regs;
    ticks++;
}

void timer_init(void) {
    uint32_t divisor = PIT_BASE_HZ / TIMER_HZ;
    outb(PIT_COMMAND, 0x36);                     /* channel 0, lo/hi byte, square wave */
    outb(PIT_CHANNEL0, (uint8_t)(divisor & 0xFF));
    outb(PIT_CHANNEL0, (uint8_t)(divisor >> 8));
    irq_install_handler(0, timer_irq);
}

uint32_t timer_ticks(void) {
    return ticks;
}

void timer_sleep_ms(uint32_t ms) {
    uint32_t wait = (ms * TIMER_HZ + 999) / 1000;  /* round up to whole ticks */
    uint32_t start = ticks;
    while (ticks - start < wait)
        __asm__ volatile ("hlt");                  /* sleep until the next tick */
}
