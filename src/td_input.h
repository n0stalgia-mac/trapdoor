/* Queue events for the front application through a jGNEFilter. */
#ifndef TRAPDOOR_TD_INPUT_H
#define TRAPDOOR_TD_INPUT_H

/* Private event: move the cursor and leave the event null. */
enum { TD_EV_MOVE = 0x70 };

/* 0 on success. A missing system heap block leaves input disabled. */
int td_input_install(void);
void td_input_shutdown(void);
int td_input_ready(void);

/* Undelivered events in the pending buffer and the filter ring. */
int td_input_pending(void);
int td_input_space(void);

/* 0 on success, -1 if the pending buffer is full or input is not installed.
   v, h are global QuickDraw coordinates. */
int td_input_post(int what, long message, long when, int v, int h, int mods);

/* Move pending events into the filter ring. Call from the app loop. */
void td_input_pump(void);

#endif
