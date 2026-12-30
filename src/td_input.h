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

/* Destination for one queued event. The filter reads this; it does not
   decide. The low 7 bits: 0 is another application, 1 is Trapdoor, 2 is
   whichever process is inside GetNextEvent (a cursor move). 3 is the front
   process, which is where a click or a key goes: the front application
   receives it, and the Process Manager switches if the point is in another
   application's window. TD_HOLD (bit 7) on a mouseDown asks the filter to
   leave the button down. The pump copies the byte unchanged. */
enum { TD_TO_OTHER = 0, TD_TO_SELF = 1, TD_TO_ANY = 2, TD_TO_FRONT = 3, TD_HOLD = 0x80 };

/* 0 on success, -1 if the pending buffer is full or input is not installed.
   v, h are global QuickDraw coordinates. */
int td_input_post(int what, long message, long when, int v, int h, int mods, int dest);

/* Move pending events into the filter ring and refresh which process is
   front. Call from the app loop. An event still queued after about two
   seconds is dropped. */
void td_input_pump(void);

/* Events dropped because they were not delivered in time. */
unsigned long td_input_drops(void);

/* Drop the ring and the pending buffer. The drop count includes them. */
void td_input_drop_all(void);

#endif
