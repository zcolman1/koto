/* The glyph of a play/pause button (the mini player's, Now Playing's, its sheets' strip): play, pause, or a ring going
 * round while a streamed track is slow to be heard (ui_play_ring) or a station connects. */
#ifndef R1_UI_PLAYICON_H
#define R1_UI_PLAYICON_H

#include <stdbool.h>

#include "lvgl.h"
#include "src/ui/style.h"

typedef struct {
	lv_obj_t *label, *ring; /* one of the two shows */
} playicon_t;

/* Centred in the button, in the role's colour. The icon lives as long as the UI. */
void playicon_create(playicon_t *, lv_obj_t *button, role_t role);
/* path: the track the button is for ("" or NULL: none loaded); playing: it plays. */
void playicon_set(playicon_t *, const char *path, bool playing);
void playicon_set_opa(playicon_t *, lv_opa_t opa);

#endif
