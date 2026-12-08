/* ui.h — the Edition 6 look: the boot screen, and the desktop with the
   terminal window and the taskbar. Does nothing in text mode. */
#ifndef UI_H
#define UI_H

/* After gfx_init(), before console_init(): lays out the screen and tells
   the console where its text goes. */
void ui_init(void);

/* Once the timer runs: the logo slides up and settles. Boot messages then
   show quietly at the bottom until ui_boot_finish() brings up the desktop. */
void ui_boot_start(void);
void ui_boot_finish(void);

/* The window's title and its name in the taskbar, e.g. "EDITOR: NOTES"
   and "Editor". NULL, NULL puts back the terminal's. */
void ui_set_window(const char *title, const char *task_name);

#endif
