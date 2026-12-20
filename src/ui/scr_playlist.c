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
#include "src/ui/rowcache.h"
#include "src/ui/rows.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define COVER_SCAN 64 /* entries looked at for the mosaic; a playlist that stays in fewer albums shows fewer */
#define FAV_PAGE 64
#define EDIT_W 120 /* the header's Edit / Done target */
#define HANDLE_W KIT_TOUCH_MIN
#define HANDLE_CHILD 5 /* a row's drag handle, after the track row's five children */
#define LIST_TOP (KIT_STATUS_H + KIT_TOPBAR_H) /* where the list is on the screen */
#define H 800
#define AUTOSCROLL_MS 16
#define FILE_CAP 1100

/* One screen for Favourites (arg 0) and for a file playlist (arg = its id). */
static struct {
	nav_screen_t scr;
	lv_obj_t *header, *mosaic, *name_label, *meta, *play, *shuffle, *edit, *edit_label, *flt;
	vlist_t *list;
	rowcache_t *cache; /* Favourites' rows */
	bool favourites;
	char name[128];
	char **paths; /* a file playlist's entries that are on the card */
	size_t n;
	size_t listed; /* a file playlist's entries in its file when over PL_MAX_ENTRIES (only those were read), else 0 */
	lib_album_t covers[MOSAIC_COVERS]; /* the first distinct albums among a file playlist's tracks; title is the album's */
	size_t n_covers;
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

static size_t fetch(void *ud, size_t offset, size_t limit, void *out) {
	(void)ud;
	return ui_library() ? library_favourite_tracks(ui_library(), ui_userdata(), offset, limit, out) : 0;
}

/* Favourites' paths, newest first, in a malloc'd array (NULL when none). */
static size_t favourite_paths(char ***out) {
	*out = NULL;
	lib_track_t *page = malloc(FAV_PAGE * sizeof *page);
	char **v = NULL;
	size_t n = 0, got;
	bool ok = page != NULL;
	do {
		got = ok ? library_favourite_tracks(ui_library(), ui_userdata(), n, FAV_PAGE, page) : 0;
		char **nv = got ? realloc(v, (n + got) * sizeof *nv) : v;
		if (got && !nv) ok = false;
		else v = nv;
		for (size_t i = 0; ok && i < got; i++)
			if (!(v[n] = strdup(page[i].path))) ok = false;
			else n++;
	} while (ok && got == FAV_PAGE);
	free(page);
	if (!ok) {
		library_free_paths(v, n);
		return 0;
	}
	*out = v;
	return n;
}

/* Plays the list from start (shuffle as for ui_actions_t.play). */
static void play_from(size_t start, int shuffle) {
	const ui_actions_t *act = ui_actions();
	if (!act || !act->play || !ui_library()) return;
	char origin[600];
	origin_now(origin, sizeof origin);
	if (!s.favourites) {
		if (start >= s.n) return;
		act->play((const char *const *)s.paths, s.n, start, shuffle, s.name, origin);
		char rel[FILE_CAP]; /* for Playlists' Recently played */
		if (library_rel(ui_library(), s.file, rel, sizeof rel)) userdata_playlist_played(ui_userdata(), rel, (int64_t)time(NULL));
		return;
	}
	char **paths;
	size_t n = favourite_paths(&paths);
	if (n) act->play((const char *const *)paths, n, start < n ? start : 0, shuffle, s.name, origin);
	library_free_paths(paths, n);
}

static void on_tap(lv_event_t *e) {
	if (s.editing) return;
	play_from(vlist_index_of(lv_event_get_current_target(e)), 0);
}

static void on_play(lv_event_t *e) {
	(void)e;
	play_from(0, 0);
}

static void on_shuffle(lv_event_t *e) {
	(void)e;
	if (s.n) play_from((size_t)rand() % s.n, 1);
}

static void refresh(void);

/* A favourite was added or removed from the sheet. */
static void after_favourite(void) {
	if (s.favourites) refresh();
}

/* The track at a row: Favourites' from the cache, a file entry's when it is in the library. */
static const lib_track_t *track_at(size_t i, lib_track_t *buf) {
	if (s.favourites) return rowcache_get(s.cache, i);
	return i < s.n && ui_library() && library_track_by_path(ui_library(), s.paths[i], buf) ? buf : NULL;
}

static void remove_entry(void);

static void on_long(lv_obj_t *row) {
	if (s.editing) return;
	s.sheet_pos = vlist_index_of(row);
	lib_track_t t;
	const lib_track_t *tr = track_at(s.sheet_pos, &t);
	if (!tr) return; /* an entry the library does not have: no sheet */
	if (s.favourites) rows_track_sheet(tr, after_favourite);
	else rows_playlist_track_sheet(tr, after_favourite, remove_entry);
}

/* ---- Edit: a drag handle on every row ----------------------------------------------- */

static void on_handle_press(lv_event_t *e);
static void on_handle_release(lv_event_t *e);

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

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_track_art(ud, parent);
	make_handle(r);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	rows_on_long_press(r, on_long);
	return r;
}

/* The entry at index i of the list (not the row's own): its art, title, artist and, outside Edit, duration. */
static void bind_entry(lv_obj_t *row, size_t i) {
	lib_track_t buf;
	const lib_track_t *t = track_at(i, &buf);
	const char *path = t ? t->path : i < s.n && !s.favourites ? s.paths[i] : NULL;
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
	/* In Edit the handle shows (its glyph not in the gap a lifted row leaves; the handle itself stays, a finger is on it);
	 * while a row is lifted the others show the positions np_drag_map gives. */
	lv_obj_t *h = lv_obj_get_child(row, HANDLE_CHILD);
	if (lv_obj_get_width(row) > 0) s.row_w = lv_obj_get_width(row);
	lv_obj_set_flag(h, LV_OBJ_FLAG_HIDDEN, !s.editing);
	bool gap = s.lifting && i == s.slot;
	lv_obj_set_flag(lv_obj_get_child(h, 0), LV_OBJ_FLAG_HIDDEN, gap);
	if (gap) {
		rows_clear(row);
		return;
	}
	bind_entry(row, s.lifting ? np_drag_map(i, s.from, s.slot) : i);
}

/* Whether two tracks are of one album: the same cover, else (one has none) the same album title. */
static bool same_album(const lib_album_t *a, const lib_track_t *t) {
	if (a->cover[0] && t->cover[0]) return strcmp(a->cover, t->cover) == 0;
	return strcmp(a->title, t->album) == 0;
}

/* A file playlist's first MOSAIC_COVERS distinct albums, in track order, for the mosaic (an entry the
 * library does not know has none). Looks at the first COVER_SCAN entries. */
static void pick_covers(void) {
	s.n_covers = 0;
	library_t *lib = ui_library();
	for (size_t i = 0; lib && i < s.n && i < COVER_SCAN && s.n_covers < MOSAIC_COVERS; i++) {
		lib_track_t t;
		if (!library_track_by_path(lib, s.paths[i], &t)) continue;
		bool seen = false;
		for (size_t k = 0; k < s.n_covers && !seen; k++)
			seen = same_album(&s.covers[k], &t);
		if (seen) continue;
		lib_album_t *a = &s.covers[s.n_covers++];
		memset(a, 0, sizeof *a);
		snprintf(a->title, sizeof a->title, "%s", t.album);
		snprintf(a->cover, sizeof a->cover, "%s", t.cover);
		a->color = t.color;
	}
}

/* Favourites' heart chip, else the mosaic of the albums picked. */
static void bind_art(void) {
	if (s.favourites) mosaic_heart(s.mosaic);
	else mosaic_bind(s.mosaic, s.covers, s.n_covers);
}

/* The header's line and buttons for s.n entries; empty says why. */
static void set_meta(const char *empty) {
	char text[256];
	if (s.n) snprintf(text, sizeof text, trn("%zu track", "%zu tracks", (long)s.n), s.n);
	if (s.n && s.listed) { /* the file was cut at its read */
		char max[16], all[16];
		fmt_count(max, sizeof max, PL_MAX_ENTRIES);
		fmt_count(all, sizeof all, s.listed);
		size_t k = strlen(text);
		text[k++] = '\n';
		/* TR: %1$s is the most entries kept, %2$s the playlist's real count (a number each). */
		snprintf(text + k, sizeof text - k, tr("The first %1$s of %2$s"), max, all);
	}
	lv_label_set_text(s.meta, s.n ? text : empty);
	/* The count is one line (two when cut); a note wraps to up to three. */
	lv_obj_set_height(s.meta, (s.n ? (s.listed ? 2 : 1) : 3) * lv_font_get_line_height(type_caption));
	lv_obj_t *b[] = {s.play, s.shuffle};
	for (int k = 0; k < 2; k++)
		if (s.n) lv_obj_remove_flag(b[k], LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(b[k], LV_OBJ_FLAG_HIDDEN);
}

static void refresh(void) {
	rowcache_clear(s.cache);
	s.n = ui_library() ? library_favourite_count(ui_library(), ui_userdata()) : 0;
	vlist_set_count(s.list, s.n);
	set_meta(tr("Long-press a track to add it here"));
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

/* A file playlist's entries that are on the card, in order (an entry the library has counts as there, unread: a stat
 * of a file in an album folder not read since the cache dropped costs ~5 ms on the card; only the others are stat'ed): *out is a malloc'd array of *kept paths (NULL when none),
 * *total how many entries were read (PL_MAX_ENTRIES at most), *listed how many the file lists, *len its size. False
 * with *why set when it cannot be read. */
static bool file_entries(const lib_playlist_t *p, char ***out, size_t *kept, size_t *total, size_t *listed, size_t *len,
						 const char **why) {
	*out = NULL;
	*kept = *total = *listed = 0;
	plfile_recover(p->path); /* a save cut short by a power cut left it as its backup */
	char *text = read_file(p->path, len, why);
	if (!text) return false;
	char dir[sizeof p->path];
	snprintf(dir, sizeof dir, "%s", p->path);
	char *slash = strrchr(dir, '/');
	if (slash) *slash = '\0';
	char **all;
	size_t n = m3u_parse_listed(text, *len, dir, library_root(ui_library()), listed, &all);
	free(text);
	size_t k = 0;
	library_t *lib = ui_library();
	for (size_t i = 0; i < n; i++) {
		struct stat st;
		if (library_has_path(lib, all[i]) || (stat(all[i], &st) == 0 && S_ISREG(st.st_mode))) all[k++] = all[i];
		else free(all[i]);
	}
	*out = all;
	*kept = k;
	*total = n;
	return true;
}

size_t playlist_paths(int64_t id, char ***out) {
	*out = NULL;
	if (!ui_library()) return 0;
	lib_playlist_t p;
	size_t kept, total, listed, len;
	const char *why;
	if (!library_playlist(ui_library(), id, &p) || !file_entries(&p, out, &kept, &total, &listed, &len, &why)) return 0;
	return kept;
}

/* Reads and resolves a file playlist, keeping the entries that are on the card. */
static void load_file(const lib_playlist_t *p, bool notify) {
	int64_t t0 = now_ms();
	size_t len = 0, kept, n, listed;
	const char *why;
	char **all;
	s.listed = 0;
	if (!file_entries(p, &all, &kept, &n, &listed, &len, &why)) {
		if (notify) ui_toast("%s", why);
		set_meta(why);
		return;
	}
	s.paths = all;
	s.n = kept;
	s.listed = listed > n ? listed : 0;
	size_t missing = n - kept;
	printf("playlist: %s: %zu bytes, %zu entries (of %zu), %zu not found, %lld ms\n", p->name, len, n, listed, missing,
		   (long long)(now_ms() - t0));
	if (missing && notify) ui_toast(trn("%zu track not found", "%zu tracks not found", (long)missing), missing);
	set_meta(n ? tr("No tracks of this playlist are on the card") : tr("No tracks yet. Long-press a track or album to add it."));
}

/* Edit's button: shown for a file playlist with tracks, reading Edit or Done. */
static void sync_edit_button(void) {
	bool on = !s.favourites && s.n > 0;
	lv_obj_set_flag(s.edit, LV_OBJ_FLAG_HIDDEN, !on);
	nav_header_set_right(s.header, on ? EDIT_W : 0); /* the centred title keeps clear of it */
	lv_label_set_text(s.edit_label, s.editing ? tr("Done") : tr("Edit"));
	vlist_set_fastscroll_clear(s.list, s.editing); /* Edit's handles keep out of the bar's column */
}

/* The file playlist again from its file (after a save), the scroll kept. */
static void reload(void) {
	int32_t y = vlist_scroll_y(s.list);
	lib_playlist_t p;
	m3u_free(s.paths, s.n);
	s.paths = NULL;
	s.n = 0;
	if (ui_library() && library_playlist(ui_library(), s.id, &p)) load_file(&p, false);
	else set_meta(tr("This playlist is gone"));
	pick_covers();
	bind_art();
	vlist_set_count(s.list, s.n);
	vlist_scroll_to(s.list, y);
	sync_edit_button();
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

/* "Remove from playlist": the entry of the pressed row, by position (the k-th copy of its path among the shown
 * rows is the k-th copy in the file, since a path is on the card or not whatever its place), saved at once. */
static void remove_entry(void) {
	size_t i = s.sheet_pos;
	if (s.favourites || s.editing || i >= s.n || !ui_library()) return;
	plfile_t p;
	bool ok = plfile_load(s.file, library_root(ui_library()), &p) == PL_OK;
	size_t k = 0, at = (size_t)-1;
	for (size_t j = 0; j < i; j++)
		if (strcmp(s.paths[j], s.paths[i]) == 0) k++;
	for (size_t j = 0; ok && j < p.n; j++)
		if (strcmp(p.entries[j], s.paths[i]) == 0 && k-- == 0) {
			at = j;
			break;
		}
	if (!ok) ui_toast(tr("Could not save the playlist"));
	else if (at != (size_t)-1 && plfile_remove_at(&p, at)) save_file(&p);
	plfile_free(&p);
	reload(); /* also when the file changed under the page: it shows what is there now */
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
	if (fy > H - KIT_ROW_H) fy = H - KIT_ROW_H;
	lv_obj_set_y(s.flt, fy - KIT_STATUS_H);
	size_t slot = np_drop_slot(fy + KIT_ROW_H / 2 - LIST_TOP + vlist_scroll_y(s.list) - MOSAIC_LINED_H, KIT_ROW_H, s.n);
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
	int32_t d = np_autoscroll(s.finger_y, LIST_TOP, H);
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
	s.grab = pt.y - (LIST_TOP + MOSAIC_LINED_H + (int32_t)pos * KIT_ROW_H - vlist_scroll_y(s.list));
	lv_obj_remove_flag(vlist_scroller(s.list), LV_OBJ_FLAG_SCROLLABLE); /* the finger moves the row, not the list */
	lv_obj_set_width(s.flt, s.row_w); /* its grip where the row's handle was */
	bind_entry(s.flt, pos);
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
		s.editing = true;
		s.dirty = false;
	} else if (!end_edit(true)) {
		return;
	} else {
		reload(); /* what the file holds now, the gained entries too */
	}
	sync_edit_button();
	vlist_rebind(s.list);
}

/* Another screen is shown instead (Back, a swipe, Home): unsaved moves are saved, and the entries let go (a long
 * playlist's are a megabyte or two, kept for days otherwise); the next show reads the file again. */
static void hide(void) {
	if (s.editing && !end_edit(true)) s.editing = s.dirty = false; /* the toast says so; the file is as it was */
	m3u_free(s.paths, s.n);
	s.paths = NULL;
	s.n = 0;
	vlist_set_count(s.list, 0);
}

static bool owns_touch(int32_t x, int32_t y) {
	return s.editing && x >= s.row_w - HANDLE_W && y >= LIST_TOP; /* a handle's drag is no swipe */
}

static void show(intptr_t arg, int32_t scroll_y) {
	bool notify = nav_preview() != &s.scr;
	if (notify) ui_toast_hide(); /* previews must not change the current page's toast */
	m3u_free(s.paths, s.n);
	s.paths = NULL;
	s.n = 0;
	s.listed = 0;
	drop(false);
	s.editing = s.dirty = false;
	s.favourites = arg == 0;
	s.id = arg;
	s.file[0] = '\0';
	lib_playlist_t p;
	if (s.favourites) {
		snprintf(s.name, sizeof s.name, "%s", tr("Favourites"));
		rows_header_title(s.header, s.name);
		refresh();
	} else {
		bool found = ui_library() && library_playlist(ui_library(), (int64_t)arg, &p);
		snprintf(s.name, sizeof s.name, "%s", found ? p.name : tr("Playlist"));
		rows_header_title(s.header, s.name);
		rowcache_clear(s.cache);
		if (found) {
			snprintf(s.file, sizeof s.file, "%s", p.path);
			load_file(&p, notify);
		}
		else set_meta(tr("This playlist is gone"));
		pick_covers();
		vlist_set_count(s.list, s.n);
	}
	mosaic_header_name(s.name_label, s.meta, s.name);
	bind_art();
	sync_edit_button();
	vlist_scroll_to(s.list, scroll_y);
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(s.list);
}

static bool visible(void) {
	return !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN);
}

/* A scan may add or remove favourites' files, and make a file entry's title known. */
static void library_changed(void) {
	if (!visible()) return;
	if (s.favourites) {
		refresh();
	} else {
		pick_covers();
		bind_art();
		vlist_rebind(s.list);
	}
}

static void rebind(void) {
	if (visible()) vlist_rebind(s.list);
}

/* The entry the mark just left or came to: a bind reads the library for each row, and only these two change. */
static bool mark_moved(void *ud, size_t i) {
	(void)ud;
	lib_track_t buf;
	const lib_track_t *t = s.favourites ? track_at(i, &buf) : NULL;
	const char *path = t ? t->path : i < s.n && !s.favourites ? s.paths[i] : NULL;
	return path && (strcmp(path, ui_playing_path()) == 0 || strcmp(path, ui_playing_was()) == 0);
}

static void now_playing_changed(void) {
	if (!visible()) return;
	if (s.lifting) vlist_rebind(s.list); /* the rows show other positions than their own */
	else vlist_rebind_if(s.list, mark_moved);
}

static void art_ready(void) {
	bind_art();
	rebind();
}

/* An appearance switch: the mosaic's outer corners were blended into the old page colour. */
static void appearance_changed(void) {
	bind_art();
}

static bool available(intptr_t arg, const char *state) {
	(void)state;
	lib_playlist_t p;
	return ui_library() && (arg == 0 || library_playlist(ui_library(), (int64_t)arg, &p)); /* 0: Favourites */
}

void playlist_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .library_changed = library_changed,
						   .now_playing_changed = now_playing_changed, .art_ready = art_ready, .available = available,
						   .hide = hide, .owns_touch = owns_touch};
	s.header = nav_header(root, tr("Playlist"), true);
	s.cache = rowcache_create(sizeof(lib_track_t), 32, 4, fetch, NULL);
	s.list = vlist_create(rows_body(root), KIT_ROW_H, MOSAIC_LINED_H, make_row, bind_row, NULL);
	vlist_set_fastscroll(s.list, NULL, NULL);
	s.row_w = 480;
	nav_header_track(s.header, vlist_scroller(s.list));
	/* Edit / Done: accent text in the bar's right EDIT_W px, transparent until pressed. */
	s.edit = lv_obj_create(s.header);
	lv_obj_remove_style_all(s.edit);
	lv_obj_set_size(s.edit, EDIT_W, KIT_TOPBAR_H);
	lv_obj_set_pos(s.edit, 480 - EDIT_W, 0);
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
	lv_obj_remove_flag(s.flt, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(s.flt, LV_OBJ_FLAG_HIDDEN);
	lv_obj_t *h = vlist_header(s.list);
	s.mosaic = mosaic_create(h);
	lv_obj_set_pos(s.mosaic, KIT_MARGIN, MOSAIC_TOP);
	s.name_label = mosaic_header_label(h, type_title, ROLE_TEXT, MOSAIC_TOP, 2);
	/* The line is one of the counts or of the notes ("No tracks of this playlist are on the card"): up to three lines. */
	s.meta = mosaic_header_label(h, type_caption, ROLE_TEXT_DIM, MOSAIC_TOP, 3);
	s.play = kit_button(h, KIT_BUTTON_PRIMARY, ICON_PLAY, tr("Play"), KIT_MARGIN, MOSAIC_LINED_BUTTONS_Y, MOSAIC_BUTTON_W, on_play, NULL);
	s.shuffle = kit_button(h, KIT_BUTTON_SECONDARY, ICON_SHUFFLE, tr("Shuffle"), MOSAIC_BUTTON2_X, MOSAIC_LINED_BUTTONS_Y, MOSAIC_BUTTON_W, on_shuffle, NULL);
	kit_hairline(h, KIT_MARGIN, MOSAIC_LINED_LINE_Y, 480 - 2 * KIT_MARGIN, ROLE_SEP);
	style_listen(appearance_changed);
	nav_register(SCR_PLAYLIST, &s.scr);
}
