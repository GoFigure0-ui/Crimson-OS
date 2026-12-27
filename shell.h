/* shell.h — a simple command-line shell. */
#ifndef SHELL_H
#define SHELL_H

#include <stdbool.h>
#include <stddef.h>

/* Reads and runs commands in the running thread's console. Returns after
   'exit' on the desktop (the window then closes); otherwise never. */
void shell_run(void);
/* Runs one command line, as if typed at the prompt (for the AI's "do"). */
void shell_execute(const char *line);

/* Is this thread running a 'bg' command (or something that one runs)? */
bool shell_in_background(void);

/* Save everything, then restart / switch off (for the desktop's menu). */
void shell_reboot(void);
void shell_reboot_safe(void);     /* (Ed7 V10) restart into safe mode */
void shell_power_off(void);

/* (Ed8 V7) Is `name` one of the shell's own commands? (Installed programs can't take those names.) */
bool shell_is_command(const char *name);

/* Calls fn for each rerun preset, with the name and command (not
   '\0'-ended; lengths given). Stops early if fn returns false. */
typedef bool (*preset_fn)(const char *name, size_t name_len,
                          const char *cmd, size_t cmd_len, void *ctx);
void shell_preset_each(preset_fn fn, void *ctx);

#endif
