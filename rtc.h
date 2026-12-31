/* rtc.h — the PC's real-time clock (the battery-backed CMOS clock). */
#ifndef RTC_H
#define RTC_H

#include <stdbool.h>

struct rtc_time { int hour, minute, second; };
struct rtc_date { int year, month, day; };    /* month 1-12, day 1-31 */

/* Reads the time of day. In QEMU/UTM it's usually UTC unless the virtual
   machine is set to use local time. */
bool rtc_read(struct rtc_time *t);

/* Reads the date (Ed7 V3, for the calendar). */
bool rtc_read_date(struct rtc_date *d);

/* (Ed11 V3) Sets the chip's date and time: false if they make no sense or it didn't take them. */
bool rtc_set(const struct rtc_date *d, const struct rtc_time *t);
void cmd_date(const char *args);     /* the shell's `date` */

uint8_t cmos_read(uint8_t reg);      /* (Ed11 V3) one of the chip's registers; entropy.c listens to its beat */

#endif
