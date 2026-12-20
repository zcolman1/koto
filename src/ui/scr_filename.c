#include "src/ui/scr_filename.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "src/core/lang.h"
#include "src/library/fname.h"
#include "src/ui/folderpath.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/keyboard.h"
#include "src/ui/kit.h"
#include "src/ui/namefield.h"
#include "src/ui/nav.h"
#include "src/ui/scr_folders.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* In the root's coordinates (it starts under the status bar): the bar, the field, the rule line, the message line;
 * the keyboard takes the screen's bottom 330 px. As the playlist namer's. */
#define FIELD_X KIT_MARGIN
#define FIELD_Y (KIT_TOPBAR_H + 16)
#define FIELD_W (480 - 2 * KIT_MARGIN)
#define FIELD_H 64
#define TEXT_X (KIT_MARGIN + 12)
#define RULE_Y (FIELD_Y + FIELD_H + 10)
#define MESSAGE_Y (RULE_Y + 34)

static struct {
	nav_screen_t scr;
	lv_obj_t *header, *ta, *rule, *message;
	keyboard_t *kb;
	char abs[FOLDERPATH_MAX + 1]; /* what is renamed */
	char dir[FOLDERPATH_MAX + 1]; /* the folder it is in */
	const char *name;             /* its name, in abs */
	bool fresh;                   /* the next show starts the field over */
	fname_list_t names;           /* dir's names, read once while the page shows (not at each keystroke) */
	bool listed;
} s;

/* dir's names read again (a failure leaves what could be read; Save's rename still refuses a name taken). */
static void list_names(void) {
	fname_list_free(&s.names);
	fname_list_read(s.dir, &s.names);
	s.listed = true;
}

/* What the field takes: the card's characters, and at most FNAME_MAX_BYTES bytes. */
static const namefield_rule_t typing = {fname_char_ok, FNAME_MAX_BYTES};

/* The full path dir/name, false when it would pass FOLDERPATH_MAX. */
static bool target(const char *name, char *out, size_t cap) {
	int n = snprintf(out, cap, "%s%s%s", s.dir, strcmp(s.dir, "/") == 0 ? "" : "/", name);
	return n >= 0 && (size_t)n < cap && (size_t)n <= FOLDERPATH_MAX;
}

/* The message under the rule line and whether Save is live, from what is typed. */
static void sync(void) {
	char name[FNAME_MAX_BYTES + 8], path[FOLDERPATH_MAX + 2];
	namefield_trimmed(s.ta, name, sizeof name);
	bool ok = fname_check(name), fits = ok && target(name, path, sizeof path);
	bool taken = fits && fname_list_taken(&s.names, name, s.name); /* its own entry aside: a change of case passes */
	char text[FNAME_MAX_BYTES + 160] = "";
	if (taken) snprintf(text, sizeof text, tr("'%s' is already here"), name);
	else if (ok && !fits) snprintf(text, sizeof text, "%s", tr("The name is too long for this folder"));
	lv_label_set_text(s.message, text);
	keyboard_set_action_enabled(s.kb, fits && !taken);
}

static void on_changed(lv_event_t *e) {
	(void)e;
	sync();
}

static void on_action(void *ud) {
	(void)ud;
	const ui_actions_t *act = ui_actions();
	char name[FNAME_MAX_BYTES + 8], path[FOLDERPATH_MAX + 2];
	namefield_trimmed(s.ta, name, sizeof name);
	if (!act || !act->file_move || !fname_check(name) || !target(name, path, sizeof path) ||
		fname_list_taken(&s.names, name, s.name))
		return;
	ui_toast(tr("Renaming\xe2\x80\xa6")); /* a big folder takes seconds: the toast is drawn first */
	lv_refr_now(NULL);
	if (!act->file_move(s.abs, path)) return; /* refused or failed: toasted, and the page stays */
	ui_toast(tr("Renamed to '%s'"), name);
	nav_back();
	nav_drop_forward(); /* the old name is gone: Forward does not open its Rename again */
	files_reload();
}

static bool owns_touch(int32_t x, int32_t y) {
	return keyboard_owns_touch(s.kb, x, y);
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	if (!s.listed) list_names();
	if (s.fresh) {
		s.fresh = false;
		lv_textarea_set_text(s.ta, s.name ? s.name : "");
		keyboard_set_page(s.kb, KBD_PAGE_LETTERS);
	}
	keyboard_show(s.kb, true);
	lv_obj_add_state(s.ta, LV_STATE_FOCUSED);
	sync();
}

/* Leaving the page: the keyboard goes down (the next page has the mini player). */
static void hide(void) {
	keyboard_show(s.kb, false);
	lv_obj_remove_state(s.ta, LV_STATE_FOCUSED);
	s.fresh = true;
	fname_list_free(&s.names);
	s.listed = false;
}

static int32_t no_scroll(void) {
	return 0;
}

/* Still there to rename (a restore after the card changed finds nothing). */
static bool available(intptr_t arg, const char *state) {
	(void)arg;
	(void)state;
	struct stat st;
	return ui_library() && s.abs[0] && lstat(s.abs, &st) == 0;
}

void filename_open(const char *abs) {
	if (!ui_library() || !abs) return;
	snprintf(s.abs, sizeof s.abs, "%s", abs);
	char *slash = strrchr(s.abs, '/');
	if (!slash || !slash[1]) return;
	if (slash == s.abs) snprintf(s.dir, sizeof s.dir, "/");
	else snprintf(s.dir, sizeof s.dir, "%.*s", (int)(slash - s.abs), s.abs);
	s.name = slash + 1;
	s.fresh = true;
	list_names();
	nav_go(SCR_FILE_NAME, 0);
}

void filename_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = no_scroll, .hide = hide, .owns_touch = owns_touch, .available = available};
	s.header = nav_header(root, tr("Rename"), true);

	s.ta = lv_textarea_create(root);
	lv_obj_set_pos(s.ta, FIELD_X, FIELD_Y);
	lv_obj_set_size(s.ta, FIELD_W, FIELD_H);
	lv_textarea_set_one_line(s.ta, true);
	lv_textarea_set_max_length(s.ta, FNAME_MAX_BYTES); /* characters; the typing rule keeps to the bytes */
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
	lv_textarea_set_placeholder_text(s.ta, tr("Name"));
	namefield_filter(s.ta, &typing);
	lv_obj_add_event_cb(s.ta, on_changed, LV_EVENT_VALUE_CHANGED, NULL);

	s.rule = kit_label(root, type_secondary, ROLE_TEXT_DIM, FIELD_W - 24);
	lv_obj_set_pos(s.rule, TEXT_X, RULE_Y);
	lv_label_set_text(s.rule, tr("Not allowed: \\ / : * ? \" < > |"));
	s.message = kit_label(root, type_secondary, ROLE_HEART, FIELD_W - 24);
	lv_obj_set_pos(s.message, TEXT_X, MESSAGE_Y);

	s.kb = keyboard_create(root, s.ta, tr("Save"), on_action, NULL);
	keyboard_show(s.kb, false);
	s.fresh = true;
	nav_register(SCR_FILE_NAME, &s.scr);
}
