#ifndef R1_UI_SCR_STREAMING_H
#define R1_UI_SCR_STREAMING_H

/* Online shows known Spotify and TIDAL account details without starting either service.
 * Podcasts and Radio require the card's user.db. */
void streaming_create(void);
/* An account changed (ui_spotify_changed): the lines are read again while the screen shows. */
void streaming_changed(void);

#endif
