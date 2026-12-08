/* wm.h — the window manager: the desktop with its windows, the taskbar
   and the MyOS menu. Graphics mode only. */
#ifndef WM_H
#define WM_H

#include <stdbool.h>
#include <stddef.h>

/* Starts the desktop with one terminal window showing the main console
   (the one with the boot messages) and its own shell thread. False if
   there's no graphics screen or not enough memory. */
bool wm_start(void);
bool wm_running(void);

/* The running thread becomes the desktop thread and never returns. */
void wm_run(void) __attribute__((noreturn));

/* Opens a new terminal window (cols x rows characters) with its own shell.
   `command`, if not NULL, is typed into it straight away. */
bool wm_new_terminal(size_t cols, size_t rows, const char *command);

/* The window showing the running thread's console gets this title (shown
   in capitals) and taskbar name; NULL, NULL puts back the terminal's. */
void wm_set_title(const char *title, const char *task_name);

/* Size of the first terminal window, for the main console at boot. */
void wm_first_window_size(size_t *cols, size_t *rows);

#endif
