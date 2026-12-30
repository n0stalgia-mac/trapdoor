#ifndef TRAPDOOR_TD_CMDS_H
#define TRAPDOOR_TD_CMDS_H

#include "td_session.h"

int td_dispatch(void *ctx, const Td1View *req, TdReply *rep);
void td_hello_fill(void *ctx, TdReply *rep);

/* Path walk shared with the file commands. file_name is a Pascal string
   when the path names a file, and empty when it names a directory.
   0, an OSErr, or TD1_ERR_SYNTAX. */
int td_resolve(const char *path, short *vref, long *dir, int *is_dir,
               unsigned char file_name[64]);

/* Parent directory and the last component. The leaf may be absent.
   *exists is 1 when that name is already in the parent. A path that is
   only a volume has no leaf. */
int td_resolve_leaf(const char *path, short *vref, long *dir,
                    unsigned char leaf[64], int *exists, int *is_dir);

/* Drop a partial upload, including its temporary file. Safe when idle. */
void td_files_reset(void);

/* 1 when req is a file command. The reply is filled either way. */
int td_cmd_files(const Td1View *req, TdReply *rep);

/* 1 when req is read_text, write_text, search_files, rename_file,
   move_file, list_resources, get_resource, or get_menu_state. */
int td_cmd_extra(const Td1View *req, TdReply *rep);

#endif
