/* Work that waits for the UI to be still: no finger on the screen and no animation running (a flick's
 * coast, a page slide, a sheet) for a quiet spell. Work that is due while playing (a save, a
 * prepared page) then lands between the user's gestures instead of inside one. */
#ifndef R1_UI_UIIDLE_H
#define R1_UI_UIIDLE_H

#include <stdbool.h>
#include <stdint.h>

typedef void (*uiidle_fn)(void *ud);

/* fn(ud) runs once, on the UI thread, when the UI has been still for quiet_ms and that long has passed
 * since the ask; with max_ms > 0 after max_ms from the ask at the latest, still or not. Asking again for a pending (fn, ud) keeps
 * the first ask (max_ms counts from it). At most one job runs per turn of the poll (POLL_MS), so a
 * chain of steps that ask again spreads over frames, a press getting in between any two. */
void uiidle_when_still(uiidle_fn fn, void *ud, uint32_t quiet_ms, uint32_t max_ms);
/* The pending (fn, ud) is dropped; nothing when none is. */
void uiidle_cancel(uiidle_fn fn, void *ud);
bool uiidle_pending(uiidle_fn fn, void *ud);

#endif
