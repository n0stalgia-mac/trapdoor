#ifndef TRAPDOOR_TD_CMDS_H
#define TRAPDOOR_TD_CMDS_H

#include "td_session.h"

int td_dispatch(void *ctx, const Td1View *req, TdReply *rep);
void td_hello_fill(void *ctx, TdReply *rep);

#endif
