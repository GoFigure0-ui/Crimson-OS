/* stdlib.h — Crimson OS's small C library (Edition 8 V4), libc.c. */
#ifndef CRIMSON_STDLIB_H
#define CRIMSON_STDLIB_H
#include <stddef.h>
void *malloc(long size);                 /* (libmyos: sizes are long there) */
void  free(void *p);
void *calloc(size_t n, size_t size);
void *realloc(void *p, size_t size);
void  exit(int code) __attribute__((noreturn));
void  abort(void) __attribute__((noreturn));
int   abs(int v);
long  strtol(const char *s, char **end, int base);
unsigned long strtoul(const char *s, char **end, int base);
int   atoi(const char *s);
void  qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));
#endif
