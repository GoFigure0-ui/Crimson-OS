/* myos.h — everything a MyOS program can ask MyOS for (libmyos.c).
   Programs are ordinary C, built on the Mac by `make` and put on the CD. */
#ifndef MYOS_H
#define MYOS_H

/* Printing */
void print(const char *s);
void print_char(char c);
void print_num(long n);
void print_text(const char *s, long len);   /* (Ed9 V1) exactly len characters */
void clear_screen(void);
void set_color(int colour);          /* 1-15, like the 'color' command; 0 = back to normal */

/* Keys */
int  getkey(void);                   /* waits for a key */
int  key_waiting(void);              /* 1 if a key is waiting */
int  read_line(char *buf, int max);  /* a line of text, with Backspace; returns its length */

/* (Ed9 V5) Sound. A voice plays your samples: rate Hz (e.g. 44100),
   1 or 2 channels, 8 bits (unsigned) or 16 (signed). sound_write takes
   what fits (it waits up to 0.1 s when the voice is full), so write in
   pieces and check for keys in between. */
int  sound_open(int rate, int channels, int bits);   /* a voice >= 0, or negative */
long sound_write(int voice, const void *data, long len);   /* bytes taken */
int  sound_finish(int voice);                        /* waits until it has played, then closes */
int  sound_close(int voice);                         /* stops it now */
long sound_waiting(int voice);                       /* ms still to play */
void beep(int hz, int ms);                           /* a tone; returns when it has played */
int  sound_pause(int voice, int on);                 /* (Ed11 V1) 1: silent at once, and keeps its place; 0: goes on */
int  sound_forget(int voice);                        /* what's waiting isn't played (to jump elsewhere in a song) */

/* (Ed11 V1) A program that plays music says what it's playing, a few times
   a second: the taskbar and the Sound app show it. The answer is what the
   user asked for with their buttons since the last time, or 0. */
enum { PLAYER_PLAYING = 1, PLAYER_PAUSED };          /* playing: one of these, or 0 = stopped */
enum { PLAYER_TOGGLE = 1, PLAYER_NEXT, PLAYER_BACK, PLAYER_PAUSE };
int  player_report(const char *title, int playing, long at_ms, long long_ms);

/* (Ed11 V1) The sound settings, how loud each of the equalizer's bands is,
   and what's playing. Any program that isn't sandboxed may look; only the
   Sound app (mixer) may change them. */
#define SOUND_BANDS 7                                /* 63, 160, 400 Hz, 1, 2.5, 6.3 and 16 kHz */
struct sound_state {
    int  card, volume, left, right, linked;          /* 0-100; linked: left and right move together */
    int  band[SOUND_BANDS];                          /* dB, -12 to 12 */
    int  level[SOUND_BANDS];                         /* 0 to 32767, or more */
    int  playing;
    long at_ms, long_ms;
    char title[80];
};
enum { SOUND_VOLUME, SOUND_LEFT, SOUND_RIGHT, SOUND_LINKED, SOUND_BAND, SOUND_KEEP = 100, SOUND_ASK = 200 };   /* SOUND_BAND + 0..6; KEEP: also after a restart; ASK: PLAYER_TOGGLE... */
int  sound_get(struct sound_state *s);
int  sound_set(int what, int value);

/* (Ed9 V7) Reserved memory, as Windows' VirtualAlloc has it: reserve a
   range of addresses (64 KiB-aligned), then commit pages in it, which only
   then use memory. Protection: VM_NONE, VM_READ or VM_READ_WRITE (memory
   from here is never runnable). Results: an address or 0 and up, or
   negative: -1 bad request, -2 no memory or room, -20 not allowed. */
#define VM_RESERVE 1
#define VM_COMMIT  2
#define VM_STACK_REGION 0x100                         /* its lowest page is a stack's guard */
#define VM_NONE 0
#define VM_READ 1
#define VM_READ_WRITE 3
struct vm_info {
    unsigned long base, alloc_base, size;
    unsigned state, prot, alloc_flags, pad;          /* state: 0 free, 1 reserved, 2 committed */
    unsigned long process_kb;                         /* all of this program's memory, as the Monitor counts it */
};
long vm_alloc(unsigned long addr, unsigned long size, int how, int prot);
long vm_protect(unsigned long addr, unsigned long size, int prot);   /* the old protection */
long vm_decommit(unsigned long addr, unsigned long size);
long vm_release(unsigned long base);
long vm_query(unsigned long addr, struct vm_info *out);

/* (Ed9 V8) Threads: a program may run up to 16 at once, all sharing its
   memory. thread_new() starts fn(arg) on a stack of its own (256 KB that
   grows as it's used) and returns its id (negative: refused). A thread
   ends when fn returns, or with thread_end(); the program ends when its
   last thread does, or at once when any thread calls exit().
   thread_join() waits for a thread to end (ms: 0xFFFFFFFF = forever): 0
   it has, 2 time ran out. */
long thread_new(void (*fn)(void *), void *arg);
void thread_end(int code) __attribute__((noreturn));
int  thread_join(long id, unsigned long ms);
long thread_self(void);
/* The raw call: start at `rip` (in the program's code) with stack top
   `rsp` (16-byte aligned) and `arg` in rdi (and rcx). */
long thread_create_raw(void *rip, unsigned long rsp, void *arg);
/* Waiting on a word ("futex"): wait_addr sleeps while *addr == expected,
   until wake_addr(addr) or ms pass. 0 woken, 1 it wasn't expected, 2 time
   ran out. */
int  wait_addr(volatile unsigned *addr, unsigned expected, unsigned long ms);
void wake_addr(volatile unsigned *addr);
/* A lock for threads (malloc and free use one). */
struct lock { volatile unsigned v; };
#define LOCK_INIT { 0 }
void lock_take(struct lock *l);
void lock_give(struct lock *l);

/* Time */
void sleep_ms(long ms);
long uptime_ms(void);
long asked_ms(void);      /* how long this program has waited for the user to answer "allow the internet?" */

/* Memory */
void *malloc(long size);             /* 0 if there's no more */
void  free(void *ptr);
long  malloc_size(void *ptr);        /* how big a block from malloc() is (at least what was asked) */
void  malloc_debug(int on);          /* (Ed10 V4) freed memory filled with 0x5A and held back a while: finds use after free */
void  malloc_stats(long *taken, long *waiting, long *held);   /* (Ed10 V5) from MyOS so far; freed, waiting for reuse; held by malloc_debug */

/* Files and folders. Paths work like in the shell ("notes", "/a/b", "../x"),
   starting from the folder the program was run in. Functions returning
   long/int give a negative number on failure: error_text() says what. */
long file_read(const char *path, long offset, void *buf, long len);   /* bytes read */
long file_write(const char *path, const void *buf, long len);         /* create or replace */
long file_append(const char *path, const void *buf, long len);        /* create or add to the end */
long file_size(const char *path);
long file_write_at(const char *path, long offset, const void *buf, long len);   /* (Ed9 V4) inside a file (made if missing) */
long file_truncate(const char *path, long size);                      /* (Ed9 V4) cut short, or grow with zeros */
int  is_folder(const char *path);
int  file_info(const char *path, long *size);                         /* (Ed9 V4) 1 folder, 0 file, or negative */                                     /* 1 yes, 0 no (or missing) */
int  file_delete(const char *path);                                   /* a file, or an empty folder */
int  make_folder(const char *path);
int  file_rename(const char *from, const char *to);                   /* also moves */
struct entry { char name[64]; long size; int is_dir; int reserved; };
int  list_folder(const char *path, long *cursor, struct entry *e);    /* start with *cursor = 0; 1 = got one, 0 = no more */
const char *error_text(long error);

/* Keys getkey() and events give besides ordinary characters */
#define KEY_ESCAPE 0x1B
#define KEY_UP     0x84
#define KEY_DOWN   0x85
#define KEY_LEFT   0x86
#define KEY_RIGHT  0x87
#define KEY_HOME   0x88
#define KEY_END    0x89
#define KEY_DELETE 0x8A
#define KEY_PAGE_UP   0x80
#define KEY_PAGE_DOWN 0x81
#define KEY_CTRL(c) ((c) & 0x1F)             /* e.g. KEY_CTRL('s') */

/* Date and time, from the PC's clock. weekday: 0 = Sunday ... 6 = Saturday. */
struct date_time { int year, month, day, hour, minute, second, weekday; };
int  date_time(struct date_time *t);             /* 0, or negative if the clock can't be read */

/* ---------- Windows (Edition 7 V3) ----------
   A program can open one window on the desktop. It draws into a picture
   in its own memory, then window_show() puts it on screen. Colours are
   0xRRGGBB, like on the web. Once a program has a window, the terminal
   that started it carries on without it. */
struct picture { int width, height; unsigned *pixels; };
int  window_open(int width, int height, const char *title, struct picture *pic);   /* 0 = done */
/* (Edition 7 V4) A window the user can resize (and maximize). It's made to
   fit the screen, so check pic->width and pic->height. After a resize you
   get EVENT_RESIZE (x, y = the new size): call window_resize() with it
   and draw everything again. */
int  window_open_resizable(int width, int height, const char *title, struct picture *pic);
int  window_resize(struct picture *pic, int width, int height);   /* a new, black picture */
void window_title(const char *title, const char *task);   /* new title; task = taskbar name (0 = same) */
void window_show(struct picture *pic);
void window_show_part(struct picture *pic, int x, int y, int w, int h);   /* faster, for small changes */

/* What happened: a key, the mouse (x, y inside the picture), or the close
   box. wait_event() waits up to wait_ms; 1 = got one, 0 = nothing yet. */
enum { EVENT_NONE, EVENT_KEY, EVENT_MOUSE_DOWN, EVENT_MOUSE_UP, EVENT_MOUSE_MOVE, EVENT_CLOSE,
       EVENT_RESIZE, EVENT_WHEEL };      /* WHEEL: key = how far, positive = down */
/* MOUSE_DOWN: key = the buttons, plus EVENT_CTRL if Ctrl is held (Ed8 V6). */
#define EVENT_CTRL 0x100
/* MOUSE_MOVE: key = the buttons held. With none (Ed8 V5), the pointer is just
   passing over the window; with the left one, it's a drag. */
struct event { int type, x, y, key; };
int  wait_event(struct event *e, long wait_ms);
/* (Ed9 V10) Several windows: a program may open up to 8, by number (0 is
   its first). Each event says which: EVENT_WINDOW(e), and its kind is
   EVENT_KIND(e) (with one window, type is the kind as before). */
#define EVENT_WINDOW(e) ((e)->type >> 16)
#define EVENT_KIND(e)   ((e)->type & 0xFFFF)
#define WINDOW_RESIZABLE 1
#define WINDOW_EXTRA     2                   /* not the first even if it comes first (it can be closed) */
int  window_new(int width, int height, const char *title, int flags, struct picture *pic);   /* its number, or negative */
int  window_new_size(int n, struct picture *pic);    /* after EVENT_RESIZE: a new (black) picture of its new size */
void window_put(int n, struct picture *pic, int x, int y, int w, int h);   /* (w = h = 0: all of it) */
void window_retitle(int n, const char *title);
int  window_close(int n);                            /* an extra one (not 0) */
/* (Ed9 V10) Modifier keys held now: 1 Shift, 2 Ctrl, 4 Alt. */
#define MOD_SHIFT_KEY 1
#define MOD_CTRL_KEY  2
#define MOD_ALT_KEY   4
int  key_mods(void);
/* (Ed10 V1) A program's report of its own crash, for the crash log
   (`crashes`): once per run, under its own name. */
int  crash_note(const char *what);

/* (Ed10 V8) Tabs: a program may start copies of itself, each in a strict
   sandbox (no files, windows, clipboard, sound, terminal or programs; the
   internet as its parent may), and talk to them by messages. tab_start()
   returns the tab's number (1..; at most 8); in the tab, its parent is 0.
   chan_send() sends a message (1..64 KB): 0, or CHAN_FULL (no room yet:
   try again later) or CHAN_GONE. chan_recv() takes the next: its length,
   0 if none, CHAN_SMALL (too big for room: it stays), or CHAN_GONE.
   wait_event() says EVENT_MESSAGE (x: the channel) when one arrives, and
   in the parent EVENT_TAB_ENDED (x: the tab, y: its exit code, key: how).
   tab_lend() lets the tab draw in part of a window (w or h 0: nowhere);
   the tab draws with tab_show(), from a picture of exactly that size
   (all of it if w and h are 0): 0 done, 1 the lent part has another
   size, 2 nothing is lent. tab_stop() ends a tab. */
enum { EVENT_MESSAGE = 8, EVENT_TAB_ENDED = 9 };
enum { TAB_EXITED, TAB_CRASHED, TAB_STOPPED };
#define CHAN_FULL  (-11)
#define CHAN_SMALL (-7)
#define CHAN_GONE  (-32)
#define CHAN_MSG_MAX 65536
int  tab_start(const char *args);
long chan_send(int ch, const void *msg, long len);
long chan_recv(int ch, void *buf, long room);
int  tab_stop(int tab);
int  tab_lend(int tab, int window, int x, int y, int w, int h);
int  tab_show(struct picture *pic, int x, int y, int w, int h);

/* Starting other programs (Edition 7 V4): launch() starts a program from
   the CD, with arguments; open_terminal() opens a terminal window and
   types a command into it (e.g. "edit /notes"). 0 = done. */
int  launch(const char *program, const char *args);
int  open_terminal(const char *command);

/* Drawing on a picture (anything outside it is cut off) */
void draw_pixel(struct picture *p, int x, int y, unsigned colour);
void fill_rect(struct picture *p, int x, int y, int w, int h, unsigned colour);
void draw_rect(struct picture *p, int x, int y, int w, int h, unsigned colour);   /* outline, 1 pixel */
void draw_line(struct picture *p, int x0, int y0, int x1, int y1, unsigned colour);
void draw_circle(struct picture *p, int cx, int cy, int r, unsigned colour);
void fill_circle(struct picture *p, int cx, int cy, int r, unsigned colour);
/* Text in MyOS's 8x16 font, `scale` times bigger (1 = normal); returns its width. */
int  draw_text(struct picture *p, int x, int y, const char *s, unsigned colour, int scale);
int  text_width(const char *s, int scale);
/* (Edition 7 V6) The font itself: 256 characters x 16 rows, one byte per
   row, the top bit leftmost. For programs that draw a lot of text fast. */
const unsigned char *font_8x16(void);

/* The clipboard (Edition 7 V6), shared by all programs: up to 256 KB of
   text. clipboard_get() fills buf with up to `room` bytes and returns
   the clipboard's whole length (0 = empty). */
int  clipboard_set(const char *text, long len);
long clipboard_get(char *buf, long room);

/* ---------- The internet (Edition 8 V3) ----------
   A connection to a computer on the internet (TCP). The first time, the
   user is asked whether this program may use the internet; a sandboxed
   one can't. Errors are negative (error_text() says what). */
int  net_connect(const char *host, int port);            /* a handle >= 0 */
long net_send(int h, const void *data, long len);         /* bytes sent */
long net_recv(int h, void *buf, long max, long wait_ms);  /* bytes; 0 = they closed; -31 = nothing in time */
void net_close(int h);

/* (Edition 8 V4) Random bytes good enough for encryption keys, from the
   CPU's hardware generator; up to 4096 at a time. 0 = done; negative if
   the computer has no such generator. */
int  random_bytes(void *buf, long len);

/* ---------- Downloaded programs (Edition 8 V7) ----------
   A program from the internet comes as a .crimson file. Installing it is
   the kernel's job: install_program() hands it the file, and Crimson OS
   itself asks you (signed by Crimson OS: install or not; not signed: how far
   to trust it). 0 = installed; negative: error_text() says why (e.g. you
   said no). uninstall_program() asks you too. */
enum { PROGRAM_SIGNED, PROGRAM_TRUSTED, PROGRAM_MILD, PROGRAM_INTERNET_ONLY, PROGRAM_STRICT };
struct program_info { char name[32], publisher[64], about[128]; int windowed, trust; unsigned size; };
int install_program(const char *path);
int uninstall_program(const char *name);
int program_info(int i, struct program_info *out);   /* the i-th installed one: 1, or 0 past the end */

/* ---------- Window pieces (Edition 7 V4, libui.c) ----------
   Buttons, a text box and dialogs in the MyOS look, for programs with
   windows. Dialogs wait for an answer themselves; they draw over your
   picture, so set ui_redraw to a function that draws your whole window:
   it's called when the dialog goes, and after a resize. */
#define UI_BG    0x000000
#define UI_FG    0xC2C3C7
#define UI_DIM   0x5F5E5A
#define UI_RED   0xFF004D
#define UI_WHITE 0xFFFFFF
extern void (*ui_redraw)(void);
/* (Ed10 V8) Events a dialog doesn't use (a tab's messages: EVENT_MESSAGE and up)
   go here while it's open, so a program can keep them for afterwards. */
extern void (*ui_other_event)(struct event *e);
extern struct picture *ui_picture;           /* the picture dialogs draw on (set it) */

enum { UI_NORMAL, UI_ACTIVE, UI_OFF };
void ui_button(struct picture *p, int x, int y, int w, int h, const char *label, int state);
int  ui_inside(int px, int py, int x, int y, int w, int h);

struct text_box { char text[1024]; int len, cursor, scroll, anchor; };   /* (Ed8 V5: room for web addresses; V6: anchor = where the selection starts) */
void text_box_set(struct text_box *t, const char *s);
int  text_box_key(struct text_box *t, int key);       /* 1 = Enter, -1 = Esc, 0 = anything else */
void text_box_click(struct text_box *t, int x);       /* x from the box's left edge */
void text_box_drag(struct text_box *t, int x);        /* (Ed8 V6) the mouse dragged to x: selects */
void text_box_select_all(struct text_box *t);         /* (Ed8 V6) also Ctrl+A; typing then replaces it all */
void text_box_draw(struct picture *p, struct text_box *t, int x, int y, int w, int focused);

/* A question with buttons: "Save|Don't save|Cancel". Returns the button's
   number (0 = the first), or -1 for Esc / the close box. */
int  ask_choice(const char *title, const char *message, const char *buttons);
/* Asks for a line of text (answer starts as what's in it). 1 = OK, 0 = cancelled. */
int  ask_text(const char *title, const char *message, char *answer, int max);
/* Says something, with an OK button. */
void tell(const char *title, const char *message);

/* Ending */
void exit(int code) __attribute__((noreturn));

/* Small helpers */
long str_to_num(const char *s);
int  str_len(const char *s);
int  str_eq(const char *a, const char *b);
unsigned random_number(void);        /* not secure, just for games */

/* (Ed9 V1) For winrun only (apps/winrun), which runs Windows programs:
   where the .exe's bytes and its image's room are, and locking each part
   of the image once (prot: 1 read, 2 write, 4 run). */
struct win_info {
    unsigned long raw, raw_size, image, image_size;
    unsigned long stack_lo, stack_hi;           /* (Ed9 V2) */
    char args[512];                             /* (Ed9 V2) the arguments as typed */
    char cdrive[256];                           /* (Ed9 V4) the folder that is its C: drive */
    char cwd[256];                              /* (Ed9 V4) the folder it starts in */
};
struct win_seal { unsigned int rva, len, prot; };
int win_info(struct win_info *out);
int win_seal(const struct win_seal *parts, long n);
int win_set_teb(void *teb);                     /* (Ed9 V2) where gs: points (the thread block) */
int win_set_exc(void *handler);                 /* (Ed9 V9) where the program's faults go (winrun's code) */
int win_resume(const void *context);            /* (Ed9 V9) carry on from a Windows CONTEXT (returns only if refused) */
int win_protect(void *addr, long len, int writable);   /* (Ed9 V2) data only, after the seal */

#endif
