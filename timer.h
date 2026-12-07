/* timer.h — the PIT (Programmable Interval Timer) on IRQ 0. */
#ifndef TIMER_H
#define TIMER_H

#include <stdint.h>

#define TIMER_HZ 100   /* ticks per second */

void     timer_init(void);
uint32_t timer_ticks(void);          /* ticks since boot */
void     timer_sleep_ms(uint32_t ms);

/* Calls fn on every tick (100 times a second), from the timer interrupt, so
   it must be quick and must not wait. False if there's no room for more. */
#include <stdbool.h>
bool     timer_on_tick(void (*fn)(void));

#endif
