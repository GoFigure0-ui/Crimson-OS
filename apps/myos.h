/* myos.h — everything a MyOS program can ask MyOS for (libmyos.c).
   Programs are ordinary C, built on the Mac by `make` and put on the CD. */
#ifndef MYOS_H
#define MYOS_H

/* Printing */
void print(const char *s);
void print_char(char c);
void print_num(long n);
void clear_screen(void);
void set_color(int colour);          /* 1-15, like the 'color' command */

/* Keys */
int  getkey(void);                   /* waits for a key */
int  key_waiting(void);              /* 1 if a key is waiting */
int  read_line(char *buf, int max);  /* a line of text, with Backspace; returns its length */

/* Time */
void sleep_ms(long ms);
long uptime_ms(void);

/* Ending */
void exit(int code) __attribute__((noreturn));

/* Small helpers */
long str_to_num(const char *s);
int  str_len(const char *s);
int  str_eq(const char *a, const char *b);
unsigned random_number(void);        /* not secure, just for games */

#endif
