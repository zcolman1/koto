/* What the start script (koto.sh) learns from a run, from one 30 s timer (R1_ALIVE_MS sets it):
 *  - the heartbeat: a count rewritten in place to /tmp/koto-alive (R1_ALIVE; on the host only with
 *    it), going on from the file's (a re-execute). koto.sh kills a koto whose count stands still for
 *    about 90 s once it beats (10 min before), and counts that as a crash. The shutdown beats too.
 *  - health: three beats (60 to 90 s) after the first frame (or after the start, when the screen starts dark: a
 *    re-execute, the run before it drew), <state>/starts is deleted: koto.sh's count of starts that
 *    failed goes back to 0. Once a run.
 *  - the log's cap: stdout over 512 KiB is rotated (logcap.c). */
#ifndef R1_APP_ALIVE_H
#define R1_APP_ALIVE_H

#include "lvgl.h"

void alive_init(const char *state_dir); /* the paths, and the first beat: early in main */
void alive_start(lv_display_t *disp);   /* the timer, and the first frame looked for */
void alive_beat(void);                  /* one beat now (the end of the main loop: the shutdown's own time) */
void alive_healthy(void);               /* this start did not fail (also a power off asked of koto) */
/* The one timer: it runs with the screen off too (a wake-up every 30 s), and verify.c's "timers" leaves it out. */
lv_timer_t *alive_timer(void);

#endif
