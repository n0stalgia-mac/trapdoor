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
   read. No image and no extra buffer. Does not replace a stored grid. */
int td_screen_sig(char sig[9], int *w, int *h, int *depth, int *step);

/* Same grid as td_screen_sig, kept in slot 0 or 1 of the screenshot
   buffer. The hash matches td_screen_sig. 0 on success. A full grid is
   required for td_screen_kind; the hash is still written if the grid
   does not fit. The slot remembers this signature until it is replaced
   or forgotten. */
int td_screen_sample(int slot, char sig[9], int *w, int *h, int *depth, int *step);

/* Slot whose stored grid hashes to sig, or -1. */
int td_screen_match(const char *sig);

/* 0 identical, 1 a difference that fits in a 16-by-32 source-pixel box,
   2 a larger difference, -1 if either slot has no grid. */
int td_screen_kind(int slot_a, int slot_b);

/* Copies one stored grid onto the other. 0 on success. */
int td_screen_copy(int dst, int src);

/* Drops a stored grid so a later compare cannot use a stale sample. */
void td_screen_forget(int slot);

#endif
