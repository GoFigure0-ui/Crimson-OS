/* rtc.c — reads the time from the CMOS clock chip.

   The chip is reached through two ports: write a register number to 0x70,
   read its value from 0x71. Values may be in BCD (0x59 meaning 59) and the
   hour may be 12-hour, depending on status register B. The chip updates
   itself once a second; we read until two readings agree, so we never get
   a half-updated time. */

#include <stdint.h>
#include "rtc.h"
#include "io.h"
#include "thread.h"
#include "console.h"
#include "security.h"

static uint8_t cmos(uint8_t reg) {
    uint64_t f = irq_save();             /* (Ed11 V3: another thread must not choose another register in between) */
    outb(0x70, (uint8_t)(0x80 | reg));   /* 0x80: keep NMIs off while reading */
    uint8_t v = inb(0x71);
    irq_restore(f);
    return v;
}
uint8_t cmos_read(uint8_t reg) { return cmos(reg); }

static bool updating(void) { return cmos(0x0A) & 0x80; }

bool rtc_read(struct rtc_time *t) {
    uint8_t s, m, h, s2, m2, h2;
    int tries = 0;
    do {
        for (int i = 0; i < 100000 && updating(); i++) { }
        s = cmos(0x00); m = cmos(0x02); h = cmos(0x04);
        for (int i = 0; i < 100000 && updating(); i++) { }
        s2 = cmos(0x00); m2 = cmos(0x02); h2 = cmos(0x04);
        if (++tries > 5) return false;
    } while (s != s2 || m != m2 || h != h2);

    uint8_t b = cmos(0x0B);
    bool pm = h & 0x80;
    h &= 0x7F;
    if (!(b & 0x04)) {                   /* BCD */
        s = (uint8_t)((s & 0x0F) + (s >> 4) * 10);
        m = (uint8_t)((m & 0x0F) + (m >> 4) * 10);
        h = (uint8_t)((h & 0x0F) + (h >> 4) * 10);
    }
    if (!(b & 0x02)) {                   /* 12-hour clock */
        if (h == 12) h = 0;
        if (pm) h += 12;
    }
    t->hour = h; t->minute = m; t->second = s;
    return h < 24 && m < 60 && s < 60;
}

static uint8_t from_bcd(uint8_t v, uint8_t b) { return (b & 0x04) ? v : (uint8_t)((v & 0x0F) + (v >> 4) * 10); }

bool rtc_read_date(struct rtc_date *d) {
    uint8_t day, mon, yr, day2, mon2, yr2;
    int tries = 0;
    do {
        for (int i = 0; i < 100000 && updating(); i++) { }
        day = cmos(0x07); mon = cmos(0x08); yr = cmos(0x09);
        for (int i = 0; i < 100000 && updating(); i++) { }
        day2 = cmos(0x07); mon2 = cmos(0x08); yr2 = cmos(0x09);
        if (++tries > 5) return false;
    } while (day != day2 || mon != mon2 || yr != yr2);
    uint8_t b = cmos(0x0B);
    /* The century register (0x32) isn't on every PC; assume the 2000s
       unless it says otherwise. */
    uint8_t c = from_bcd(cmos(0x32), b);
    int century = (c >= 19 && c <= 30) ? c : 20;
    d->day = from_bcd(day, b);
    d->month = from_bcd(mon, b);
    d->year = century * 100 + from_bcd(yr, b);
    return d->month >= 1 && d->month <= 12 && d->day >= 1 && d->day <= 31;
}

/* ---------- Setting it (Ed11 V3) ----------
   The first real PC's clock was years behind, and then no https site can prove who it is:
   its certificate seems to start in the future. */

static int days_in(int year, int month) {
    static const uint8_t n[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return n[month - 1] + (month == 2 && year % 4 == 0 && (year % 100 || year % 400 == 0));
}
static uint8_t as_chip(int v, uint8_t b) { return (uint8_t)((b & 0x04) ? v : v / 10 << 4 | v % 10); }
static void cmos_write(uint8_t reg, uint8_t v) { outb(0x70, (uint8_t)(0x80 | reg)); outb(0x71, v); }

bool rtc_set(const struct rtc_date *d, const struct rtc_time *t) {
    if (d->year < 2000 || d->year > 2099 || d->month < 1 || d->month > 12 || d->day < 1 || d->day > days_in(d->year, d->month)) return false;
    if (t->hour < 0 || t->hour > 23 || t->minute < 0 || t->minute > 59 || t->second < 0 || t->second > 59) return false;
    static const int k[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    int y = d->year - (d->month < 3), weekday = (y + y / 4 - y / 100 + y / 400 + k[d->month - 1] + d->day) % 7;
    uint64_t f = irq_save();
    uint8_t b = cmos(0x0B);
    uint8_t c = from_bcd(cmos(0x32), b);
    uint8_t h = as_chip(t->hour, b);
    if (!(b & 0x02)) h = (uint8_t)(as_chip(t->hour % 12 ? t->hour % 12 : 12, b) | (t->hour >= 12 ? 0x80 : 0));   /* 12-hour clock */
    cmos_write(0x0B, b | 0x80);                      /* stop counting while it's set */
    cmos_write(0x00, as_chip(t->second, b)); cmos_write(0x02, as_chip(t->minute, b)); cmos_write(0x04, h);
    cmos_write(0x06, (uint8_t)(weekday + 1));
    cmos_write(0x07, as_chip(d->day, b)); cmos_write(0x08, as_chip(d->month, b)); cmos_write(0x09, as_chip(d->year % 100, b));
    if (c >= 19 && c <= 30 && c != 20) cmos_write(0x32, as_chip(20, b));      /* only where there is a century */
    cmos_write(0x0B, b & 0x7F);
    irq_restore(f);
    /* Did it take them? A few seconds may have gone by, and even midnight. */
    struct rtc_date now;
    struct rtc_time at;
    if (!rtc_read(&at) || !rtc_read_date(&now)) return false;
    int gone = (at.hour - t->hour) * 3600 + (at.minute - t->minute) * 60 + at.second - t->second;
    bool same_day = now.year == d->year && now.month == d->month && now.day == d->day;
    if (same_day) return gone >= 0 && gone <= 5;
    return (gone >= 0 ? gone : gone + 86400) <= 5 && t->hour == 23 && t->minute == 59 && t->second >= 54;
}

static void two(int v) { if (v < 10) kprint("0"); kprint_dec((uint64_t)v); }
static bool number(const char **s, int *v) {
    int n = 0;
    *v = 0;
    while (**s >= '0' && **s <= '9' && n < 4) { *v = *v * 10 + (*(*s)++ - '0'); n++; }
    return n > 0;
}

void cmd_date(const char *args) {
    static const char *const names[12] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
    struct rtc_date d;
    struct rtc_time t;
    const char *s = args ? args : "";
    while (*s == ' ') s++;
    bool setting = *s;
    if (setting) {
        if (!security_shell_typed("date")) return;   /* (a clock set back would make certificates that have run out good again) */
        bool ok = number(&s, &d.year) && *s++ == '-' && number(&s, &d.month) && *s++ == '-' && number(&s, &d.day);
        while (ok && *s == ' ') s++;
        if (!ok) { }
        else if (*s) { t.second = 0; ok = number(&s, &t.hour) && *s++ == ':' && number(&s, &t.minute); }
        else ok = rtc_read(&t);                      /* only a date: the time stays */
        while (ok && *s == ' ') s++;
        if (!ok || *s) { kprint("Write it like this: date 2026-12-31 18:30 (year-month-day, then the time).\n"); return; }
        if (!rtc_set(&d, &t)) { kprint("The clock didn't take that. Is it a real date, from 2000 to 2099?\n"); return; }
    }
    if (!rtc_read_date(&d) || !rtc_read(&t)) { kprint("This computer's clock can't be read. Set it: date 2026-12-31 18:30\n"); return; }
    kprint(setting ? "The clock is set: " : "It's ");
    kprint_dec((uint64_t)d.day); kprint(" "); kprint(names[d.month - 1]); kprint(" "); kprint_dec((uint64_t)d.year);
    kprint(", "); two(t.hour); kprint(":"); two(t.minute); kprint(".\n");
    if (setting) security_log("shell", "set the clock", true);
    if (setting) kprint("The computer keeps it when it's off. If it's wrong again next time, the CMOS battery\non the mainboard is probably empty.\n");
    else kprint("To set it: date 2026-12-31 18:30\n");
}
