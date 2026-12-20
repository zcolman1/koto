#include "src/ui/scr_plname.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "src/core/lang.h"
#include "src/library/plfile.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/keyboard.h"
#include "src/ui/kit.h"
#include "src/ui/namefield.h"
#include "src/ui/nav.h"
#include "src/ui/scr_pladd.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* In the root's coordinates (it starts under the status bar): the bar, the field, the rule line, the message line;
 * the keyboard takes the screen's bottom 330 px. */
#define FIELD_X KIT_MARGIN
#define FIELD_Y (KIT_TOPBAR_H + 16)
#define FIELD_W (480 - 2 * KIT_MARGIN)
#define FIELD_H 64
#define TEXT_X (KIT_MARGIN + 12)
#define RULE_Y (FIELD_Y + FIELD_H + 10)
#define MESSAGE_Y (RULE_Y + 34)
#define PATH_MAX_LEN 1100

static struct {
	nav_screen_t scr;
	lv_obj_t *header, *ta, *rule, *message;
	keyboard_t *kb;
	bool rename;
	char **paths; /* create: what the new playlist holds */
	size_t n;
	char file[PATH_MAX_LEN]; /* rename: the playlist's file */
	int64_t id;
	bool fresh; /* the next show starts the field over */
} s;

static void paths_free(void) {
	for (size_t i = 0; i < s.n; i++)
		free(s.paths[i]);
	free(s.paths);
	s.paths = NULL;
	s.n = 0;
}

/* What the field takes: the card's characters, and at most PL_NAME_MAX bytes. */
static const namefield_rule_t typing = {plname_char_ok, PL_NAME_MAX};

/* Whether a playlist of that name (any case, .m3u or .m3u8) is in the folder the new file would go to; a rename
 * leaves its own file out. */
static bool name_taken(const char *name) {
	library_t *lib = ui_library();
	if (!lib) return false;
	char dir[PATH_MAX_LEN];
	const char *own = NULL;
	if (s.rename) {
		const char *slash = strrchr(s.file, '/');
		snprintf(dir, sizeof dir, "%.*s", slash ? (int)(slash - s.file) : 0, s.file);
		own = slash ? slash + 1 : s.file;
	} else {
		snprintf(dir, sizeof dir, "%s/Playlists", library_root(lib));
	}
	DIR *d = opendir(dir);
	if (!d) return false;
	bool taken = false;
	for (struct dirent *e; !taken && (e = readdir(d));) {
		const char *dot = strrchr(e->d_name, '.');
		if (!dot || (strcasecmp(dot, ".m3u") != 0 && strcasecmp(dot, ".m3u8") != 0)) continue;
		if (own && strcmp(e->d_name, own) == 0) continue;
		taken = strlen(name) == (size_t)(dot - e->d_name) && strncasecmp(e->d_name, name, (size_t)(dot - e->d_name)) == 0;
	}
	closedir(d);
	return taken;
}

/* The message under the rule line and whether the action key is live, from what is typed. */
static void sync(void) {
	char name[PL_NAME_MAX + 8];
	namefield_trimmed(s.ta, name, sizeof name);
	bool ok = plname_check(name) == PL_OK;
	bool taken = ok && name_taken(name);
	if (taken) {
		char text[PL_NAME_MAX + 160];
		snprintf(text, sizeof text, tr("A playlist called %s exists"), name);
		lv_label_set_text(s.message, text);
	} else {
		lv_label_set_text(s.message, "");
	}
	keyboard_set_action_enabled(s.kb, ok && !taken);
}

static void on_changed(lv_event_t *e) {
	(void)e;
	sync();
}

/* failed is the toast for an error other than a name taken. */
static void toast_err(pl_err_t err, const char *name, const char *failed) {
	if (err == PL_EXISTS) {
		char text[PL_NAME_MAX + 160];
		snprintf(text, sizeof text, tr("A playlist called %s exists"), name);
		lv_label_set_text(s.message, text);
	} else {
		ui_toast("%s", failed);
	}
}

static void on_action(void *ud) {
	(void)ud;
	library_t *lib = ui_library();
	char name[PL_NAME_MAX + 8], path[PATH_MAX_LEN];
	namefield_trimmed(s.ta, name, sizeof name);
	if (!lib || plname_check(name) != PL_OK || name_taken(name)) return;
	if (s.rename) {
		pl_err_t err = plfile_rename(s.file, name, path, sizeof path);
		if (err != PL_OK) return toast_err(err, name, tr("Could not rename the playlist"));
		library_playlist_renamed(lib, s.id, path);
		char old_rel[PATH_MAX_LEN], new_rel[PATH_MAX_LEN]; /* Recently played keeps its place */
		if (library_rel(lib, s.file, old_rel, sizeof old_rel) && library_rel(lib, path, new_rel, sizeof new_rel))
			userdata_playlist_moved(ui_userdata(), old_rel, new_rel);
		nav_back();
		return;
	}
	pl_err_t err = plfile_create(library_root(lib), name, path, sizeof path);
	if (err != PL_OK) return toast_err(err, name, tr("Could not create the playlist"));
	if (library_playlist_saved(lib, path) == 0) fprintf(stderr, "playlist row not saved: %s\n", path);
	/* Should the add fail, the empty playlist stays (pladd_append says why); the person is back where they were. */
	if (s.n) pladd_append(path, name, (const char *const *)s.paths, s.n);
	nav_back_past(SCR_PLAYLIST_NAME, SCR_PLAYLIST_ADD);
}

static bool owns_touch(int32_t x, int32_t y) {
	return keyboard_owns_touch(s.kb, x, y);
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	nav_header_set_title(s.header, s.rename ? tr("Rename playlist") : tr("New playlist"));
	if (s.fresh) {
		s.fresh = false;
		lv_textarea_set_text(s.ta, "");
		if (s.rename) {
			const char *slash = strrchr(s.file, '/'), *dot = strrchr(s.file, '.');
			const char *base = slash ? slash + 1 : s.file;
			char name[PL_NAME_MAX + 8];
			snprintf(name, sizeof name, "%.*s", dot && dot > base ? (int)(dot - base) : (int)strlen(base), base);
			lv_textarea_set_text(s.ta, name);
		}
		keyboard_set_page(s.kb, KBD_PAGE_LETTERS);
	}
	lv_label_set_text(s.message, "");
	keyboard_show(s.kb, true);
	lv_obj_add_state(s.ta, LV_STATE_FOCUSED);
	sync();
}

/* Leaving the page: the keyboard goes down (the next page has the mini player). */
static void hide(void) {
	keyboard_show(s.kb, false);
	lv_obj_remove_state(s.ta, LV_STATE_FOCUSED);
	s.fresh = true;
}

static int32_t no_scroll(void) {
	return 0;
}

static bool available(intptr_t arg, const char *state) {
	(void)arg;
	(void)state;
	return ui_library() != NULL;
}

static void prepare(bool rename) {
	s.rename = rename;
	s.fresh = true;
	keyboard_set_action_label(s.kb, rename ? tr("Rename") : tr("Create"));
}

void plname_open_create(const char *const *abs, size_t n) {
	if (!ui_library()) {
		ui_toast(tr("Playlists need the card"));
		return;
	}
	paths_free();
	if (n && abs) {
		s.paths = calloc(n, sizeof *s.paths);
		if (!s.paths) return;
		for (size_t i = 0; i < n; i++) {
			if (!(s.paths[i] = strdup(abs[i]))) {
				paths_free();
				return;
			}
			s.n = i + 1;
		}
	}
	prepare(false);
	nav_go(SCR_PLAYLIST_NAME, 0);
}

void plname_open_rename(const char *abs_path, int64_t id) {
	if (!ui_library() || !abs_path) return;
	paths_free();
	snprintf(s.file, sizeof s.file, "%s", abs_path);
	s.id = id;
	prepare(true);
	nav_go(SCR_PLAYLIST_NAME, 0);
}

void plname_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = no_scroll, .hide = hide, .owns_touch = owns_touch, .available = available};
	s.header = nav_header(root, tr("New playlist"), true);

	s.ta = lv_textarea_create(root);
	lv_obj_set_pos(s.ta, FIELD_X, FIELD_Y);
	lv_obj_set_size(s.ta, FIELD_W, FIELD_H);
	lv_textarea_set_one_line(s.ta, true);
	lv_textarea_set_max_length(s.ta, PL_NAME_MAX); /* characters; the typing rule keeps to the bytes */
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
	lv_textarea_set_placeholder_text(s.ta, tr("Playlist name"));
	namefield_filter(s.ta, &typing);
	lv_obj_add_event_cb(s.ta, on_changed, LV_EVENT_VALUE_CHANGED, NULL);

	s.rule = kit_label(root, type_secondary, ROLE_TEXT_DIM, FIELD_W - 24);
	lv_obj_set_pos(s.rule, TEXT_X, RULE_Y);
	lv_label_set_text(s.rule, tr("Not allowed: \\ / : * ? \" < > |"));
	s.message = kit_label(root, type_secondary, ROLE_HEART, FIELD_W - 24);
	lv_obj_set_pos(s.message, TEXT_X, MESSAGE_Y);

	s.kb = keyboard_create(root, s.ta, tr("Create"), on_action, NULL);
	keyboard_show(s.kb, false);
	s.fresh = true;
	nav_register(SCR_PLAYLIST_NAME, &s.scr);
}
