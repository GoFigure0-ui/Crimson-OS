/* aicmds.h — the built-in AI's shell commands (aicmds.c). */
#ifndef AICMDS_H
#define AICMDS_H

void cmd_ai(const char *args);   /* ai <question>: ask it anything */
void cmd_do(const char *args);   /* do <request>: it picks a CrimsonOS command */

#endif
