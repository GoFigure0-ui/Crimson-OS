/* ed25519.h — digital signatures (Edition 8 V7): SHA-512 and Ed25519, as in
   FIPS 180-4 and RFC 8032.

   A signature proves two things about a file: that whoever holds a
   particular secret key made it, and that not one byte has changed since.
   Crimson OS has one public key built in (the "Crimson OS key"); a program
   signed with the secret key that goes with it is one you vouched for.

   This file needs nothing but <stdint.h> and <stddef.h>, so the very same
   code is built into the kernel (which only checks signatures) and into
   tools/crimson-sign on the Mac (which also makes keys and signs). */
#ifndef ED25519_H
#define ED25519_H

#include <stdint.h>
#include <stddef.h>

/* SHA-512, a piece at a time. */
struct sha512 { uint64_t h[8]; uint8_t buf[128]; size_t used; uint64_t total; };
void sha512_init(struct sha512 *s);
void sha512_add(struct sha512 *s, const void *data, size_t len);
void sha512_done(struct sha512 *s, uint8_t out[64]);

/* Checking a signature over a message that comes in pieces: start, add the
   message, then finish. 1 = genuine; 0 = not (wrong key, or changed). */
struct ed25519_check { struct sha512 hash; uint8_t sig[64], key[32]; };
void ed25519_check_start(struct ed25519_check *c, const uint8_t sig[64], const uint8_t key[32]);
void ed25519_check_add(struct ed25519_check *c, const void *data, size_t len);
int  ed25519_check_done(struct ed25519_check *c);

#ifdef ED25519_SIGNING
/* (The Mac's tools only.) seed: 32 random bytes, the secret. */
void ed25519_public_key(const uint8_t seed[32], uint8_t key[32]);
void ed25519_sign(const uint8_t seed[32], const void *msg, size_t len, uint8_t sig[64]);
#endif

#endif
