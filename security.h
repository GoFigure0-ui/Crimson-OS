/* security.h — what programs may do (Edition 7 V8).

   Programs run in user mode and can only ask the kernel for things
   (process.c). This decides which of those requests need the user's OK:
     - changing protected places: /scripts and /presets hold commands that
       run by themselves, so a program changing them could make Crimson OS
       run anything later. /system is the kernel's own (it keeps the
       permissions there) and programs can never change it;
     - typing a command into a new terminal (any command at all);
     - more memory than the usual limit, or writing a lot to the disk.
   The question is asked by the kernel itself (wm_ask(), drawn by the
   window manager on top of everything), never by a program. "Always
   allow" is remembered per program in /system/permissions.

   Everything decided, and every program started, goes into a small log
   (`security` in the shell; the Monitor will show it). */
#ifndef SECURITY_H
#define SECURITY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Things a program has to be allowed (bits). */
#define PERM_PROTECTED 0x1      /* change /scripts or /presets */
#define PERM_TERMINAL  0x2      /* type a command into a new terminal */
#define PERM_MEMORY    0x4      /* more than the usual memory limit */
#define PERM_DISK      0x8      /* write more than the usual amount */
#define PERM_NETWORK   0x10     /* (Ed8 V3) use the internet */

/* The place `path` means (relative to the running thread's folder), as a
   tidy absolute path: "/a/b". False if it's too long. */
bool security_absolute(const char *path, char *out, size_t max);

/* 0 = anyone may change it, 1 = protected (ask), 2 = the kernel's alone. */
int security_protection(const char *abs_path);

/* ---------- Ed9 V3.1 (after a friend's security test) ---------- */
#define STARTUP_PATH "/scripts/startup"
bool security_is_startup(const char *abs_path);
/* For programs: as security_protection, but the startup script is 2. */
int  security_protection_program(const char *abs_path);
/* The shell: never /system; /scripts and /presets only when typed (not
   from a script, startup, a preset or a program's command). Says why if not. */
bool security_shell_may_change(const char *path);
/* Commands that change trust or safety work only when typed. */
bool security_shell_typed(const char *command);
/* After the typed shell changed `path`: if that's the startup script, it's approved. */
void security_shell_changed(const char *path);
/* The startup script's fingerprint, as last approved by you. */
void security_startup_approve(void);
bool security_startup_approved(void);

/* ---------- Ed9 V3.2: signed trust files ----------
   A per-machine key (in a disk sector no file command reaches) signs
   Crimson OS's own trust files; `path`.mac holds the signature. */
void security_trust_sign(const char *path, const void *data, size_t len);
bool security_trust_ok(const char *path, const void *data, size_t len);
bool security_key_new(void);          /* made this start: it vouches for nothing older */
void security_boot_check(void);       /* checks the "Always allow" answers */
void security_key_settle(void);       /* after the start-up checks */

/* Asks the user whether program `name` may do `what` (one line, shown in
   the question). True = allowed. `perm` is the PERM_ bit; if the user
   picked "Always allow" before, it's allowed without asking. */
bool security_ask(const char *name, uint32_t perm, const char *what, const char *why);

/* The same, but only "Allow once" or "Deny", and nothing is remembered
   (for sandboxed programs). */
bool security_ask_once(const char *name, const char *what, const char *why);

/* Remembers something for the log. Refusals, alerts and your decisions
   are also kept on the disk, in /system/security.log (Ed7 V9). */
void security_log(const char *name, const char *what, bool allowed);
void security_alert(const char *name, const char *what);   /* the watchdog */

/* The log for the Monitor: entry k (0 = newest). False past the end. */
enum { LOG_OK, LOG_REFUSED, LOG_ALERT };
struct security_entry { uint32_t tick; int kind; char name[32]; char what[88]; };
bool security_entry(int k, struct security_entry *out);
uint32_t security_log_count(void);         /* goes up by one with every entry */

/* ---------- Safe mode (Ed7 V10) ----------
   Started by holding S on the boot screen, or 'reboot safe' (which leaves
   /system/safe-next for the next start). In safe mode only programs
   signed by Crimson OS run, nothing starts by itself (no startup script,
   no run/rerun), and "Always allow" isn't used: everything is asked. */
bool security_safe_mode(void);
void security_set_safe_mode(bool on);
bool security_safe_requested(void);       /* reads (and removes) /system/safe-next */
void security_request_safe(void);         /* the next start is in safe mode */

/* Shell commands */
void cmd_security(const char *args);      /* the log */
void cmd_permissions(const char *args);   /* "always allow" decisions; forget <name|all> */
void security_forget(const char *name);   /* (Ed9 V3) forget its "Always allow"s (uninstalled) */

#endif
