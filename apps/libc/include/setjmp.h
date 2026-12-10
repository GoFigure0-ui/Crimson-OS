/* setjmp.h — Crimson OS's small C library (Edition 8 V8), using gcc's built-in versions. */
#ifndef CRIMSON_SETJMP_H
#define CRIMSON_SETJMP_H
typedef void *jmp_buf[5];
#define setjmp(b)     __builtin_setjmp(b)
#define longjmp(b, v) __builtin_longjmp(b, 1)
#endif
