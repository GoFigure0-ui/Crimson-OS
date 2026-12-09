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

/* Ending */
void exit(int code) __attribute__((noreturn));

/* Small helpers */
long str_to_num(const char *s);
int  str_len(const char *s);
int  str_eq(const char *a, const char *b);
unsigned random_number(void);        /* not secure, just for games */

#endif
