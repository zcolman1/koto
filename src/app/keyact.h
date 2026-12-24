#ifndef R1_APP_KEYACT_H
#define R1_APP_KEYACT_H

#include "src/app/keybind.h"

/* A button's action that is not a key's own (player_key does play/pause, next, previous and the volume): a skip within
 * the track, shuffle and repeat, a shuffle or the last book started, the sleep timer, a favourite or bookmark, the equalizer, ambient, night mode, a page opened (the screen comes on for it,
 * past the lock). What changed shows as a
 * toast where nothing else on the screen would tell. The ones about what plays do nothing over the recap's stories,
 * and say so in a DAC mode. */
/* slot: where the action is set (keybind.h), for the thing it is on. */
void keyact_run(kb_action_t a, int slot);

#endif
