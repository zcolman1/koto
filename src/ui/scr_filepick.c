#include "src/ui/scr_filepick.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "src/core/lang.h"
#include "src/library/dirlist.h"
#include "src/ui/folderpath.h"
#include "src/ui/keyboard.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/navstack.h"
#include "src/ui/rows.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

/* Two roots alternate between adjacent levels, as the Folders page does, so a back swipe previews
 * the level below. Each level is a nav entry (arg the level, state the folder's path). */
#define PATH_H 32
#define PATH_W (480 - 2 * KIT_MARGIN)
#define PATH_SEP " \xe2\x80\xba "
#define CHIP_SIZE 48
#define CHIP_X 90
#define SAVE_H 64 /* "Save here": docked above the bottom inset */
#define SAVE_GAP 12
#define FIELD_Y (KIT_TOPBAR_H + 16)
#define FIELD_H 64
#define NAME_MAX_BYTES 255
#define MAX_LEVEL 16 /* well inside the navigation stack */
_Static_assert(NAV_MAX > MAX_LEVEL + 1, "history must hold every picker level plus the pages under it");

typedef struct {
	nav_screen_t scr;
	lv_obj_t *header, *pathline, *note, *body, *save, *plus;
	lv_obj_t *namer, *ta, *message; /* the New folder panel over the list */
	keyboard_t *kb;
	vlist_t *list;
	dirent_t *ents; /* directories, then .txt files */
	size_t n, ndirs, alloc; /* n shown (the folders only in folder mode); alloc as dirlist gave */
	bool loaded_folder; /* the mode it was loaded in */
	int loaded; /* its level, -1 for none */
	char path[FOLDERPATH_MAX + 1];
	char route[FOLDERPATH_MAX + 1];
} inst_t;

/* The picker has two modes: the Equalizer's (folders and .txt files, "Import") and LocalSend's folders-only
 * "Save to", set by filepick_open_folder and back to the first when the picker is left. */
static struct {
	inst_t inst[2];
	bool folder;
	char folder_title[64];
	char folder_confirm[64];
	void (*on_chosen)(const char *);
} g;

static inst_t *other(inst_t *in) {
	return in == &g.inst[0] ? &g.inst[1] : &g.inst[0];
}

static const char *root_dir(void) {
	return ui_library() ? library_root(ui_library()) : "/";
}

/* "SD card" at the root, else the folders below it joined by " › ". */
static void path_line(const char *path, int level, char *out, size_t cap) {
	const char *root = root_dir();
	size_t rn = strlen(root);
	if (level == 0 || strncmp(path, root, rn) != 0) {
		snprintf(out, cap, "%s", tr("SD card"));
		return;
	}
	const char *rel = path + rn;
	while (*rel == '/')
		rel++;
	size_t o = 0;
	for (const char *p = rel; *p && o + 1 < cap;) {
		const char *end = strchr(p, '/');
		size_t n = end ? (size_t)(end - p) : strlen(p);
		o += (size_t)snprintf(out + o, cap - o, "%s%.*s", o ? PATH_SEP : "", (int)n, p);
		p += n;
		while (*p == '/')
			p++;
	}
	if (!o) snprintf(out, cap, "%s", tr("SD card"));
}

static void load(inst_t *in, const char *path, int level) {
	dirlist_free(in->ents, in->alloc);
	in->ents = NULL;
	in->n = in->ndirs = in->alloc = 0;
	in->loaded = level;
	in->loaded_folder = g.folder;
	snprintf(in->path, sizeof in->path, "%s", path);
	ssize_t n = ui_library() ? dirlist_read(in->path, DIRLIST_TXT, &in->ents) : -1;
	if (n > 0) {
		in->n = in->alloc = (size_t)n;
		while (in->ndirs < in->n && in->ents[in->ndirs].dir)
			in->ndirs++;
		if (g.folder) in->n = in->ndirs;
	}
	const char *slash = strrchr(in->path, '/');
	const char *ftitle = g.folder_title[0] ? g.folder_title : tr("Save to");
	rows_header_title(in->header, g.folder ? ftitle : level == 0 ? tr("Import") : slash ? slash + 1 : in->path);
	if (g.folder) lv_label_set_text(kit_button_label(in->save), g.folder_confirm[0] ? g.folder_confirm : tr("Save here"));
	char line[3 * FOLDERPATH_MAX + 16];
	path_line(in->path, level, line, sizeof line);
	lv_label_set_text(in->pathline, line);
	vlist_set_count(in->list, in->n);
	if (n < 0) lv_label_set_text(in->note, level == 0 ? tr("No card") : tr("Can't open this folder"));
	else if (in->n == 0) lv_label_set_text(in->note, g.folder ? tr("No folders here") : tr("No text files here"));
	if (in->n) lv_obj_add_flag(in->note, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_remove_flag(in->note, LV_OBJ_FLAG_HIDDEN);
	vlist_scroll_to(in->list, 0);
}

static bool entry_name_path(const inst_t *in, const char *name, char *out, size_t cap) {
	int n = snprintf(out, cap, "%s%s%s", in->path, strcmp(in->path, "/") == 0 ? "" : "/", name);
	return n >= 0 && (size_t)n < cap;
}

static bool entry_path(const inst_t *in, size_t i, char *out, size_t cap) {
	return entry_name_path(in, in->ents[i].name, out, cap);
}

/* The file's name without its ".txt" (the extension is any case, four bytes). */
static void shown_name(const char *name, char *out, size_t cap) {
	size_t len = strlen(name);
	if (len > 4) len -= 4;
	snprintf(out, cap, "%.*s", (int)len, name);
}

static void on_tap(lv_event_t *e) {
	inst_t *in = lv_event_get_user_data(e);
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	char path[FOLDERPATH_MAX + 1];
	if (i >= in->n || !entry_path(in, i, path, sizeof path)) return;
	if (in->ents[i].dir) {
		if (in->loaded + 1 >= MAX_LEVEL) {
			ui_toast(tr("This folder is nested too deep"));
			return;
		}
		nav_go_state(other(in) == &g.inst[0] ? SCR_FILEPICK : SCR_FILEPICK2, in->loaded + 1, path);
		return;
	}
	char why[160], name[64];
	snprintf(why, sizeof why, "%s", tr("Can't read the file"));
	int id = ui_actions() && ui_actions()->eq_import ? ui_actions()->eq_import(path, why, sizeof why) : -1;
	if (id < 0) {
		ui_toast("%s", why);
		return;
	}
	shown_name(in->ents[i].name, name, sizeof name);
	ui_eq_item_t items[UI_EQ_MAX];
	size_t n = ui_actions()->eq_list ? ui_actions()->eq_list(items, UI_EQ_MAX) : 0;
	for (size_t k = 0; k < n; k++)
		if (items[k].id == id) snprintf(name, sizeof name, "%s", items[k].name); /* as stored */
	nav_back_past(SCR_FILEPICK, SCR_FILEPICK2); /* to the page that opened the picker */
	ui_toast(tr("Imported %s"), name);
}

/* A name runs to the row's margin, which the fast-scroll bar moves in (after the numbered row's own sizing, which
 * keeps room for a duration these rows never show). */
static void row_size(lv_event_t *e) {
	lv_obj_t *r = lv_event_get_target(e), *title = lv_obj_get_child(r, 1);
	int32_t w = lv_obj_get_width(r) - KIT_MARGIN - CHIP_X;
	if (w > 0 && lv_obj_get_style_width(title, LV_PART_MAIN) != w) lv_obj_set_width(title, w);
}

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_numbered(NULL, parent);
	lv_obj_delete(lv_obj_get_child(r, 0)); /* the number column becomes the chip */
	lv_obj_t *chip = kit_icon_chip(r, ICON_FOLDER_SIMPLE, false);
	lv_obj_move_to_index(chip, 0);
	lv_obj_set_pos(chip, KIT_MARGIN, (KIT_ROW_H - CHIP_SIZE) / 2);
	lv_obj_set_user_data(chip, (void *)(intptr_t)1);
	rows_text_inset(r, CHIP_X);
	lv_obj_set_width(lv_obj_get_child(r, 1), 480 - KIT_MARGIN - CHIP_X);
	lv_obj_add_event_cb(r, row_size, LV_EVENT_SIZE_CHANGED, NULL);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, ud);
	return r;
}

/* The chip: a folder (accent glyph on the accent chip) or a text file (list glyph, dim, on surface). */
static void set_lead(lv_obj_t *row, bool dir) {
	lv_obj_t *chip = lv_obj_get_child(row, 0);
	intptr_t kind = dir ? 1 : 2;
	if ((intptr_t)lv_obj_get_user_data(chip) == kind) return;
	lv_obj_set_user_data(chip, (void *)kind);
	lv_obj_t *glyph = lv_obj_get_child(chip, 0);
	style_bg(chip, dir ? ROLE_ACCENT_CHIP : ROLE_SURFACE);
	style_text(glyph, &icons_r28, dir ? ROLE_ACCENT : ROLE_TEXT_DIM);
	lv_label_set_text(glyph, dir ? ICON_FOLDER_SIMPLE : ICON_LIST);
}

static void bind_row(void *ud, lv_obj_t *row, size_t i) {
	inst_t *in = ud;
	if (i >= in->n) {
		rows_clear(row);
		return;
	}
	char name[FOLDERPATH_MAX + 1];
	bool dir = in->ents[i].dir;
	if (dir) snprintf(name, sizeof name, "%s", in->ents[i].name);
	else shown_name(in->ents[i].name, name, sizeof name);
	set_lead(row, dir);
	rows_bind(row, NULL, name, ROLE_TEXT, NULL, "");
}

static void do_show(inst_t *in, intptr_t arg, int32_t scroll_y) {
	char path[FOLDERPATH_MAX + 1];
	int level = arg >= 0 && arg < MAX_LEVEL ? (int)arg : 0;
	snprintf(path, sizeof path, "%s", level > 0 && in->route[0] ? in->route : root_dir());
	/* The list ends above "Save here" in the folder mode. */
	int32_t h = 800 - KIT_STATUS_H - KIT_TOPBAR_H - PATH_H - (g.folder ? SAVE_H + SAVE_GAP : 0);
	lv_obj_set_height(in->body, h);
	lv_obj_set_y(in->save, 800 - KIT_STATUS_H - kit_bottom_pad() - SAVE_H); /* the list's last row ends SAVE_GAP over it */
	if (g.folder) lv_obj_remove_flag(in->save, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(in->save, LV_OBJ_FLAG_HIDDEN);
	if (g.folder) lv_obj_remove_flag(in->plus, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(in->plus, LV_OBJ_FLAG_HIDDEN);
	nav_header_set_right(in->header, g.folder ? KIT_BAR_TARGET : 0); /* the title's room beside "+" */
	if (in->loaded == level && in->loaded_folder == g.folder && strcmp(in->path, path) == 0) {
		if (g.folder) {
			rows_header_title(in->header, g.folder_title[0] ? g.folder_title : tr("Save to"));
			lv_label_set_text(kit_button_label(in->save), g.folder_confirm[0] ? g.folder_confirm : tr("Save here"));
		}
		vlist_rebind(in->list);
	} else {
		load(in, path, level);
	}
	vlist_scroll_to(in->list, scroll_y);
}

static bool available(intptr_t arg, const char *state) {
	(void)arg;
	struct stat st;
	return !state[0] || (stat(state, &st) == 0 && S_ISDIR(st.st_mode));
}

static void namer_close(inst_t *in) {
	if (!lv_obj_has_flag(in->namer, LV_OBJ_FLAG_HIDDEN)) {
		keyboard_show(in->kb, false);
		lv_obj_remove_state(in->ta, LV_STATE_FOCUSED);
		lv_obj_add_flag(in->namer, LV_OBJ_FLAG_HIDDEN);
	}
}

static void deliver_none(void *arg) {
	void (*cb)(const char *) = (void (*)(const char *))arg;
	cb(NULL);
}

/* Another screen is shown instead. Leaving the picker for good (back from the first level, Home) in the
 * folder mode is a choice of nothing; it is told after the page below is up, so a sheet can open over it. */
static void hide(inst_t *in) {
	namer_close(in);
	screen_id_t now = nav_current_id();
	if (!g.folder || now == SCR_FILEPICK || now == SCR_FILEPICK2) return;
	void (*cb)(const char *) = g.on_chosen;
	g.folder = false;
	g.on_chosen = NULL;
	nav_drop_forward(); /* Forward would open the picker again, out of its folder mode */
	if (cb) lv_async_call(deliver_none, (void *)cb);
}

/* Back closes the New folder panel before it leaves the level. */
static bool up(inst_t *in) {
	if (lv_obj_has_flag(in->namer, LV_OBJ_FLAG_HIDDEN)) return false;
	namer_close(in);
	return true;
}

static bool owns_touch(inst_t *in, int32_t x, int32_t y) {
	return keyboard_owns_touch(in->kb, x, y);
}

#define HOOKS(k)                                                                  \
	static void show##k(intptr_t arg, int32_t y) { do_show(&g.inst[k], arg, y); } \
	static int32_t scroll_y##k(void) { return vlist_scroll_y(g.inst[k].list); }   \
	static void save##k(char *out, size_t cap) { snprintf(out, cap, "%s", g.inst[k].path); } \
	static void restore##k(const char *state) { snprintf(g.inst[k].route, sizeof g.inst[k].route, "%s", state); } \
	static void hide##k(void) { hide(&g.inst[k]); }                               \
	static bool up##k(void) { return up(&g.inst[k]); }                            \
	static bool owns##k(int32_t x, int32_t y) { return owns_touch(&g.inst[k], x, y); }
HOOKS(0)
HOOKS(1)

static void on_save(lv_event_t *e) {
	inst_t *in = lv_event_get_user_data(e);
	void (*cb)(const char *) = g.on_chosen;
	char path[FOLDERPATH_MAX + 1];
	snprintf(path, sizeof path, "%s", in->path);
	g.folder = false; /* before the pop: its hide is no cancel */
	g.on_chosen = NULL;
	nav_back_past(SCR_FILEPICK, SCR_FILEPICK2);
	nav_drop_forward(); /* the choice is made: Forward does not open the picker again */
	if (cb) cb(path);
}

static void on_plus(lv_event_t *e) {
	inst_t *in = lv_event_get_user_data(e);
	if (!g.folder || !lv_obj_has_flag(in->namer, LV_OBJ_FLAG_HIDDEN)) return;
	lv_textarea_set_text(in->ta, "");
	lv_label_set_text(in->message, "");
	keyboard_set_page(in->kb, KBD_PAGE_LETTERS);
	lv_obj_remove_flag(in->namer, LV_OBJ_FLAG_HIDDEN);
	keyboard_show(in->kb, true);
	lv_obj_add_state(in->ta, LV_STATE_FOCUSED);
}

static void on_name_changed(lv_event_t *e) {
	inst_t *in = lv_event_get_user_data(e);
	lv_label_set_text(in->message, "");
}

/* Create: refuses an empty name, one with a slash, "." and "..", and one that exists; else makes the folder
 * and opens it as the next level. */
static void on_create(void *ud) {
	inst_t *in = ud;
	const char *name = lv_textarea_get_text(in->ta);
	const char *why = NULL;
	char path[FOLDERPATH_MAX + 1];
	if (!name[0]) why = tr("Enter a name");
	else if (strchr(name, '/')) why = tr("A name can't contain /");
	else if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) why = tr("Choose another name");
	else if (!entry_name_path(in, name, path, sizeof path)) why = tr("That name is too long");
	else if (in->loaded + 1 >= MAX_LEVEL) why = tr("This folder is nested too deep");
	else {
		struct stat st;
		if (lstat(path, &st) == 0) why = tr("That name is taken");
		else if (mkdir(path, 0777) != 0 && errno != EEXIST) why = tr("Couldn't make the folder");
		else if (errno == EEXIST) why = tr("That name is taken");
	}
	if (why) {
		lv_label_set_text(in->message, why);
		return;
	}
	namer_close(in);
	int level = in->loaded;
	in->loaded = -1; /* back to this level reads it again, with the new folder */
	nav_go_state(other(in) == &g.inst[0] ? SCR_FILEPICK : SCR_FILEPICK2, level + 1, path);
}

static void make_namer(inst_t *in) {
	in->namer = lv_obj_create(in->scr.root);
	lv_obj_remove_style_all(in->namer);
	lv_obj_set_pos(in->namer, 0, KIT_TOPBAR_H);
	lv_obj_set_size(in->namer, 480, 800 - KIT_STATUS_H - KIT_TOPBAR_H);
	style_bg(in->namer, ROLE_BG);
	lv_obj_remove_flag(in->namer, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(in->namer, LV_OBJ_FLAG_HIDDEN);
	in->ta = lv_textarea_create(in->namer);
	lv_obj_set_pos(in->ta, KIT_MARGIN, 16);
	lv_obj_set_size(in->ta, 480 - 2 * KIT_MARGIN, FIELD_H);
	lv_textarea_set_one_line(in->ta, true);
	lv_textarea_set_max_length(in->ta, NAME_MAX_BYTES);
	lv_textarea_set_placeholder_text(in->ta, tr("Folder name"));
	style_apply(in->ta, PROP_TEXT, ROLE_TEXT_DIM, LV_PART_TEXTAREA_PLACEHOLDER);
	style_text(in->ta, type_body, ROLE_TEXT);
	style_bg(in->ta, ROLE_SURFACE);
	lv_obj_set_style_radius(in->ta, 14, 0);
	lv_obj_set_style_border_width(in->ta, 0, 0);
	lv_obj_set_style_border_width(in->ta, 0, LV_STATE_FOCUSED);
	lv_obj_set_style_outline_width(in->ta, 0, LV_STATE_FOCUS_KEY);
	lv_obj_set_style_pad_hor(in->ta, 18, 0);
	lv_obj_set_style_pad_ver(in->ta, (FIELD_H - lv_font_get_line_height(type_body)) / 2, 0);
	lv_obj_set_scrollbar_mode(in->ta, LV_SCROLLBAR_MODE_OFF);
	style_apply(in->ta, PROP_BORDER, ROLE_ACCENT, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_border_width(in->ta, 2, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_anim_duration(in->ta, 0, LV_PART_CURSOR | LV_STATE_FOCUSED); /* a steady cursor */
	lv_obj_remove_flag(in->ta, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
	lv_obj_add_event_cb(in->ta, on_name_changed, LV_EVENT_VALUE_CHANGED, in);
	in->message = kit_label(in->namer, type_secondary, ROLE_HEART, 480 - 2 * KIT_MARGIN - 12);
	lv_obj_set_pos(in->message, KIT_MARGIN + 12, 16 + FIELD_H + 10);
	in->kb = keyboard_create(in->scr.root, in->ta, tr("Create"), on_create, in);
	keyboard_show(in->kb, false);
}

static void make_inst(int k, screen_id_t id, nav_screen_t scr) {
	inst_t *in = &g.inst[k];
	scr.root = nav_make_root();
	scr.available = available;
	in->scr = scr;
	in->loaded = -1;
	in->header = nav_header(scr.root, tr("Import"), true);
	in->pathline = kit_label(scr.root, type_caption, ROLE_TEXT_DIM, PATH_W);
	lv_obj_set_pos(in->pathline, KIT_MARGIN, KIT_TOPBAR_H + (PATH_H - lv_font_get_line_height(type_caption)) / 2);
	lv_obj_t *body = in->body = rows_body(scr.root); /* the list starts under the path line */
	lv_obj_set_y(body, KIT_TOPBAR_H + PATH_H);
	lv_obj_set_height(body, 800 - KIT_STATUS_H - KIT_TOPBAR_H - PATH_H);
	in->list = vlist_create(body, KIT_ROW_H, 0, make_row, bind_row, in);
	vlist_set_fastscroll(in->list, NULL, NULL);
	nav_header_track(in->header, vlist_scroller(in->list));
	in->note = lv_label_create(body);
	style_text(in->note, type_body, ROLE_TEXT_DIM);
	lv_obj_set_pos(in->note, 16, 24);
	lv_obj_add_flag(in->note, LV_OBJ_FLAG_HIDDEN);

	/* The folder mode's controls: "Save here" above the bottom inset (placed in do_show) and "+" in the bar (hidden in the
	 * Equalizer's mode), then the New folder panel over the list. */
	in->save = kit_button(scr.root, KIT_BUTTON_PRIMARY, NULL, tr("Save here"), KIT_MARGIN, 0, 480 - 2 * KIT_MARGIN, on_save, in);
	in->plus = kit_icon_button(in->header, ICON_FOLDER_SIMPLE_PLUS, 480 - KIT_BAR_TARGET, 0, on_plus, in);
	make_namer(in);
	nav_register(id, &in->scr);
}

void filepick_create(void) {
	make_inst(0, SCR_FILEPICK, (nav_screen_t){.show = show0, .scroll_y = scroll_y0, .save_state = save0, .restore_state = restore0, .hide = hide0, .up = up0, .owns_touch = owns0});
	make_inst(1, SCR_FILEPICK2, (nav_screen_t){.show = show1, .scroll_y = scroll_y1, .save_state = save1, .restore_state = restore1, .hide = hide1, .up = up1, .owns_touch = owns1});
}

void filepick_open_folder_ex(const char *start_abs, const char *title, const char *confirm_label,
	void (*on_chosen)(const char *abs_or_null)) {
	const char *root = root_dir();
	size_t rn = strlen(root);
	while (rn > 1 && root[rn - 1] == '/')
		rn--;
	g.folder = true;
	snprintf(g.folder_title, sizeof g.folder_title, "%s", title ? title : "");
	snprintf(g.folder_confirm, sizeof g.folder_confirm, "%s", confirm_label ? confirm_label : "");
	g.on_chosen = on_chosen;
	nav_go(SCR_FILEPICK, 0);
	/* Below the root: one level for each folder down to it, so back walks up. */
	struct stat st;
	if (!start_abs || strncmp(start_abs, root, rn) != 0 || (start_abs[rn] && start_abs[rn] != '/') ||
		stat(start_abs, &st) != 0 || !S_ISDIR(st.st_mode))
		return;
	char path[FOLDERPATH_MAX + 1];
	snprintf(path, sizeof path, "%.*s", (int)rn, start_abs);
	int level = 0;
	for (const char *p = start_abs + rn; *p && level + 1 < MAX_LEVEL;) {
		while (*p == '/')
			p++;
		const char *end = strchr(p, '/');
		size_t n = end ? (size_t)(end - p) : strlen(p);
		size_t len = strlen(path);
		if (!n || len + 1 + n >= sizeof path) break;
		snprintf(path + len, sizeof path - len, "%s%.*s", len > 1 ? "/" : "", (int)n, p);
		p += n;
		level++;
		nav_jump_next(); /* the walk down arrives at once */
		nav_go_state(level % 2 ? SCR_FILEPICK2 : SCR_FILEPICK, level, path);
	}
}

void filepick_open_folder(const char *start_abs, void (*on_chosen)(const char *abs_or_null)) {
	filepick_open_folder_ex(start_abs, NULL, NULL, on_chosen);
}

void filepick_folder_abort(void) {
	if (!g.folder) return;
	screen_id_t now = nav_current_id();
	if (now != SCR_FILEPICK && now != SCR_FILEPICK2) return;
	g.folder = false; /* its hide is no cancel */
	g.on_chosen = NULL;
	nav_back_past(SCR_FILEPICK, SCR_FILEPICK2);
	nav_drop_forward();
}
