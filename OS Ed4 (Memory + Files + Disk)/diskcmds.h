/* diskcmds.h — shell commands for the ATA disk driver. Command names are
   chosen in the table in shell.c. */
#ifndef DISKCMDS_H
#define DISKCMDS_H

void cmd_disk_list(const char *args);
void cmd_disk_read(const char *args);
void cmd_disk_write(const char *args);

#endif
