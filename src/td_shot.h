/* Screen capture into a TD1 reply body. Classic Toolbox only. */
#ifndef TRAPDOOR_TD_SHOT_H
#define TRAPDOOR_TD_SHOT_H

#include "td_session.h"

int td_shot_init(void);
void td_shot_shutdown(void);
void td_screen_info(int *w, int *h, int *depth);

/* Rectangle is ignored when full is set. step is 1, 2, or 4.
   maxw 0 means no width cap. mono asks for 1-bit output.
   indexed asks to keep the colour table; direct colour stays direct.
   raw selects FMT raw; otherwise each row is PackBits.
   Fills rep, including an error reply. */
typedef struct TdShotIn {
    int x, y, w, h;
    int full;
    int raw;
    int step;
    int maxw;
    int mono;
    int indexed;
} TdShotIn;

void td_capture(const TdShotIn *in, TdReply *rep);

/* 0 on success. sig receives 8 lowercase hex digits and a NUL.
   Samples the main screen on a coarse grid. The cursor is hidden for the
   read. No image and no extra buffer. */
int td_screen_sig(char sig[9], int *w, int *h, int *depth, int *step);

#endif
