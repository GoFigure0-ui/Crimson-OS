/* rtc.c — reads the time from the CMOS clock chip.

   The chip is reached through two ports: write a register number to 0x70,
   read its value from 0x71. Values may be in BCD (0x59 meaning 59) and the
   hour may be 12-hour, depending on status register B. The chip updates
   itself once a second; we read until two readings agree, so we never get
   a half-updated time. */

#include <stdint.h>
#include "rtc.h"
#include "io.h"

static uint8_t cmos(uint8_t reg) {
    outb(0x70, (uint8_t)(0x80 | reg));   /* 0x80: keep NMIs off while reading */
    return inb(0x71);
}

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
