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
int       wm_open_window(int w, int h, const char *title, bool resizable);
uint32_t *wm_window_pixels(int id, int *w, int *h);     /* its picture, 0xRRGGBB */
void      wm_window_changed(int id, int x, int y, int w, int h);   /* redraw that part */
/* (Ed7 V4) Copies part of a program's pw x ph picture in (all of it if w
   and h are 0); 1 if the window has another size by now, -1 if it's gone. */
void      wm_hotkey(int what);                             /* (Ed11 V2) a shortcut (hotkeys.h); also from an interrupt */
void      wm_player_changed(void);                       /* (Ed11 V1) music started, paused or stopped: the taskbar shows it */
int       wm_window_put(int id, const uint32_t *src, int pw, int ph, int x, int y, int w, int h);
/* (Ed10 V8) Part (x, y, w, h) of a pw x ph picture into window id at (ox + x, oy + y), clipped: a tab's page. */
int       wm_window_put_area(int id, const uint32_t *src, int pw, int ph, int x, int y, int w, int h, int ox, int oy);
void      wm_close_seen(int id);                         /* the program got its close event */
/* (Ed9 V10) A program's extra windows: opened without moving its threads
   to them, and kept until the program closes them (or ends). */
int       wm_open_extra_window(int w, int h, const char *title, bool resizable);
void      wm_close_window(int id);
void     *wm_window_console(int id);                     /* its keys */
void      wm_set_window_title(int id, const char *title);
/* A program asks for a new terminal with `command` typed into it. */
bool      wm_request_terminal(const char *command);

/* RESIZE: x, y = the picture's new size. WHEEL: value = the wheel (+ = down). */
enum { WM_EV_NONE, WM_EV_KEY, WM_EV_DOWN, WM_EV_UP, WM_EV_MOVE, WM_EV_CLOSE, WM_EV_RESIZE, WM_EV_WHEEL };
struct wm_event { int type, x, y, value; };   /* value: the key, the mouse buttons, or the wheel */
bool      wm_take_event(int id, struct wm_event *e);   /* a mouse event, if any */

/* (Ed7 V8) The kernel's own question, drawn on top of everything: only
   the kernel can open it, and programs can't draw over it or answer it.
   Waits for the user and returns the button's number (0 = first), or -1
   if there's no desktop. `def` is the button Enter picks (Esc picks the
   last). Questions from several threads wait their turn. */
/* (Ed7 V9) Brings window `id` to the front, from any thread. */
void wm_raise(int id);

int  wm_ask(const char *title, const char *text, const char *const *buttons, int nbuttons, int def);   /* 1-5 buttons */

/* Size of the first terminal window, for the main console at boot. */
void wm_first_window_size(size_t *cols, size_t *rows);

#endif
