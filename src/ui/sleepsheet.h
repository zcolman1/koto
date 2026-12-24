/* The Sleep timer sheet (spec 6b-ii §4): Off, 15, 30, 45 and 60 min, then End of chapter for a book
 * or End of queue for music or a book without a chapter list (what sleep_choose -1 does: sleep_state's
 * end_kind), with the timer's state over them. Now
 * Playing's book page (its moon) and the Control Panel's Sleep tile open it. */
#ifndef R1_UI_SLEEPSHEET_H
#define R1_UI_SLEEPSHEET_H

#include <stdbool.h>

/* Opens it: dark, the always-dark set; else the appearance's (Now Playing, the Control Panel). The
 * body is "<n> min left", "Ends with chapter <n>" or "Ends after the last track" (none while off).
 * A row ticks the timer that runs: for minutes, the last choice made here, else the shortest that
 * holds what is left. A choice goes to sleep_choose. */
void sleepsheet_open(bool dark);
/* The timer was set elsewhere (a button), to these minutes: the choice it ticks. */
void sleepsheet_chosen(int minutes);

#endif
