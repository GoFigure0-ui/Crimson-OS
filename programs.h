/* programs.h — programs you download and install (Edition 8 V7).

   A downloaded program comes as a .crimson package (package.h). Installing
   it is the kernel's job, never a program's: the kernel reads the package,
   checks its signature, and asks you itself (wm_ask, which programs can't
   fake or answer):
     - signed with the Crimson OS key: install it or not;
     - not signed (or signed by a key Crimson OS doesn't know): how far to
       trust it, one of
         trust it        like Crimson OS's own programs
         mild sandbox    its own folder; asks before anything else, and
                         before using the internet
         internet only   its own folder and the internet, nothing else
         strict sandbox  its own folder and nothing else; never asks
       or don't install it.
   Installed programs, and what you chose, are kept where only the kernel
   can reach: /system/programs. Each time one starts, it's checked again:
   a signature that no longer matches, or a file that changed since you
   installed it, and it doesn't run. Safe mode runs only signed ones. */
#ifndef PROGRAMS_H
#define PROGRAMS_H

#include <stdbool.h>
#include <stdint.h>

enum trust { TRUST_SIGNED, TRUST_FULL, TRUST_MILD, TRUST_NET, TRUST_STRICT };

struct installed {
    char     name[32], publisher[64], about[128];
    bool     windowed;
    uint8_t  trust;                 /* enum trust */
    uint32_t size;                  /* the package, in bytes */
    uint8_t  sha[32];               /* its SHA-256 when installed */
};

/* Results (negative, as programs see them; error_text() in libmyos knows them). */
#define PROG_CANCELLED   (-40)      /* you said no */
#define PROG_NOT_PACKAGE (-41)      /* not a Crimson OS program, or damaged */
#define PROG_BROKEN_SIG  (-42)      /* signed, but changed since */
#define PROG_NAME_TAKEN  (-43)      /* a built-in command or program has that name */
#define PROG_SAFE_MODE   (-44)      /* safe mode installs and runs only signed programs */
#define PROG_FULL        (-45)      /* too many installed */
#define PROG_NO_ROOM     (-46)      /* couldn't save it */
#define PROG_NOT_FOUND   (-47)      /* no installed program by that name */
#define PROG_WINDOWS_CANT (-48)     /* (Ed9 V3) a Windows program Crimson can't run (programs_error says why) */
const char *programs_error(int code);

int  programs_install(const char *path, const char *asked_by);   /* 0 = installed */
int  programs_uninstall(const char *name, bool ask);              /* 0 = removed */
int  programs_count(void);
bool programs_get(int i, struct installed *out);
bool programs_find(const char *name, struct installed *out);
const char *programs_trust_name(int trust);

/* For starting one: reads and checks it. On success *elf points at the
   program inside memory that programs_release() gives back. */
struct loaded_program { uint32_t pages, npages; const uint8_t *elf; uint32_t elf_size; int trust; };
const char *programs_load(const char *name, struct loaded_program *out);   /* NULL = ready, else why not */
void programs_release(struct loaded_program *l);
void programs_boot_check(void);   /* (Ed9 V3.2) at start: is the list the one Crimson OS signed? */

/* Shell commands */
void cmd_install(const char *args);
void cmd_uninstall(const char *args);
void cmd_installed(const char *args);
void cmd_trust(const char *args);

#endif
