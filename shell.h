/* shell.h — a simple command-line shell. */
#ifndef SHELL_H
#define SHELL_H

/* Reads and runs commands in the running thread's console. Returns after
   'exit' on the desktop (the window then closes); otherwise never. */
void shell_run(void);
/* Runs one command line, as if typed at the prompt (for the AI's "do"). */
void shell_execute(const char *line);

/* Save everything, then restart / switch off (for the desktop's menu). */
void shell_reboot(void);
void shell_power_off(void);

#endif
