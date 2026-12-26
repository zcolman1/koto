#include "src/ui/scr_folders.h"

#include <dirent.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "src/app/lsrules.h"
#include "src/core/bgprio.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/decoders/tags.h"
#include "src/library/dirlist.h"
#include "src/library/text.h"
#include "src/ui/fmt.h"
#include "src/ui/files.h"
#include "src/ui/folderpath.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/origin.h"
#include "src/ui/navstack.h"
#include "src/ui/rows.h"
#include "src/ui/sheet.h"
#include "src/ui/sortsheet.h"
#include "src/ui/spinner.h"
#include "src/ui/theme.h"
#include "src/ui/trackswipe.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

/* Folders and Files are one piece of code in two modes: instances 0 and 1 are Folders, 2 and 3 Files. Each mode has
 * two independent roots that alternate between adjacent folder routes. History owns
 * each full directory path: preparing a preview never changes the current path. */
_Static_assert(NAV_MAX > FOLDERPATH_LEVELS, "history must hold every folder level plus Home");
#define PATH_H 32 /* the path line's band under the top bar */
#define PATH_W (480 - 2 * KIT_MARGIN)
#define STATUS_W 150    /* "Copying 100%" in the caption type, with room to spare */
#define SPACE_MAX_W 270 /* "128.45 GB / 256.12 GB (50%)" in the caption type */
#define STATUS_GAP 8
#define DIRSIZE_CACHE_N 16
#define DIRSIZE_DEPTH_MAX 64
#define DIRSIZE_PATH_MAX 4096
#define DIRSIZE_POLL_MS 20
#define DIRSIZE_SPINNER_MS 120
#define SIZE_SPINNER 18
#define SIZE_SPINNER_W 2
#define PATH_SEP " \xe2\x80\xba " /* " › " (U+203A) */
#define PATH_ELLIPSIS "\xe2\x80\xa6" PATH_SEP /* "… › " (U+2026) */
#define PATH_PARTS (FOLDERPATH_LEVELS + 1)

typedef struct {
	nav_screen_t scr;
	lv_obj_t *header, *pathline, *note;
	lv_obj_t *status;  /* Files: copy progress (accent, clickable) or card/folder size (dim) at the path line's right */
	lv_obj_t *spinner; /* Files: small ring at the path line's right while a subdirectory's size is being counted */
	vlist_t *list;
	bool files; /* the Files mode: every file, shown by name with its size */
	dirent_t *ents; /* the folder loaded: directories, then files (Folders: only audio files) */
	size_t n, ndirs;
	int loaded; /* its level, -1 for none */
	char path[FOLDERPATH_MAX + 1]; /* the folder loaded */
	char route[FOLDERPATH_MAX + 1]; /* destination context restored before show */
	bool stale; /* read again when next shown: a scan ran, or the read failed */
} inst_t;

typedef struct {
	char path[FOLDERPATH_MAX + 1];
	uint64_t bytes;
	uint32_t size_gen, lib_gen;
	bool valid;
} dirsize_ent_t;

typedef struct {
	pthread_t thread;
	char path[FOLDERPATH_MAX + 1];
	uint32_t size_gen, lib_gen;
	uint64_t bytes;
	atomic_bool cancel;
	atomic_bool done;
} dirsize_job_t;

static struct {
	inst_t inst[4];
	char status_text[96]; /* Files' active copy status, "" when idle (card or folder size shows instead) */
	dirsize_ent_t size_cache[DIRSIZE_CACHE_N];
	size_t size_cache_next;
	uint32_t size_gen;
	dirsize_job_t *size_job;
	lv_timer_t *size_poll;
	char size_want[FOLDERPATH_MAX + 1];
} g;

/* The other copy of the same mode. */
static inst_t *other(inst_t *in) {
	return &g.inst[(in - g.inst) ^ 1];
}

static const screen_id_t ids[4] = {SCR_FOLDERS, SCR_FOLDERS2, SCR_FILES, SCR_FILES2};

static bool show_hidden(void) {
	return strcmp(prefs_get("files.hidden", "0"), "1") == 0;
}

/* The path line of a folder: "SD card" at the root, else the folders below it joined by " › ". When
 * that is wider than max_w, whole parts are dropped from the left and "… › " stands in for them. */
static void path_line(const char *path, int level, int32_t max_w, char *out, size_t cap) {
	const char *root = ui_library() ? library_root(ui_library()) : "/";
	size_t rn = strlen(root);
	if (level == 0 || strncmp(path, root, rn) != 0) {
		snprintf(out, cap, "%s", tr("SD card"));
		return;
	}
	const char *rel = path + rn;
	while (*rel == '/')
		rel++;
	const char *part[PATH_PARTS];
	size_t plen[PATH_PARTS], np = 0;
	for (const char *p = rel; *p && np < PATH_PARTS;) {
		const char *end = strchr(p, '/');
		size_t n = end ? (size_t)(end - p) : strlen(p);
		part[np] = p;
		plen[np++] = n;
		p += n;
		while (*p == '/')
			p++;
	}
	for (size_t drop = 0; drop < np; drop++) {
		size_t o = 0;
		if (drop) o += (size_t)snprintf(out, cap, "%s", PATH_ELLIPSIS);
		for (size_t k = drop; k < np && o + 1 < cap; k++)
			o += (size_t)snprintf(out + o, cap - o, "%s%.*s", k > drop ? PATH_SEP : "", (int)plen[k], part[k]);
		/* The last part alone is kept even if it is too wide: the label cuts it with "…". */
		if (drop + 1 == np || lv_text_get_width(out, (uint32_t)strlen(out), type_caption, 0) <= max_w) return;
	}
	snprintf(out, cap, "%s", tr("SD card")); /* no parts: the path is the root itself */
}

/* ---- background folder size counter (Files subdirectories) ------------------- */

static bool visible(const inst_t *in);
static void refresh_path(inst_t *in, bool allow_start);

static bool dirsize_cache_get(const char *path, uint64_t *bytes) {
	uint32_t lgen = ui_library_gen();
	for (size_t i = 0; i < DIRSIZE_CACHE_N; i++) {
		const dirsize_ent_t *e = &g.size_cache[i];
		if (e->valid && e->size_gen == g.size_gen && e->lib_gen == lgen && strcmp(e->path, path) == 0) {
			*bytes = e->bytes;
			return true;
		}
	}
	return false;
}

static void dirsize_cache_put(const char *path, uint64_t bytes, uint32_t sgen, uint32_t lgen) {
	for (size_t i = 0; i < DIRSIZE_CACHE_N; i++) {
		if (g.size_cache[i].valid && strcmp(g.size_cache[i].path, path) == 0) {
			g.size_cache[i].bytes = bytes;
			g.size_cache[i].size_gen = sgen;
			g.size_cache[i].lib_gen = lgen;
			return;
		}
	}
	dirsize_ent_t *e = &g.size_cache[g.size_cache_next % DIRSIZE_CACHE_N];
	g.size_cache_next++;
	snprintf(e->path, sizeof e->path, "%s", path);
	e->bytes = bytes;
	e->size_gen = sgen;
	e->lib_gen = lgen;
	e->valid = true;
}

static void dirsize_walk(char *buf, size_t len, int depth, const atomic_bool *cancel, uint64_t *bytes) {
	if (depth >= DIRSIZE_DEPTH_MAX || atomic_load_explicit(cancel, memory_order_relaxed)) return;
	DIR *d = opendir(buf);
	if (!d) return;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (atomic_load_explicit(cancel, memory_order_relaxed)) break;
		const char *name = de->d_name;
		if (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]))) continue;
		size_t nl = strlen(name);
		bool slash = len > 0 && buf[len - 1] != '/';
		if (len + (slash ? 1 : 0) + nl >= DIRSIZE_PATH_MAX) continue;
		size_t at = len;
		if (slash) buf[at++] = '/';
		memcpy(buf + at, name, nl + 1);
		struct stat st;
		if (lstat(buf, &st) == 0) {
			if (S_ISREG(st.st_mode)) *bytes += (uint64_t)st.st_size;
			else if (S_ISDIR(st.st_mode)) dirsize_walk(buf, at + nl, depth + 1, cancel, bytes);
		}
		buf[len] = '\0';
	}
	closedir(d);
}

static void *dirsize_worker(void *arg) {
	dirsize_job_t *j = arg;
	bgprio("files-size");
	char *buf = malloc(DIRSIZE_PATH_MAX);
	if (buf) {
		size_t len = (size_t)snprintf(buf, DIRSIZE_PATH_MAX, "%s", j->path);
		if (len < DIRSIZE_PATH_MAX) dirsize_walk(buf, len, 0, &j->cancel, &j->bytes);
		free(buf);
	}
	atomic_store(&j->done, true);
	return NULL;
}

static void dirsize_start(const char *path);

static void dirsize_poll_cb(lv_timer_t *t) {
	(void)t;
	dirsize_job_t *j = g.size_job;
	if (!j) {
		if (g.size_poll) {
			lv_timer_delete(g.size_poll);
			g.size_poll = NULL;
		}
		return;
	}
	if (!atomic_load(&j->done)) return;
	pthread_join(j->thread, NULL);
	g.size_job = NULL;
	if (!atomic_load(&j->cancel) && j->size_gen == g.size_gen && j->lib_gen == ui_library_gen()) {
		dirsize_cache_put(j->path, j->bytes, j->size_gen, j->lib_gen);
		for (int k = 2; k < 4; k++)
			if (visible(&g.inst[k])) refresh_path(&g.inst[k], false);
	}
	free(j);
	if (g.size_want[0]) {
		char next[FOLDERPATH_MAX + 1];
		snprintf(next, sizeof next, "%s", g.size_want);
		g.size_want[0] = '\0';
		uint64_t cached;
		if (!dirsize_cache_get(next, &cached)) dirsize_start(next);
	}
	if (!g.size_job && g.size_poll) {
		lv_timer_delete(g.size_poll);
		g.size_poll = NULL;
	}
}

static void dirsize_start(const char *path) {
	if (!path || !path[0]) return;
	uint32_t lgen = ui_library_gen();
	if (g.size_job) {
		if (!atomic_load(&g.size_job->cancel) && g.size_job->size_gen == g.size_gen && g.size_job->lib_gen == lgen &&
			strcmp(g.size_job->path, path) == 0)
			return;
		atomic_store(&g.size_job->cancel, true);
		snprintf(g.size_want, sizeof g.size_want, "%s", path);
		return;
	}
	dirsize_job_t *j = calloc(1, sizeof *j);
	if (!j) return;
	snprintf(j->path, sizeof j->path, "%s", path);
	j->size_gen = g.size_gen;
	j->lib_gen = lgen;
	if (pthread_create(&j->thread, NULL, dirsize_worker, j) != 0) {
		free(j);
		return;
	}
	g.size_job = j;
	g.size_want[0] = '\0';
	if (!g.size_poll) g.size_poll = lv_timer_create(dirsize_poll_cb, DIRSIZE_POLL_MS, NULL);
}

static void dirsize_cancel(void) {
	g.size_want[0] = '\0';
	if (g.size_job) atomic_store(&g.size_job->cancel, true);
}

static void dirsize_invalidate(void) {
	g.size_gen++;
	for (size_t i = 0; i < DIRSIZE_CACHE_N; i++) g.size_cache[i].valid = false;
	dirsize_cancel();
}

static void show_dim_right(inst_t *in, const char *txt, int32_t *path_w) {
	int32_t sw = lv_text_get_width(txt, (uint32_t)strlen(txt), type_caption, 0);
	if (sw > SPACE_MAX_W) sw = SPACE_MAX_W;
	kit_label_set(in->status, txt);
	style_text(in->status, NULL, ROLE_TEXT_DIM);
	lv_obj_set_x(in->status, 480 - KIT_MARGIN - sw);
	lv_obj_set_width(in->status, sw);
	lv_obj_remove_flag(in->status, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	*path_w = PATH_W - sw - STATUS_GAP;
}

static void root_size_text(uint64_t bytes, char *out, size_t cap) {
	if (bytes >= 1000000000000ull) snprintf(out, cap, "%.2f TB", (double)bytes / 1e12);
	else if (bytes >= 1000000000ull) snprintf(out, cap, "%.2f GB", (double)bytes / 1e9);
	else snprintf(out, cap, "%.2f MB", (double)bytes / 1e6);
}

/* Files' right caption on the path bar: active copy progress (clickable, accent), else card usage at the root
 * ("used / total (pct%)") or the folder's size in subdirectories (dim). Returns the width left for in->pathline. */
static int32_t update_right(inst_t *in, bool allow_start) {
	if (!in->status) return PATH_W;
	int32_t path_w = PATH_W;
	bool spinning = false;
	if (g.status_text[0]) {
		kit_label_set(in->status, g.status_text);
		style_text(in->status, NULL, ROLE_ACCENT);
		lv_obj_set_x(in->status, 480 - KIT_MARGIN - STATUS_W);
		lv_obj_set_width(in->status, STATUS_W);
		lv_obj_add_flag(in->status, LV_OBJ_FLAG_CLICKABLE);
		lv_obj_remove_flag(in->status, LV_OBJ_FLAG_HIDDEN);
		path_w = PATH_W - STATUS_W - STATUS_GAP;
	} else if (in->loaded <= 0) {
		if (allow_start) dirsize_cancel();
		uint64_t avail = 0, total = 0;
		if (ui_card_space(&avail, &total)) {
			uint64_t used = avail >= total ? 0 : total - avail;
			unsigned pct = (unsigned)((used * 100 + total / 2) / total);
			char u[32], t[32], txt[80];
			root_size_text(used, u, sizeof u);
			root_size_text(total, t, sizeof t);
			snprintf(txt, sizeof txt, "%s / %s (%u%%)", u, t, pct);
			show_dim_right(in, txt, &path_w);
		} else {
			lv_obj_add_flag(in->status, LV_OBJ_FLAG_HIDDEN);
			lv_obj_remove_flag(in->status, LV_OBJ_FLAG_CLICKABLE);
		}
	} else {
		uint64_t bytes = 0;
		if (dirsize_cache_get(in->path, &bytes)) {
			char txt[32];
			ls_size_text(bytes, txt, sizeof txt);
			show_dim_right(in, txt, &path_w);
		} else {
			if (allow_start && ui_library()) dirsize_start(in->path);
			lv_obj_add_flag(in->status, LV_OBJ_FLAG_HIDDEN);
			lv_obj_remove_flag(in->status, LV_OBJ_FLAG_CLICKABLE);
			if (ui_library()) {
				spinning = true;
				path_w = PATH_W - SIZE_SPINNER - STATUS_GAP;
			}
		}
	}
	if (in->spinner) spinner_set(in->spinner, spinning, DIRSIZE_SPINNER_MS);
	lv_obj_set_width(in->pathline, path_w);
	return path_w;
}

static void refresh_path(inst_t *in, bool allow_start) {
	int32_t path_w = in->files ? update_right(in, allow_start) : PATH_W;
	if (in->loaded < 0) return;
	char line[3 * FOLDERPATH_MAX + 16];
	path_line(in->path, in->loaded, path_w, line, sizeof line);
	kit_label_set(in->pathline, line);
}

/* Reads the folder of a level into in. */
static void load(inst_t *in, const char *path, int level) {
	dirlist_free(in->ents, in->n);
	in->ents = NULL;
	in->n = in->ndirs = 0;
	in->loaded = level;
	if (path != in->path) snprintf(in->path, sizeof in->path, "%s", path); /* a refresh passes in->path itself */
	ssize_t n = !ui_library() ? -1
			  : in->files ? dirlist_read_ex(in->path, DIRLIST_ALL, show_hidden(), &in->ents)
						  : dirlist_read(in->path, DIRLIST_AUDIO, &in->ents);
	in->stale = n < 0;
	if (n > 0) {
		in->n = (size_t)n;
		while (in->ndirs < in->n && in->ents[in->ndirs].dir)
			in->ndirs++;
	}
	const char *slash = strrchr(in->path, '/');
	rows_header_title(in->header, level == 0 ? (in->files ? tr("Files") : tr("Folders")) : slash ? slash + 1 : in->path);
	refresh_path(in, true);
	vlist_set_count(in->list, in->n);
	if (n < 0) lv_label_set_text(in->note, tr("Can't open this folder"));
	else if (n == 0) lv_label_set_text(in->note, in->files ? tr("This folder is empty") : tr("Nothing to play here"));
	if (in->n) lv_obj_add_flag(in->note, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_remove_flag(in->note, LV_OBJ_FLAG_HIDDEN);
	vlist_scroll_to(in->list, 0);
}

static bool file_path(const inst_t *in, size_t i, char *out, size_t cap) {
	int n = snprintf(out, cap, "%s%s%s", in->path, strcmp(in->path, "/") == 0 ? "" : "/", in->ents[i].name);
	return n >= 0 && (size_t)n < cap;
}

static inst_t *inst_of(lv_obj_t *obj) {
	for (; obj; obj = lv_obj_get_parent(obj))
		for (int k = 0; k < 4; k++)
			if (obj == g.inst[k].scr.root) return &g.inst[k];
	return &g.inst[0];
}

static void on_tap(lv_event_t *e) {
	inst_t *in = lv_event_get_user_data(e);
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	if (i >= in->n) return;
	if (in->ents[i].dir) {
		char path[FOLDERPATH_MAX + 1];
		if (in->loaded + 1 >= FOLDERPATH_LEVELS || !file_path(in, i, path, sizeof path)) {
			ui_toast(tr("This folder is nested too deep"));
			return;
		}
		nav_go_state(ids[other(in) - g.inst], in->loaded + 1, path);
		return;
	}
	char buf[FOLDERPATH_MAX + 1];
	if (in->files && file_path(in, i, buf, sizeof buf) && media_kind_of(buf) == MEDIA_NONE) {
		files_hold(buf, false);
		return;
	}
	if (!ui_actions() || !ui_actions()->play) return;
	/* The folder's files in the order shown (Files: its audio files). */
	size_t nf = 0, at = 0;
	for (size_t k = in->ndirs; k < in->n; k++) {
		if (in->files && (!file_path(in, k, buf, sizeof buf) || media_kind_of(buf) == MEDIA_NONE)) continue;
		if (k == i) at = nf;
		nf++;
	}
	char **paths = malloc(nf * sizeof *paths);
	size_t made = 0;
	for (size_t k = in->ndirs; paths && k < in->n; k++) {
		if (!file_path(in, k, buf, sizeof buf)) break;
		if (in->files && media_kind_of(buf) == MEDIA_NONE) continue;
		if (!(paths[made] = strdup(buf))) break;
		made++;
	}
	if (paths && made == nf) {
		const char *slash = strrchr(in->path, '/');
		const char *name = in->loaded == 0 ? (in->files ? tr("Files") : tr("Folders")) : slash ? slash + 1 : in->path;
		char origin[600];
		origin_now(origin, sizeof origin);
		ui_actions()->play((const char *const *)paths, nf, at, -1, name, origin);
	}
	for (size_t k = 0; k < made; k++)
		free(paths[k]);
	free(paths);
}

#define COLLECT_MAX 20001 /* one more than the queue holds: queue_add refuses past it */
#define COLLECT_DEPTH FOLDERPATH_LEVELS

/* Appends the audio files under dir to *v in Folders' order (a folder's subfolders, each whole, then its files). */
static bool collect(const char *dir, int depth, char ***v, size_t *n) {
	dirent_t *ents;
	ssize_t cnt = dirlist_read(dir, DIRLIST_AUDIO, &ents);
	if (cnt < 0) return true; /* unreadable: skipped */
	bool ok = true;
	for (ssize_t k = 0; ok && k < cnt && *n < COLLECT_MAX; k++) {
		char path[FOLDERPATH_MAX + 1];
		int w = snprintf(path, sizeof path, "%s%s%s", dir, strcmp(dir, "/") == 0 ? "" : "/", ents[k].name);
		if (w < 0 || (size_t)w >= sizeof path) continue;
		if (ents[k].dir) {
			if (depth + 1 < COLLECT_DEPTH) ok = collect(path, depth + 1, v, n);
			continue;
		}
		char **nv = realloc(*v, (*n + 1) * sizeof **v);
		if (!nv) {
			ok = false;
			break;
		}
		*v = nv;
		if (!((*v)[*n] = strdup(path))) ok = false;
		else (*n)++;
	}
	dirlist_free(ents, (size_t)cnt);
	return ok;
}

/* A folder's path relative to the library root ("" for the root itself); false outside it. */
static bool rel_of(const char *abs, char *rel, size_t cap) {
	library_t *l = ui_library();
	if (!l) return false;
	if (strcmp(abs, library_root(l)) == 0) {
		rel[0] = '\0';
		return true;
	}
	return library_rel(l, abs, rel, cap);
}

/* The paths of a folder's Play next / Add to queue: the library's (no disk walk), else, for a folder not scanned
 * yet, the walk. */
static size_t gather(const char *abs, char ***paths) {
	char rel[FOLDERPATH_MAX + 1];
	*paths = NULL;
	bool known = rel_of(abs, rel, sizeof rel);
	size_t n = known ? library_track_paths_under(ui_library(), rel, paths) : 0;
	if (n == 0) {
		int depth = 0; /* the level of the folder: its parts below the root */
		for (const char *c = known ? rel : ""; *c; c++)
			if (c == rel || *c == '/') depth++;
		collect(abs, depth, paths, &n); /* what it found, even when memory ran out */
		return n;
	}
	if (n > COLLECT_MAX) { /* queue_add refuses past it */
		for (size_t k = COLLECT_MAX; k < n; k++)
			free((*paths)[k]);
		n = COLLECT_MAX;
	}
	return n;
}

static void on_long(lv_obj_t *r) {
	inst_t *in = inst_of(r);
	size_t i = vlist_index_of(r);
	char buf[FOLDERPATH_MAX + 1];
	if (i >= in->n || !ui_library() || !file_path(in, i, buf, sizeof buf)) return;
	if (in->files) {
		files_hold(buf, in->ents[i].dir);
		return;
	}
	if (!in->ents[i].dir) {
		lib_track_t t;
		if (library_track_by_path(ui_library(), buf, &t)) {
			rows_file_sheet(&t, buf);
		} else { /* not scanned yet: no title or favourite, but it still queues and deletes */
			char *p = buf;
			rows_paths_sheet(in->ents[i].name, &p, 1, true, buf);
		}
		return;
	}
	char rel[FOLDERPATH_MAX + 1];
	bool any = rel_of(buf, rel, sizeof rel) && library_track_count_under(ui_library(), rel) > 0;
	if (!any) { /* not in the library (not scanned yet?): live if its own level lists anything to play or open */
		dirent_t *ents = NULL;
		ssize_t k = dirlist_read(buf, DIRLIST_AUDIO, &ents);
		any = k > 0;
		dirlist_free(ents, k > 0 ? (size_t)k : 0);
	}
	rows_folder_sheet(in->ents[i].name, any, gather, buf); /* nothing to play under it: the queue rows are dim */
}

/* A file of Folders the library has; Files' rows have no swipe. */
static bool swiped(lv_obj_t *r, lib_track_t *out) {
	inst_t *in = inst_of(r);
	size_t i = vlist_index_of(r);
	char buf[FOLDERPATH_MAX + 1];
	return !in->files && i < in->n && !in->ents[i].dir && file_path(in, i, buf, sizeof buf) &&
		library_track_by_path(ui_library(), buf, out);
}

static const trackswipe_row_t swipes = {.track = swiped};

/* The lead chip's looks, kept in its user data so a bind changes it only when the row's kind does. */
typedef enum { LEAD_FOLDER = 1, LEAD_FILE, LEAD_PLAYING, LEAD_LIST, LEAD_IMAGE, LEAD_OTHER } lead_t;

#define CHIP_SIZE 48
#define CHIP_X 90 /* the title and the hairline start after the chip at x KIT_MARGIN */

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_numbered(NULL, parent);
	/* The number column becomes the chip: the same child 0, no number in a folder list. */
	lv_obj_delete(lv_obj_get_child(r, 0));
	lv_obj_t *chip = kit_icon_chip(r, ICON_FOLDER_SIMPLE, false);
	lv_obj_move_to_index(chip, 0);
	lv_obj_set_pos(chip, KIT_MARGIN, (KIT_ROW_H - CHIP_SIZE) / 2);
	lv_obj_set_user_data(chip, (void *)(intptr_t)LEAD_FOLDER);
	rows_text_inset(r, CHIP_X);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, ud);
	rows_on_long_press(r, on_long);
	trackswipe_row(r, &swipes);
	return r;
}

/* The chip of a folder (accent glyph on the accent chip), a file (note, dim, on surface) or the
 * playing file (level glyph in the accent on surface). Roles and glyph change only with the kind. */
static void set_lead(lv_obj_t *row, lead_t kind) {
	lv_obj_t *chip = lv_obj_get_child(row, 0);
	if ((lead_t)(intptr_t)lv_obj_get_user_data(chip) == kind) return;
	lv_obj_set_user_data(chip, (void *)(intptr_t)kind);
	lv_obj_t *glyph = lv_obj_get_child(chip, 0);
	style_bg(chip, kind == LEAD_FOLDER ? ROLE_ICON_CHIP : ROLE_SURFACE);
	style_text(glyph, kind == LEAD_PLAYING ? &icons_f24 : &icons_r28, kind == LEAD_FOLDER ? ROLE_ICON : kind == LEAD_PLAYING ? ROLE_ACCENT : ROLE_TEXT_DIM);
	const char *icon = ICON_MUSIC_NOTE_SIMPLE;
	switch (kind) {
	case LEAD_FOLDER: icon = ICON_FOLDER_SIMPLE; break;
	case LEAD_PLAYING: icon = ICON_CHART_BAR; break;
	case LEAD_LIST: icon = ICON_PLAYLIST; break;
	case LEAD_IMAGE: icon = ICON_IMAGE; break;
	case LEAD_OTHER: icon = ICON_FILE; break;
	default: break;
	}
	lv_label_set_text(glyph, icon);
}

/* True when name ends with ext, any case. */
static bool has_ext(const char *name, const char *ext) {
	size_t n = strlen(name), e = strlen(ext);
	return n > e && strcasecmp(name + n - e, ext) == 0;
}

/* A Files row: the file name (dim when hidden) and its size, a chip by kind. */
static void bind_file(inst_t *in, lv_obj_t *row, size_t i) {
	const dirent_t *d = &in->ents[i];
	role_t role = lib_skipped_name(d->name) ? ROLE_TEXT_DIM : ROLE_TEXT;
	if (d->dir) {
		set_lead(row, LEAD_FOLDER);
		rows_bind(row, NULL, d->name, role, NULL, "");
		return;
	}
	char buf[FOLDERPATH_MAX + 1], size[24];
	bool have = file_path(in, i, buf, sizeof buf);
	bool playing = have && strcmp(buf, ui_playing_path()) == 0;
	lead_t kind = LEAD_OTHER;
	if (have && media_kind_of(buf) != MEDIA_NONE) kind = LEAD_FILE;
	else if (has_ext(d->name, ".m3u") || has_ext(d->name, ".m3u8")) kind = LEAD_LIST;
	else if (has_ext(d->name, ".jpg") || has_ext(d->name, ".jpeg") || has_ext(d->name, ".png")) kind = LEAD_IMAGE;
	set_lead(row, playing ? LEAD_PLAYING : kind);
	ls_size_text(d->size > 0 ? (uint64_t)d->size : 0, size, sizeof size);
	rows_bind(row, NULL, d->name, playing ? ROLE_ACCENT : role, NULL, size);
}

static void bind_row(void *ud, lv_obj_t *row, size_t i) {
	inst_t *in = ud;
	if (i >= in->n) {
		rows_clear(row);
		return;
	}
	if (in->files) { /* folders too: a hidden one is dim */
		bind_file(in, row, i);
		return;
	}
	if (in->ents[i].dir) {
		set_lead(row, LEAD_FOLDER);
		rows_bind(row, NULL, in->ents[i].name, ROLE_TEXT, NULL, "");
		return;
	}
	char buf[FOLDERPATH_MAX + 1], dur[24] = "";
	const char *title = in->ents[i].name;
	lib_track_t t;
	bool have = file_path(in, i, buf, sizeof buf);
	if (have && ui_library() && library_track_by_path(ui_library(), buf, &t)) {
		title = t.title;
		fmt_duration(dur, sizeof dur, t.duration_ms);
	}
	bool playing = have && strcmp(buf, ui_playing_path()) == 0;
	set_lead(row, playing ? LEAD_PLAYING : LEAD_FILE);
	rows_bind(row, NULL, title, playing ? ROLE_ACCENT : ROLE_TEXT, NULL, dur);
}

/* The file the mark just left or came to: a bind reads the library for each row, and only these two change. */
static bool mark_moved(void *ud, size_t i) {
	inst_t *in = ud;
	char buf[FOLDERPATH_MAX + 1];
	return i < in->n && !in->ents[i].dir && file_path(in, i, buf, sizeof buf) &&
		   (strcmp(buf, ui_playing_path()) == 0 || strcmp(buf, ui_playing_was()) == 0);
}

static void do_show(inst_t *in, intptr_t arg, int32_t scroll_y) {
	char path[FOLDERPATH_MAX + 1];
	const char *root = ui_library() ? library_root(ui_library()) : "/";
	int level = arg >= 0 && arg < FOLDERPATH_LEVELS ? (int)arg : 0;
	snprintf(path, sizeof path, "%s", level > 0 && in->route[0] ? in->route : root);
	if (in->loaded == level && !in->stale && strcmp(in->path, path) == 0) {
		vlist_rebind(in->list);
		if (in->files) refresh_path(in, true);
	} else {
		load(in, path, level);
	}
	vlist_scroll_to(in->list, scroll_y);
}

static bool visible(const inst_t *in) {
	return !lv_obj_has_flag(in->scr.root, LV_OBJ_FLAG_HIDDEN);
}

/* The copies from..to-1 read their folder again (the visible one keeps its place). */
static void refresh_range(int from, int to) {
	for (int k = from; k < to; k++) {
		inst_t *in = &g.inst[k];
		if (in->loaded < 0) continue;
		in->stale = true; /* a copy not on top reads again when next shown */
		if (!visible(in)) continue;
		int32_t y = vlist_scroll_y(in->list);
		load(in, in->path, in->loaded);
		vlist_scroll_to(in->list, y);
	}
}

void folders_refresh(void) {
	dirsize_invalidate();
	refresh_range(0, 4); /* a move or delete shows in both pages */
}

void files_reload(void) {
	dirsize_invalidate();
	refresh_range(2, 4);
}

static void do_hide(inst_t *in) {
	if (in->spinner) spinner_set(in->spinner, false, 0);
	if (in->files && !visible(other(in))) dirsize_cancel();
}

void files_set_status(const char *text) {
	snprintf(g.status_text, sizeof g.status_text, "%s", text ? text : "");
	for (int k = 2; k < 4; k++)
		if (visible(&g.inst[k])) refresh_path(&g.inst[k], true);
}

static void on_status(lv_event_t *e) {
	(void)e;
	files_status_tapped();
}

/* One set of nav hooks per copy: they carry no user data. */
#define HOOKS(k)                                                                  \
	static void show##k(intptr_t arg, int32_t y) { do_show(&g.inst[k], arg, y); } \
	static void hide##k(void) { do_hide(&g.inst[k]); }                            \
	static int32_t scroll_y##k(void) { return vlist_scroll_y(g.inst[k].list); }   \
	static void save##k(char *out, size_t cap) { snprintf(out, cap, "%s", g.inst[k].path); } \
	static void restore##k(const char *state) {                                  \
		snprintf(g.inst[k].route, sizeof g.inst[k].route, "%s", state);            \
	}                                                                            \
	/* playing moves the accent */                                                \
	static void rebind##k(void) {                                                 \
		if (visible(&g.inst[k])) vlist_rebind_if(g.inst[k].list, mark_moved);     \
	}                                                                             \
	/* a scan makes titles and durations known; the folder is read again when     \
	 * next shown */                                                              \
	static void scanned##k(void) {                                                \
		g.inst[k].stale = true;                                                   \
		rebind##k();                                                              \
	}
HOOKS(0)
HOOKS(1)
HOOKS(2)
HOOKS(3)

static void on_view_chosen(void *ud, int choice) {
	(void)ud;
	if (choice != 0) return;
	prefs_set("files.hidden", show_hidden() ? "0" : "1");
	files_reload();
}

static void on_view(lv_event_t *e) {
	sheet_row_t row = {.kind = SHEET_ROW_CHECK, .text = tr("Show hidden files"), .checked = show_hidden()};
	sheet_pop_from(lv_event_get_current_target_obj(e));
	sheet_open_rows(tr("View"), &row, 1, on_view_chosen, NULL);
}

static void make_inst(int k, screen_id_t id, nav_screen_t scr) {
	inst_t *in = &g.inst[k];
	in->files = id == SCR_FILES || id == SCR_FILES2;
	scr.root = nav_make_root();
	in->scr = scr;
	in->loaded = -1;
	in->header = nav_header(scr.root, in->files ? tr("Files") : tr("Folders"), true);
	if (in->files) {
		nav_header_set_right(in->header, KIT_BAR_TARGET);
		sortsheet_button(in->header, 480 - KIT_BAR_TARGET, on_view, NULL);
	}
	int32_t path_y = KIT_TOPBAR_H + (PATH_H - lv_font_get_line_height(type_caption)) / 2;
	in->pathline = kit_label(scr.root, type_caption, ROLE_TEXT_DIM, PATH_W);
	lv_obj_set_pos(in->pathline, KIT_MARGIN, path_y);
	if (in->files) {
		in->status = kit_label(scr.root, type_caption, ROLE_ACCENT, STATUS_W);
		lv_obj_set_style_text_align(in->status, LV_TEXT_ALIGN_RIGHT, 0);
		lv_obj_set_pos(in->status, 480 - KIT_MARGIN - STATUS_W, path_y);
		lv_obj_add_flag(in->status, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_ext_click_area(in->status, (PATH_H - lv_font_get_line_height(type_caption)) / 2 + 8);
		lv_obj_add_event_cb(in->status, on_status, LV_EVENT_SHORT_CLICKED, NULL);
		in->spinner = spinner_create(scr.root, SIZE_SPINNER, SIZE_SPINNER_W, ROLE_TEXT_DIM);
		lv_obj_set_pos(in->spinner, 480 - KIT_MARGIN - SIZE_SPINNER, KIT_TOPBAR_H + (PATH_H - SIZE_SPINNER) / 2);
	}
	lv_obj_t *body = rows_body(scr.root); /* the list starts under the path line */
	lv_obj_set_y(body, KIT_TOPBAR_H + PATH_H);
	lv_obj_set_height(body, 800 - KIT_STATUS_H - KIT_TOPBAR_H - PATH_H); /* rows_body to the screen bottom, less the line */
	in->list = vlist_create(body, KIT_ROW_H, 0, make_row, bind_row, in);
	vlist_set_fastscroll(in->list, NULL, NULL);
	nav_header_track(in->header, vlist_scroller(in->list));
	in->note = lv_label_create(body);
	style_text(in->note, type_body, ROLE_TEXT_DIM);
	lv_obj_set_pos(in->note, 16, 24);
	lv_obj_add_flag(in->note, LV_OBJ_FLAG_HIDDEN);
	nav_register(id, &in->scr);
}

/* The route's state is the folder's path (empty: the library root). */
static bool available(intptr_t arg, const char *state) {
	(void)arg;
	struct stat st;
	return ui_library() && (!state[0] || (stat(state, &st) == 0 && S_ISDIR(st.st_mode)));
}

static nav_screen_t hooks(int k) {
#define H(k) {.show = show##k, .hide = hide##k, .scroll_y = scroll_y##k, .library_changed = scanned##k, .now_playing_changed = rebind##k, .save_state = save##k, .restore_state = restore##k, .available = available}
	static const nav_screen_t h[4] = {H(0), H(1), H(2), H(3)};
#undef H
	return h[k];
}

void folders_create(void) {
	make_inst(0, SCR_FOLDERS, hooks(0));
	make_inst(1, SCR_FOLDERS2, hooks(1));
}

void files_create(void) {
	make_inst(2, SCR_FILES, hooks(2));
	make_inst(3, SCR_FILES2, hooks(3));
}
