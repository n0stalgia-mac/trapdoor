/* Screen capture into a TD1 reply body. Classic Toolbox only. */
#ifndef TRAPDOOR_TD_SHOT_H
#define TRAPDOOR_TD_SHOT_H

#include "td_session.h"

int td_shot_init(void);
void td_shot_shutdown(void);
void td_screen_info(int *w, int *h, int *depth);

/* full ignores x,y,w,h and captures the main screen.
   raw selects FMT raw; otherwise each row is PackBits.
   Fills rep, including an error reply. */
void td_capture(int x, int y, int w, int h, int full, int raw, TdReply *rep);

#endif
