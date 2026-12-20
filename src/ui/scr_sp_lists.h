#ifndef R1_UI_SCR_SP_LISTS_H
#define R1_UI_SCR_SP_LISTS_H

#include "src/core/spproto.h"

/* Builds and registers the three screens that show the services' lists (Spotify's, TIDAL's; the route's arg is the
 * service for the first two, the key names it for the third): SCR_SP_PLAYLISTS (rows with the cover, name
 * and "<n> songs · <owner>"; SP_ARG_MIXES + service: Made For You or Mixes & Radio in the same rows), SCR_SP_ALBUMS (the Albums grid) and SCR_SP_LIST (a track list under a Play and
 * Shuffle header). Each shows "Loading..." until its list arrives and "Couldn't load. Tap to retry" if it fails. */
#define SP_ARG_MIXES SVC_COUNT
#define SP_ARG_RECENT (2 * SVC_COUNT) /* Spotify only, each row carries a complete list key */
void sp_lists_create(void);
/* ui_spotify_changed: the shown one reads its list again (the others read on show). */
void sp_lists_changed(void);
/* Opens SCR_SP_LIST for a list key (liked, playlist:<id>, album:<id>, mix:<id>; TIDAL's after "tidal:") under the title, its header showing the
 * cover key ("": the first song's cover); all three copied into the route's state, so each history entry shows its
 * own list. */
void sp_list_open(const char *key, const char *cover, const char *title);

#endif
