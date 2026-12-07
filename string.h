/* string.h — the few C library string/memory functions the kernel needs.
   There's no standard library in a kernel, so we write our own. */
#ifndef STRING_H
#define STRING_H

#include <stddef.h>

size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
void  *memset(void *dest, int value, size_t n);
void  *memcpy(void *dest, const void *src, size_t n);
void  *memmove(void *dest, const void *src, size_t n);
int    memcmp(const void *a, const void *b, size_t n);

#endif
