/* package.h — a Crimson OS program, packed for downloading (Edition 8 V7).

   A .crimson file is this 512-byte header followed by the program itself
   (the same ELF file the build makes for programs on the CD). The header
   says what it is and who it's from, and carries a signature: Ed25519
   (ed25519.h) over the whole file, with the 64 signature bytes counted as
   zeros. A program signed with the Crimson OS key (keys/) is one you
   vouched for; key all zeros means nobody signed it.

   tools/crimson-sign makes these; programs.c checks and installs them.
   Numbers are little-endian. */
#ifndef PACKAGE_H
#define PACKAGE_H

#include <stdint.h>

#define PACKAGE_MAGIC   "CRIMSON1"
#define PACKAGE_HEADER  512
#define PACKAGE_MAX     (16u << 20)        /* 16 MB, header and program together */
#define PKG_ELF         0                  /* (older packages have 0 here) */
#define PKG_WINDOWS     1

struct package {
    char     magic[8];          /* "CRIMSON1" */
    uint32_t header_size;       /* 512 */
    uint32_t program_size;      /* the ELF file's bytes, after the header */
    char     name[32];          /* what you type to run it: a-z, 0-9, '-' and '_' */
    char     publisher[64];     /* who it says it's from (only the signature proves it) */
    char     about[256];        /* one or two lines about it */
    uint8_t  windowed;          /* 1 = it opens a window (an app in the sidebar) */
    uint8_t  format;            /* (Ed9 V3) PKG_ELF: a Crimson program; PKG_WINDOWS: a Windows .exe (winrun runs it) */
    uint8_t  reserved[46];
    uint8_t  key[32];           /* the public key that signed it; all 0 = not signed */
    uint8_t  signature[64];
} __attribute__((packed));

_Static_assert(sizeof(struct package) == PACKAGE_HEADER, "the package header is 512 bytes");

#endif
