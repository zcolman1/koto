#include "src/ui/scr_history.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/app/listen.h"
#include "src/core/lang.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/rows.h"
#include "src/ui/sheet.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

enum { LT_TODAY, LT_WEEK, LT_MONTH, LT_YEAR, LT_ALL, LT_COUNT };
static const char *const periods[LT_COUNT] = {
	TR_MARK("Today"), TR_MARK("This week"), TR_MARK("This month"), TR_MARK("This year"), TR_MARK("All time")
};
enum { CARD_W = 448, RING = 206 };
static struct {
	nav_screen_t scr;
	lv_obj_t *col;
	int period;
	char from[11], to[11], dates[96]; /* snapshot of the displayed period, even across midnight */
	lv_obj_t *art[2];
	lib_album_t album[2];
} stats;

static void stats_render(int32_t scroll_y);

static void reset_chosen(void *ud, int choice) {
	(void)ud;
	if (choice != 0 || !ui_userdata()) return;
	const ui_actions_t *act = ui_actions();
	if (act && act->listen_flush) act->listen_flush();
	bool ok = stats.period == LT_ALL ? userdata_listen_reset(ui_userdata())
		: userdata_listen_reset_range(ui_userdata(), stats.from, stats.to);
	if (!ok) ui_toast(tr("Could not reset listening stats"));
	else stats_render(0);
}

static void on_reset(lv_event_t *e) {
	(void)e;
	sheet_row_t rows[] = {{.kind = SHEET_ROW_ACTION, .text = tr("Reset"), .red = true},
		{.kind = SHEET_ROW_ACTION, .text = tr("Cancel")}};
	char body[384];
	if (stats.period == LT_ALL)
		sheet_set_body(tr("This clears all listening time, including individual book totals, and all play counts, music history and recaps. This cannot be undone."));
	else {
		/* TR: selected period, then its dates. */
		snprintf(body, sizeof body, tr("Clear listening time, plays and music history for %1$s (%2$s)? Most played and recaps will update. This cannot be undone."),
			tr(periods[stats.period]), stats.dates);
		sheet_set_body(body);
	}
	sheet_open_rows(tr("Reset listening stats?"), rows, 2, reset_chosen, NULL);
}

static void period_chosen(void *ud, int choice) {
	(void)ud;
	if (choice < 0 || choice >= LT_COUNT) return;
	stats.period = choice;
	stats_render(0);
}

static void on_period(lv_event_t *e) {
	(void)e;
	sheet_row_t rows[LT_COUNT];
	for (int i = 0; i < LT_COUNT; i++)
		rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(periods[i]), .checked = i == stats.period};
	sheet_open_rows(tr("Period"), rows, LT_COUNT, period_chosen, NULL);
}

static void short_date(char *out, size_t cap, const char *day, bool year) {
	const char *month = lang_month_in_date(atoi(day + 5) - 1, true);
	if (year) snprintf(out, cap, tr("%1$02d %2$s %3$d"), atoi(day + 8), month, atoi(day));
	else snprintf(out, cap, tr("%1$d %2$s"), atoi(day + 8), month);
}

static void set_period(void) {
	int64_t now = time(NULL);
	char today[11], start[40], end[40];
	listen_day(now, today);
	listen_tomorrow(now, stats.to);
	switch (stats.period) {
	case LT_ALL:
		stats.from[0] = 0;
		/* Include dates logged while the clock was ahead, as the full reset does. */
		memcpy(stats.to, "9999-12-31", sizeof stats.to);
		snprintf(stats.dates, sizeof stats.dates, "%s", tr("All dates"));
		return;
	case LT_WEEK: listen_week_start(now, stats.from); break;
	case LT_MONTH: listen_month_start(now, stats.from); break;
	case LT_YEAR:
		memcpy(stats.from, today, sizeof today);
		memcpy(stats.from + 4, "-01-01", 7);
		break;
	default: memcpy(stats.from, today, sizeof today); break;
	}
	if (!strcmp(stats.from, today)) short_date(stats.dates, sizeof stats.dates, today, true);
	else {
		short_date(start, sizeof start, stats.from, false);
		short_date(end, sizeof end, today, false);
		snprintf(stats.dates, sizeof stats.dates, "%s – %s", start, end);
	}
}

static lv_obj_t *block(lv_obj_t *parent, int w, int h) {
	lv_obj_t *b = lv_obj_create(parent);
	lv_obj_remove_style_all(b);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_size(b, w, h);
	return b;
}

static lv_obj_t *card(int height) {
	lv_obj_t *c = block(stats.col, CARD_W, height);
	style_bg(c, ROLE_CARD);
	lv_obj_set_style_radius(c, KIT_R_CARD, 0);
	return c;
}

/* Coordinates are the left edge and the vertical centre of a line. */
static void line(lv_obj_t *p, int x, int y, int w, const char *text, const lv_font_t *font, role_t ink, lv_text_align_t align) {
	if (font != type_caption && lv_text_get_width(text, (uint32_t)strlen(text), font, 0) > w)
		font = font == type_secondary ? type_caption : type_secondary;
	lv_obj_t *l = kit_label(p, font, ink, w);
	lv_obj_set_pos(l, x, y - lv_font_get_line_height(font) / 2);
	lv_obj_set_style_text_align(l, align, 0);
	lv_label_set_text(l, text);
}

static void period_bar(void) {
	lv_obj_t *bar = block(stats.col, CARD_W, KIT_BUTTON_H);
	lv_obj_t *b = block(bar, 212, KIT_BUTTON_H);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
	style_pressable(b, ROLE_CARD, ROLE_PRESSED);
	lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
	lv_obj_add_event_cb(b, on_period, LV_EVENT_CLICKED, NULL);
	line(b, 14, 32, 148, tr(periods[stats.period]), type_button, ROLE_TEXT, LV_TEXT_ALIGN_CENTER);
	lv_obj_align(kit_icon(b, &icons_r32, ICON_CARET_DOWN, ROLE_ACCENT), LV_ALIGN_RIGHT_MID, -16, 0);
	line(bar, 220, 32, 220, stats.dates, type_secondary, ROLE_TEXT_DIM, LV_TEXT_ALIGN_RIGHT);
}

/* Keep the legend and ring in the same order. The two secondary hues follow the user's accent. */
static lv_color_t media_color(int kind) {
	if (kind == LISTEN_MUSIC) return nighttint_color(style_rgb(ROLE_ACCENT));
	int hue = (style_accent() + (kind == LISTEN_BOOK ? 70 : 310)) % 360;
	lv_color_t color = lv_color_hsv_to_rgb(hue, 60, style_appearance() == APPEARANCE_DARK ? 96 : 70);
	return nighttint_color(lv_color_to_u32(color) & 0xffffff);
}

static void segment(lv_obj_t *parent, int start, int span, lv_color_t color) {
	lv_obj_t *arc = lv_arc_create(parent);
	lv_obj_remove_style_all(arc);
	lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_size(arc, RING, RING);
	lv_obj_set_pos(arc, 16, 18);
	lv_obj_set_style_arc_width(arc, 16, LV_PART_MAIN);
	lv_obj_set_style_arc_color(arc, color, LV_PART_MAIN);
	lv_obj_set_style_arc_opa(arc, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_arc_opa(arc, LV_OPA_TRANSP, LV_PART_INDICATOR);
	lv_arc_set_rotation(arc, (270 + start) % 360);
	lv_arc_set_bg_angles(arc, 0, span);
}

static void breakdown(const ud_listen_stats_t *s, uint64_t total) {
	lv_obj_t *c = card(242);
	const char *names[] = {tr("Music"), tr("Books"), tr("Podcasts")};
	char text[96];
	if (!total) segment(c, 0, 360, nighttint_color(style_rgb(ROLE_PRESSED)));
	int start = 0;
	uint64_t cumulative = 0;
	for (int i = LISTEN_MUSIC; i <= LISTEN_PODCAST; i++) {
		lv_color_t color = media_color(i);
		if (s->ms[i]) {
			cumulative += s->ms[i];
			int end = (int)(360.0 * cumulative / total + 0.5);
			int gap = end - start > 4 && s->ms[i] != total ? 3 : 0;
			if (end > start) segment(c, start, end - start - gap, color);
			start = end;
		}
		int y = 38 + i * 70;
		lv_obj_t *dot = block(c, 12, 12);
		lv_obj_set_pos(dot, 246, y - 6);
		lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_style_bg_color(dot, color, 0);
		lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
		line(c, 270, y, 166, names[i], type_secondary, ROLE_TEXT_DIM, LV_TEXT_ALIGN_LEFT);
		fmt_listen(text, sizeof text, s->ms[i]);
		line(c, 270, y + 29, 166, text, type_button, s->ms[i] ? ROLE_TEXT : ROLE_TEXT_FAINT, LV_TEXT_ALIGN_LEFT);
	}
	lv_obj_align(kit_icon(c, &icons_r28, ICON_HEADPHONES, ROLE_TEXT_DIM), LV_ALIGN_TOP_MID, -105, 84);
	fmt_listen(text, sizeof text, total);
	line(c, 38, 136, 162, total ? text : tr("None yet"), type_title, ROLE_TEXT, LV_TEXT_ALIGN_CENTER);
}

static void activity(const ud_listen_stats_t *s, uint64_t total) {
	lv_obj_t *c = card(156);
	char value[64], date[64];
	snprintf(value, sizeof value, "%u", s->days);
	line(c, 8, 35, 208, value, type_title, ROLE_TEXT, LV_TEXT_ALIGN_CENTER);
	line(c, 8, 66, 208, tr("Active days"), type_secondary, ROLE_TEXT_DIM, LV_TEXT_ALIGN_CENTER);
	fmt_listen(value, sizeof value, total / s->days);
	line(c, 232, 35, 208, value, type_title, ROLE_TEXT, LV_TEXT_ALIGN_CENTER);
	line(c, 232, 66, 208, tr("Per active day"), type_secondary, ROLE_TEXT_DIM, LV_TEXT_ALIGN_CENTER);
	lv_obj_t *sep = block(c, 1, 54);
	lv_obj_set_pos(sep, 224, 22);
	style_bg(sep, ROLE_SEP_CARD);
	kit_hairline(c, 20, 94, 408, ROLE_SEP_CARD);
	short_date(date, sizeof date, s->best_day, stats.period == LT_ALL);
	fmt_listen(value, sizeof value, s->best_ms);
	line(c, 20, 124, 140, tr("Busiest day"), type_secondary, ROLE_TEXT_DIM, LV_TEXT_ALIGN_LEFT);
	line(c, 162, 124, 128, date, type_secondary, ROLE_TEXT, LV_TEXT_ALIGN_CENTER);
	line(c, 292, 124, 136, value, type_secondary, ROLE_ACCENT, LV_TEXT_ALIGN_RIGHT);
}

static void art_ready(void) {
	for (int i = 0; i < 2; i++)
		if (stats.art[i]) rows_art_bind(stats.art[i], &stats.album[i]);
}

/* A long title or artist can use several lines without displacing the play count. */
static int tag(lv_obj_t *c, int y, const char *text, const lv_font_t *font, role_t role) {
	lv_obj_t *l = kit_label(c, font, role, 330);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_height(l, LV_SIZE_CONTENT);
	lv_obj_set_pos(l, 98, y);
	lv_label_set_text(l, text);
	lv_point_t size;
	lv_text_get_size(&size, text, font, 0, 0, 330, LV_TEXT_FLAG_NONE);
	return size.y;
}

static int top_row(lv_obj_t *c, int i, int y, const ud_top_row_t *top) {
	const char *titles[] = {tr("Top track"), tr("Top album"), tr("Top artist")};
	const char *icons[] = {ICON_MUSIC_NOTE, ICON_VINYL_RECORD, ICON_MICROPHONE_STAGE};
	kit_hairline(c, 20, y, 408, ROLE_SEP_CARD);
	if (i != UD_TOP_ARTISTS && ui_library() && library_album_by_identity(ui_library(), top->album_identity, &stats.album[i])
			&& stats.album[i].cover[0]) {
		stats.art[i] = rows_art_create(c, 64);
		rows_art_set_bg(stats.art[i], ROLE_CARD);
		lv_obj_set_pos(stats.art[i], 18, y + 24);
	} else lv_obj_set_pos(kit_icon_chip(c, icons[i], false), 26, y + 32);
	char count[64], shown[128];
	snprintf(count, sizeof count, trn("%u play", "%u plays", top->plays), top->plays);
	line(c, 98, y + 26, 178, titles[i], type_caption, ROLE_TEXT_DIM, LV_TEXT_ALIGN_LEFT);
	line(c, 276, y + 26, 152, count, type_caption, ROLE_ACCENT, LV_TEXT_ALIGN_RIGHT);
	int h = *top->artist ? 40 : 49;
	h += tag(c, y + h, *top->title ? top->title : tr("Unknown"), type_button, ROLE_TEXT);
	if (*top->artist)
		h += tag(c, y + h, fmt_shown_name(top->artist, shown, sizeof shown), type_secondary, ROLE_TEXT_DIM);
	return LV_MAX(112, h + 14);
}

static void music(const ud_listen_stats_t *s, const ud_top_row_t top[3], const bool top_ok[3]) {
	lv_obj_t *heading = block(stats.col, CARD_W, 30);
	kit_section_label(heading, tr("Music history"), 8, 6);
	lv_obj_t *c = card(96);
	const char *names[] = {tr("Plays"), tr("Tracks"), tr("Albums"), tr("Artists")};
	unsigned counts[] = {s->plays, s->tracks, s->albums, s->artists};
	for (int i = 0; i < 4; i++) {
		char n[24];
		snprintf(n, sizeof n, "%u", counts[i]);
		line(c, i * 112, 33, 112, n, type_title, ROLE_TEXT, LV_TEXT_ALIGN_CENTER);
		line(c, i * 112, 66, 112, names[i], type_secondary, ROLE_TEXT_DIM, LV_TEXT_ALIGN_CENTER);
	}
	if (!s->plays) return;
	int y = 96;
	for (int i = UD_TOP_SONGS; i <= UD_TOP_ARTISTS; i++) {
		if (!top_ok[i]) continue;
		y += top_row(c, i, y, &top[i]);
	}
	lv_obj_set_height(c, y);
	art_ready();
}

static void clear_page(void) {
	memset(stats.art, 0, sizeof stats.art);
	lv_obj_clean(stats.col);
}

static void stats_render(int32_t scroll_y) {
	clear_page();
	set_period();
	period_bar();
	ud_listen_stats_t s;
	ud_top_row_t top[3];
	bool top_ok[3];
	if (!userdata_listen_summary(ui_userdata(), stats.from, stats.to, &s, top, top_ok)) {
		line(card(80), 16, 40, 416, tr("Could not load listening stats"), type_secondary, ROLE_TEXT_DIM, LV_TEXT_ALIGN_CENTER);
		return;
	}
	uint64_t total = s.ms[LISTEN_MUSIC] + s.ms[LISTEN_BOOK] + s.ms[LISTEN_PODCAST];
	breakdown(&s, total);
	if (s.days && stats.period != LT_TODAY) activity(&s, total);
	music(&s, top, top_ok);
	if (total || s.plays) {
		lv_obj_t *reset = kit_button(stats.col, KIT_BUTTON_SECONDARY, NULL, tr("Reset listening stats"), 0, 0, CARD_W, on_reset, NULL);
		style_text(kit_button_label(reset), type_secondary, ROLE_TEXT_DIM);
	}
	lv_obj_update_layout(stats.col);
	lv_obj_scroll_to_y(stats.col, scroll_y, LV_ANIM_OFF);
}

static void stats_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	stats_render(scroll_y);
}

static int32_t stats_scroll_y(void) {
	return lv_obj_get_scroll_y(stats.col);
}

static void theme_changed(void) {
	if (!lv_obj_has_flag(stats.scr.root, LV_OBJ_FLAG_HIDDEN)) stats_render(stats_scroll_y());
}

void listening_stats_create(void) {
	lv_obj_t *root = nav_make_root();
	stats.scr = (nav_screen_t){.root = root, .show = stats_show, .scroll_y = stats_scroll_y, .grouped = true,
		.hide = clear_page, .art_ready = art_ready};
	style_bg(root, ROLE_BG_GROUPED);
	stats.period = LT_WEEK;
	lv_obj_t *header = nav_header(root, tr("Listening stats"), true);
	lv_obj_t *col = stats.col = lv_obj_create(root);
	lv_obj_remove_style_all(col);
	lv_obj_set_pos(col, 0, KIT_TOPBAR_H);
	lv_obj_set_size(col, 480, 800 - KIT_STATUS_H - KIT_TOPBAR_H);
	lv_obj_set_scroll_dir(col, LV_DIR_VER);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(col, 16, 0);
	lv_obj_set_style_pad_top(col, 12, 0);
	kit_bottom_inset(col);
	nav_header_track(header, col);
	nav_register(SCR_LISTENING_STATS, &stats.scr);
	style_listen(theme_changed);
}

void history_open_listening(void) {
	nav_go(SCR_LISTENING_STATS, 0);
}
