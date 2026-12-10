/* signing.h — which programs Crimson OS vouches for (Edition 7 V10).

   When Crimson OS is built, every program's SHA-256 fingerprint goes into
   the kernel itself (tools/mksigned.py makes apps/build/signed_apps.h).
   Before a program starts, its fingerprint is worked out again and looked
   up: a program on the list whose bytes changed is refused; one that
   isn't on the list at all is "not signed by Crimson OS". (Ed8 V7)
   Downloaded programs carry a real signature instead (ed25519.h,
   programs.h). Safe mode runs only signed programs. */
#ifndef SIGNING_H
#define SIGNING_H

#include <stddef.h>
#include <stdint.h>

enum sign_result { SIGNED, NOT_SIGNED, CHANGED };
enum sign_result signing_check(const char *name, const void *data, size_t len);

/* SHA-256 of len bytes into out[32]. */
void sha256(const void *data, size_t len, uint8_t out[32]);

#endif
