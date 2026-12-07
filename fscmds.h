/* fscmds.h — shell commands for files. The command *names* are chosen in
   the table in shell.c, so you can call them anything. */
#ifndef FSCMDS_H
#define FSCMDS_H

void cmd_fs_list(const char *args);
void cmd_fs_show(const char *args);
void cmd_fs_write(const char *args);
void cmd_fs_append(const char *args);
void cmd_fs_delete(const char *args);
void cmd_fs_rename(const char *args);
void cmd_fs_copy(const char *args);
void cmd_fs_save(const char *args);
void cmd_fs_format(const char *args);
void cmd_fs_check(const char *args);
void cmd_fs_test(const char *args);
void cmd_fs_mkdir(const char *args);
void cmd_fs_rmdir(const char *args);
void cmd_fs_cd(const char *args);
void cmd_fs_pwd(const char *args);

#endif
