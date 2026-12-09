/* wm.h — the window manager: the desktop with its windows, the taskbar
   and the MyOS menu. Graphics mode only. */
#ifndef WM_H
#define WM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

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

/* ---------- Program windows (Ed7 V3) ----------
   Called by a program's own thread (process.c). wm_open_window() makes a
   window w x h pixels with that title, focused, and moves the calling
   thread onto the window's console (so its keys arrive there, and the
   window closes when the thread ends). Returns its number, or -1. */
int       wm_open_window(int w, int h, const char *title);
uint32_t *wm_window_pixels(int id, int *w, int *h);     /* its picture, 0xRRGGBB */
void      wm_window_changed(int id, int x, int y, int w, int h);   /* redraw that part */

enum { WM_EV_NONE, WM_EV_KEY, WM_EV_DOWN, WM_EV_UP, WM_EV_MOVE, WM_EV_CLOSE };
struct wm_event { int type, x, y, value; };   /* value: the key, or the mouse buttons */
bool      wm_take_event(int id, struct wm_event *e);   /* a mouse event, if any */

/* Size of the first terminal window, for the main console at boot. */
void wm_first_window_size(size_t *cols, size_t *rows);

#endif
