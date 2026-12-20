/* The year's own story cards (a year's recap only): the opening, month by month, by the numbers, the #1 song each
 * month, and the first and last play. Drawn with recapcard.h's helpers into the stories' card box. */
#ifndef R1_UI_RECAPYEAR_H
#define R1_UI_RECAPYEAR_H

#include "lvgl.h"
#include "src/library/userdata.h"
#include "src/ui/recapcard.h"
#include "src/ui/recaplogic.h"

typedef struct {
	recap_period_t p;
	const ud_recap_totals_t *t;
	const ud_recap_year_t *y;
	toplist_t *lists;         /* LIST_COUNT */
	cover_t month_covers[12]; /* month_top's albums (the #1 songs'), resolved at open */
	cover_t month_album_covers[12]; /* month_album's (each month's #1 album), resolved at open */
	cover_t first_cover, last_cover;
	recap_run_t run;
} recapyear_t;

void recapyear_opening(lv_obj_t *card, const recapyear_t *y);
void recapyear_months(lv_obj_t *card, const recapyear_t *y);
void recapyear_numbers(lv_obj_t *card, const recapyear_t *y);
void recapyear_month_tops(lv_obj_t *card, const recapyear_t *y);
void recapyear_first_last(lv_obj_t *card, const recapyear_t *y);
/* Card 8, the top songs counted down to step (recaplogic's countdown): every row at its final place, only what the
 * step shows created; See all (on_see_songs) at the last step. */
void recapyear_countdown(lv_obj_t *card, const recapyear_t *y, int step, lv_event_cb_t on_see_songs);

#endif
