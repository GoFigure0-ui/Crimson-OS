/* rtc.h — the PC's real-time clock (the battery-backed CMOS clock). */
#ifndef RTC_H
#define RTC_H

#include <stdbool.h>

struct rtc_time { int hour, minute, second; };

/* Reads the time of day. In QEMU/UTM it's usually UTC unless the virtual
   machine is set to use local time. */
bool rtc_read(struct rtc_time *t);

#endif
