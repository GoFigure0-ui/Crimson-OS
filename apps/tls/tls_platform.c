/* tls_platform.c — what Mbed TLS needs from Crimson OS (Edition 8 V4):
   random numbers (only the CPU's hardware generator, through the kernel),
   the date for checking certificates, and a millisecond clock. */
#include <stddef.h>
#include <string.h>
#include <time.h>
#include "mbedtls/build_info.h"
#include "mbedtls/platform_time.h"
#include "../myos.h"

/* Mbed TLS's entropy source: fills output with len bytes. 0 = done. */
int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen) {
    (void)data;
    size_t done = 0;
    while (done < len) {
        size_t n = len - done > 4096 ? 4096 : len - done;
        if (random_bytes(output + done, (long)n) != 0) { *olen = done; return -1; }
        done += n;
    }
    *olen = done;
    return 0;
}

struct tm *mbedtls_platform_gmtime_r(const mbedtls_time_t *tt, struct tm *tm_buf) {
    time_t t = (time_t)*tt;
    return gmtime_r(&t, tm_buf);
}

mbedtls_ms_time_t mbedtls_ms_time(void) { return (mbedtls_ms_time_t)uptime_ms(); }
