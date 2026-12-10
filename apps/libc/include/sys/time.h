/* sys/time.h — Crimson OS's small C library (Edition 8 V8). */
#ifndef CRIMSON_SYS_TIME_H
#define CRIMSON_SYS_TIME_H
#include <time.h>
struct timeval { long tv_sec, tv_usec; };
int gettimeofday(struct timeval *tv, void *tz);      /* the PC's clock (UTC), to the millisecond */
#endif
