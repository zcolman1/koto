/* Night mode (spec 6c): the on / off state, the schedule and its manual override. The tint itself is the UI's
 * (ui_night_changed reads night_get). */
#ifndef R1_APP_NIGHT_H
#define R1_APP_NIGHT_H

#include <stdbool.h>

#include "src/ui/ui.h"

void night_init(void);                /* reads the prefs, evaluates the schedule */
void night_minute(int minute_of_day); /* the minute tick and screen on */
bool night_now(void);                 /* the effective state at the current minute, from a copy: changes nothing */

/* the UI's actions (player.c's table) */
void night_get(ui_night_t *out);
void night_set_on(bool on); /* the manual switch: held until the next schedule edge */
void night_set_warmth(int warmth, bool save);
void night_set_schedule(bool on, int from_min, int to_min);

/* pure core, for tests */
typedef struct {
	bool on, schedule, override_set, override_on;
	int warmth, from_min, to_min;
	int last_eval;
} night_t;
bool night_effective(night_t *n, int minute_of_day, bool clock_set); /* applies edges since last_eval */
night_t night_state(void); /* the app's copy, for tests */

#endif
