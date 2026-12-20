#ifndef R1_UI_SCR_STREAMING_H
#define R1_UI_SCR_STREAMING_H

/* Builds and registers the Online screen (SCR_STREAMING): the large title and four rows, Spotify and TIDAL, whose
 * lines are the accounts' names, "Needs Premium" or "Not signed in", which open SCR_SPOTIFY and SCR_TIDAL, Podcasts, which opens
 * SCR_PODCASTS, and Radio, which opens SCR_RADIO (both off without a card's user.db). It works without a card. */
void streaming_create(void);
/* An account changed (ui_spotify_changed): the lines are read again while the screen shows. */
void streaming_changed(void);

#endif
