/* entropy.h — (Ed11 V3) random numbers for secret keys on processors without a generator of their own. */
#ifndef ENTROPY_H
#define ENTROPY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void entropy_start(void);                        /* once threads run */
bool entropy_ready(void);
bool entropy_get(void *out, size_t len);         /* false: not enough yet, and nothing weaker is given. Never waits. */
void entropy_best(uint8_t out[32]);              /* the best there is now, for what must have something: not for https */

/* From the drivers of real keyboards and mice, for each key pressed and each movement (also in an
   interrupt). `what` is what was done: the key, or how far. Nothing else may call these: keys
   that repeat, or a pointer moved by a program, aren't a person. */
void entropy_key(uint32_t what);
void entropy_mouse(int32_t x, int32_t y);
void entropy_event(uint32_t what);               /* anything else that happens (a packet, the timer): mixed in, not counted */

void cmd_random(const char *args);               /* the shell's `random` */

#endif
