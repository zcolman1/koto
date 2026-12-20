#include "src/ui/playicon.h"

#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/spinner.h"
#include "src/ui/trackmeta.h"
#include "src/ui/ui.h"

#define RING 36
#define RING_W 4

void playicon_create(playicon_t *p, lv_obj_t *button, role_t role) {
	p->label = kit_icon(button, &icons_f36, ICON_PLAY, role);
	lv_obj_center(p->label);
	p->ring = spinner_create(button, RING, RING_W, role);
	lv_obj_center(p->ring);
}

void playicon_set(playicon_t *p, const char *path, bool playing) {
	bool busy; /* a station connecting or reconnecting */
	ui_station_line(path, "", &busy);
	ui_start_t start = ui_play_starting();
	bool loading = busy || ui_play_ring();
	kit_label_set(p->label, start == UI_START_LOADING || (playing && start != UI_START_HELD) ? ICON_PAUSE : ICON_PLAY);
	lv_obj_set_flag(p->label, LV_OBJ_FLAG_HIDDEN, loading);
	spinner_set(p->ring, loading, 0);
}

void playicon_set_opa(playicon_t *p, lv_opa_t opa) {
	lv_obj_set_style_opa(p->label, opa, 0);
	lv_obj_set_style_opa(p->ring, opa, 0);
}
