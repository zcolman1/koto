#include "src/ui/recapyear.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/core/lang.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/kit.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"

#define BAR_W 28
#define BAR_GAP 8
#define BAR_X 32
#define BAR_BASE 640 /* the bars' bottom */
#define BAR_MAX 300  /* the tallest bar */
#define BAR_COVER 28
#define TOPS_Y 120 /* the #1s' first row */
#define TOPS_PITCH 54
#define TOPS_COVER 44
#define BLOCK_COVER 160 /* first and last */
#define SMALL_THUMB 64 /* the thumbnail the small covers (28, 44 px) are scaled from: the wall keeps the 160s cached */

/* A time as the page's rows word it: "41 h", "45 min". */
static void amount_short(uint64_t ms, char *out, size_t cap) {
	recap_short_amount(ms, out, cap);
}

/* Month m0's full name ("August"): the title of that month's period without its year. */
static void month_full(int year, int m0, char *out, size_t cap) {
	recap_title((recap_period_t){year, m0 + 1}, out, cap);
	char *sp = strrchr(out, ' ');
	if (sp) *sp = 0;
}

/* A label wrapped over w, as tall as its lines; its height after layout. */
static lv_obj_t *para(lv_obj_t *card, const lv_font_t *f, int32_t x, int32_t y, int32_t w, const char *t, int opa) {
	lv_obj_t *l = kit_label(card, f, ROLE_WHITE, w);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_height(l, LV_SIZE_CONTENT);
	if (opa < 100) lv_obj_set_style_text_opa(l, (lv_opa_t)(255 * opa / 100), 0);
	lv_obj_set_pos(l, x, y);
	lv_label_set_text(l, t);
	lv_obj_update_layout(l);
	return l;
}

/* ---- 1. the opening ---------------------------------------------------------------------------------------------- */

/* "Your year in music", the year in the hours' 200 px digits (closer, then scaled to fit, as card_hours does), and
 * "1,234 hours · 4,812 plays", laid out by their ink in the lower half (where the cover wall darkens). */
void recapyear_opening(lv_obj_t *card, const recapyear_t *y) {
	enum { NUM_X = 22, NUM_AVAIL = W - NUM_X - TEXT_X, CAP_Y = 410, GAP = 28 };
	rc_caps(card, TEXT_X, CAP_Y, TEXT_W, tr("Your year in music"));
	char num[8];
	snprintf(num, sizeof num, "%d", y->p.year);
	lv_obj_t *n = lv_label_create(card);
	style_text(n, &recap_bold_200, ROLE_WHITE);
	int32_t space = -8, w = lv_text_get_width(num, (uint32_t)strlen(num), &recap_bold_200, space);
	if (w > NUM_AVAIL) w = lv_text_get_width(num, (uint32_t)strlen(num), &recap_bold_200, space = -14);
	lv_obj_set_style_text_letter_space(n, space, 0);
	lv_label_set_text(n, num);
	int32_t n_top, n_base, l_top, l_base;
	rc_ink(&recap_bold_200, num, &n_top, &n_base);
	int scale = recap_fit_scale(w, NUM_AVAIL);
	if (scale != 256) {
		lv_obj_set_style_transform_pivot_x(n, 0, 0);
		lv_obj_set_style_transform_pivot_y(n, n_top, 0);
		lv_obj_set_style_transform_scale(n, scale, 0);
	}
	int32_t n_ink = (n_base - n_top) * scale / 256;
	int32_t y_num_ink = CAP_Y + lv_font_get_line_height(&inter_medium_18) + 20; /* the digits' top */
	lv_obj_set_pos(n, NUM_X, y_num_ink - n_top);

	char amount[24], plays[24], time[96], count[96], line[200];
	const char *unit; /* its words come with the plural forms below */
	recap_amount(y->t->music_ms, amount, sizeof amount, &unit);
	unsigned long long hm = strtoull(amount, NULL, 10);
	recap_commas(hm, amount, sizeof amount); /* "1,234 hours", as the plays */
	recap_commas(y->t->plays, plays, sizeof plays);
	/* TR: %s is a number of hours with thousands separators: "1,234 hours". */
	if (y->t->music_ms >= 3600000u) snprintf(time, sizeof time, trn("%s hour", "%s hours", (long)hm), amount);
	/* TR: %s is a number of minutes with thousands separators: "45 minutes". */
	else snprintf(time, sizeof time, trn("%s minute", "%s minutes", (long)hm), amount);
	/* TR: %s is a number of plays with thousands separators: "4,812 plays". */
	snprintf(count, sizeof count, trn("%s play", "%s plays", (long)y->t->plays), plays);
	snprintf(line, sizeof line, "%s \xC2\xB7 %s", time, count);
	rc_ink(&inter_semibold_28, line, &l_top, &l_base);
	rc_text(card, &inter_semibold_28, TEXT_X, y_num_ink + n_ink + GAP - l_top, TEXT_W, line, 100);
}

/* ---- 2. month by month ------------------------------------------------------------------------------------------- */

void recapyear_months(lv_obj_t *card, const recapyear_t *y) {
	const ud_recap_year_t *yr = y->y;
	rc_caps(card, TEXT_X, 110, TEXT_W, tr("Month by month"));
	int best = -1;
	if (y->t->best_month[0] && atoi(y->t->best_month) == y->p.year) best = atoi(y->t->best_month + 5) - 1;
	if (best < 0 || best > 11) best = -1;
	char name[96], amt[64], line[192];
	if (best >= 0) {
		month_full(y->p.year, best, name, sizeof name);
		amount_short(y->t->best_month_ms, amt, sizeof amt);
		/* TR: month name, listening time: "August was your biggest month: 41 h". */
		snprintf(line, sizeof line, tr("%1$s was your biggest month: %2$s"), name, amt);
		para(card, &inter_bold_40, TEXT_X, 142, TEXT_W, line, 100);
	}

	uint64_t max = 0;
	bool played[12];
	for (int i = 0; i < 12; i++) {
		if (yr->month_ms[i] > max) max = yr->month_ms[i];
		played[i] = yr->month_top[i].plays > 0;
	}
	int32_t i_top, i_base;
	rc_ink(&inter_medium_17, "J", &i_top, &i_base);
	for (int i = 0; i < 12; i++) {
		int32_t x = BAR_X + i * (BAR_W + BAR_GAP);
		int32_t bh = max ? (int32_t)((yr->month_ms[i] * BAR_MAX + max / 2) / max) : 0;
		if (bh > 0) {
			lv_obj_t *b = rc_box(card, x, BAR_BASE - bh, BAR_W, bh);
			lv_obj_set_style_radius(b, 5, 0);
			lv_obj_set_style_bg_color(b, lv_color_white(), 0);
			lv_obj_set_style_bg_opa(b, i == best ? LV_OPA_COVER : (lv_opa_t)(255 * 28 / 100), 0);
		}
		if (played[i]) rc_cover(card, x, BAR_BASE - bh - 6 - BAR_COVER, BAR_COVER, SMALL_THUMB, 4, &y->month_album_covers[i]);
		char ini[64];
		recap_month_initial(i, ini, sizeof ini);
		lv_obj_t *l = rc_text(card, &inter_medium_17, x - 4, BAR_BASE + 14 - i_top, BAR_W + 8, ini, i == best ? 100 : 55);
		lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	}

	int q = recap_quietest(yr->month_ms, played);
	if (q >= 0) {
		month_full(y->p.year, q, name, sizeof name);
		amount_short(yr->month_ms[q], amt, sizeof amt);
		/* TR: month name, listening time: "Your quietest: February, 3 h". */
		snprintf(line, sizeof line, tr("Your quietest: %1$s, %2$s"), name, amt);
		rc_text(card, &inter_regular_20, TEXT_X, 700, TEXT_W, line, 73);
	}
}

/* ---- 3. by the numbers ------------------------------------------------------------------------------------------- */

/* The caption, three figures with their labels in a row, the days line and the run line, the group a little above the
 * middle of the card. */
void recapyear_numbers(lv_obj_t *card, const recapyear_t *y) {
	enum { COL_W = TEXT_W / 3 };
	const ud_recap_year_t *yr = y->y;
	lv_obj_t *cap = rc_caps(card, TEXT_X, 0, TEXT_W, tr("By the numbers"));
	const unsigned figs[3] = {yr->artists, yr->albums, yr->songs};
	lv_obj_t *fig[3], *lab[3];
	for (int k = 0; k < 3; k++) {
		char num[24];
		recap_commas(figs[k], num, sizeof num);
		/* TR: the word under a count of distinct artists on the year recap ("12" over "artists"). */
		const char *label = k == 0 ? trn("artist", "artists", (long)figs[k])
			/* TR: the word under a count of albums ("12" over "albums"). */
			: k == 1 ? trn("album", "albums", (long)figs[k])
			/* TR: the word under a count of songs ("12" over "songs"). */
			: trn("song", "songs", (long)figs[k]);
		fig[k] = rc_text(card, &inter_bold_40, TEXT_X + k * COL_W, 0, COL_W - 8, num, 100);
		lab[k] = rc_text(card, type_secondary, TEXT_X + k * COL_W, 0, COL_W - 8, label, 75);
	}
	char days[192], run[320];
	recap_days_line(yr->days, y->p.year, days, sizeof days);
	recap_run_line(&y->run, run, sizeof run);
	lv_obj_t *d = para(card, &inter_regular_30, TEXT_X, 0, TEXT_W, days, 100);
	lv_obj_t *r = run[0] ? para(card, &inter_regular_24, TEXT_X, 0, TEXT_W, run, 80) : NULL;

	int32_t y_fig = lv_font_get_line_height(&inter_medium_18) + 24;
	int32_t y_lab = y_fig + lv_font_get_line_height(&inter_bold_40);
	int32_t y_days = y_lab + lv_font_get_line_height(type_secondary) + 44;
	int32_t y_run = y_days + lv_obj_get_height(d) + 16;
	int32_t total = r ? y_run + lv_obj_get_height(r) : y_days + lv_obj_get_height(d);
	int32_t y0 = (H - total) / 2 - 24;
	if (y0 < 94) y0 = 94;
	lv_obj_set_y(cap, y0);
	for (int k = 0; k < 3; k++) {
		lv_obj_set_y(fig[k], y0 + y_fig);
		lv_obj_set_y(lab[k], y0 + y_lab);
	}
	lv_obj_set_y(d, y0 + y_days);
	if (r) lv_obj_set_y(r, y0 + y_run);
}

/* ---- 7. the #1 song each month ----------------------------------------------------------------------------------- */

void recapyear_month_tops(lv_obj_t *card, const recapyear_t *y) {
	enum { MON_X = TEXT_X + TOPS_COVER + 14, SONG_X = MON_X + 62, SONG_W = W - TEXT_X - SONG_X, SEP = 6 };
	rc_caps(card, TEXT_X, 78, TEXT_W, tr("Your #1 song each month"));
	const lv_font_t *f = type_secondary;
	int32_t ty = (TOPS_COVER - lv_font_get_line_height(f)) / 2;
	int32_t my = (TOPS_COVER - lv_font_get_line_height(&inter_semibold_24)) / 2;
	for (int i = 0; i < 12; i++) {
		const ud_top_row_t *r = &y->y->month_top[i];
		int32_t row = TOPS_Y + i * TOPS_PITCH;
		char mon[64];
		recap_month_short(i, mon, sizeof mon);
		rc_set_light(rc_text(card, &inter_semibold_24, MON_X, row + my, SONG_X - MON_X, mon, 100));
		if (!r->plays) {
			rc_text(card, f, SONG_X, row + ty, SONG_W, "\xE2\x80\x94", 50); /* U+2014 */
			continue;
		}
		rc_cover(card, TEXT_X, row, TOPS_COVER, SMALL_THUMB, 6, &y->month_covers[i]);
		/* The title cut with dots so "· N plays" always shows after it. */
		char plays[64], tail[96];
		rc_plays_text(r->plays, plays, sizeof plays);
		snprintf(tail, sizeof tail, "\xC2\xB7 %s", plays);
		int32_t pw = lv_text_get_width(tail, (uint32_t)strlen(tail), f, 0);
		int32_t tw = lv_text_get_width(r->title, (uint32_t)strlen(r->title), f, 0) + 2;
		int32_t room = SONG_W - pw - SEP;
		if (tw > room) tw = room;
		if (tw < 0) tw = 0;
		rc_text(card, f, SONG_X, row + ty, tw, r->title, 100);
		rc_text(card, f, SONG_X + tw + SEP, row + ty, pw + 2, tail, 70);
	}
}

/* ---- 9. first and last ------------------------------------------------------------------------------------------- */

/* One play: its cover, title, artist and when it counted (local time). How far down it ends. */
static int32_t play_block(lv_obj_t *card, int32_t y, const ud_top_row_t *r, const cover_t *c) {
	rc_cover(card, TEXT_X, y, BLOCK_COVER, 160, 12, c);
	y += BLOCK_COVER + 14;
	rc_text(card, &inter_semibold_28, TEXT_X, y, TEXT_W, r->title, 100);
	y += 36;
	if (r->artist[0]) {
		char sa[160];
		rc_text(card, type_secondary, TEXT_X, y, TEXT_W, fmt_shown_name(r->artist, sa, sizeof sa), 75);
		y += 30;
	}
	char when[48] = "";
	time_t at = (time_t)r->last;
	struct tm tm;
	if (localtime_r(&at, &tm)) recap_when(&tm, when, sizeof when);
	rc_text(card, &inter_regular_20, TEXT_X, y, TEXT_W, when, 60);
	return y + lv_font_get_line_height(&inter_regular_20);
}

void recapyear_first_last(lv_obj_t *card, const recapyear_t *y) {
	const ud_recap_year_t *yr = y->y;
	rc_caps(card, TEXT_X, 94, TEXT_W, tr("First and last"));
	if (!yr->first.plays) return;
	if (y->t->plays == 1) {
		rc_text(card, &inter_bold_40, TEXT_X, 132, TEXT_W, tr("Your only play"), 100);
		play_block(card, 200, &yr->first, &y->first_cover);
		return;
	}
	int32_t end = play_block(card, 136, &yr->first, &y->first_cover);
	if (yr->last.plays) play_block(card, end + 40, &yr->last, &y->last_cover);
}

/* ---- 8. the top songs countdown --------------------------------------------------------------------------------- */

#define CD_BIG_Y 130
#define CD_BIG_COVER 200
#define CD_BIG_TEXT_X (TEXT_X + CD_BIG_COVER + 16)
#define CD_ROW_Y 350 /* #2's row */
#define CD_ROW_PITCH 96
#define CD_ROW_COVER 72
#define CD_SEEALL_Y 712


void recapyear_countdown(lv_obj_t *card, const recapyear_t *y, int step, lv_event_cb_t on_see_songs) {
	rc_caps(card, TEXT_X, 94, TEXT_W, tr("Your top songs"));
	toplist_t *l = &y->lists[LIST_SONGS];
	if (!l->n) return;
	if (step <= 0) {
		lv_obj_t *hint = rc_text(card, &inter_regular_24, 0, 380, W, tr("Tap to count down"), 50);
		lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
	}
	for (int rank = 2; rank <= 5; rank++) {
		if (!recap_countdown_shows(rank, step, l->n)) continue;
		size_t i = (size_t)rank - 1;
		const ud_top_row_t *r = &l->rows[i];
		int32_t ry = CD_ROW_Y + (rank - 2) * CD_ROW_PITCH;
		int32_t tx = TEXT_X + CD_ROW_COVER + 16;
		rc_cover(card, TEXT_X, ry, CD_ROW_COVER, 160, 12, rc_cover_at(l, i));
		char rk[8], plays[64], line[300], sa[160];
		snprintf(rk, sizeof rk, "#%d", rank);
		rc_set_light(rc_text(card, &inter_semibold_24, tx, ry - 2, 120, rk, 100));
		rc_text(card, &inter_semibold_26, tx, ry + 22, W - tx - TEXT_X, r->title, 100);
		rc_plays_text(r->plays, plays, sizeof plays);
		if (r->artist[0]) snprintf(line, sizeof line, "%s \xC2\xB7 %s", fmt_shown_name(r->artist, sa, sizeof sa), plays);
		else snprintf(line, sizeof line, "%s", plays);
		rc_text(card, type_secondary, tx, ry + 50, W - tx - TEXT_X, line, 75);
	}
	if (!recap_countdown_shows(1, step, l->n)) return;
	const ud_top_row_t *r = &l->rows[0];
	char plays[64], line[300], sa[160];
	rc_cover(card, TEXT_X, CD_BIG_Y, CD_BIG_COVER, 220, 16, rc_cover_at(l, 0));
	rc_set_light(rc_text(card, &inter_semibold_24, CD_BIG_TEXT_X, CD_BIG_Y, 120, "#1", 100));
	int32_t w = W - CD_BIG_TEXT_X - TEXT_X;
	rc_text_lines(card, &inter_semibold_28, CD_BIG_TEXT_X, CD_BIG_Y + 34, w, 2, r->title, 100);
	int32_t ty = CD_BIG_Y + 34 + 2 * lv_font_get_line_height(&inter_semibold_28) + 8;
	if (r->artist[0]) {
		rc_text(card, type_secondary, CD_BIG_TEXT_X, ty, w, fmt_shown_name(r->artist, sa, sizeof sa), 90);
		ty += lv_font_get_line_height(type_secondary) + 4;
	}
	rc_plays_text(r->plays, plays, sizeof plays);
	snprintf(line, sizeof line, "%s", plays);
	rc_text(card, type_secondary, CD_BIG_TEXT_X, ty, w, line, 70);

	if (step < recap_countdown_steps(l->n)) return;
	lv_obj_t *t = rc_box(card, TEXT_X - 16, CD_SEEALL_Y, 280, 64);
	lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_style_opa(t, LV_OPA_60, LV_STATE_PRESSED);
	lv_obj_add_event_cb(t, on_see_songs, LV_EVENT_CLICKED, NULL);
	char more[96];
	/* TR: %zu is how many songs the list has: "See all 100 ›". */
	snprintf(more, sizeof more, tr("See all %zu \xE2\x80\xBA"), l->n);
	lv_obj_t *lb = rc_text(t, &inter_medium_22, 16, 0, 248, more, 100);
	lv_obj_set_y(lb, (64 - lv_font_get_line_height(&inter_medium_22)) / 2);
	rc_set_light(lb);
}
