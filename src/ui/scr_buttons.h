#ifndef R1_UI_SCR_BUTTONS_H
#define R1_UI_SCR_BUTTONS_H

/* The Button actions page (SCR_BUTTONS), opened from Settings > Controls: the R1's buttons (power, volume, then play and
 * next) drawn on the screen's right edge at the height of the real ones, each with what it does beside it, for the press,
 * double press or hold picked below. Its top bar is at the bottom, as power is where that would be. A tap opens the picker (SCR_BUTTON_PICK, its arg the slot): the action it
 * has, Nothing, and four groups of the others, each a plain list (SCR_BUTTON_GROUP). Some rows
 * open a list of the person's own (SCR_BUTTON_THING): playlists, albums, artists, genres, stations (things.h), and where
 * it is to start, a sheet asks whether to play or shuffle it. The one tapped is applied and saved at once (set_button),
 * and the page is back. The bar has a reset while a button is changed. The slots and
 * actions are src/app/keybind.h's. */
void buttons_page_create(void);
/* The headphone remote's one, two and three clicks, in a sheet over Controls. */
void buttons_remote_open(void);

#endif
