/* crash.h — (Ed10 V1) a record of programs that crashed: what, where and
   when, kept in /system/crashes.log (and the last few in memory), so a
   crash in a window that has closed can still be looked at. */
#ifndef CRASH_H
#define CRASH_H

/* Writes it down: "2026-12-12 21:30  browser: it touched memory ... at 0x...". */
void crash_note(const char *program, const char *what);
/* The shell's `crashes`: the most recent ones. */
void cmd_crashes(const char *args);

#endif
