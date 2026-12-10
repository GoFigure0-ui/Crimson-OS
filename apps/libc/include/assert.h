/* assert.h — Crimson OS's small C library (Edition 8 V4). */
#ifndef CRIMSON_ASSERT_H
#define CRIMSON_ASSERT_H
void crimson_assert_failed(const char *what, const char *file, int line) __attribute__((noreturn));
#ifdef NDEBUG
#define assert(x) ((void)0)
#else
#define assert(x) ((x) ? (void)0 : crimson_assert_failed(#x, __FILE__, __LINE__))
#endif
#endif
