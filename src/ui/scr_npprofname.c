#include "src/ui/scr_npprofname.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/keyboard.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/npprof.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* As the playlist namer's (scr_plname.c): the bar, the field, the message line; the keyboard below. */
#define FIELD_X KIT_MARGIN
#define FIELD_Y (KIT_TOPBAR_H + 16)
#define FIELD_W (480 - 2 * KIT_MARGIN)
#define FIELD_H 64
#define TEXT_X (KIT_MARGIN + 12)
#define MESSAGE_Y (FIELD_Y + FIELD_H + 10)

static struct {
	nav_screen_t scr;
	lv_obj_t *ta, *message;
	keyboard_t *kb;
} s;

/* The typed name without its leading and trailing white space. */
static void trimmed(char *out, size_t cap) {
	const char *t = lv_textarea_get_text(s.ta);
	while (*t && isspace((unsigned char)*t)) t++;
	size_t len = strlen(t);
	while (len && isspace((unsigned char)t[len - 1])) len--;
	snprintf(out, cap, "%.*s", (int)len, t);
}

/* The index of the profile called name (in any case), or -1. */
static int named(const char *name) {
	for (int i = 0; i < np_prof_count(); i++) {
		np_look_t l;
		char had[NP_PROF_NAME_MAX + 1];
		if (np_prof_get(i, &l, had, sizeof had) && strcasecmp(had, name) == 0) return i;
	}
	return -1;
}

static void sync(void) {
	char name[NP_PROF_NAME_MAX + 8];
	trimmed(name, sizeof name);
	bool over = name[0] && named(name) >= 0;
	if (over) {
		char text[NP_PROF_NAME_MAX + 96];
		/* TR: %s is the name of an existing look profile that saving would replace */
		snprintf(text, sizeof text, tr("Saves over the profile called %s"), name);
		lv_label_set_text(s.message, text);
	} else {
		lv_label_set_text(s.message, "");
	}
	keyboard_set_action_enabled(s.kb, name[0] && strlen(name) <= NP_PROF_NAME_MAX);
}

static void on_changed(lv_event_t *e) {
	(void)e;
	sync();
}

/* The field holds at most NP_PROF_NAME_MAX bytes (max_length counts characters). */
static void on_insert(lv_event_t *e) {
	const char *add = lv_event_get_param(e);
	if (!add || !add[0]) return;
	if ((add[0] == LV_KEY_DEL || add[0] == LV_KEY_BACKSPACE) && !add[1]) return;
	if (strlen(lv_textarea_get_text(s.ta)) + strlen(add) > NP_PROF_NAME_MAX) lv_textarea_set_insert_replace(s.ta, "");
}

static void on_action(void *ud) {
	(void)ud;
	char name[NP_PROF_NAME_MAX + 8];
	trimmed(name, sizeof name);
	np_look_t l;
	np_look_read(&l);
	if (!np_prof_save(&l, name)) {
		ui_toast(tr("Could not save the profile"));
		return;
	}
	ui_toast(tr("Saved %s"), name);
	nav_back();
}

static bool owns_touch(int32_t x, int32_t y) {
	return keyboard_owns_touch(s.kb, x, y);
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	lv_textarea_set_text(s.ta, "");
	keyboard_set_page(s.kb, KBD_PAGE_LETTERS);
	keyboard_show(s.kb, true);
	lv_obj_add_state(s.ta, LV_STATE_FOCUSED);
	sync();
}

static void hide(void) {
	keyboard_show(s.kb, false);
	lv_obj_remove_state(s.ta, LV_STATE_FOCUSED);
}

static int32_t no_scroll(void) {
	return 0;
}

void npprofname_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = no_scroll, .hide = hide, .owns_touch = owns_touch};
	nav_header(root, tr("Save as profile"), true);

	s.ta = lv_textarea_create(root);
	lv_obj_set_pos(s.ta, FIELD_X, FIELD_Y);
	lv_obj_set_size(s.ta, FIELD_W, FIELD_H);
	lv_textarea_set_one_line(s.ta, true);
	lv_textarea_set_max_length(s.ta, NP_PROF_NAME_MAX); /* characters; on_insert keeps to the bytes */
	style_text(s.ta, type_body, ROLE_TEXT);
	style_bg(s.ta, ROLE_SURFACE);
	lv_obj_set_style_radius(s.ta, 14, 0);
	lv_obj_set_style_border_width(s.ta, 0, 0);
	lv_obj_set_style_border_width(s.ta, 0, LV_STATE_FOCUSED);
	lv_obj_set_style_outline_width(s.ta, 0, LV_STATE_FOCUS_KEY);
	lv_obj_set_style_pad_hor(s.ta, 18, 0);
	lv_obj_set_style_pad_ver(s.ta, (FIELD_H - lv_font_get_line_height(type_body)) / 2, 0);
	lv_obj_set_scrollbar_mode(s.ta, LV_SCROLLBAR_MODE_OFF);
	style_apply(s.ta, PROP_TEXT, ROLE_TEXT_DIM, LV_PART_TEXTAREA_PLACEHOLDER);
	style_apply(s.ta, PROP_BORDER, ROLE_ACCENT, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_border_width(s.ta, 2, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_anim_duration(s.ta, 0, LV_PART_CURSOR | LV_STATE_FOCUSED); /* a steady cursor */
	lv_obj_remove_flag(s.ta, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
	lv_textarea_set_placeholder_text(s.ta, tr("Profile name"));
	lv_obj_add_event_cb(s.ta, on_insert, LV_EVENT_INSERT, NULL);
	lv_obj_add_event_cb(s.ta, on_changed, LV_EVENT_VALUE_CHANGED, NULL);

	s.message = kit_label(root, type_secondary, ROLE_TEXT_DIM, FIELD_W - 24);
	lv_obj_set_pos(s.message, TEXT_X, MESSAGE_Y);

	s.kb = keyboard_create(root, s.ta, tr("Save"), on_action, NULL);
	keyboard_show(s.kb, false);
	nav_register(SCR_NPPROF_NAME, &s.scr);
}
