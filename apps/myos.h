/* myos.h — everything a MyOS program can ask MyOS for (libmyos.c).
   Programs are ordinary C, built on the Mac by `make` and put on the CD. */
#ifndef MYOS_H
#define MYOS_H

/* Printing */
void print(const char *s);
void print_char(char c);
void print_num(long n);
void clear_screen(void);
void set_color(int colour);          /* 1-15, like the 'color' command; 0 = back to normal */

/* Keys */
int  getkey(void);                   /* waits for a key */
int  key_waiting(void);              /* 1 if a key is waiting */
int  read_line(char *buf, int max);  /* a line of text, with Backspace; returns its length */

/* Time */
void sleep_ms(long ms);
long uptime_ms(void);

/* Memory */
void *malloc(long size);             /* 0 if there's no more */
void  free(void *ptr);

/* Files and folders. Paths work like in the shell ("notes", "/a/b", "../x"),
   starting from the folder the program was run in. Functions returning
   long/int give a negative number on failure: error_text() says what. */
long file_read(const char *path, long offset, void *buf, long len);   /* bytes read */
long file_write(const char *path, const void *buf, long len);         /* create or replace */
long file_append(const char *path, const void *buf, long len);        /* create or add to the end */
long file_size(const char *path);
int  is_folder(const char *path);                                     /* 1 yes, 0 no (or missing) */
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
void window_show(struct picture *pic);
void window_show_part(struct picture *pic, int x, int y, int w, int h);   /* faster, for small changes */

/* What happened: a key, the mouse (x, y inside the picture), or the close
   box. wait_event() waits up to wait_ms; 1 = got one, 0 = nothing yet. */
enum { EVENT_NONE, EVENT_KEY, EVENT_MOUSE_DOWN, EVENT_MOUSE_UP, EVENT_MOUSE_MOVE, EVENT_CLOSE };
struct event { int type, x, y, key; };
int  wait_event(struct event *e, long wait_ms);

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

/* Ending */
void exit(int code) __attribute__((noreturn));

/* Small helpers */
long str_to_num(const char *s);
int  str_len(const char *s);
int  str_eq(const char *a, const char *b);
unsigned random_number(void);        /* not secure, just for games */

#endif
