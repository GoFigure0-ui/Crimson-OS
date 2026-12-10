/* fenv.h — Crimson OS's small C library (Edition 8 V8): the rounding mode
   of floating-point arithmetic (SSE's MXCSR register). */
#ifndef CRIMSON_FENV_H
#define CRIMSON_FENV_H
#define FE_TONEAREST  0x0000
#define FE_DOWNWARD   0x2000
#define FE_UPWARD     0x4000
#define FE_TOWARDZERO 0x6000
static inline int fegetround(void) { unsigned m; __asm__ volatile ("stmxcsr %0" : "=m"(m)); return (int)(m & 0x6000); }
static inline int fesetround(int r) {
    unsigned m;
    __asm__ volatile ("stmxcsr %0" : "=m"(m));
    m = (m & ~0x6000u) | ((unsigned)r & 0x6000u);
    __asm__ volatile ("ldmxcsr %0" : : "m"(m));
    return 0;
}
#endif
