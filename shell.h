/* shell.h — a simple command-line shell. */
#ifndef SHELL_H
#define SHELL_H

/* Reads and runs commands in the running thread's console. Returns after
   'exit' on the desktop (the window then closes); otherwise never. */
void shell_run(void);

/* Save everything, then restart / switch off (for the desktop's menu). */
void shell_reboot(void);
void shell_power_off(void);

#endif
