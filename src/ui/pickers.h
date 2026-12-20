/* Reusable visual pickers for Appearance (Light / Dark) and Open Now Playing
 * (Mini player / Swipe left), shared by Settings → Display and first-run Setup. */
#ifndef R1_UI_PICKERS_H
#define R1_UI_PICKERS_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

typedef struct {
	lv_obj_t *fill[2]; /* Light [0] / Dark [1] selected radio disc */
} picker_appearance_t;

typedef struct {
	lv_obj_t *fill[2]; /* Mini player [0] / Swipe left [1] selected radio disc */
	lv_obj_t *mini_np, *mini_dot, *mini_bar;
	lv_obj_t *swipe_base, *swipe_np, *swipe_dot;
	int32_t anim_t;
	int32_t last_my, last_mopa, last_sx, last_sbx, last_sdx, last_sopa;
	bool last_mpress;
	void (*on_change)(void *ud);
	void *ud;
} picker_np_open_t;

/* Builds the Light / Dark miniature screen picker inside card (CARD_W = 448).
 * bottom_hairline: adds a sep_card hairline at the bottom when more rows follow. */
void picker_appearance_create(picker_appearance_t *p, lv_obj_t *card, bool bottom_hairline);
/* Updates the selected radio disc to match style_appearance(). */
void picker_appearance_sync(picker_appearance_t *p);

/* Builds the animated Mini player / Swipe left miniature picker inside card.
 * on_change (optional) is called after ui_set_np_swipe() when the user taps an option. */
void picker_np_open_create(picker_np_open_t *p, lv_obj_t *card, bool bottom_hairline, void (*on_change)(void *ud), void *ud);
/* Updates the selected radio disc to match nav_np_swipe(). */
void picker_np_open_sync(picker_np_open_t *p);
/* Starts / stops the looping gesture preview animation. */
void picker_np_open_start(picker_np_open_t *p);
void picker_np_open_stop(picker_np_open_t *p);

#endif
