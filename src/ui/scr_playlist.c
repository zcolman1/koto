#include "src/ui/scr_playlist.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "src/core/lang.h"
#include "src/library/m3u.h"
#include "src/library/plfile.h"
#include "src/library/userdata.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/mosaic.h"
#include "src/ui/nav.h"
#include "src/ui/nplogic.h"
#include "src/ui/origin.h"
#include "src/ui/pagebg.h"
#include "src/ui/pagehdr.h"
#include "src/ui/playbtn.h"
#include "src/ui/rows.h"
#include "src/ui/scr_plname.h"
#include "src/ui/sheet.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/touch.h"
#include "src/ui/trackswipe.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"
#include "src/ui/wallhdr.h"

#define COVER_SCAN 64 /* entries looked at for the mosaic or the wall; a list that stays in fewer albums shows fewer */
#define EDIT_PAD 14 /* the header's Edit / Done text to each side of its target, never under KIT_BAR_TARGET wide */
#define HANDLE_W KIT_TOUCH_MIN
#define REMOVE_W KIT_TOUCH_MIN
#define HANDLE_CHILD 5 /* a row's drag handle, after the track row's five children */
#define REMOVE_CHILD 6 /* ... and its remove button, left of the handle */
#define TEXT_GAP 8     /* between a row's text and what is right of it */
#define LIST_TOP (KIT_STATUS_H + KIT_TOPBAR_H) /* where the list is on the screen */
#define AUTOSCROLL_MS 16
#define FILE_CAP 1100
/* The entries are looked up a slice at a time (a playlist may have thousands): the first of them before the page shows,
 * the rest behind it, WORK_MS of every WORK_TICK_MS, or of every WORK_HOLD_MS while the page moves. */
#define SLICE 32
#define WORK_TICK_MS 20
#define WORK_MS 8
#define WORK_HOLD_MS 500
#define STILL_MS 100
#define SHOW_MS 60 /* the longest the page waits for the entries in view (each file looked for on the card takes a while) */

typedef enum { NONE, PLAY, SHUFFLE, PLAY_ROW, ROW_SHEET, EDIT, NEXT, QUEUE } action_t;

/* One screen for Favourites (arg 0) and for a file playlist (arg = its id). */
static struct {
	nav_screen_t scr;
	lv_obj_t *header, *meta, *play, *shuffle, *edit, *edit_label, *more, *flt;
	pagehdr_t hdr;    /* the mosaic (Favourites' heart), the name and the hairline */
	wallhdr_t wall;   /* Favourites' header in hdr's place, when any of them has a cover */
	pagebg_view_t bg; /* the backdrop, from the mosaic's first cover, or the wall */
	vlist_t *list;
	bool favourites;
	char name[128];
	char **paths; /* the entries, in order: those that are there up to `checked`, and all that were read past it */
	size_t n;
	size_t checked;  /* entries looked up so far; one that is not on the card (a favourite: not in the library) goes */
	size_t missing;  /* that went */
	bool found[SLICE]; /* database answers awaiting a possible stat, starting at checked */
	size_t at, batch;
	action_t pending; /* last request waiting for validation, cancelled on leaving the page */
	size_t top;       /* first visible row at the start of a tick, adjusted for entries removed above it */
	size_t target;    /* for PLAY_ROW and ROW_SHEET, follows this occurrence through compaction */
	bool notify;     /* a toast says how many, once all are looked up */
	size_t listed; /* a file playlist's entries in its file when over PL_MAX_ENTRIES (only those were read), else 0 */
	lib_album_t covers[PAGEBG_WALL]; /* the first distinct albums among the tracks (a file playlist's: MOSAIC_COVERS at
	                                  * most; Favourites': those with a cover); title is the album's */
	size_t n_covers;
	lv_timer_t *work; /* looks up the rest of the entries, then reads their durations */
	uint32_t work_from, work_at; /* the ticks it began at, and did some at last */
	bool refresh_due; /* a scan changed Favourites during a press or while its action was waiting */
	/* The tracks' total time, read once every entry is looked up, so a long list's comes in after the page is up. */
	bool total_due;
	size_t total_at;     /* tracks read so far */
	uint64_t total_sum;  /* theirs */
	uint64_t total_ms;   /* shown in the header; 0 while it is not known, or not for every track */
	int64_t id;
	char file[FILE_CAP]; /* a file playlist's file */
	size_t sheet_pos;    /* the row whose sheet is open */
	/* Edit: handles on the rows; a drag lifts a row (s.from) over a drop slot, the touch is read by a timer. */
	bool editing, dirty, lifting;
	size_t from, slot;
	int32_t grab, finger_y;
	int32_t row_w; /* the rows' width as last bound: 480, or less beside the fast-scroll bar */
	lv_timer_t *drag_timer;
	lv_indev_t *drag_indev;
} s;

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool on_card(const char *path) {
#ifdef R1_HOST
	/* The host check simulates a cold directory lookup on the card. */
	const char *delay = getenv("R1_PLAYLIST_STAT_MS");
	if (delay) usleep((unsigned)atoi(delay) * 1000);
#endif
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* Keeps those of the n entries at v that are there, in order, and frees the others: a file playlist's that are on the card
 * (one the library has counts as there, unread: a stat of a file in an album folder not read since the cache dropped
 * costs ~5 ms on the card; only the others are stat'ed), Favourites' that are music in the library. Their count. */
static size_t keep_there(char **v, size_t n, bool favourites) {
	size_t kept = 0;
	for (size_t at = 0; at < n; at += SLICE) {
		size_t m = LV_MIN(n - at, SLICE);
		bool found[SLICE];
		library_has_paths(ui_library(), (const char *const *)&v[at], m, favourites, found);
		for (size_t i = at; i < at + m; i++) {
			if (found[i - at] || (!favourites && on_card(v[i]))) v[kept++] = v[i];
			else free(v[i]);
		}
	}
	return kept;
}

static void request(action_t action, size_t target);

/* Plays the list from start (shuffle as for ui_actions_t.play). */
static void play_from(size_t start, int shuffle) {
	const ui_actions_t *act = ui_actions();
	if (!act || !act->play || !ui_library()) return;
	char origin[600];
	origin_now(origin, sizeof origin);
	if (start >= s.n) return;
	act->play((const char *const *)s.paths, s.n, start, shuffle, s.name, origin);
	char rel[FILE_CAP]; /* for Playlists' Recently played */
	if (!s.favourites && library_rel(ui_library(), s.file, rel, sizeof rel))
		userdata_playlist_played(ui_userdata(), rel, (int64_t)time(NULL));
}

static void on_tap(lv_event_t *e) {
	if (s.editing) return;
	request(PLAY_ROW, vlist_index_of(lv_event_get_current_target(e)));
}

static void on_play(lv_event_t *e) {
	(void)e;
	if (!playbtn_toggle(SCR_PLAYLIST, (intptr_t)s.id, NULL)) request(PLAY, 0);
}

static void sync_play(void) {
	playbtn_t st = playbtn_state(SCR_PLAYLIST, (intptr_t)s.id, NULL);
	playbtn_set(s.play, st);
	playbtn_set(s.wall.play, st);
}

static void on_shuffle(lv_event_t *e) {
	(void)e;
	request(SHUFFLE, 0);
}

static void refresh(int32_t scroll_y);

static void refresh_bg(void);

/* A favourite was added or removed from the sheet. */
static void after_favourite(void) {
	if (!s.favourites) return;
	refresh(vlist_scroll_y(s.list));
	refresh_bg();
}

/* The track at a row, when the library has it. */
static const lib_track_t *track_at(size_t i, lib_track_t *buf) {
	return i < s.n && ui_library() && library_track_by_path(ui_library(), s.paths[i], buf) ? buf : NULL;
}

static void remove_entry(void);

static void on_long(lv_obj_t *row) {
	if (s.editing) return;
	request(ROW_SHEET, vlist_index_of(row));
}

static void open_row_sheet(size_t pos) {
	s.sheet_pos = pos;
	lib_track_t t;
	const lib_track_t *tr = track_at(s.sheet_pos, &t);
	if (!tr) return; /* an entry the library does not have: no sheet */
	if (s.favourites) rows_track_sheet(tr, after_favourite);
	else rows_playlist_track_sheet(tr, after_favourite, remove_entry);
}

/* ---- Edit: a drag handle on every row ----------------------------------------------- */

static void on_handle_press(lv_event_t *e);
static void on_handle_release(lv_event_t *e);
static void on_remove(lv_event_t *e);

static void set_width(lv_obj_t *o, int32_t w) {
	if (w > 0 && lv_obj_get_style_width(o, 0) != w) lv_obj_set_width(o, w);
}

/* In Edit a row's title and artist end before the remove button; else the title before its duration, as rows_bind has
 * it, and the artist at the margin. After the bind, which knows nothing of Edit. */
static void fit_text(lv_obj_t *row, int32_t row_w) {
	if (row_w <= 0) return; /* not laid out yet: its size event comes back here */
	int32_t edit_end = row_w - HANDLE_W - REMOVE_W - TEXT_GAP;
	if (s.editing) set_width(lv_obj_get_child(row, 1), edit_end - ROWS_TEXT_X);
	set_width(lv_obj_get_child(row, 2), (s.editing ? edit_end : row_w - KIT_MARGIN) - ROWS_TEXT_X);
}

/* After the row's own size handler (rows.c), which knows nothing of Edit. */
static void on_row_size(lv_event_t *e) {
	lv_obj_t *row = lv_event_get_target_obj(e);
	fit_text(row, lv_obj_get_width(row));
}

/* Edit's remove button: the entry goes at once, as from the hold's sheet. */
static void make_remove(lv_obj_t *row) {
	lv_obj_t *b = lv_obj_create(row);
	lv_obj_remove_style_all(b);
	lv_obj_set_size(b, REMOVE_W, KIT_ROW_H);
	lv_obj_align(b, LV_ALIGN_TOP_RIGHT, -HANDLE_W, 0);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(b, on_remove, LV_EVENT_SHORT_CLICKED, NULL);
	kit_press_fade(b);
	lv_obj_center(kit_icon(b, &icons_f24, ICON_X_CIRCLE, ROLE_REMOVE_TEXT));
}

static void make_handle(lv_obj_t *row) {
	lv_obj_t *h = lv_obj_create(row);
	lv_obj_remove_style_all(h);
	lv_obj_set_size(h, HANDLE_W, KIT_ROW_H);
	lv_obj_align(h, LV_ALIGN_TOP_RIGHT, 0, 0); /* at the row's right edge, left of the fast-scroll bar */
	lv_obj_remove_flag(h, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(h, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(h, on_handle_press, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(h, on_handle_release, LV_EVENT_RELEASED, NULL);
	lv_obj_t *l = lv_label_create(h);
	style_text(l, &icons_r28, ROLE_TEXT_DIM);
	lv_label_set_text(l, ICON_LIST);
	lv_obj_center(l);
}

/* Not in Edit, and none for an entry the library does not have. */
static bool swiped(lv_obj_t *row, lib_track_t *out) {
	return !s.editing && track_at(vlist_index_of(row), out);
}

static const trackswipe_row_t swipes = {.track = swiped};

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_track_art(ud, parent);
	make_handle(r);
	make_remove(r);
	lv_obj_add_event_cb(r, on_row_size, LV_EVENT_SIZE_CHANGED, NULL);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	rows_on_long_press(r, on_long);
	trackswipe_row(r, &swipes);
	return r;
}

/* The entry at index i of the list (not the row's own): its art, title, artist and, outside Edit, duration. */
static void bind_entry(lv_obj_t *row, size_t i) {
	lib_track_t buf;
	const lib_track_t *t = track_at(i, &buf);
	const char *path = i < s.n ? s.paths[i] : NULL;
	if (!path) {
		rows_clear(row);
		return;
	}
	role_t role = strcmp(path, ui_playing_path()) == 0 ? ROLE_ACCENT : ROLE_TEXT;
	if (!t) { /* not indexed (yet): the file name */
		const char *slash = strrchr(path, '/');
		rows_art_bind(lv_obj_get_child(row, 0), NULL);
		rows_bind(row, NULL, slash ? slash + 1 : path, role, "", "");
		return;
	}
	lib_album_t album = {.color = t->color};
	snprintf(album.cover, sizeof album.cover, "%s", t->cover);
	rows_art_bind(lv_obj_get_child(row, 0), &album);
	char dur[24];
	fmt_duration(dur, sizeof dur, t->duration_ms);
	char shown[128];
	rows_bind(row, NULL, t->title, role, fmt_shown_name(t->artist, shown, sizeof shown), s.editing ? "" : dur);
}

static void bind_row(void *ud, lv_obj_t *row, size_t i) {
	(void)ud;
	rows_set_over_backdrop(row, s.hdr.behind);
	/* In Edit the handle shows (its glyph not in the gap a lifted row leaves; the handle itself stays, a finger is on it);
	 * while a row is lifted the others show the positions np_drag_map gives. */
	lv_obj_t *h = lv_obj_get_child(row, HANDLE_CHILD);
	if (lv_obj_get_width(row) > 0) s.row_w = lv_obj_get_width(row);
	lv_obj_set_flag(h, LV_OBJ_FLAG_HIDDEN, !s.editing);
	bool gap = s.lifting && i == s.slot;
	lv_obj_set_flag(lv_obj_get_child(h, 0), LV_OBJ_FLAG_HIDDEN, gap);
	lv_obj_set_flag(lv_obj_get_child(row, REMOVE_CHILD), LV_OBJ_FLAG_HIDDEN, !s.editing || gap);
	if (gap) {
		rows_clear(row);
		return;
	}
	bind_entry(row, s.lifting ? np_drag_map(i, s.from, s.slot) : i);
	fit_text(row, lv_obj_get_width(row));
}

/* Whether two tracks are of one album: the same cover, else (one has none) the same album title. */
static bool same_album(const lib_album_t *a, const lib_track_t *t) {
	if (a->cover[0] && t->cover[0]) return strcmp(a->cover, t->cover) == 0;
	return strcmp(a->title, t->album) == 0;
}

/* t's album into the n of them unless it is one already. Their count. */
static size_t add_cover(lib_album_t *albums, size_t n, const lib_track_t *t) {
	for (size_t k = 0; k < n; k++)
		if (same_album(&albums[k], t)) return n;
	lib_album_t *a = &albums[n];
	memset(a, 0, sizeof *a);
	snprintf(a->title, sizeof a->title, "%s", t->album);
	snprintf(a->cover, sizeof a->cover, "%s", t->cover);
	a->color = t->color;
	return n + 1;
}

/* The first `max` distinct albums among the first COVER_SCAN of n entries, in their order (one the library does not know
 * has none); with `art`, only those with a cover. */
static size_t covers_of(char *const *paths, size_t n, bool art, size_t max, lib_album_t *out) {
	size_t k = 0;
	lib_track_t t;
	for (size_t i = 0; ui_library() && i < n && i < COVER_SCAN && k < max; i++)
		if (library_track_by_path(ui_library(), paths[i], &t) && (t.cover[0] || !art)) k = add_cover(out, k, &t);
	return k;
}

void playlist_favourites_prepare(void) {
	char **paths = NULL;
	size_t n = ui_library() ? library_favourite_paths(ui_library(), COVER_SCAN, &paths) : 0;
	n = keep_there(paths, n, true);
	lib_album_t *albums = malloc(PAGEBG_WALL * sizeof *albums);
	for (size_t k = albums ? covers_of(paths, n, true, PAGEBG_WALL, albums) : 0; k-- > 0;)
		thumbs_prefetch(albums[k].cover, PAGEBG_W / PAGEBG_WALL_SIDE);
	free(albums);
	library_free_paths(paths, n);
}

/* The albums for a file playlist's mosaic; for Favourites' wall, those with a cover. */
static void pick_covers(void) {
	s.n_covers = covers_of(s.paths, s.n, s.favourites, s.favourites ? PAGEBG_WALL : MOSAIC_COVERS, s.covers);
	if (s.favourites) wallhdr_covers(&s.wall, s.covers, s.n_covers);
}

static void set_name(void);

/* The header the list has: Favourites' wall when there is a cover for it, else the picture with the name beside it. */
static void pick_header(void) {
	bool wall = s.favourites && s.n_covers;
	bool was = s.wall.on;
	lv_obj_set_flag(s.hdr.box, LV_OBJ_FLAG_HIDDEN, wall);
	wallhdr_show(&s.wall, wall);
	if (wall) s.hdr.behind = 0; /* the rows lie on the page's own colour, below the wall */
	else if (was) {
		vlist_set_header_h(s.list, PAGEHDR_H);
		set_name();
	}
}

/* Favourites' heart chip, else the mosaic of the albums picked. */
static void bind_art(void) {
	if (s.favourites) mosaic_heart(s.hdr.art);
	else mosaic_bind(s.hdr.art, s.covers, s.n_covers);
}

static bool visible(void) {
	return !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN);
}

/* The backdrop (the wall's, or none when no album of the mosaic has art) and what changes over it, as on the
 * artist page: the clear bar, the mosaic's corners and, over the whole page, the rows and the header's hairline. Cheap
 * when nothing changed. */
static void refresh_bg(void) {
	if (s.wall.on) {
		wallhdr_bind_bg(&s.wall, s.n > 0);
		return;
	}
	const lib_album_t *a = NULL;
	for (size_t i = 0; !a && i < s.n_covers; i++)
		if (s.covers[i].cover[0]) a = &s.covers[i];
	bool over = pagebg_view_bind_playlist(&s.bg, a ? a->cover : "", a ? a->color : 0, PAGEHDR_FADE_Y,
		vlist_scroll_y(s.list));
	pagehdr_over_begin(&s.hdr, &s.bg, over);
	bind_art();
	pagehdr_over_end(&s.hdr, &s.bg, true);
}

static void on_scroll(lv_event_t *e) {
	(void)e;
	if (s.wall.on) wallhdr_scrolled(&s.wall);
	else pagebg_view_scroll(&s.bg, vlist_scroll_y(s.list));
}

static void swipe_cancelled(void) {
	if (visible()) refresh_bg();
}

/* The header's line ("4 tracks · 16 min", the time once it is known) and buttons for s.n entries; empty says why. */
static void set_meta(const char *empty) {
	char text[256];
	if (s.n) fmt_tracks(text, sizeof text, s.n);
	if (s.n && s.total_ms) {
		char len[48];
		fmt_listen(len, sizeof len, s.total_ms);
		size_t k = strlen(text);
		snprintf(text + k, sizeof text - k, " \xc2\xb7 %s", len);
	}
	if (s.n && s.listed) { /* the file was cut at its read */
		char max[16], all[16];
		fmt_count(max, sizeof max, PL_MAX_ENTRIES);
		fmt_count(all, sizeof all, s.listed);
		size_t k = strlen(text);
		text[k++] = '\n';
		/* TR: %1$s is the most entries kept, %2$s the playlist's real count (a number each). */
		snprintf(text + k, sizeof text - k, tr("The first %1$s of %2$s"), max, all);
	}
	const char *meta = s.n ? text : empty;
	if (s.pending && s.checked < s.n) meta = tr("Loading\xe2\x80\xa6");
	if (s.wall.on) wallhdr_set(&s.wall, s.name, meta, s.n > 0, false);
	kit_label_set(s.meta, meta);
	lv_obj_t *b[] = {s.play, s.shuffle};
	for (int k = 0; k < 2; k++) lv_obj_set_flag(b[k], LV_OBJ_FLAG_HIDDEN, !s.n);
}

/* The header's name, and the line under it as tall as the rest of the column beside the picture: a note ("No tracks of
 * this playlist are on the card") wraps to several lines. The bar's title comes once the name has scrolled away. */
static void set_name(void) {
	rows_header_title(s.header, s.name);
	int32_t y = pagehdr_set_name(&s.hdr, s.name, s.meta), lh = lv_font_get_line_height(type_caption);
	lv_obj_set_height(s.meta, (MOSAIC_TOP + PAGEHDR_ART - y) / lh * lh);
}

/* ---- the entries looked up, and the total time ---------------------------------------- */

static void sync_bar(void);

static const char *empty_text(void) {
	if (s.favourites) return tr("Long-press a track to add it here");
	return s.missing ? tr("No tracks of this playlist are on the card") : tr("No tracks yet. Long-press a track or album to add it.");
}

/* Keep a batch's database answers across ticks. Even a single stat can take most of a frame. Never hold a
 * read transaction while waiting for the card. A row action must follow the exact occurrence, even with duplicates. */
static void check(int64_t deadline) {
	char **paths = s.paths + s.checked;
	if (s.at == s.batch) {
		s.at = 0;
		s.batch = library_lookup_paths_until(ui_library(), (const char *const *)paths, LV_MIN(s.n - s.checked, SLICE),
		                                     s.favourites, NULL, s.found, deadline);
	}
	size_t kept = 0, gone = 0;
	while (s.at < s.batch) {
		char *path = paths[kept + gone];
		bool keep = s.found[s.at];
		if (!keep && !s.favourites) {
			if (now_ms() >= deadline) break;
			keep = on_card(path);
		}
		s.at++;
		if (keep) {
			paths[kept++] = path;
		} else {
			size_t pos = s.checked + kept;
			if (pos < s.top) s.top--;
			if (s.pending == PLAY_ROW || s.pending == ROW_SHEET) {
				if (s.target == pos) s.pending = NONE;
				else if (s.target > pos) s.target--;
			}
			free(path);
			gone++;
		}
	}
	s.checked += kept;
	if (!gone) return;
	memmove(&s.paths[s.checked], &s.paths[s.checked + gone], (s.n - gone - s.checked) * sizeof *s.paths);
	s.n -= gone;
	s.missing += gone;
}

/* Every entry is looked up: the header has their number, and their time is next. */
static void all_checked(void) {
	if (s.missing && s.notify && !s.favourites)
		ui_toast(trn("%zu track not found", "%zu tracks not found", (long)s.missing), s.missing);
	s.notify = false;
	s.total_due = s.n > 0;
	set_meta(empty_text());
}

/* Adds the next tracks' durations. True when there is nothing more to read: all are in, or one has no known length
 * (not in the library yet, or its file has none), and then no total is right. */
static bool total_slice(int64_t deadline) {
	uint64_t ms[SLICE];
	bool found[SLICE], ok = true;
	size_t n = LV_MIN(s.n - s.total_at, SLICE);
	n = library_lookup_paths_until(ui_library(), (const char *const *)&s.paths[s.total_at], n, false, ms, found, deadline);
	for (size_t i = 0; i < n; i++) {
		s.total_sum += ms[i];
		ok = ok && found[i] && ms[i];
	}
	s.total_at += n;
	if (ok && s.total_at < s.n) return false;
	uint64_t total = ok ? s.total_sum : 0;
	if (total != s.total_ms) {
		s.total_ms = total;
		set_meta("");
	}
	return true;
}

/* The next slice of what is left to look up. False when nothing is. */
static bool work_slice(int64_t deadline) {
	if (!ui_library()) return false;
	if (s.checked < s.n) {
		check(deadline);
		if (s.checked == s.n) all_checked();
	} else if (s.total_due) {
		s.total_due = !total_slice(deadline);
	}
	return s.checked < s.n || s.total_due;
}

static void work_stop(void) {
	if (s.work) lv_timer_delete(s.work);
	s.work = NULL;
}

static void work_tick(lv_timer_t *t) {
	(void)t;
	/* Do not change the row under a finger between press and release, even during a long press. */
	uint32_t still = touch_still_ms();
	if (!still && (s.checked < s.n || s.refresh_due)) return;
	if (s.refresh_due && !s.pending) {
		refresh(vlist_scroll_y(s.list));
		refresh_bg();
		return;
	}
	/* Give the page slide and scrolling priority, but not a continuously scrolling title. */
	bool moving = still < STILL_MS || lv_obj_is_scrolling(vlist_scroller(s.list)) ||
		(lv_anim_count_running() > 0 && lv_tick_elaps(s.work_from) < WORK_HOLD_MS);
	if (!s.pending && moving && lv_tick_elaps(s.work_at) < WORK_HOLD_MS) return;
	int64_t t0 = now_ms();
	int32_t y = vlist_scroll_y(s.list);
	int32_t rows_y = y - lv_obj_get_height(vlist_header(s.list));
	size_t was = s.n, top = (size_t)LV_MAX(0, rows_y) / KIT_ROW_H;
	s.top = top;
	bool more = true, checking = s.checked < s.n;
	while (more && now_ms() - t0 < WORK_MS) {
		more = work_slice(t0 + WORK_MS);
		if (s.pending && s.checked == s.n) break;
	}
	s.work_at = lv_tick_get();
	if (was != s.n) {
		vlist_set_count(s.list, s.n);
		/* Keep the same rows under the viewport and clamp at the new end, even after a fast scroll. */
		if (y > 0) {
			int32_t shift = (int32_t)(top - s.top) * KIT_ROW_H;
			int32_t bottom = lv_obj_get_scroll_bottom(vlist_scroller(s.list));
			vlist_scroll_to(s.list, LV_MAX(0, y - LV_MAX(shift, -bottom)));
		}
		if (s.checked < s.n) set_meta(empty_text());
		if (!s.n) sync_bar();
	}
	if (checking && s.checked == s.n && s.missing) { /* the first entries, for the covers, may be others now */
		pick_covers();
		pick_header();
		set_meta(empty_text());
		refresh_bg();
	}
	if (!more && !s.refresh_due) work_stop();
	if (s.pending && s.checked == s.n) {
		action_t action = s.pending;
		s.pending = NONE;
		if (nav_current() == &s.scr && !sheet_is_open() && !ui_now_playing_open() && !ui_control_panel_open())
			request(action, s.target);
	}
}

static void work_on(void) {
	if (s.work) return;
	s.work = lv_timer_create(work_tick, WORK_TICK_MS, NULL);
	s.work_from = s.work_at = lv_tick_get();
}

/* Starts on the entries just read into s.paths, for a page to be shown at scroll_y: as many as WORK_MS takes, and those
 * in view and the covers' whatever that takes, to SHOW_MS. The rest is the timer's. */
static void work_start(int32_t scroll_y) {
	work_stop();
	s.checked = s.missing = s.total_at = s.at = s.batch = s.top = 0;
	s.total_sum = 0;
	s.total_due = false;
	size_t need = LV_MAX(COVER_SCAN, (size_t)(LV_MAX(scroll_y, 0) + kit_content_bottom()) / KIT_ROW_H + 1);
	int64_t t0 = now_ms();
	if (!s.n) all_checked();
	bool more = s.n > 0;
	while (more) {
		int64_t deadline = t0 + (s.checked < LV_MIN(need, s.n) ? SHOW_MS : WORK_MS);
		if (now_ms() >= deadline) break;
		more = work_slice(deadline);
	}
	if (more) work_on();
}

/* The total for the entries again; the one shown stays until it is known (a scan's progress asks again and again). */
static void total_again(void) {
	s.total_at = 0;
	s.total_sum = 0;
	if (s.checked < s.n || !s.n) return; /* it comes after them */
	s.total_due = true;
	work_on();
}

static void cancel_request(void) {
	if (!s.pending) return;
	s.pending = NONE;
	set_meta(empty_text());
}

/* Play and Edit need the whole list. A track sheet also needs a stable position for Remove. Let the same
 * bounded timer finish checking the entries before doing any of these, without waiting for the total. */
static void request(action_t action, size_t target) {
	if (s.checked < s.n && !(action == ROW_SHEET && target < s.checked)) {
		s.pending = action;
		s.target = target;
		set_meta(empty_text());
		return;
	}
	cancel_request();
	if (!s.n) {
		if (action == NEXT || action == QUEUE) ui_toast(tr("Nothing to play here"));
		return;
	}
	const ui_actions_t *act = ui_actions();
	switch (action) {
	case PLAY: play_from(0, 0); break;
	case SHUFFLE: play_from((size_t)rand() % s.n, 1); break;
	case PLAY_ROW: play_from(target, -1); break;
	case ROW_SHEET: open_row_sheet(target); break;
	case EDIT:
		s.editing = true;
		s.dirty = false;
		sync_bar();
		vlist_rebind(s.list);
		break;
	case NEXT:
	case QUEUE:
		if (act && act->queue_add) act->queue_add((const char *const *)s.paths, s.n, action == NEXT, s.name);
		break;
	case NONE: break;
	}
}

static void free_paths(void) {
	work_stop();
	s.pending = NONE;
	s.refresh_due = false;
	library_free_paths(s.paths, s.n);
	s.paths = NULL;
	s.n = s.checked = s.missing = 0;
}

/* Favourites as they are now, for the page at scroll_y. */
static void refresh(int32_t scroll_y) {
	free_paths();
	s.n = ui_library() ? library_favourite_paths(ui_library(), 0, &s.paths) : 0;
	work_start(scroll_y);
	pick_covers();
	pick_header();
	vlist_set_count(s.list, s.n);
	set_meta(empty_text());
}

/* The playlist file whole, NUL-terminated (len bytes before the NUL); NULL with why when it
 * cannot be read or is over PL_FILE_MAX. */
static char *read_file(const char *path, size_t *len, const char **why) {
	*why = tr("Can't open this playlist");
	*len = 0;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return NULL;
	struct stat st;
	char *buf = NULL;
	bool stat_ok = fstat(fd, &st) == 0;
	if (stat_ok && st.st_size > PL_FILE_MAX) {
		*why = tr("Playlist too large");
	} else if (stat_ok && (buf = malloc(PL_FILE_MAX + 2))) {
		size_t n = 0;
		ssize_t r = 0;
		while (n <= PL_FILE_MAX && ((r = read(fd, buf + n, PL_FILE_MAX + 1 - n)) > 0 || (r < 0 && errno == EINTR)))
			if (r > 0) n += (size_t)r;
		if (r < 0 || n > PL_FILE_MAX) { /* a read error, or it grew past the cap */
			if (n > PL_FILE_MAX) *why = tr("Playlist too large");
			free(buf);
			buf = NULL;
		} else {
			buf[n] = '\0';
			*len = n;
		}
	}
	close(fd);
	return buf;
}

/* A file playlist's entries, in order, whether on the card or not: *out is a malloc'd array of *n paths (NULL when none,
 * PL_MAX_ENTRIES at most), *listed how many the file lists, *len its size. False with *why set when it cannot be read. */
static bool file_entries(const lib_playlist_t *p, char ***out, size_t *n, size_t *listed, size_t *len, const char **why) {
	*out = NULL;
	*n = *listed = 0;
	plfile_recover(p->path); /* a save cut short by a power cut left it as its backup */
	char *text = read_file(p->path, len, why);
	if (!text) return false;
	size_t tlen = *len;
	if (!m3u_to_utf8(&text, &tlen, PL_FILE_MAX, NULL)) {
		*why = tr("Playlist too large");
		return false;
	}
	char dir[sizeof p->path];
	snprintf(dir, sizeof dir, "%s", p->path);
	char *slash = strrchr(dir, '/');
	if (slash) *slash = '\0';
	*n = m3u_parse_listed(text, tlen, dir, library_root(ui_library()), listed, out);
	free(text);
	return true;
}

size_t playlist_paths(int64_t id, char ***out) {
	*out = NULL;
	if (!ui_library()) return 0;
	lib_playlist_t p;
	size_t n, listed, len;
	const char *why;
	if (!library_playlist(ui_library(), id, &p) || !file_entries(&p, out, &n, &listed, &len, &why)) return 0;
	return keep_there(*out, n, false);
}

/* Reads a file playlist, for the page to be shown at scroll_y. */
static void load_file(const lib_playlist_t *p, bool notify, int32_t scroll_y) {
	int64_t t0 = now_ms();
	size_t len = 0, n, listed;
	const char *why;
	s.listed = 0;
	if (!file_entries(p, &s.paths, &n, &listed, &len, &why)) {
		if (notify) ui_toast("%s", why);
		set_meta(why);
		return;
	}
	s.n = n;
	s.listed = listed > n ? listed : 0;
	s.notify = notify;
	int64_t t1 = now_ms();
	work_start(scroll_y);
	set_meta(empty_text());
	printf("playlist: %s: %zu bytes, %zu entries (of %zu) read in %lld ms, %zu looked up in %lld ms, %zu not found\n", p->name,
		   len, n, listed, (long long)(t1 - t0), s.checked + s.missing, (long long)(now_ms() - t1), s.missing);
}

/* The bar's own controls, for a file playlist: Edit (Done while editing), when it has tracks, and at the edge More,
 * which waits while the rows are being moved. Favourites has neither. */
static void sync_bar(void) {
	bool more = !s.favourites && s.file[0] && !s.editing, edit = !s.favourites && s.n > 0;
	const char *text = s.editing ? tr("Done") : tr("Edit");
	lv_point_t sz;
	lv_text_get_size(&sz, text, type_label, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	int32_t edit_w = LV_MAX(sz.x + 2 * EDIT_PAD, KIT_BAR_TARGET), more_w = more ? KIT_BAR_PAIR : 0;
	kit_label_set(s.edit_label, text);
	lv_obj_set_width(s.edit, edit_w);
	lv_obj_set_x(s.edit, 480 - more_w - edit_w);
	lv_obj_set_flag(s.edit, LV_OBJ_FLAG_HIDDEN, !edit);
	lv_obj_set_flag(s.more, LV_OBJ_FLAG_HIDDEN, !more);
	nav_header_set_right(s.header, more_w + (edit ? edit_w : 0)); /* the centred title keeps clear of them */
	vlist_set_fastscroll_clear(s.list, s.editing); /* Edit's handles keep out of the bar's column */
}

/* The file playlist again from its file (after a save), the scroll kept. */
static void reload(void) {
	int32_t y = vlist_scroll_y(s.list);
	lib_playlist_t p;
	free_paths();
	if (ui_library() && library_playlist(ui_library(), s.id, &p)) load_file(&p, false, y);
	else set_meta(tr("This playlist is gone"));
	if (s.editing && s.checked < s.n) {
		s.editing = false; /* no drag handles until every row has its final position */
		request(EDIT, 0);
	}
	if (!s.n) s.editing = false; /* the last one was removed: nothing to edit */
	pick_covers();
	vlist_set_count(s.list, s.n);
	vlist_scroll_to(s.list, y);
	sync_bar();
	refresh_bg(); /* and the mosaic: its covers may be others now */
}

/* Saves p to its file and records the row (the library's -1, pending, is not an error). */
static bool save_file(plfile_t *p) {
	library_t *lib = ui_library();
	pl_err_t err = plfile_save(p, library_root(lib), library_extinf, lib);
	if (err == PL_FULL) { /* read cut short: saving would lose the rest */
		ui_toast(tr("Playlist too large"));
		return false;
	}
	if (err == PL_UNREADABLE) { /* saving would lose the lines it could not read */
		ui_toast(tr("Playlist is damaged"));
		return false;
	}
	if (err != PL_OK) {
		ui_toast(tr("Could not save the playlist"));
		return false;
	}
	if (library_playlist_saved(lib, s.file) == 0) fprintf(stderr, "playlist row not saved: %s\n", s.file);
	return true;
}

/* p's entries in the order the page showed them, the others where they are (Ruling P1, spec section 2): each shown
 * path claims the first copy of it the file still has, then the claimed places, in the file's order, take the
 * claimed paths in the page's order. The entries not claimed (not on the card, or gained) keep their places; a
 * path the file lost stays lost. */
static const char *const *sort_keys;
static int cmp_entry(const void *a, const void *b) {
	size_t i = *(const size_t *)a, j = *(const size_t *)b;
	int c = strcmp(sort_keys[i], sort_keys[j]);
	return c ? c : (i > j) - (i < j);
}

static bool order_like_shown(plfile_t *p) {
	size_t n = p->n, k = 0;
	if (!n) return true;
	size_t *ord = malloc(n * sizeof *ord);
	bool *used = calloc(n, sizeof *used);
	char **out = malloc(n * sizeof *out); /* the claimed paths, in the page's order */
	bool ok = ord && used && out;
	if (ok) {
		for (size_t i = 0; i < n; i++)
			ord[i] = i;
		sort_keys = (const char *const *)p->entries;
		qsort(ord, n, sizeof *ord, cmp_entry);
		for (size_t i = 0; i < s.n; i++) {
			size_t lo = 0, hi = n;
			while (lo < hi) {
				size_t mid = (lo + hi) / 2;
				if (strcmp(p->entries[ord[mid]], s.paths[i]) < 0) lo = mid + 1;
				else hi = mid;
			}
			for (; lo < n && strcmp(p->entries[ord[lo]], s.paths[i]) == 0; lo++)
				if (!used[ord[lo]]) {
					used[ord[lo]] = true;
					out[k++] = p->entries[ord[lo]];
					break;
				}
		}
		k = 0;
		for (size_t j = 0; j < n; j++)
			if (used[j]) p->entries[j] = out[k++];
	}
	free(ord);
	free(used);
	free(out);
	return ok;
}

/* Takes the entry of row i out of the file, saved at once: the k-th copy of its path among the shown rows is the k-th
 * copy in the file, since a path is on the card or not whatever its place. In Edit the moves made so far are saved with
 * it, for the page to read the file again. */
static void remove_at(size_t i) {
	if (s.favourites || s.lifting || i >= s.n || !ui_library()) return;
	plfile_t p;
	bool ok = plfile_load(s.file, library_root(ui_library()), &p) == PL_OK && (!s.dirty || order_like_shown(&p));
	size_t k = 0, at = (size_t)-1;
	for (size_t j = 0; j < i; j++)
		if (strcmp(s.paths[j], s.paths[i]) == 0) k++;
	for (size_t j = 0; ok && j < p.n; j++)
		if (strcmp(p.entries[j], s.paths[i]) == 0 && k-- == 0) {
			at = j;
			break;
		}
	if (!ok) ui_toast(tr("Could not save the playlist"));
	else if ((at != (size_t)-1 && plfile_remove_at(&p, at)) || s.dirty) ok = save_file(&p); /* which says so itself */
	plfile_free(&p);
	if (!ok && s.dirty) return; /* the moves are not in the file: they stay on the page, for Done to save */
	s.dirty = false;
	reload(); /* also when the file changed under the page: it shows what is there now */
}

/* "Remove from playlist" on the hold's sheet: the entry of the pressed row, by position. */
static void remove_entry(void) {
	if (!s.editing) remove_at(s.sheet_pos);
}

static void on_remove(lv_event_t *e) {
	if (s.editing) remove_at(vlist_index_of(lv_obj_get_parent(lv_event_get_current_target_obj(e))));
}

/* Puts the lifted row down: moved to its slot when `move`, else back where it was. */
static void drop(bool move) {
	if (!s.lifting) return;
	s.lifting = false;
	if (s.drag_timer) lv_timer_delete(s.drag_timer);
	s.drag_timer = NULL;
	lv_obj_add_flag(s.flt, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_flag(vlist_scroller(s.list), LV_OBJ_FLAG_SCROLLABLE);
	if (move && s.from != s.slot) {
		char *lifted = s.paths[s.from];
		if (s.from < s.slot) memmove(&s.paths[s.from], &s.paths[s.from + 1], (s.slot - s.from) * sizeof *s.paths);
		else memmove(&s.paths[s.slot + 1], &s.paths[s.slot], (s.from - s.slot) * sizeof *s.paths);
		s.paths[s.slot] = lifted;
		s.dirty = true;
	}
	vlist_rebind(s.list);
}

/* The floating row follows the finger, inside the list; the slot is the row under its middle. */
static void follow(void) {
	int32_t fy = s.finger_y - s.grab;
	if (fy < LIST_TOP) fy = LIST_TOP;
	if (fy > kit_content_bottom() - KIT_ROW_H) fy = kit_content_bottom() - KIT_ROW_H; /* not under the mini player */
	lv_obj_set_y(s.flt, fy - KIT_STATUS_H);
	size_t slot = np_drop_slot(fy + KIT_ROW_H / 2 - LIST_TOP + vlist_scroll_y(s.list) - PAGEHDR_H, KIT_ROW_H, s.n);
	if (slot != s.slot) {
		s.slot = slot;
		vlist_rebind(s.list);
	}
}

static void drag_tick(lv_timer_t *t) {
	(void)t;
	if (!s.drag_indev || lv_indev_get_state(s.drag_indev) == LV_INDEV_STATE_RELEASED) {
		drop(true);
		return;
	}
	lv_point_t pt;
	lv_indev_get_point(s.drag_indev, &pt);
	s.finger_y = pt.y;
	int32_t d = np_autoscroll(s.finger_y, LIST_TOP, kit_content_bottom());
	if (d) vlist_scroll_to(s.list, vlist_scroll_y(s.list) + d); /* bounded by the list's ends */
	follow();
}

static void on_handle_press(lv_event_t *e) {
	lv_indev_t *pointer = lv_indev_active();
	size_t pos = vlist_index_of(lv_obj_get_parent(lv_event_get_current_target(e)));
	if (!s.editing || s.lifting || !pointer || pos >= s.n) return;
	lv_point_t pt;
	lv_indev_get_point(pointer, &pt);
	s.drag_indev = pointer;
	s.lifting = true;
	s.from = s.slot = pos;
	s.finger_y = pt.y;
	s.grab = pt.y - (LIST_TOP + PAGEHDR_H + (int32_t)pos * KIT_ROW_H - vlist_scroll_y(s.list));
	lv_obj_remove_flag(vlist_scroller(s.list), LV_OBJ_FLAG_SCROLLABLE); /* the finger moves the row, not the list */
	lv_obj_set_width(s.flt, s.row_w); /* its grip where the row's handle was */
	bind_entry(s.flt, pos);
	fit_text(s.flt, s.row_w);
	lv_obj_remove_flag(s.flt, LV_OBJ_FLAG_HIDDEN);
	vlist_rebind(s.list); /* the lifted row leaves its gap */
	follow();
	s.drag_timer = lv_timer_create(drag_tick, AUTOSCROLL_MS, NULL);
}

static void on_handle_release(lv_event_t *e) {
	(void)e;
	drop(true);
}

/* Ends Edit; with save, writes the new order first (false, and Edit stays, when it cannot be written). */
static bool end_edit(bool save) {
	drop(false);
	if (save && s.dirty && ui_library()) {
		plfile_t p;
		bool ok = plfile_load(s.file, library_root(ui_library()), &p) == PL_OK && order_like_shown(&p);
		if (!ok) ui_toast(tr("Could not save the playlist"));
		else ok = save_file(&p); /* which says so itself */
		plfile_free(&p);
		if (!ok) return false;
	}
	s.editing = s.dirty = false;
	return true;
}

static void on_edit(lv_event_t *e) {
	(void)e;
	if (s.favourites) return;
	if (!s.editing) {
		request(EDIT, 0);
		return;
	}
	if (!end_edit(true)) return;
	reload();
	sync_bar();
	vlist_rebind(s.list);
}

/* ---- More: the playlist's own sheet, as Playlists' hold on it --------------------------- */

static void on_delete_chosen(void *ud, int choice) {
	(void)ud;
	if (choice != 0 || !ui_library() || s.favourites) return;
	if (plfile_delete(s.file) != PL_OK) {
		ui_toast(tr("Could not delete the playlist"));
		return;
	}
	library_playlist_removed(ui_library(), s.id);
	if (nav_current() == &s.scr) nav_back();
}

enum { MORE_NEXT, MORE_QUEUE, MORE_RENAME, MORE_DELETE, MORE_CANCEL, MORE_N };

static void on_more_chosen(void *ud, int choice) {
	(void)ud;
	if (choice == MORE_NEXT || choice == MORE_QUEUE) {
		request(choice == MORE_NEXT ? NEXT : QUEUE, 0);
	} else if (choice == MORE_RENAME) {
		plname_open_rename(s.file, s.id);
	} else if (choice == MORE_DELETE) {
		char title[160];
		snprintf(title, sizeof title, tr("Delete %s?"), s.name);
		sheet_row_t rows[] = {{.kind = SHEET_ROW_ACTION, .text = tr("Delete"), .red = true}, {.kind = SHEET_ROW_ACTION, .text = tr("Cancel")}};
		sheet_open_rows(title, rows, 2, on_delete_chosen, NULL);
	}
}

static void on_more(lv_event_t *e) {
	(void)e;
	cancel_request();
	sheet_row_t rows[MORE_N] = {
		[MORE_NEXT] = {.kind = SHEET_ROW_ACTION, .text = tr("Play next")},
		[MORE_QUEUE] = {.kind = SHEET_ROW_ACTION, .text = tr("Add to queue")},
		[MORE_RENAME] = {.kind = SHEET_ROW_ACTION, .text = tr("Rename\xe2\x80\xa6")},
		[MORE_DELETE] = {.kind = SHEET_ROW_ACTION, .text = tr("Delete"), .red = true},
		[MORE_CANCEL] = {.kind = SHEET_ROW_ACTION, .text = tr("Cancel")},
	};
	sheet_open_rows(s.name, rows, MORE_N, on_more_chosen, NULL);
}

/* Another screen is shown instead (Back, a swipe, Home): unsaved moves are saved, and the entries let go (a long
 * playlist's are a megabyte or two, kept for days otherwise); the next show reads the file again. */
static void hide(void) {
	bool moved = s.editing && s.dirty;
	if (s.editing && !end_edit(true)) s.editing = s.dirty = moved = false; /* the toast says so; the file is as it was */
	/* The next page was shown before this save (a slide does not show it again: .backdrop), and Playlists lists the last
	 * changed first. */
	const nav_screen_t *next = nav_current();
	if (moved && next && next != &s.scr && next->library_changed) next->library_changed();
	pagebg_view_hide(&s.bg);
	free_paths();
	vlist_set_count(s.list, 0);
}

static bool owns_touch(int32_t x, int32_t y) {
	return s.editing && x >= s.row_w - HANDLE_W && y >= LIST_TOP; /* a handle's drag is no swipe */
}

static void show(intptr_t arg, int32_t scroll_y) {
	bool notify = nav_preview() != &s.scr;
	if (notify) ui_toast_hide(); /* previews must not change the current page's toast */
	drop(false);
	free_paths();
	s.listed = 0;
	s.total_ms = 0;
	s.editing = s.dirty = false;
	s.favourites = arg == 0;
	s.id = arg;
	s.file[0] = '\0';
	lib_playlist_t p;
	if (s.favourites) {
		snprintf(s.name, sizeof s.name, "%s", tr("Favourites"));
		set_name();
		refresh(scroll_y);
	} else {
		bool found = ui_library() && library_playlist(ui_library(), (int64_t)arg, &p);
		snprintf(s.name, sizeof s.name, "%s", found ? p.name : tr("Playlist"));
		set_name();
		if (found) {
			snprintf(s.file, sizeof s.file, "%s", p.path);
			load_file(&p, notify, scroll_y);
		}
		else set_meta(tr("This playlist is gone"));
		pick_covers();
		pick_header();
		vlist_set_count(s.list, s.n);
	}
	sync_bar();
	sync_play();
	vlist_scroll_to(s.list, scroll_y);
	refresh_bg(); /* and the mosaic */
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(s.list);
}

/* A scan may add or remove favourites' files, and make a file entry's title known. */
static void library_changed(void) {
	if (!visible()) return;
	if (s.favourites) {
		if (s.pending || !touch_still_ms()) {
			s.refresh_due = true;
			work_on();
			return;
		}
		refresh(vlist_scroll_y(s.list));
		refresh_bg();
	} else {
		pick_covers();
		refresh_bg();
		vlist_rebind(s.list);
		total_again();
	}
}

static void rebind(void) {
	if (visible()) vlist_rebind(s.list);
}

/* The entry the mark just left or came to: a bind reads the library for each row, and only these two change. */
static bool mark_moved(void *ud, size_t i) {
	(void)ud;
	const char *path = i < s.n ? s.paths[i] : NULL;
	return path && (strcmp(path, ui_playing_path()) == 0 || strcmp(path, ui_playing_was()) == 0);
}

static void now_playing_changed(void) {
	if (!visible()) return;
	sync_play();
	if (s.lifting) vlist_rebind(s.list); /* the rows show other positions than their own */
	else vlist_rebind_if(s.list, mark_moved);
}

static void play_state_changed(void) {
	if (visible()) sync_play();
}

static void art_ready(void) {
	if (visible()) refresh_bg(); /* and the mosaic */
	else bind_art();
	rebind();
}

/* An appearance switch or a night tint: the backdrop is painted again, and the mosaic's outer corners were blended into
 * the old colour. */
static void appearance_changed(void) {
	if (visible()) refresh_bg(); /* and the mosaic */
	else bind_art();
}

static bool available(intptr_t arg, const char *state) {
	(void)state;
	lib_playlist_t p;
	return ui_library() && (arg == 0 || library_playlist(ui_library(), (int64_t)arg, &p)); /* 0: Favourites */
}

void playlist_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .library_changed = library_changed,
						   .now_playing_changed = now_playing_changed, .play_state_changed = play_state_changed, .art_ready = art_ready, .available = available,
						   .hide = hide, .owns_touch = owns_touch, .swipe_cancelled = swipe_cancelled, .backdrop = true};
	s.header = nav_header(root, tr("Playlist"), true);
	s.list = vlist_create(rows_body(root), KIT_ROW_H, PAGEHDR_H, make_row, bind_row, NULL);
	vlist_set_fastscroll(s.list, NULL, NULL);
	s.row_w = 480;
	nav_header_track(s.header, vlist_scroller(s.list));
	lv_obj_add_event_cb(vlist_scroller(s.list), on_scroll, LV_EVENT_SCROLL, NULL);
	s.more = kit_icon_button_sized(s.header, ICON_DOTS_THREE, 480 - KIT_BAR_PAIR, (KIT_TOPBAR_H - KIT_BAR_PAIR) / 2, KIT_BAR_PAIR, on_more, NULL);
	/* Edit / Done: accent text as tall as the bar, transparent until pressed; sync_bar sizes and places it. */
	s.edit = lv_obj_create(s.header);
	lv_obj_remove_style_all(s.edit);
	lv_obj_set_size(s.edit, KIT_BAR_TARGET, KIT_TOPBAR_H);
	lv_obj_set_style_radius(s.edit, KIT_R_BUTTON, 0);
	style_apply(s.edit, PROP_BG, ROLE_SURFACE, LV_STATE_PRESSED);
	lv_obj_remove_flag(s.edit, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(s.edit, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(s.edit, on_edit, LV_EVENT_CLICKED, NULL);
	s.edit_label = lv_label_create(s.edit);
	style_text(s.edit_label, type_label, ROLE_HEADER); /* as the back label */
	lv_label_set_text(s.edit_label, tr("Edit"));
	lv_obj_center(s.edit_label);
	/* The lifted row, over the list. */
	s.flt = rows_make_track_art(NULL, root);
	lv_obj_set_pos(s.flt, 0, 0);
	lv_obj_set_size(s.flt, 480, KIT_ROW_H); /* the list sizes its own rows; this one is not in it */
	lv_obj_t *grip = lv_label_create(s.flt);
	style_text(grip, &icons_r28, ROLE_TEXT);
	lv_label_set_text(grip, ICON_LIST);
	lv_obj_align(grip, LV_ALIGN_RIGHT_MID, -(HANDLE_W - lv_font_get_line_height(&icons_r28)) / 2, 0);
	style_bg(s.flt, ROLE_PRESSED);
	rows_art_set_bg(lv_obj_get_child(s.flt, 0), ROLE_PRESSED); /* its cover's corners round into the lifted row */
	lv_obj_add_event_cb(s.flt, on_row_size, LV_EVENT_SIZE_CHANGED, NULL);
	lv_obj_remove_flag(s.flt, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(s.flt, LV_OBJ_FLAG_HIDDEN);
	pagehdr_create(&s.hdr, s.header, s.list);
	s.meta = pagehdr_label(&s.hdr, type_caption, ROLE_TEXT_DIM, 1); /* set_name sizes it */
	s.play = pagehdr_button(&s.hdr, KIT_BUTTON_PRIMARY, ICON_PLAY, tr("Play"), on_play, NULL);
	s.shuffle = pagehdr_button(&s.hdr, KIT_BUTTON_SECONDARY, ICON_SHUFFLE, tr("Shuffle"), on_shuffle, NULL);
	pagehdr_place_buttons(s.play, s.shuffle);
	wallhdr_create(&s.wall, s.header, s.list, &s.bg, on_play, on_shuffle, NULL);
	pagebg_view_create(&s.bg, root); /* behind the bar and the list */
	style_listen(appearance_changed);
	nav_register(SCR_PLAYLIST, &s.scr);
}
