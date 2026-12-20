/* The book glue (book.h). The chapter list is built when a book becomes the
 * queue: files with an MP4-family or MP3 extension are opened for their marks,
 * the others are one chapter each; titles and durations come from the library.
 * A show queue's files (podcast episodes, which the library does not index) are
 * one chapter each, never opened (no marks, no decoder: a queue can be long and
 * this runs at the tap and at start-up): the title and the length from the
 * episode's row, the length then the engine's once the file loads
 * (book_track_length).
 *
 * Between position events (5 s apart with the screen off) the place is
 * followed from the clock while playing, at the speed: the sleep timer
 * (sleep.c) reads the chapter playing and its time left from it. */

#include "src/app/book.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "lvgl.h"
#include "src/app/bookmark.h"
#include "src/app/bookspeed.h"
#include "src/app/chapters.h"
#include "src/app/player.h"
#include "src/app/sleep.h"
#include "src/core/prefs.h"
#include "src/decoders/decoder.h"
#include "src/library/library.h"

#define MERGE_POLL_MS 50
#define MAX_MARKS 1024        /* marks read from one file */
#define MARKS_FIRST 32        /* room for a file's marks at the first read */

static struct {
	bool active; /* a book is the queue: ch is its list */
	chapters_t ch;
	size_t shown; /* the chapter last given to Now Playing */
	int speed;    /* as last set: book.speed (an episode: its show's) when queued */
	bool episode; /* a show queue (player_episode) */
	bool *known; /* a show queue's: each episode's length is the file's (book_track_length), not only its row's */
	int64_t show; /* its show, whose speed it plays at; 0 for a book or a show not found */
	int applied;  /* as last sent to the engine */
	bookspeed_merge_t merge;
	lv_timer_t *merge_timer;
	/* The place last read (player_place), when, and whether it was playing. */
	size_t place_file;
	uint64_t place_ms, place_at;
	bool place_playing;
	/* The book's bookmarks, in book order: the queue's key and each one's place. */
	char key[512];
	struct bookmark {
		int64_t id;
		size_t file;
		uint64_t ms;
		int64_t added;
	} *bm;
	size_t n_bm;
} b = {.speed = 100, .applied = 100};

static uint64_t mono_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

/* ---- the place ------------------------------------------------------------ */

/* The place now: the player's, carried on by the clock while playing when
 * no event has moved it since it was last read. */
static bool place_now(size_t *file, uint64_t *ms) {
	size_t f;
	uint64_t m, now = mono_ms();
	if (!player_place(&f, &m)) return false;
	if (f == b.place_file && m == b.place_ms && b.place_playing) {
		m += (now - b.place_at) * (uint64_t)b.applied / 100;
	} else {
		b.place_file = f;
		b.place_ms = m;
		b.place_at = now;
		b.place_playing = player_playing();
	}
	*file = f;
	*ms = m;
	return true;
}

/* Reads the place afresh (an event just moved it). */
static void place_reset(void) {
	b.place_playing = false;
	size_t f;
	uint64_t m;
	if (player_place(&f, &m)) {
		b.place_file = f;
		b.place_ms = m;
		b.place_at = mono_ms();
		b.place_playing = player_playing();
	}
}

/* The chapter at the place, its heard and left (UINT64_MAX: its length is
 * not known). */
static size_t chapter_at(size_t file, uint64_t ms, uint64_t *heard, uint64_t *left) {
	size_t i = chapters_at(&b.ch, file, ms);
	const chapter_t *c = &b.ch.ch[i];
	uint64_t at = chapters_book_ms(&b.ch, file, ms);
	uint64_t h = at > c->book_ms ? at - c->book_ms : 0;
	if (heard) *heard = h;
	if (left) *left = c->dur_ms == 0 ? UINT64_MAX : c->dur_ms > h ? c->dur_ms - h : 0;
	return i;
}

/* ---- the speed ------------------------------------------------------------ */

static void send_speed(int x100) {
	b.applied = x100;
	player_send_speed(x100);
}

static void merge_due(lv_timer_t *t) {
	(void)t;
	int x100;
	if (bookspeed_due(&b.merge, mono_ms(), &x100)) send_speed(x100);
	if (!b.merge.have_pending) {
		lv_timer_delete(b.merge_timer);
		b.merge_timer = NULL;
	}
}

static void merge_stop(void) {
	b.merge.have_pending = false;
	if (b.merge_timer) {
		lv_timer_delete(b.merge_timer);
		b.merge_timer = NULL;
	}
}

/* ---- building the list ---------------------------------------------------- */

static bool has_marks_ext(const char *path) {
	const char *dot = strrchr(path, '.');
	return dot && (strcasecmp(dot, ".m4b") == 0 || strcasecmp(dot, ".m4a") == 0 || strcasecmp(dot, ".mp4") == 0 ||
				 strcasecmp(dot, ".mp3") == 0);
}

/* A file's marks, read into mark_ms and mark_title (malloc'd; freed by the
 * caller); f->n_marks 0 when it has none or cannot be read. A length not
 * known yet (f->dur_ms 0) is the decoder's, when it knows it. The marks are
 * read once (an MP3's ID3 tag walked once, its CHAP frames alone), again only
 * when there are more than MARKS_FIRST. */
static void read_marks(const char *path, chapter_file_t *f, uint64_t **mark_ms, char (**mark_title)[CHAPTER_TITLE]) {
	*mark_ms = NULL;
	*mark_title = NULL;
	bool marks = has_marks_ext(path);
	if (!marks && f->dur_ms) return;
	audio_format_t fmt;
	decoder_t *d = decoder_open(path, &fmt, NULL, 0);
	if (!d) return;
	if (!f->dur_ms && fmt.rate) f->dur_ms = (fmt.total_frames * 1000 + fmt.rate / 2) / fmt.rate;
	size_t n = 0, cap = marks && fmt.rate ? MARKS_FIRST : 0;
	uint64_t *ms = cap ? malloc(cap * sizeof *ms) : NULL;
	char(*titles)[CHAPTER_TITLE] = cap ? malloc(cap * sizeof *titles) : NULL;
	if (ms && titles) {
		n = decoder_chapters(d, ms, titles, cap);
		if (n > cap) { /* more than the room: all of them, up to MAX_MARKS */
			cap = n < MAX_MARKS ? n : MAX_MARKS;
			uint64_t *more_ms = realloc(ms, cap * sizeof *ms);
			if (more_ms) ms = more_ms;
			char(*more_titles)[CHAPTER_TITLE] = realloc(titles, cap * sizeof *titles);
			if (more_titles) titles = more_titles;
			n = more_ms && more_titles ? decoder_chapters(d, ms, titles, cap) : 0;
			if (n > cap) n = cap;
		}
	}
	if (n) {
		for (size_t k = 0; k < n; k++) ms[k] = (ms[k] * 1000 + fmt.rate / 2) / fmt.rate;
		f->n_marks = n;
		f->mark_ms = *mark_ms = ms;
		f->mark_title = (const char(*)[CHAPTER_TITLE])(*mark_title = titles);
	} else {
		free(ms);
		free(titles);
	}
	decoder_close(d);
}

/* Whether chapter c's length is its file's: a show queue's is its row's until the file loads, and a place past it can
 * be good. */
static bool length_known(size_t c) {
	return !b.episode || (b.known && c < b.ch.n && b.known[c]);
}

/* A show queue's files are its episodes (player_episode_queued: the title and the length). */
static void build(void) {
	const char *const *paths;
	size_t n;
	player_book_paths(&paths, &n);
	library_t *lib = ui_library();
	chapter_file_t *files = calloc(n ? n : 1, sizeof *files);
	char(*fallback)[512] = calloc(n ? n : 1, sizeof *fallback); /* chapters.c cuts it to fit */
	uint64_t **ms = calloc(n ? n : 1, sizeof *ms);
	char(**titles)[CHAPTER_TITLE] = calloc(n ? n : 1, sizeof *titles);
	ud_episode_t *ep = b.episode ? malloc(sizeof *ep) : NULL;
	if (files && fallback && ms && titles && (ep || !b.episode)) {
		for (size_t i = 0; i < n; i++) {
			lib_track_t t;
			bool row = ep && player_episode_queued(paths[i], ep);
			if (!b.episode && lib && library_track_by_path(lib, paths[i], &t)) {
				files[i].dur_ms = t.duration_ms;
				snprintf(fallback[i], sizeof fallback[i], "%s", t.title);
			}
			if (row) {
				snprintf(fallback[i], sizeof fallback[i], "%s", ep->title);
				files[i].dur_ms = ep->duration_ms;
			}
			if (!fallback[i][0]) { /* the file's name without its extension */
				const char *s = strrchr(paths[i], '/');
				s = s ? s + 1 : paths[i];
				const char *dot = strrchr(s, '.');
				int len = dot && dot > s ? (int)(dot - s) : (int)strlen(s);
				snprintf(fallback[i], sizeof fallback[i], "%.*s", len, s);
			}
			files[i].fallback = fallback[i];
			if (!b.episode) read_marks(paths[i], &files[i], &ms[i], &titles[i]);
		}
		if (!chapters_build(&b.ch, files, n)) fprintf(stderr, "r1player: book: no memory for the chapters\n");
		for (size_t i = 0; i < n; i++) {
			free(ms[i]);
			free(titles[i]);
		}
	} else {
		fprintf(stderr, "r1player: book: no memory for the chapters\n");
	}
	free(files);
	free(fallback);
	free(ms);
	free(titles);
	free(ep);
	b.known = b.episode && b.ch.n ? calloc(b.ch.n, sizeof *b.known) : NULL;
	printf("book: %zu chapters\n", b.ch.n);
	fflush(stdout);
}

/* ---- the bookmarks -------------------------------------------------------- */

static int bookmark_cmp(const void *x, const void *y) {
	const struct bookmark *p = x, *q = y;
	int c = bookmark_place_cmp(p->file, p->ms, q->file, q->ms);
	return c ? c : p->id < q->id ? -1 : p->id > q->id;
}

static void bookmarks_sort(void) {
	if (b.n_bm > 1) qsort(b.bm, b.n_bm, sizeof *b.bm, bookmark_cmp);
}

/* Appends one bookmark; false when out of memory. */
static bool bookmarks_append(int64_t id, size_t file, uint64_t ms, int64_t added) {
	struct bookmark *more = realloc(b.bm, (b.n_bm + 1) * sizeof *more);
	if (!more) return false;
	b.bm = more;
	b.bm[b.n_bm++] = (struct bookmark){id, file, ms, added};
	return true;
}

/* The index of the book's file that a bookmark's file names (an episode's are "", its file: the one playing); SIZE_MAX
 * when none. */
static size_t bookmark_file(const char *file) {
	const char *const *paths;
	size_t n;
	player_book_paths(&paths, &n);
	library_t *lib = ui_library();
	size_t playing;
	uint64_t ms;
	if (b.episode) return n && !file[0] && player_place(&playing, &ms) ? playing : SIZE_MAX;
	for (size_t i = 0; lib && i < n; i++) {
		char rel[512];
		if (library_rel(lib, paths[i], rel, sizeof rel) && strcmp(rel, file) == 0) return i;
	}
	return SIZE_MAX;
}

static void bookmark_row(void *ctx, const ud_bookmark_t *row) {
	(void)ctx;
	size_t file = bookmark_file(row->file);
	if (file != SIZE_MAX && !bookmarks_append(row->id, file, row->pos_ms, row->added))
		fprintf(stderr, "r1player: book: no memory for a bookmark\n");
}

/* Reads the queue's bookmarks (rows of files no longer in the book are skipped, and stay in user.db); an episode's
 * while the key's row is the playing file's. */
static void bookmarks_load(void) {
	userdata_t *ud = ui_userdata();
	snprintf(b.key, sizeof b.key, "%s", player_book_key());
	ud_episode_t *ep = b.episode ? malloc(sizeof *ep) : NULL;
	bool stranger = b.episode && (!ep || !player_episode_row(ep));
	free(ep);
	if (stranger) return;
	if (ud && !userdata_bookmark_each(ud, b.key, bookmark_row, NULL))
		fprintf(stderr, "r1player: cannot read the bookmarks\n");
	bookmarks_sort();
}

static void bookmarks_free(void) {
	free(b.bm);
	b.bm = NULL;
	b.n_bm = 0;
}

/* ---- player.c's calls ----------------------------------------------------- */

/* A show's speed (shows.speed) when it is one of the book speeds; 0 (the book default) or any other is not. */
static bool is_book_speed(int x100) {
	return x100 >= BOOKSPEED_MIN && x100 <= BOOKSPEED_MAX && x100 % BOOKSPEED_STEP == 0;
}

void book_queued(void) {
	if (b.active) book_left();
	b.active = true;
	/* A show queue: its episode's row for the show's speed (none when the row is gone or another file's). */
	userdata_t *ud = ui_userdata();
	int64_t id = player_episode();
	ud_episode_t *ep = id && ud ? malloc(sizeof *ep) : NULL;
	if (ep && !player_episode_row(ep)) {
		free(ep);
		ep = NULL;
	}
	ud_show_t *show = ep ? malloc(sizeof *show) : NULL;
	b.episode = id != 0;
	b.show = ep ? ep->show : 0;
	int speed = show && userdata_show_get(ud, b.show, show) ? show->speed : 0;
	free(show);
	free(ep);
	build();
	bookmarks_load();
	b.shown = 0;
	place_reset();
	b.speed = is_book_speed(speed) ? speed : bookspeed_parse(prefs_get("book.speed", ""));
	b.merge = (bookspeed_merge_t){0};
	if (b.applied != b.speed) send_speed(b.speed);
}

/* The speed of show (its shows.speed when one of the book speeds, else book.speed). */
static int show_speed(int64_t show) {
	userdata_t *ud = ui_userdata();
	ud_show_t *sh = show && ud ? malloc(sizeof *sh) : NULL;
	int speed = sh && userdata_show_get(ud, show, sh) ? sh->speed : 0;
	free(sh);
	return is_book_speed(speed) ? speed : bookspeed_parse(prefs_get("book.speed", ""));
}

void book_episode_changed(void) {
	if (!b.active) return;
	ud_episode_t *ep = b.episode ? malloc(sizeof *ep) : NULL;
	if (ep && player_episode_row(ep) && ep->show != b.show) { /* another show's episode (a mixed queue): its speed */
		b.show = ep->show;
		b.speed = show_speed(b.show);
		b.merge = (bookspeed_merge_t){0};
		if (b.applied != b.speed) send_speed(b.speed);
	}
	free(ep);
	bookmarks_free();
	bookmarks_load();
	place_reset();
}

void book_files_added(void) {
	if (!b.active || !b.episode) return;
	size_t had = b.ch.n;
	bool *known = b.known;
	b.known = NULL;
	chapters_free(&b.ch);
	build(); /* every file's chapter again, the new ones' from their rows */
	for (size_t i = 0; known && b.known && i < had && i < b.ch.n; i++) b.known[i] = known[i];
	free(known);
	place_reset();
}

void book_track_length(size_t file, uint64_t ms) {
	/* (One chapter a file: chapter file is file.) */
	if (!b.active || !b.episode || !ms || file >= b.ch.n || b.ch.ch[file].file != file) return;
	if (b.known) b.known[file] = true;
	if (b.ch.ch[file].dur_ms == ms) return;
	b.ch.ch[file].dur_ms = ms;
	uint64_t at = 0;
	for (size_t i = 0; i < b.ch.n; i++) {
		b.ch.ch[i].book_ms = at;
		at += b.ch.ch[i].dur_ms;
	}
	b.ch.total_ms = at;
}

void book_left(void) {
	if (!b.active) return;
	sleep_book_left();
	merge_stop();
	chapters_free(&b.ch);
	free(b.known);
	b.known = NULL;
	bookmarks_free();
	b.active = false;
	b.episode = false;
	b.show = 0;
	if (b.applied != 100) send_speed(100);
}

void book_shutdown(void) {
	sleep_shutdown();
}

void book_position(void) {
	if (!b.active) return;
	place_reset();
	size_t file;
	uint64_t ms;
	if (b.ch.n && player_place(&file, &ms) && chapters_at(&b.ch, file, ms) != b.shown) player_refresh();
}

bool book_place_now(size_t *file, uint64_t *ms) {
	return b.active && place_now(file, ms);
}

void book_now_playing(ui_np_t *np) {
	if (!b.active) return;
	np->speed_x100 = b.speed;
	np->sleeping = sleep_on();
	size_t file;
	uint64_t ms;
	if (!b.ch.n || !player_place(&file, &ms)) return;
	uint64_t heard;
	size_t i = chapter_at(file, ms, &heard, NULL);
	b.shown = i;
	np->chapter = i;
	np->chapters = b.ch.n;
	np->chapter_title = b.ch.ch[i].title;
	np->chapter_ms = heard;
	np->chapter_dur_ms = b.ch.ch[i].dur_ms;
	np->book_left_ms = chapters_left_ms(&b.ch, file, ms, b.speed);
}

/* ---- the UI's actions ----------------------------------------------------- */

/* The sleep timer's chapter of a place: a show queue's is its episode's position in the play order (the queue can be
 * reordered: the next one played is always after), a book's its chapter. */
static size_t sleep_chapter(size_t file, uint64_t ms) {
	return b.episode ? player_play_pos(file) : chapters_at(&b.ch, file, ms);
}

/* A move there; an end-of-chapter timer follows it to its chapter. */
static void move_to(book_place_t p) {
	if (!player_goto(p.file, p.ms)) return;
	place_reset();
	player_refresh();
	sleep_book_moved(sleep_chapter(p.file, p.ms));
}

/* The place a move goes from: the one heard, or the end a book played to, which Now Playing still shows. */
static bool move_from(size_t *file, uint64_t *ms) {
	return player_book_end(file, ms) || place_now(file, ms);
}

void book_skip(int delta_ms) {
	size_t file;
	uint64_t ms;
	if (!b.active || !b.ch.n || (delta_ms > 0 && player_book_end(&file, &ms)) || !move_from(&file, &ms)) return;
	if (!b.episode) {
		move_to(chapters_skip(&b.ch, file, ms, delta_ms));
		return;
	}
	/* Within the episode playing: past its end, its end (it plays out, and the next one starts). */
	size_t c = chapters_at(&b.ch, file, ms);
	uint64_t dur = b.ch.ch[c].dur_ms;
	uint64_t to = delta_ms < 0 && ms < (uint64_t)-(int64_t)delta_ms ? 0 : ms + (uint64_t)(int64_t)delta_ms;
	if (dur && length_known(c) && to > dur) to = dur;
	move_to((book_place_t){file, to});
}

void book_chapter(int dir) {
	size_t file;
	uint64_t ms;
	if (!b.active || !b.ch.n || !move_from(&file, &ms)) return;
	book_place_t p;
	if (dir < 0) move_to(chapters_prev(&b.ch, file, ms));
	else if (chapters_next(&b.ch, file, ms, &p)) move_to(p);
}

void book_goto_chapter(size_t i) {
	if (!b.active || i >= b.ch.n) return;
	move_to((book_place_t){b.ch.ch[i].file, b.ch.ch[i].file_ms});
}

/* A place's offset into its chapter, and the chapter, after bookmark_clamp_ms. */
static uint64_t bookmark_in_chapter(size_t file, uint64_t ms, size_t *chapter, uint64_t *clamped) {
	size_t c = chapters_at(&b.ch, file, ms);
	const chapter_t *ch = &b.ch.ch[c];
	uint64_t at = bookmark_clamp_ms(ms, ch->file_ms, length_known(c) ? ch->dur_ms : 0);
	if (chapter) *chapter = c;
	if (clamped) *clamped = at;
	return at - ch->file_ms;
}

ui_bookmark_result_t book_bookmark_add(uint64_t *chapter_ms) {
	size_t file;
	uint64_t ms;
	userdata_t *ud = ui_userdata();
	if (!b.active || !b.ch.n || !ud || player_played_out() || !place_now(&file, &ms)) return UI_BOOKMARK_FAILED;
	if (b.episode) { /* the key's row is the playing file's (not the one before's, as bookmarks_load) */
		ud_episode_t *ep = malloc(sizeof *ep);
		bool ok = ep && player_episode_row(ep);
		free(ep);
		if (!ok) return UI_BOOKMARK_FAILED;
	}
	for (size_t i = 0; i < b.n_bm; i++)
		if (bookmark_near(b.bm[i].file, b.bm[i].ms, file, ms)) return UI_BOOKMARK_NEAR;
	/* An episode's one file is stored as ""; a book's as its path relative to the root. */
	char rel[512] = "";
	const char *const *paths;
	size_t n;
	player_book_paths(&paths, &n);
	if (!b.episode && (file >= n || !library_rel(ui_library(), paths[file], rel, sizeof rel))) return UI_BOOKMARK_FAILED;
	int64_t now = (int64_t)time(NULL);
	if (!userdata_bookmark_add(ud, b.key, rel, ms, now)) return UI_BOOKMARK_FAILED;
	/* The row's id is the database's: the list is read again. */
	bookmarks_free();
	bookmarks_load();
	if (chapter_ms) *chapter_ms = bookmark_in_chapter(file, ms, NULL, NULL);
	return UI_BOOKMARK_SAVED;
}

size_t book_bookmark_count(void) {
	return b.active ? b.n_bm : 0;
}

bool book_bookmark_get(size_t i, ui_bookmark_t *out) {
	if (!b.active || !b.ch.n || i >= b.n_bm) return false;
	size_t c;
	out->chapter_ms = bookmark_in_chapter(b.bm[i].file, b.bm[i].ms, &c, NULL);
	out->chapter = c;
	out->added = b.bm[i].added;
	snprintf(out->title, sizeof out->title, "%s", b.ch.ch[c].title);
	return true;
}

void book_bookmark_goto(size_t i) {
	if (!b.active || !b.ch.n || i >= b.n_bm) return;
	uint64_t at;
	bookmark_in_chapter(b.bm[i].file, b.bm[i].ms, NULL, &at);
	move_to((book_place_t){b.bm[i].file, at});
}

bool book_bookmark_delete(size_t i) {
	userdata_t *ud = ui_userdata();
	if (!b.active || i >= b.n_bm || !ud || !userdata_bookmark_delete(ud, b.bm[i].id)) return false;
	memmove(&b.bm[i], &b.bm[i + 1], (b.n_bm - i - 1) * sizeof *b.bm);
	b.n_bm--;
	return true;
}

size_t book_chapter_count(void) {
	return b.active ? b.ch.n : 0;
}

bool book_chapter_get(size_t i, ui_chapter_t *out) {
	if (!b.active || i >= b.ch.n) return false;
	const chapter_t *c = &b.ch.ch[i];
	snprintf(out->title, sizeof out->title, "%s", c->title);
	out->dur_ms = c->dur_ms;
	out->book_ms = c->book_ms;
	out->file_ms = c->file_ms;
	return true;
}

/* The loaded episode's show, while its row still names the queued file; 0 when not (the row gone, or another
 * episode's now: an old user.db uses ids again). */
static int64_t queued_show(void) {
	ud_episode_t *ep = b.show ? malloc(sizeof *ep) : NULL;
	int64_t show = ep && player_episode_row(ep) && ep->show == b.show ? b.show : 0;
	free(ep);
	return show;
}

void book_set_speed(int x100, bool save) {
	int v = x100 < BOOKSPEED_MIN ? BOOKSPEED_MIN : x100 > BOOKSPEED_MAX ? BOOKSPEED_MAX : x100;
	v -= v % BOOKSPEED_STEP;
	b.speed = v;
	if (b.active) {
		if (bookspeed_offer(&b.merge, v, mono_ms())) {
			send_speed(v);
		} else if (!b.merge_timer) {
			b.merge_timer = lv_timer_create(merge_due, MERGE_POLL_MS, NULL);
			if (!b.merge_timer) { /* no timer: now, unmerged */
				b.merge.have_pending = false;
				send_speed(v);
			}
		}
	}
	if (save && b.episode) { /* an episode's is its show's; none found (its row gone or another file's): not saved */
		userdata_t *ud = ui_userdata();
		int64_t show = queued_show();
		if (show && (!ud || !userdata_show_set_speed(ud, show, v)))
			fprintf(stderr, "r1player: cannot save the show's speed\n");
	} else if (save) {
		char text[8];
		snprintf(text, sizeof text, "%d", v);
		prefs_set("book.speed", text);
	}
	player_refresh();
}

int book_speed(void) {
	return b.speed;
}

bool book_active(void) {
	return b.active;
}

bool book_sleep_place(size_t *chapter, uint64_t *left_ms) {
	size_t file;
	uint64_t ms;
	if (!b.active || !b.ch.n || !place_now(&file, &ms)) return false;
	chapter_at(file, ms, NULL, left_ms);
	*chapter = sleep_chapter(file, ms);
	return true;
}
