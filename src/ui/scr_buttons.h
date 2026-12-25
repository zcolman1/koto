#ifndef R1_UI_SCR_BUTTONS_H
#define R1_UI_SCR_BUTTONS_H

#include <stdbool.h>

#include "src/device/keys.h"

/* The Button actions page (SCR_BUTTONS), opened from Settings > Controls: the R1's buttons (power, volume, then play and
 * next) drawn on the screen's right edge at the height of the real ones, each with what it does beside it, for the press,
 * double press or hold picked below. The drawn ones are blank, as what each does is the person's to set; only power has
 * its icon, for its press is always the screen. The top bar is at the bottom, as power is where that would be.
 * A tap opens the picker (SCR_BUTTON_PICK, its arg the slot), the same buttons at its edge with the one being set lit: the
 * action it has, the one it has at first, Nothing, and four groups of the others, each a plain list (SCR_BUTTON_GROUP)
 * with a small R1 in its top bar, its button going in as it is to be pressed: once, twice or held. Some rows open a list of the person's own (SCR_BUTTON_THING): playlists,
 * albums, artists, genres, stations (things.h), and where it is to start, a sheet asks whether to play or shuffle it. The
 * one tapped is applied and saved at once (set_button), and the page is back. The bar has a reset while a button is
 * changed. The slots and actions are src/app/keybind.h's. */
void buttons_page_create(void);
/* The headphone remote's one, two and three clicks, in a sheet over Controls. */
void buttons_remote_open(void);
/* A side button went down or up: while the page shows, its drawing is lit as long as it is held, and a moment more. */
void buttons_key(key_action_t key, bool down);
/* The screen went dark or is lit again: the small R1 rests while it is dark. */
void buttons_screen(bool on);

#endif
