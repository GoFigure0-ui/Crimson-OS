/* ui.h — the Edition 6 boot screen, which hands over to the desktop
   (wm.c) at the end. Does nothing in text mode. */
#ifndef UI_H
#define UI_H

/* After gfx_init(), before console_init(): lays out the screen and tells
   the console where its text goes. */
void ui_init(void);

/* Once the timer runs: the logo slides up and settles. Boot messages then
   show quietly at the bottom until ui_boot_finish() brings up the desktop. */
void ui_boot_start(void);
void ui_boot_step(const char *what);   /* (Ed11 V2) what it's busy with, small under the logo: if it ever hangs, you can see where */
void ui_boot_wait(void);          /* (Ed7 V10) until the boot screen has had its time */
void ui_boot_finish(void);

/* The window's title and its name in the taskbar, e.g. "EDITOR: NOTES"
   and "Editor". NULL, NULL puts back the terminal's. */
void ui_set_window(const char *title, const char *task_name);

#endif
