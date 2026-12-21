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

/* The services' screens (Online, the services' pages, the lists) hold sp_page(true) while any of them shows: each
 * calls family_show with its service when it is shown (SVC_COUNT: Online, which names both accounts; the other
 * service's page is then released) and family_hide when it is left; the last is released only when the
 * screen now on top is none of them (a preview that is cancelled hides without leaving). */
void sp_family_show(sp_service_t svc);
void sp_family_hide(void);
/* Whether id is one of them. */
bool sp_family_has(int screen_id);

#endif
