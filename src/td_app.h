/* App shell state shared with the command dispatcher. */
#ifndef TRAPDOOR_TD_APP_H
#define TRAPDOOR_TD_APP_H

#include "nillib/mtcplisten.h"

typedef struct TdApp {
    NlMtcpSrv *srv;
    int reverse;
    char rev_host[64];
    int rev_port;
    int listen_port;
    char token[64];
    int in_back;
} TdApp;

/* Multiline status, CR-separated. Same text the window draws. */
void td_app_format_status(char *dst, int cap);

/* One event-loop turn. Pumps input and MacTCP. Does not read a command. */
void td_app_yield(void);

/* 1 when Trapdoor's window is visible and hilited. */
int td_app_hilited(void);

/* 1 when FindWindow hits Trapdoor's window at this global point.
   FindWindow only sees this process, so a covering window of another
   application is invisible here. */
int td_app_owns_point(int x, int y);

#endif
