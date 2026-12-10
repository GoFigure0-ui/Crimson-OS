/* stdio.h — Crimson OS's small C library (Edition 8 V4), libc.c.
   Formatting into memory (snprintf) is complete enough for real code;
   printing goes to the program's terminal. There are no FILE streams yet
   (files are libmyos's file_read/file_write): stdout and stderr exist so
   code that names them builds, and both print to the terminal. */
#ifndef CRIMSON_STDIO_H
#define CRIMSON_STDIO_H
#include <stddef.h>
#include <stdarg.h>
typedef struct crimson_file FILE;
extern FILE *stdout, *stderr;
#define EOF (-1)
int snprintf(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
int printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int fprintf(FILE *f, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int puts(const char *s);
int putchar(int c);
/* (Ed8 V8) to the terminal, for stdout and stderr */
int fputc(int c, FILE *f);
int fputs(const char *s, FILE *f);
size_t fwrite(const void *p, size_t size, size_t n, FILE *f);
#define putc fputc
#endif
