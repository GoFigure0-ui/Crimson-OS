/* wnd.h — (Ed9 V10) winrun's windows, shared by user32.c (windows and
   messages), controls.c (buttons, text boxes, labels, lists) and dialog.c
   (dialogs, resources, MessageBox, the clipboard, the file dialogs).

   Every window, top-level or child, is a struct wnd. A top-level window
   is a Crimson window of its own (a program may have up to 8); a child
   window (a control) is drawn into its top-level window's picture, kept
   inside its own rectangle. Text is kept as UTF-8. */
#ifndef WND_H
#define WND_H
#include "win.h"

typedef i64 (WINAPI *wndproc)(HANDLE, unsigned, u64, i64);

/* Messages */
#define WM_CREATE 0x0001
#define WM_DESTROY 0x0002
#define WM_MOVE 0x0003
#define WM_SIZE 0x0005
#define WM_ACTIVATE 0x0006
#define WM_SETFOCUS 0x0007
#define WM_KILLFOCUS 0x0008
#define WM_ENABLE 0x000A
#define WM_SETTEXT 0x000C
#define WM_GETTEXT 0x000D
#define WM_GETTEXTLENGTH 0x000E
#define WM_PAINT 0x000F
#define WM_CLOSE 0x0010
#define WM_QUIT 0x0012
#define WM_ERASEBKGND 0x0014
#define WM_SHOWWINDOW 0x0018
#define WM_SETFONT 0x0030
#define WM_GETFONT 0x0031
#define WM_NCCREATE 0x0081
#define WM_NCDESTROY 0x0082
#define WM_NCHITTEST 0x0084
#define WM_GETDLGCODE 0x0087
#define WM_KEYDOWN 0x0100
#define WM_KEYUP 0x0101
#define WM_CHAR 0x0102
#define WM_SYSKEYDOWN 0x0104
#define WM_INITDIALOG 0x0110
#define WM_COMMAND 0x0111
#define WM_SYSCOMMAND 0x0112
#define WM_TIMER 0x0113
#define WM_CTLCOLOREDIT 0x0133
#define WM_CTLCOLORSTATIC 0x0138
#define WM_MOUSEMOVE 0x0200
#define WM_LBUTTONDOWN 0x0201
#define WM_LBUTTONUP 0x0202
#define WM_LBUTTONDBLCLK 0x0203
#define WM_MOUSEWHEEL 0x020A
#define WM_CUT 0x0300
#define WM_COPY 0x0301
#define WM_PASTE 0x0302
#define WM_CLEAR 0x0303
#define WM_USER 0x0400

/* Styles */
#define WS_POPUP 0x80000000u
#define WS_CHILD 0x40000000u
#define WS_VISIBLE 0x10000000u
#define WS_DISABLED 0x08000000u
#define WS_CAPTION 0x00C00000u
#define WS_BORDER 0x00800000u
#define WS_VSCROLL 0x00200000u
#define WS_HSCROLL 0x00100000u
#define WS_THICKFRAME 0x00040000u
#define WS_GROUP 0x00020000u
#define WS_TABSTOP 0x00010000u
#define WS_EX_CLIENTEDGE 0x00000200u
#define CS_DBLCLKS 0x0008
#define CW_USEDEFAULT ((int)0x80000000)

/* Errors */
#define ERROR_CLASS_ALREADY_EXISTS 1410
#define ERROR_CANNOT_FIND_WND_CLASS 1407
#define ERROR_INVALID_WINDOW_HANDLE 1400
#define ERROR_RESOURCE_NAME_NOT_FOUND 1814
#define ERROR_RESOURCE_TYPE_NOT_FOUND 1813

/* Dialog codes and command ids */
#define DLGC_WANTARROWS 0x0001
#define DLGC_WANTTAB 0x0002
#define DLGC_WANTALLKEYS 0x0004
#define DLGC_WANTCHARS 0x0080
#define DLGC_BUTTON 0x2000
#define DLGC_DEFPUSHBUTTON 0x0010
#define DLGC_UNDEFPUSHBUTTON 0x0020
#define DLGC_STATIC 0x0100
#define IDOK 1
#define IDCANCEL 2

/* Colours (Crimson's 0xRRGGBB) */
#define C_FACE   0xF0F0F0              /* a dialog's and a button's grey */
#define C_WINDOW 0xFFFFFF
#define C_TEXT   0x000000
#define C_GREY   0x6D6D6D              /* disabled text */
#define C_EDGE   0x7A7A7A
#define C_SELECT 0x0078D7              /* selected items */

struct wclass {
    int used, unicode;
    char name[64];
    unsigned style;
    wndproc proc;
    HANDLE brush;
    int extra;
    int builtin;                       /* 1: Crimson's own (BUTTON, EDIT, ...) */
};

#define WND_TEXT 256
struct wnd {
    int used, unicode, visible, enabled, destroyed;
    HANDLE h;
    int order;                         /* creation order: later ones are on top */
    struct wnd *parent;                /* NULL: a top-level window */
    struct wnd *owner;                 /* a top-level one's owner (a dialog's) */
    struct wclass *cls;
    wndproc proc;
    char text[WND_TEXT];               /* its title or caption (an EDIT keeps its own) */
    DWORD style, exstyle;
    int x, y, ww, wh;                  /* where and how big (a child: in its parent's client area) */
    int cw, ch;                        /* its client area */
    u64 userdata, id;
    BYTE extra[256];
    HANDLE font;
    int invalid, erase;
    LONG inv[4];
    /* A top-level window: its Crimson window and picture. */
    int crimson;                       /* its number (-1: not on screen yet) */
    struct picture pic;
    struct gpic gp;                    /* its picture for GDI (a child's: a view into its top's) */
    struct wnd *focus;                 /* the control with the keyboard in it */
    /* A dialog */
    int is_dialog, modal, ended;
    void *dlgproc;
    i64 result, msgresult, dlguser;
    HANDLE def_id;                     /* the default button's id */
    /* A control's own state (controls.c) */
    void *ctl;
};

/* user32.c */
struct wnd *wnd_of(HANDLE h);
struct wnd *wnd_top(struct wnd *w);
struct wnd *wnd_child_by_id(struct wnd *parent, u64 id);
struct wnd *wnd_next_child(struct wnd *parent, struct wnd *after);   /* children in order (NULL: first) */
i64    wnd_send(struct wnd *w, unsigned m, u64 wp, i64 lp);
i64    wnd_send_as(struct wnd *w, unsigned m, u64 wp, i64 lp, int wide);   /* text turned into the window's kind (A or W) */
HANDLE wnd_create(DWORD ex, const void *cls, const void *title, DWORD style, int x, int y, int w, int h,
                  HANDLE parent, u64 menu_or_id, void *param, int wide);
BOOL   wnd_destroy(struct wnd *w);
BOOL   wnd_show(struct wnd *w, int cmd);
void   wnd_invalidate(struct wnd *w, int erase);
void   wnd_post(HANDLE h, unsigned m, u64 wp, i64 lp);
void   wnd_set_focus(struct wnd *w);
int    wnd_get_message(void *msg, int remove, int wait);   /* the message loop's core (a struct msg) */
i64    wnd_dispatch(const void *msg);
int    wnd_translate(const void *msg);
HANDLE wnd_dc(struct wnd *w);           /* a DC on its client area */
void   wnd_dc_done(HANDLE dc);
void   wnd_text_set(struct wnd *w, const void *s, int wide);   /* its title, from the program's text */
long   wnd_text_get(const char *utf8, void *buf, long room, int wide);   /* -> the program's text; its length */
long   wnd_text_len(const char *utf8, int wide);
int    wnd_open_crimson(struct wnd *w, int extra);
struct msg_ { HANDLE hwnd; unsigned message, pad; u64 w; i64 l; DWORD time; LONG ptx, pty; DWORD priv; };
extern volatile int wnd_quit_pending;
extern int wnd_quit_code;

/* controls.c */
void controls_register(void);
i64 WINAPI control_dlgcode(struct wnd *w);

/* dialog.c */
int  dialog_is_message(struct wnd *dlg, const struct msg_ *m);    /* IsDialogMessage: 1 = it took it */
i64  dialog_default(struct wnd *w, unsigned m, u64 wp, i64 lp);   /* DefDlgProc */

/* Bits of the program's text, both ways */
#define TEXT_FROM(p, wide, out) do { if (!(p)) (out)[0] = 0; else if (wide) win_utf16_to_utf8((const WORD *)(p), -1, (out), sizeof (out)); \
                                     else { long _i = 0; for (; ((const char *)(p))[_i] && _i < (long)sizeof (out) - 1; _i++) (out)[_i] = ((const char *)(p))[_i]; (out)[_i] = 0; } } while (0)

#endif
