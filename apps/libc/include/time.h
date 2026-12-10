/* time.h — Crimson OS's small C library (Edition 8 V4), libc.c.
   The clock is the PC's, in UTC. */
#ifndef CRIMSON_TIME_H
#define CRIMSON_TIME_H
#include <stddef.h>
typedef long long time_t;
typedef long clock_t;
struct tm { int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst; long tm_gmtoff; const char *tm_zone; };
time_t     time(time_t *t);                       /* seconds since 1 January 1970 */
struct tm *gmtime_r(const time_t *t, struct tm *out);
struct tm *localtime_r(const time_t *t, struct tm *out);  /* (Ed8 V8) the same: Crimson OS keeps UTC */
#endif
