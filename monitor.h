/* monitor.h — the Monitor (Edition 7 V9): Crimson OS's built-in view of
   what programs are doing. Not a program: it's part of the kernel, runs
   in a thread nothing can stop, and reads the kernel's own records. */
#ifndef MONITOR_H
#define MONITOR_H

/* Opens the Monitor's window, or brings it to the front. From any thread. */
void monitor_open(void);
void cmd_monitor(const char *args);

#endif
