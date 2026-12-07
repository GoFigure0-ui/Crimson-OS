/* fspersist.h — saving the RAM filesystem to disk and loading it back. */
#ifndef FSPERSIST_H
#define FSPERSIST_H

/* Shell commands (names are chosen in the table in shell.c). */
void cmd_fs_save(const char *args);
void cmd_fs_load(const char *args);

/* Call once at boot: loads saved files if a disk with a saved filesystem
   is present, and stays quiet otherwise. */
void fs_autoload(void);

#endif
