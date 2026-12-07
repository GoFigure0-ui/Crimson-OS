/* memcmds.h — shell commands for the memory allocators. Command names are
   chosen in the table in shell.c. */
#ifndef MEMCMDS_H
#define MEMCMDS_H

void cmd_mem_info(const char *args);
void cmd_mem_test(const char *args);

#endif
