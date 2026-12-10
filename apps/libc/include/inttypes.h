/* inttypes.h — Crimson OS's small C library (Edition 8 V4): printf
   formats for the fixed-size integer types (on x86-64, long is 64 bits). */
#ifndef CRIMSON_INTTYPES_H
#define CRIMSON_INTTYPES_H
#include <stdint.h>
#define PRId8  "d"
#define PRId16 "d"
#define PRId32 "d"
#define PRId64 "ld"
#define PRIu8  "u"
#define PRIu16 "u"
#define PRIu32 "u"
#define PRIu64 "lu"
#define PRIx8  "x"
#define PRIx16 "x"
#define PRIx32 "x"
#define PRIx64 "lx"
#define PRIX32 "X"
#define PRIX64 "lX"
#define PRIi32 "i"
#define PRIi64 "li"
#endif
