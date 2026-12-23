#include "src/ui/playbtn.h"

#include "src/core/lang.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/origin.h"
#include "src/ui/ui.h"

static bool loaded_from(screen_id_t page, intptr_t arg, const char *key) {
	return ui_playing_path()[0] && origin_is(ui_playing_origin(), page, arg, key);
}

playbtn_t playbtn_state(screen_id_t page, intptr_t arg, const char *key) {
	if (!loaded_from(page, arg, key)) return PLAYBTN_PLAY;
	ui_start_t start = ui_play_starting(); /* as playicon_set: a stream on its way shows pause */
	return start == UI_START_LOADING || (ui_is_playing() && start != UI_START_HELD) ? PLAYBTN_PAUSE : PLAYBTN_RESUME;
}

void playbtn_set(lv_obj_t *button, playbtn_t st) {
	kit_label_set(lv_obj_get_child(button, 0), st == PLAYBTN_PAUSE ? ICON_PAUSE : ICON_PLAY);
	if (lv_obj_get_child_count(button) < 2) return;
	kit_label_set(kit_button_label(button), st == PLAYBTN_PAUSE ? tr("Pause") : st == PLAYBTN_RESUME ? tr("Resume") : tr("Play"));
}

bool playbtn_toggle(screen_id_t page, intptr_t arg, const char *key) {
	const ui_actions_t *a = ui_actions();
	if (!a || !a->playpause || !loaded_from(page, arg, key)) return false;
	a->playpause();
	return true;
}
