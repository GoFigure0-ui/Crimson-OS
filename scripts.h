/* scripts.h — scripts: text files of shell commands (scripts.c). */
#ifndef SCRIPTS_H
#define SCRIPTS_H

#include <stddef.h>

#define SCRIPTS_FOLDER  "/scripts"
#define STARTUP_SCRIPT  "/scripts/startup"

void cmd_run(const char *args);        /* run <script> [words...] */

/* At boot, in the first terminal: runs /scripts/startup if there is one. */
void scripts_startup(void);

/* For Tab completion: the names of the scripts in /scripts. */
size_t scripts_complete(const char **out, size_t max);

#endif
