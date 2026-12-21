#ifndef R1_UI_SCR_SPOTIFY_H
#define R1_UI_SCR_SPOTIFY_H

#include <stdbool.h>

#include "src/core/spproto.h"

/* Builds and registers the Spotify and TIDAL screens (SCR_SPOTIFY, SCR_TIDAL), one page for each service: by the account's state either one card (Wi-Fi is
 * off, Not connected, the sign-in instruction, Loading..., Couldn't load, Spotify needs Premium, the last two with Retry and Sign out
 * when a login is saved) or the rows Liked Songs, Playlists,
 * Albums, Quality (a sheet of three choices) and Account (a sheet with Sign out). It works without a card. */
void spotify_page_create(void);
/* ui_spotify_changed: the shown screen reads the account again. */
void spotify_page_changed(void);

/* Service pages and lists keep their service active until navigation leaves them.
 * A cancelled preview hides without leaving. Online only reads the current state. */
void sp_family_show(sp_service_t svc);
void sp_family_hide(void);
/* Whether id is one of them. */
bool sp_family_has(int screen_id);

#endif
