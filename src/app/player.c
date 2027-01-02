/* The player glue: the queue, the engine, the saved state and books, the keys
 * and the UI's actions. Everything runs on the UI thread. */

#include <errno.h>
#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__)
#include <malloc.h>
#endif
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "lvgl.h"
#include "src/app/ambient.h"
#include "src/app/book.h"
#include "src/app/bookmark.h"
#include "src/app/bookspeed.h"
#include "src/app/bt.h"
#include "src/app/btdac.h"
#include "src/app/clock.h"
#include "src/core/lang.h"
#include "src/core/zones.h"
#include "src/app/duties.h"
#include "src/app/eqstore.h"
#include "src/app/filemove.h"
#include "src/app/fileop.h"
#include "src/app/folder.h"
#include "src/app/lastfm.h"
#include "src/app/night.h"
#include "src/app/player.h"
#include "src/app/listen.h"
#include "src/app/playcount.h"
#include "src/app/playpoint.h"
#include "src/app/sleep.h"
#include "src/app/sound.h"
#include "src/app/lsend.h"
#include "src/app/podcasts.h"
#include "src/app/podlogic.h"
#include "src/app/radio.h"
#include "src/app/recapsound.h"
#include "src/app/spotify.h"
#include "src/app/spstream.h"
#include "src/app/state.h"
#include "src/app/system.h"
#include "src/app/update.h"
#include "src/app/usbdac.h"
#include "src/app/wifi.h"
#include "src/core/fsutil.h"
#include "src/core/loop.h"
#include "src/core/prefs.h"
#include "src/core/utf8.h"
#include "src/core/volstep.h"
#include "src/device/volume.h"
#include "src/engine/engine.h"
#include "src/engine/output.h"
#include "src/engine/output_router.h"
#include "src/library/fname.h"
#include "src/library/text.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/scr_folders.h"
#include "src/ui/nplogic.h"
#include "src/ui/things.h"
#include "src/ui/ui.h"
#include "src/ui/uiidle.h"

#define START_VOLUME 20
#define POSITION_SAVE_MS 30000 /* spec 5: position written every 30 s while playing */
#define VOLUME_SAVE_MS 2000 /* quiet time after the last key press before saving */
/* A close no longer pops (output_alsa.c), but a play soon after stays quicker with
 * the PCM kept open; stock hiby_player waits 30 s too (CloseDelay 30). */
#define PAUSE_CLOSE_MS 30000
#define POSITION_FAST_MS 500 /* EV_POSITION while Now Playing is open */
#define PREV_RESTART_MS 3000 /* as the engine's (do_prev) */
#define EPISODE_END_MS 1000 /* a paused episode this near its end is at it, for Next (next_skips) */
#define POSITION_SLOW_MS 5000 /* otherwise: enough for the 30 s position save */
#define SEEK_NEAR_MS 500 /* an EV_POSITION up to this short of a seek's place is from after it */
#define DELETING_TOAST_MS 500 /* a delete still running after this says so */
#define SAVE_SOON_MS 1000 /* quiet time after a track change or a queue edit before saving */
/* The 30 s save and the minute's listening time wait for the UI to be still this long (no finger down, nothing
 * moving), but never longer than STILL_MAX_MS: a write mid-gesture is a stalled frame. */
#define STILL_MS 500
#define STILL_MAX_MS 10000
#define QUEUE_MAX 20000 /* tracks the queue takes from Play next / Add to queue: a full play (LIB_QUEUE_PLAY_MAX) leaves room */
#define SHOW_QUEUE_MAX 300 /* episodes a show queue takes: as many as a feed keeps (podcasts.c) */
#define EP_END_MS 10000     /* an episode the engine moved on from within this of its end played out */

typedef struct {
	char folder[512]; /* the queue's label: where it came from */
	char origin[600]; /* the page it came from, opaque to the player; "" for none */
	char **paths; /* the queue; owned (folder_free) unless borrowed from app.loaded */
	bool paths_owned;
	uint64_t paths_gen; /* counts the arrays paths has been: its strings live as long as their array (queue_key) */
	size_t n;
	library_t *lib; /* NULL: no card */
	userdata_t *ud; /* user.db; NULL without a card (or when none can be made) */
	engine_t *engine;
	loop_t *loop;
	int volume;

	/* What state_save writes: the queue is only "active" once the engine has
	 * been given it (engine_play / engine_restore). */
	const char *state_dir;
	bool queued; /* the live queue fields below are authoritative */
	bool sp_stopping; /* CMD_STOP sent for songs the service won't play: what else fails before its EV_STATE is not said */
	bool restoring; /* engine_restore sent, no track loaded yet: keep the loaded state */
	app_state_t loaded; /* what was read at start-up; owns the paths */
	playcount_t pc; /* when the current track counts as played */
	bool play_log_failed; /* a failed play record was logged */
	listen_t listen; /* real playing time, not yet in user.db */
	bool listen_log_failed; /* a failed listening record was logged */
	playpoint_t pt; /* the track and position to save, and what Play does when stopped */
	int repeat; /* a repeat_t: the person's (a queue of stations has the engine's repeat all) */
	int engine_repeat; /* the repeat_t the engine has */
	bool open_pending; /* a play/restore request awaits its first EV_TRACK (or a stop or pause) */
	/* A streamed track asked for whose EV_TRACK has not come (its open takes a second or two), -1 for none: what the
	 * UI shows as loaded meanwhile (shown_track), so that its title, cover and place change at the press. */
	long coming;
	uint64_t heard_at; /* when pt.pos_ms was told (heard_ms) */
	int heard_speed;   /* the speed then heard, x100 (engine_event_t's; 0: none told yet) */
	ui_start_t start; /* a streamed track asked for and not heard yet (player_set_start) */
	bool start_pausing; /* start_hold's CMD_PAUSE is not answered yet */
	bool resume_pending; /* a Play from PAUSED was sent and its EV_STATE has not come */
	/* A CMD_RESUME behind a restore was sent and PLAYING (or a stop) has not
	 * come: the restore's own PAUSED comes first. */
	bool resume_queued;
	struct timespec open_t0; /* when that request was made (CLOCK_MONOTONIC) */
	bool save_due; /* an event this wake asks for a save now */
	lv_timer_t *save_timer; /* save_soon's, while one is pending */
	uint32_t saved_key; /* state_queue_key of the state file; 0: unknown (the last state_save failed) */
	lv_timer_t *volume_timer;
	lv_timer_t *position_timer; /* runs while PLAYING */

	/* The engine's queue as the app sees it: its track indices index paths.
	 * Every order-changing request the engine accepts (play, restore,
	 * shuffle, move, remove) counts in q_sent and is applied here at once,
	 * the same pq_* call the engine makes, so the UI sees it without
	 * waiting; the EV_QUEUE whose seq equals q_sent brings the engine's own
	 * copy, which replaces this one (it settles what the app could not know:
	 * the seed a play shuffles with, an edit that raced a track change).
	 * Saved compacted (state_from_queue). */
	playqueue_t q;
	uint64_t q_sent;
	/* q's order is a guess (a shuffled play: the engine picks the seed)
	 * until the EV_QUEUE that answers it: positions in it may name other
	 * tracks in the engine's, so no jump, move or remove is sent, and the
	 * order is not saved. */
	bool q_guessed;

	engine_state_t state;
	long current; /* index into paths, -1 when nothing is loaded */

	/* The queue is the book with this key (lib_book_t.key), "" for any other
	 * queue. Its place goes to user.db at the state file's save moments, but
	 * once played or deliberately repositioned since it was queued or restored (book_played):
	 * a book restored at start-up, or one that has played to its end, is not
	 * rewritten by the saves that follow. */
	char book[512];
	bool book_played;
	bool book_ended; /* played to its end: the next save marks it finished */
	/* A mark (act_book_mark) paused the book behind a resume not yet
	 * answered: that resume's PLAYING is not the book playing again (no
	 * book_played), until a state that leaves no resume on its way. */
	bool mark_guard;
	/* A podcast episode plays in a show queue (its show's later downloads, pod_queue_build) keyed "pod:<id>" of the
	 * episode playing (episode_of): the key follows it at each track change (episode_leave, episode_follow), and
	 * its place and paused_at are its episodes row's. ep and ep_show: the key's row, as read when it became the
	 * key (ep.id 0: none), and the show's. ep_at: the index in paths of the key's file, the one playing (set when
	 * the queue is made or restored, and at each EV_TRACK). ep_move_seq: the move sequence of the latest
	 * CMD_NEXT/CMD_PREV/CMD_JUMP sent in a show queue whose EV_TRACK has not yet caught up (0 when settled):
	 * the episode left had its place saved at the send, where one the engine moved on from by itself played out.
	 * qeps: the rows of the queue's files as read when it was made, for their titles (player_episode_queued). */
	ud_episode_t ep;
	ud_show_t ep_show;
	bool ep_stranger; /* the key's row was found to be another file's (logged once a queue) */
	size_t ep_at;
	uint64_t ep_move_seq; /* nonzero while a show-queue move command is unacknowledged */
	bool ep_unheard; /* the sleep timer's end of an episode put the next one back unheard: no rewind for its pause */
	bool ep_fresh; /* the queue moved on by itself to the episode playing, and no event has come since */
	uint64_t ep_start_ms; /* where episode_follow started the episode playing (its place, or 0) */
	ud_episode_t *qeps;
	size_t n_qeps;
	long track_index; /* the track of the last EV_TRACK, -1 for none */
	uint64_t track_ms; /* its duration, 0 when not known */
	out_format_t track_fmt; /* and how it plays (ui_np_t) */
	uint8_t track_factor;
	bool track_bit_perfect;
	uint8_t track_depth_bits; /* EV_TRACK's depth_bits: a deeper source dithered to this container */
	float track_gain_db;
	bool track_dsd; /* and its source is DSD (as DoP when track_fmt.dop) */
	int dsd_gain;   /* R1_DSD_GAIN: dB, 0 to -12, while a DSD track plays (D13) */
	/* When playback last left PLAYING (wall-clock seconds), 0 while playing;
	 * for a book restored at start-up, its stored paused_at until it plays. */
	int64_t paused_at;
	bool quitting; /* the last save: a book playing counts as stopped there */
	uint64_t rewind_next_ms; /* the next resume of the book rewinds at least this (player_rewind_next) */
	/* A seek sent (player_goto, act_seek) to seek_ms in track seek_index: an
	 * EV_STATE for that track (a pause in flight, ms = the place heard) does
	 * not take the place back, until an EV_TRACK or EV_POSITION for it. */
	bool seek_pending;
	long seek_index;
	uint64_t seek_ms;

	/* Start-up only: the output, the router in front of the DAC and
	 * Bluetooth (destroyed at shutdown), and the saved queue to restore
	 * (player_load_state), at the place player_attach chose. bt_out is the
	 * Bluetooth output; bt_real: it is output_bt (on the host with btstack's
	 * fake, a second DAC output stands in for it). */
	output_t *out, *bt_out;
	bool bt_real;
	bool on_bt; /* the router's target */
	bool restore;
	size_t restore_index;
	uint64_t restore_ms;

	/* What standby is told (player_set_listener): the state last reported. */
	void (*listener)(sb_play_t play, bool transport, void *ud);
	void *listener_ud;
	int reported; /* an sb_play_t, or -1 before the first report */
} app_t;

static app_t app;

static const char *base_name(const char *path) {
	const char *s = strrchr(path, '/');
	return s ? s + 1 : path;
}

/* ---- playback for standby ---------------------------------------------------- */

/* The person's start of a station is under way: radio-play connects or reconnects, and the engine stays paused until
 * its stream is ready. It counts as loading. */
static bool station_starting(void) {
	return app.state != ENGINE_PLAYING && radio_running() && radio_path(player_loaded_path());
}

/* A streamed track waits for its connection to come back (spotify.c's ride), the engine paused: loading too. */
static bool stream_waiting(void) {
	return app.state == ENGINE_PAUSED && app.start == UI_START_LOADING;
}

/* The engine has no loading state: a request on its way counts as one (a station starting too), so
 * that standby neither suspends under it nor lets an unplug miss it. */
static sb_play_t current_play(void) {
	if (app.open_pending || app.restoring || app.resume_pending || station_starting() || stream_waiting()) return SB_PLAY_LOADING;
	if (app.state == ENGINE_PLAYING) return SB_PLAY_PLAYING;
	return app.state == ENGINE_PAUSED ? SB_PLAY_PAUSED : SB_PLAY_STOPPED;
}

/* Tells the listener the state when it changed, or always for a transport. */
static void report(bool transport) {
	sb_play_t p = current_play();
	if (!transport && (int)p == app.reported) return;
	app.reported = (int)p;
	if (app.listener) app.listener(p, transport, app.listener_ud);
}

/* ---- a streamed track's start ------------------------------------------------ */

void player_set_start(ui_start_t s) {
	app.start = s;
	ui_play_start(s);
}

ui_start_t player_start(void) {
	return app.start;
}

/* The engine was sent to play path. A streamed one (Spotify, TIDAL) is opened over the network first: the play buttons
 * say so until its EV_TRACK (start_event). A station's start is radio.c's to tell. */
static void start_asked(const char *path) {
	player_set_start(spotify_path(path) ? UI_START_LOADING : UI_START_NONE);
}

/* Paused on its way: the pause waits in the engine behind the open, the buttons show it now. With nothing on its way
 * in the engine (a wait of the app's own, player_set_start) the wait just ends. */
static bool start_hold(void) {
	if (app.state != ENGINE_PLAYING && !app.open_pending && !app.resume_pending && !app.restoring) {
		player_set_start(UI_START_NONE);
		return true;
	}
	engine_cmd_t c = {.type = CMD_PAUSE};
	if (!engine_cmd(app.engine, &c)) return false;
	app.start_pausing = true;
	player_set_start(UI_START_HELD);
	return true;
}

/* Play again before that pause was answered. */
static bool start_go_on(void) {
	engine_cmd_t c = {.type = CMD_RESUME};
	if (!engine_cmd(app.engine, &c)) return false;
	player_set_start(UI_START_LOADING);
	return true;
}

static void show_now_playing(void);

static void show_coming(void *ud) {
	(void)ud;
	if (app.coming < 0) return; /* its EV_TRACK was faster */
	show_now_playing();
	ui_position(0);
}

/* The engine was sent to track idx of the list (SIZE_MAX: not known which); plays: not to stay paused there. The UI
 * hears once the press is over: it may be in the middle of a row's event. */
static void track_asked(size_t idx, bool plays) {
	const char *path = idx < app.n ? app.paths[idx] : NULL;
	bool stream = spotify_path(path);
	if (plays) start_asked(path);
	app.coming = stream ? (long)idx : -1;
	if (stream) lv_async_call(show_coming, NULL);
}

/* The track the UI shows: the one on its way, else the one loaded; -1 for none. */
static long shown_track(void) {
	return app.coming >= 0 && (size_t)app.coming < app.n ? app.coming : app.current;
}

static void start_event(const engine_event_t *ev) {
	if (ev->type == EV_QUEUE_END || (ev->type == EV_STATE && ev->state != ENGINE_PLAYING)) {
		bool answered = app.start_pausing && ev->type == EV_STATE && ev->state == ENGINE_PAUSED;
		app.start_pausing = false;
		if (answered && app.start == UI_START_LOADING) return; /* asked for since that pause: still on its way */
		player_set_start(UI_START_NONE);
	} else if (app.start == UI_START_HELD) {
		return; /* until the pause's EV_STATE */
	} else if (ev->type == EV_STATE) {
		bool stream = ev->index >= 0 && (size_t)ev->index < app.n && spotify_path(app.paths[ev->index]);
		player_set_start(ev->opening && stream ? UI_START_LOADING : UI_START_NONE);
	} else if (ev->type == EV_TRACK && ev->state == ENGINE_PLAYING) {
		player_set_start(UI_START_NONE);
	}
}

/* ---- open-time log --------------------------------------------------------- */

/* A play or restore request starts the clock; the first EV_TRACK after it
 * logs "open: <ms> ms <name>" once. */
static void open_clock_start(struct timespec *t0) {
	clock_gettime(CLOCK_MONOTONIC, t0);
}

static void open_clock_arm(const struct timespec *t0) {
	app.open_t0 = *t0;
	app.open_pending = true;
}

static void open_clock_report(const char *path) {
	struct timespec t1;
	clock_gettime(CLOCK_MONOTONIC, &t1);
	long ms = (long)(t1.tv_sec - app.open_t0.tv_sec) * 1000 + (t1.tv_nsec - app.open_t0.tv_nsec) / 1000000;
	app.open_pending = false;
	printf("open: %ld ms %s\n", ms, base_name(path));
	fflush(stdout);
}

/* ---- now playing ----------------------------------------------------------- */

static const ud_episode_t *queued_row(const char *abs_path);

/* Tells the UI what is loaded and how it plays (nothing: path NULL). */
static void show_now_playing(void) {
	ui_np_t np;
	memset(&np, 0, sizeof np);
	long cur = shown_track();
	if (cur >= 0) {
		np.path = app.paths[cur];
		np.playing = app.state == ENGINE_PLAYING;
		np.book = app.book;
		lib_track_t t;
		if (app.coming >= 0) {
			if (spotify_meta(np.path, &t)) np.duration_ms = t.duration_ms; /* until its EV_TRACK */
		} else if (app.track_index == cur) {
			np.duration_ms = app.track_ms;
			/* An episode's MP3 without a Xing/Info header may have no length from its decoder: its feed's. */
			const ud_episode_t *e = np.duration_ms ? NULL : queued_row(np.path);
			if (e) np.duration_ms = e->duration_ms;
			/* A Spotify or TIDAL track not opened yet (a restore: lost_at_open) has none either: its service's. */
			if (!np.duration_ms && spotify_meta(np.path, &t)) np.duration_ms = t.duration_ms;
			np.rate = app.track_fmt.rate;
			np.bits = app.track_fmt.container_bits;
			np.channels = app.track_fmt.channels;
			np.factor = app.track_factor;
			np.bit_perfect = app.track_bit_perfect && !app.on_bt; /* the badge shows the codec */
			np.depth_bits = app.track_depth_bits;
			np.gain_db = app.track_gain_db;
			np.dsd = app.track_dsd;
			np.dop = app.track_fmt.dop;
		}
		static char sp_badge[32];
		if (app.on_bt) np.codec = bt_codec();
		/* One on its way has no bitrate yet: the badge stays as it was, from a track of the same service. */
		bool same = app.coming >= 0 && app.current >= 0 && sp_service_of(app.paths[app.current]) == sp_service_of(np.path);
		if (spotify_badge(same ? app.paths[app.current] : np.path, sp_badge, sizeof sp_badge)) np.badge = sp_badge; /* "Spotify 320", "TIDAL FLAC" */
		else if (radio_badge_for(np.path, sp_badge, sizeof sp_badge)) np.badge = sp_badge; /* "MP3 128 kbps" */
	}
	np.source = app.folder;
	np.origin = app.origin;
	np.shuffle = app.q.shuffle;
	np.repeat = app.book[0] ? REPEAT_OFF : app.repeat; /* (kept for the next music) */
	if (app.book[0]) book_now_playing(&np);
	ui_now_playing(&np);
	bt_now_playing(&np);
}

static void set_current(long index) {
	app.current = index >= 0 && (size_t)index < app.n ? index : -1;
	app.coming = -1;
	show_now_playing();
}

static void save_state(bool wait);

static void position_save_still(void *ud) {
	(void)ud;
	/* Between wakes every drain has completed, so the in-memory track and
	 * position are consistent here. */
	save_state(false);
}

static void position_save_due(lv_timer_t *t) {
	(void)t;
	uiidle_when_still(position_save_still, NULL, STILL_MS, STILL_MAX_MS);
}

static void set_state(engine_state_t s) {
	if (s == ENGINE_PLAYING) app.paused_at = 0;
	else if (app.state == ENGINE_PLAYING) app.paused_at = (int64_t)time(NULL);
	app.state = s;
	/* A save every 30 s while playing, so a dead battery loses at most that. */
	if (s == ENGINE_PLAYING && !app.position_timer) {
		app.position_timer = lv_timer_create(position_save_due, POSITION_SAVE_MS, NULL);
	} else if (s != ENGINE_PLAYING && app.position_timer) {
		lv_timer_delete(app.position_timer);
		app.position_timer = NULL;
	}
}

/* ---- saved state --------------------------------------------------------- */

#define EPISODE_PREFIX "pod:"

/* The episode id of a book key "pod:<id>"; 0 for any other key. */
static int64_t episode_of(const char *key) {
	if (strncmp(key, EPISODE_PREFIX, strlen(EPISODE_PREFIX)) != 0) return 0;
	char *end;
	long long id = strtoll(key + strlen(EPISODE_PREFIX), &end, 10);
	return *end || id <= 0 ? 0 : (int64_t)id;
}

/* A book's queue (not a show queue's): its order is the book's, and nothing is added, moved or removed. */
static bool book_queue(void) {
	return app.book[0] && !episode_of(app.book);
}

/* path relative to the card's root (a pointer into it); NULL when it is not under it. */
static const char *rel_of(const char *path) {
	if (!app.lib || !path) return NULL;
	const char *root = library_root(app.lib);
	size_t r = strlen(root);
	return strncmp(path, root, r) == 0 && path[r] == '/' ? path + r + 1 : NULL;
}

/* Whether e, the row of the book key's id, is still the playing file's (ep_at): an id is used again once its show is
 * gone with its files kept (in files made before AUTOINCREMENT), and the key outlives its row. */
static bool episode_is_queued(const ud_episode_t *e) {
	if (!app.paths || app.ep_at >= app.n || !e->file[0]) return false;
	const char *rel = rel_of(app.paths[app.ep_at]);
	return rel && strcmp(rel, e->file) == 0;
}

/* The row of the episode queued (the book key's id), read now; false when there is none, or it is another file's:
 * the queue is then a plain file's (no place or time saved to the row, nothing read from it). */
static bool episode_row(int64_t id, ud_episode_t *out) {
	if (!id || !app.ud || !userdata_episode_get(app.ud, id, out)) return false;
	if (episode_is_queued(out)) return true;
	if (!app.ep_stranger) printf("player: pod:%lld is another episode's now: the queue is a plain file\n", (long long)id);
	app.ep_stranger = true;
	return false;
}

bool player_episode_row(ud_episode_t *out) {
	return episode_row(episode_of(app.book), out);
}

/* The row of a file of the show queue (qeps); NULL for none, or when the queue is not a show's. */
static const ud_episode_t *queued_row(const char *abs_path) {
	const char *rel = episode_of(app.book) ? rel_of(abs_path) : NULL;
	for (size_t i = 0; rel && i < app.n_qeps; i++)
		if (strcmp(app.qeps[i].file, rel) == 0) return &app.qeps[i];
	return NULL;
}

bool player_episode_queued(const char *abs_path, ud_episode_t *out) {
	const ud_episode_t *e = queued_row(abs_path);
	if (e) *out = *e;
	return e != NULL;
}

/* Whether rel is one of the queue's files. */
static bool queued_file(const char *rel) {
	for (size_t i = 0; i < app.n; i++) {
		const char *r = rel_of(app.paths[i]);
		if (r && strcmp(r, rel) == 0) return true;
	}
	return false;
}

/* qeps becomes rows (n of them, malloc'd: taken; NULL for none). */
static void qeps_take(ud_episode_t *rows, size_t n) {
	free(app.qeps);
	app.qeps = rows;
	app.n_qeps = rows ? n : 0;
}

/* qeps for a restored queue: the row of each of app.paths, by its file (of any show: Play next and Add to queue mix
 * shows); none when no file has one, or out of memory. */
static void qeps_load(void) {
	qeps_take(NULL, 0);
	ud_episode_t *eps = app.ud && app.n ? malloc(app.n * sizeof *eps) : NULL;
	size_t k = 0;
	for (size_t i = 0; eps && i < app.n; i++) {
		const char *rel = rel_of(app.paths[i]);
		bool seen = false;
		for (size_t j = 0; rel && j < k && !seen; j++) seen = strcmp(eps[j].file, rel) == 0;
		if (rel && !seen && userdata_episode_by_file(app.ud, rel, &eps[k])) k++;
	}
	if (!k) {
		free(eps);
		return;
	}
	ud_episode_t *fit = realloc(eps, k * sizeof *eps);
	app.qeps = fit ? fit : eps;
	app.n_qeps = k;
}

/* qeps gains e (a copy) unless a row of its file is there; false when out of memory. */
static bool qeps_add(const ud_episode_t *e) {
	for (size_t i = 0; i < app.n_qeps; i++)
		if (strcmp(app.qeps[i].file, e->file) == 0) return true;
	ud_episode_t *grown = realloc(app.qeps, (app.n_qeps + 1) * sizeof *grown);
	if (!grown) return false;
	app.qeps = grown;
	app.qeps[app.n_qeps++] = *e;
	return true;
}

/* The shows of a show queue's episodes, as last read: their names and covers for act_track_meta (a queue may mix
 * shows). A few, used again round the ring. */
#define QSHOWS 8
static struct {
	int64_t id;
	char title[256], cover_key[17];
} qshows[QSHOWS];
static size_t qshows_next;

/* Show id's name and cover (from ep_show when it is the playing one's); NULL when not found. */
static const char *qshow(int64_t id, const char **cover_key) {
	if (id && id == app.ep_show.id) {
		*cover_key = app.ep_show.cover_key;
		return app.ep_show.title;
	}
	for (size_t i = 0; id && i < QSHOWS; i++)
		if (qshows[i].id == id) {
			*cover_key = qshows[i].cover_key;
			return qshows[i].title;
		}
	ud_show_t *sh = id && app.ud ? malloc(sizeof *sh) : NULL;
	bool got = sh && userdata_show_get(app.ud, id, sh);
	if (got) {
		size_t k = qshows_next++ % QSHOWS;
		qshows[k].id = id;
		snprintf(qshows[k].title, sizeof qshows[k].title, "%s", sh->title);
		snprintf(qshows[k].cover_key, sizeof qshows[k].cover_key, "%s", sh->cover_key);
		free(sh);
		*cover_key = qshows[k].cover_key;
		return qshows[k].title;
	}
	free(sh);
	return NULL;
}

/* An episode's place (the book's, in its episodes row): played at its end (the place back to 0), else the
 * position and paused_at; a played one that plays again is unplayed first. */
static bool save_episode(int64_t id, uint64_t pos_ms, int64_t paused_at, int64_t now) {
	if (app.book_ended) {
		if (app.ep.id == id) app.ep.played = true;
		return userdata_episode_set_played(app.ud, id, true, now);
	}
	if (app.ep.id == id && app.ep.played) {
		if (!userdata_episode_set_played(app.ud, id, false, now)) return false;
		app.ep.played = false;
	}
	return userdata_episode_set_place(app.ud, id, pos_ms) && userdata_episode_set_paused(app.ud, id, paused_at);
}

/* The book's place (see app_t.book): the current file relative to the root,
 * the position, paused_at (0 while playing, else the moment it paused, kept
 * across later saves) and finished from bookmark_finished, or set when it
 * played to its end. stopped: a book still playing stops now (shutdown,
 * another queue), so paused_at is now. An episode's goes to its own row
 * (save_episode), never to books. */
static void save_book(bool stopped) {
	if (!app.ud || !app.book[0] || !app.book_played || !app.queued || app.n == 0) return;
	size_t i = app.book_ended ? app.n - 1 : app.pt.index < app.n ? app.pt.index : 0;
	uint64_t file_ms = app.track_index == (long)i ? app.track_ms : 0;
	userdata_book_t b;
	memset(&b, 0, sizeof b);
	int64_t ep = episode_of(app.book);
	if (!ep && !library_rel(app.lib, app.paths[i], b.file, sizeof b.file)) return;
	ud_episode_t row;
	/* Moved by the player: saved at the send (episode_moving); the place may be the next file's already. */
	if (ep && app.ep_move_seq) return;
	if (ep && !episode_row(ep, &row)) return; /* its row gone, or another's */
	int64_t now = (int64_t)time(NULL);
	b.pos_ms = app.book_ended ? file_ms : app.pt.pos_ms;
	if (app.state == ENGINE_PLAYING) b.paused_at = stopped ? now : 0;
	else b.paused_at = app.paused_at ? app.paused_at : now;
	b.played_at = now;
	b.finished = app.book_ended || bookmark_finished(i, app.n, b.pos_ms, file_ms);
	if (ep ? save_episode(ep, b.pos_ms, b.paused_at, now) : userdata_book_put(app.ud, app.book, &b)) ui_book_saved();
	else fprintf(stderr, "koto: cannot save the place in %s\n", app.book);
	if (app.book_ended) {
		/* Finished: nothing to save until it plays again (from its start). */
		app.book_ended = false;
		app.book_played = false;
	}
}

/* Another queue replaces the book (if the queue is one): its place is saved
 * as stopped where it is. Positions survive playing music: the book's row is
 * kept. Call before the old queue's paths go. same: the new queue is this
 * book again, which keeps its chapters, speed and sleep timer. */
static void leave_book(bool same) {
	save_book(true);
	if (!same) book_left();
	app.book[0] = '\0';
	app.origin[0] = '\0';
	app.book_played = false;
	app.book_ended = false;
	app.mark_guard = false;
	app.rewind_next_ms = 0;
	app.ep_move_seq = 0;
	qeps_take(NULL, 0);
}

/* The state only (a volume change: user.db is not written then). The live
 * queue is saved compacted: the tracks still in it, in list order, with the
 * play order when shuffled and known (a guessed one is left out: the seed and
 * first track rebuild an order). A queue that has played out is saved at its
 * top (playpoint_save_track). While the state file already holds that queue
 * only the position file is written: a whole-library queue is megabytes of
 * flash, and this runs at every track change, pause and volume change. The
 * last save writes the state file anyway, which then needs no position file. */

/* state_queue_key(s), kept from the last call while s holds what it held then: that hashes every path, and the place
 * is saved every 30 s, at every track change and at every pause. The paths are compared as pointers, which is enough
 * within one paths_gen: app.paths' strings (app.loaded's too) are freed only with their array, and a new array is a
 * new gen. */
static uint32_t queue_key(const app_state_t *s) {
	static struct {
		bool valid;
		uint32_t key;
		uint64_t gen;
		char **paths;
		size_t *order;
		size_t n, cap;
		bool has_order, shuffle;
		uint32_t seed;
		size_t shuffle_first;
		int repeat;
		char folder[sizeof s->folder], origin[sizeof s->origin], book[sizeof s->book];
	} c;
	if (c.valid && c.gen == app.paths_gen && c.n == s->n && c.shuffle == s->shuffle && c.seed == s->seed &&
		c.shuffle_first == s->shuffle_first && c.repeat == s->repeat && c.has_order == (s->order != NULL) &&
		strcmp(c.folder, s->folder) == 0 && strcmp(c.origin, s->origin) == 0 && strcmp(c.book, s->book) == 0 &&
		(s->n == 0 || memcmp(c.paths, s->paths, s->n * sizeof *s->paths) == 0) &&
		(!s->order || memcmp(c.order, s->order, s->n * sizeof *s->order) == 0))
		return c.key;
	uint32_t key = state_queue_key(s);
	c.valid = false;
	if (s->n > c.cap) {
		char **p = realloc(c.paths, s->n * sizeof *p);
		if (p) c.paths = p;
		size_t *o = realloc(c.order, s->n * sizeof *o);
		if (o) c.order = o;
		if (!p || !o) return key; /* not kept: hashed again next time */
		c.cap = s->n;
	}
	if (s->n) memcpy(c.paths, s->paths, s->n * sizeof *s->paths);
	if (s->order && s->n) memcpy(c.order, s->order, s->n * sizeof *s->order);
	c.has_order = s->order != NULL;
	c.gen = app.paths_gen;
	c.n = s->n;
	c.shuffle = s->shuffle;
	c.seed = s->seed;
	c.shuffle_first = s->shuffle_first;
	c.repeat = s->repeat;
	snprintf(c.folder, sizeof c.folder, "%s", s->folder);
	snprintf(c.origin, sizeof c.origin, "%s", s->origin);
	snprintf(c.book, sizeof c.book, "%s", s->book);
	c.key = key;
	c.valid = true;
	return key;
}

/* wait: the files are written before it returns (a suspend, the exit). Else the writer thread writes them
 * (state_save_position_async, state_save_async), and here only what it cannot take. */
static void save_state_file(bool wait) {
	app_state_t live, s;
	memset(&live, 0, sizeof live);
	bool compacted = false;
	if (app.queued && app.n > 0) {
		snprintf(live.folder, sizeof live.folder, "%s", app.folder);
		snprintf(live.origin, sizeof live.origin, "%s", app.origin);
		snprintf(live.book, sizeof live.book, "%s", app.book);
		live.position_ms = app.pt.pos_ms;
		live.repeat = app.repeat;
		size_t track = playpoint_save_track(&app.pt, &app.q);
		compacted = state_from_queue(&live, app.paths, &app.q, track);
		spotify_save_queue(compacted ? live.paths : app.paths, compacted ? live.n : app.n); /* its titles, beside the state */
		if (compacted && app.q_guessed) {
			free(live.order);
			live.order = NULL;
		}
		if (!compacted) { /* out of memory: the paths as given, unshuffled */
			live.paths = app.paths;
			live.n = app.n;
			live.index = track < app.n ? track : 0;
		}
	}
	state_pick(app.queued ? &live : NULL, &app.loaded, app.volume, &s);
	/* A place the thread could not write: the state file is written whole this time, as it would have been then. */
	if (state_writer_failed()) app.saved_key = 0;
	uint32_t key = queue_key(&s);
	bool place_only = !app.quitting && s.n > 0 && key != 0 && key == app.saved_key;
	bool queued = !wait && (place_only ? state_save_position_async(app.state_dir, s.index, s.paths[s.index],
																   s.position_ms, s.volume)
									   : state_save_async(app.state_dir, &s));
	if (queued) app.saved_key = key; /* as good as written: a place queued now is written after it, and a failure is told above */
	if (!queued) {
		state_writer_wait(); /* nothing of the thread's lands after what is written here */
		if (!place_only || !state_save_position(app.state_dir, s.index, s.paths[s.index], s.position_ms, s.volume)) {
			bool saved = state_save(app.state_dir, &s);
			app.saved_key = saved ? key : 0;
			if (!saved) fprintf(stderr, "koto: cannot save the state in %s\n", app.state_dir);
		}
	}
	if (compacted) state_queue_free(&live);
}

/* The state and the book's place, now: every 30 s while playing, when
 * playback leaves PLAYING, at the queue's end and at shutdown. A pending
 * save_soon is done by this one. wait: as save_state_file's. */
static void save_state(bool wait) {
	if (app.save_timer) {
		lv_timer_delete(app.save_timer);
		app.save_timer = NULL;
	}
	save_state_file(wait);
	save_book(app.quitting);
}

static void save_soon_due(lv_timer_t *t) {
	(void)t;
	app.save_timer = NULL; /* a repeat_count of 1 deletes the timer after this */
	save_state(false);
}

/* save_state once SAVE_SOON_MS pass without another call: a track change, a
 * queue edit, shuffle or repeat (a run of them writes once). */
static void save_soon(void) {
	if (app.save_timer) {
		lv_timer_reset(app.save_timer);
		return;
	}
	app.save_timer = lv_timer_create(save_soon_due, SAVE_SOON_MS, NULL);
	if (app.save_timer) lv_timer_set_repeat_count(app.save_timer, 1);
	else save_state(false);
}

/* The queue was handed to the engine: it is what gets saved from now on. */
static void queue_started(size_t index) {
	app.queued = true;
	app.restoring = false;
	app.book_ended = false;
	app.seek_pending = false;
	playpoint_start(&app.pt, index, 0);
}

static void volume_save_due(lv_timer_t *t) {
	(void)t;
	app.volume_timer = NULL; /* a repeat_count of 1 deletes the timer after this */
	save_state_file(false);
}

/* ---- the queue copy (app.q) ------------------------------------------------ */

/* q.pos on the track loaded, as the engine's is (pq_remove refuses it). */
static void q_sync_pos(void) {
	long cur = shown_track();
	if (cur < 0) return;
	size_t at = pq_find(&app.q, (size_t)cur);
	if (at < app.q.n) app.q.pos = at;
}

static void drops_clear(void);

/* What the toast's Undo takes out again: the tracks the last Play next or Add to queue brought, by their numbers
 * (they keep them wherever they are moved). n 0: nothing. */
static struct {
	size_t first, n;
} undo;

static void queue_undo(void);

/* Track numbers start over (another queue): what Undo stood for is gone. */
static void undo_forget(void) {
	if (undo.n) ui_toast_undo_drop(queue_undo);
	undo.n = 0;
}

/* The queue or its track changed: Undo goes once nothing of it is left but, at most, the track playing. */
static void undo_check(void) {
	if (!undo.n) return;
	for (size_t i = 0; i < app.q.n; i++)
		if (i != app.q.pos && app.q.order[i] >= undo.first && app.q.order[i] - undo.first < undo.n) return;
	undo_forget();
}

/* engine_play accepted n tracks from `start`. Shuffled (when the queue was)
 * with the engine's own seed: until its EV_QUEUE only the first track is
 * known. */
static void q_played(size_t n, size_t start) {
	bool shuffle = app.q.shuffle;
	undo_forget();
	drops_clear(); /* a delete's pending drops were for the queue this one replaces */
	pq_free(&app.q);
	pq_init(&app.q, n, start);
	pq_set_repeat(&app.q, (repeat_t)app.engine_repeat); /* engine_play keeps the engine's */
	if (shuffle) pq_set_shuffle(&app.q, true, 0, SIZE_MAX);
	app.q_guessed = shuffle;
	app.q_sent++;
}

/* engine_restore accepted: the queue it builds (engine.c's do_restore). */
static void q_restored(size_t n, size_t index, bool shuffle, uint32_t seed, size_t first, const size_t *order,
					   int repeat) {
	undo_forget();
	drops_clear(); /* as q_played */
	pq_free(&app.q);
	size_t idx = index < n ? index : 0;
	if (shuffle && order && pq_init_order(&app.q, n, order, 0)) {
		app.q.seed = seed;
	} else {
		pq_init(&app.q, n, shuffle && first < n ? first : idx);
		if (shuffle) pq_set_shuffle(&app.q, true, seed, SIZE_MAX);
	}
	pq_set_repeat(&app.q, (repeat_t)repeat);
	if (repeat >= REPEAT_OFF && repeat <= REPEAT_ALL) app.engine_repeat = repeat;
	if (shuffle) {
		size_t at = pq_find(&app.q, idx);
		if (at < app.q.n) app.q.pos = at;
	}
	app.q_guessed = false; /* built as the engine builds it */
	app.q_sent++;
}

/* The same tracks in the same list and play order, with the same seed. */
static bool same_queue(const playqueue_t *a, const playqueue_t *b) {
	return a->n == b->n && a->shuffle == b->shuffle && a->seed == b->seed &&
		   (a->n == 0 || (memcmp(a->list, b->list, a->n * sizeof *a->list) == 0 &&
						  memcmp(a->order, b->order, a->n * sizeof *a->order) == 0));
}

/* An EV_QUEUE: once it answers every request sent, the engine's copy
 * replaces ours. The copy can be newer than the event (it is the latest
 * published), so its own seq is the one compared. */
static void q_answered(uint64_t seq) {
	if (seq != app.q_sent) return; /* more of ours are on their way */
	playqueue_t copy;
	uint64_t copy_seq;
	if (!engine_queue_copy(app.engine, &copy, &copy_seq)) return; /* out of memory: ours stands */
	if (copy_seq != app.q_sent) {
		pq_free(&copy);
		return;
	}
	/* What the engine settled (a shuffled play's order, an edit that raced a
	 * track change) is written. */
	if (app.q_guessed || !same_queue(&app.q, &copy)) save_soon();
	pq_free(&app.q);
	app.q = copy;
	app.q_guessed = false;
	pq_set_repeat(&app.q, (repeat_t)app.engine_repeat); /* not kept current in the copy */
	q_sync_pos();
	undo_check();
	ui_queue_changed();
	if (spotify_path(player_loaded_path())) spotify_prepare_next(); /* the order is known now */
}

/* ---- engine events ------------------------------------------------------- */

static bool send_cmd(engine_cmd_type_t type);
static void crossfade_sync(void);
static bool transport_play(const char *const *paths, size_t n, size_t start, int shuffle, const char *label,
						   const char *origin);

/* The monotonic clock, despite the name: listening time counts on it never
 * jumping (a clock set by hand or by the network moves no count). */
static uint64_t wall_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

/* The play's log row: the track's tags, its artist as the Artists list names it, its album's identity, the local day
 * of now. False when a lookup fails or the identity does not fit (a cut one would match no album): the play is then
 * counted unlogged. */
static bool play_row(const char *path, int64_t now, ud_play_t *out) {
	lib_track_t t;
	int64_t album_id, artist_id;
	if (!library_track_by_path(app.lib, path, &t) ||
		!library_track_place(app.lib, path, &album_id, &artist_id, out->artist, sizeof out->artist) ||
		!library_album_identity(app.lib, album_id, out->album_identity, sizeof out->album_identity))
		return false;
	snprintf(out->title, sizeof out->title, "%s", t.title);
	snprintf(out->album, sizeof out->album, "%s", t.album);
	out->duration_ms = t.duration_ms;
	listen_day(now, out->day);
	return true;
}

/* The track counted as played: into user.db when it is a library file. */
static void record_play(long index) {
	char rel[512];
	if (!app.ud || app.book[0] || index < 0 || (size_t)index >= app.n) return;
	if (spotify_path(app.paths[index]) || radio_path(app.paths[index]) || usbdac_on() || btdac_on()) return;
	if (!library_rel(app.lib, app.paths[index], rel, sizeof rel)) return;
	lastfm_played(app.paths[index], app.pc.listened_ms);
	ud_play_t row;
	int64_t now = (int64_t)time(NULL); /* one read: the log row's day and at are the same second */
	if (!userdata_played(app.ud, rel, now, play_row(app.paths[index], now, &row) ? &row : NULL) &&
		!app.play_log_failed) {
		app.play_log_failed = true;
		fprintf(stderr, "koto: cannot record a play in user.db\n");
	}
}

/* The counter's state: playing (never in a DAC mode, never a station) as a book, an episode or music. */
static void listen_sync(bool playing) {
	listen_kind_t kind = !app.book[0] ? LISTEN_MUSIC : episode_of(app.book) ? LISTEN_PODCAST : LISTEN_BOOK;
	bool station = radio_path(player_loaded_path());
	listen_state(&app.listen, playing && !station && !usbdac_on() && !btdac_on(), kind, wall_ms());
}

/* The counted time into user.db under its day and kind (and the book's or the episode's total). */
static void listen_flush(void) {
	listen_kind_t kind;
	uint64_t ms = listen_take(&app.listen, wall_ms(), &kind);
	char day[11];
	if (!ms || !app.ud) return;
	listen_day((int64_t)time(NULL), day);
	int64_t ep = kind == LISTEN_PODCAST ? episode_of(app.book) : 0;
	bool ok = userdata_listen_add(app.ud, day, kind, ms, kind == LISTEN_BOOK ? app.book : NULL);
	ud_episode_t row;
	if (ok && ep && episode_row(ep, &row)) ok = userdata_episode_listened_add(app.ud, ep, ms);
	if (!ok && !app.listen_log_failed) {
		app.listen_log_failed = true;
		fprintf(stderr, "koto: cannot record listening time in user.db\n");
	}
}

/* The minute's flush (EV_POSITION's) once the UI is still: user.db's write, and now and then its WAL's checkpoint
 * with an fsync on the card, between the user's gestures. Only while still due: a flush since then took it. */
static void listen_flush_still(void *ud) {
	(void)ud;
	if (listen_due(&app.listen, wall_ms())) listen_flush();
}

/* Before a queue changes: what was counted goes in as the old queue's, and
 * counting waits for the new one's EV_STATE or EV_TRACK. */
static void listen_cut(void) {
	listen_sync(false);
	listen_flush();
}

/* ---- the show queue's episode ------------------------------------------- */

static void seek_sent(uint64_t ms);

/* How far a book or an episode goes back for its pause (Settings > Controls). */
static bookmark_rewind_t pause_rewind(void) {
	return bookmark_rewind_parse(prefs_get(BOOKMARK_REWIND_PREF, NULL));
}

/* The player itself just sent a show queue to another track (CMD_NEXT, CMD_PREV, CMD_JUMP): the episode left keeps
 * its place, saved now while the place is still its, and is not marked played at the EV_TRACK. */
static void episode_moving(void) {
	if (!episode_of(app.book)) return;
	if (!app.ep_move_seq) {
		/* The place heard now: positions come 5 s apart with the screen off. */
		size_t file;
		uint64_t ms;
		if (book_place_now(&file, &ms) && file == app.pt.index && app.pt.current == (long)file)
			app.pt.pos_ms = app.track_ms && ms > app.track_ms ? app.track_ms : ms;
		save_book(true);
	}
	app.ep_move_seq = engine_move_seq(app.engine);
}

/* An EV_TRACK in a show queue for another file than the key's (before playpoint_event: the place is still the
 * episode left's). What was counted goes in as that one's; one the engine moved on from by itself played out
 * (marked played) when it was at its end (EP_END_MS; its length not known: so taken), unless it failed (its place heard
 * kept). Back by itself to the one before (a pause landing in its tail, just after the switch) this one was not heard
 * yet: its time is that one's, and nothing of it is saved (true: the caller credits it once the key is back). */
static bool episode_leave(long index) {
	if (!episode_of(app.book) || index < 0 || (size_t)index == app.ep_at) return false;
	if (!app.ep_move_seq && pq_find(&app.q, (size_t)index) < pq_find(&app.q, app.ep_at)) return true;
	listen_flush();
	if (app.ep_move_seq) return false;
	size_t file;
	uint64_t ms;
	bool at_end = true;
	if (app.track_ms && app.track_index == (long)app.ep_at && book_place_now(&file, &ms) && file == app.ep_at)
		at_end = ms + EP_END_MS >= app.track_ms;
	app.book_ended = app.book_played && !app.pt.failed && at_end;
	save_book(true);
	return false;
}

/* The rest of that EV_TRACK (after playpoint_event): the key, ep and the bookmarks move to the episode of the new file
 * (its row by file). One starting at 0 with a place (left part-way, not played) goes there, rewound for its pause. No
 * row (deleted, or its id used again): the key stays, and the stranger rule refuses every save. ep_move_seq clears
 * once EV_TRACK's move_seq has caught up to the latest move command sent (whether batched or separate). */
static void episode_follow(const engine_event_t *ev) {
	bool moved = app.ep_move_seq != 0;
	if (!episode_of(app.book) || ev->index < 0 || (size_t)ev->index >= app.n || (size_t)ev->index == app.ep_at) {
		if (app.ep_move_seq && ev->move_seq >= app.ep_move_seq) app.ep_move_seq = 0;
		return;
	}
	if (ev->move_seq >= app.ep_move_seq) app.ep_move_seq = 0;
	app.ep_at = (size_t)ev->index;
	app.ep_fresh = !moved;
	app.book_ended = false;
	app.book_played = false;
	app.paused_at = 0;
	ud_episode_t e;
	const ud_episode_t *q = queued_row(app.paths[app.ep_at]); /* its id; the row read again (by key) for now's */
	uint64_t at = ev->ms;
	if (app.ud && q && userdata_episode_get(app.ud, q->id, &e) && strcmp(e.file, q->file) == 0) {
		snprintf(app.book, sizeof app.book, EPISODE_PREFIX "%lld", (long long)e.id);
		app.ep = e;
		if (e.show != app.ep_show.id) { /* another show's episode, queued by Play next or Add to queue */
			if (!userdata_show_get(app.ud, e.show, &app.ep_show)) memset(&app.ep_show, 0, sizeof app.ep_show);
			snprintf(app.origin, sizeof app.origin, "show %lld ", (long long)e.show);
		}
		app.book_played = ev->state == ENGINE_PLAYING;
		if (ev->ms == 0 && e.pos_ms > 0 && !e.played) {
			uint64_t to = bookmark_resume_ms(e.pos_ms, e.paused_at, (int64_t)time(NULL), pause_rewind());
			engine_cmd_t c = {.type = CMD_SEEK, .ms = to};
			if (engine_cmd(app.engine, &c)) {
				seek_sent(to);
				at = to;
			}
		}
	} else {
		memset(&app.ep, 0, sizeof app.ep); /* not another's title or speed */
	}
	app.ep_start_ms = at;
	book_episode_changed();
	if (moved) sleep_book_moved(pq_find(&app.q, app.ep_at)); /* an end-of-episode timer follows a move */
	printf("book: %s file %zu at %llu ms\n", app.book, app.ep_at, (unsigned long long)at);
	fflush(stdout);
}

/* The engine's error text (emit_error: a fixed phrase, then ": detail") for the screen: the phrase translated, the
 * detail as it came. Anything else is shown as it is. The engine and the log keep English. */
static const char *engine_error_shown(const char *msg, char *out, size_t cap) {
	static const char *const phrases[] = {
		TR_MARK("cannot open the output device"), TR_MARK("output refused 24-bit and 16-bit"),
		TR_MARK("output refused 16-bit"), TR_MARK("output write failed"), TR_MARK("output device gone"),
		TR_MARK("cannot open"), TR_MARK("seek failed"), TR_MARK("read error"), TR_MARK("DSP failed"),
		TR_MARK("source gone"),
	};
	for (size_t i = 0; i < sizeof phrases / sizeof *phrases; i++) {
		size_t n = strlen(phrases[i]);
		if (strncmp(msg, phrases[i], n) != 0 || (msg[n] != '\0' && strncmp(msg + n, ": ", 2) != 0)) continue;
		snprintf(out, cap, "%s%s", tr(phrases[i]), msg + n);
		return out;
	}
	return msg;
}

static void park_engine(void);

/* (on the engine thread, which only opens what app.engine was asked for) */
static bool open_moot(void) {
	return engine_open_moot(app.engine);
}

static void handle_event(const engine_event_t *ev) {
	app.ep_fresh = false;
	/* Of the queue before the one now asked for: its indices are not this one's, its songs are no longer wanted, and
	 * its end is not this one's (it would stop the station just asked for). */
	if (engine_event_dead(app.engine, ev)) return;
	bool stale = engine_event_stale(app.engine, ev);
	bool went_back = ev->type == EV_TRACK && episode_leave(ev->index);
	/* A position from before the seek (sent ahead of a pause in flight):
	 * neither its place nor the end of the seek's wait. */
	if (app.seek_pending && ev->type == EV_POSITION && ev->index == app.seek_index &&
		ev->ms + SEEK_NEAR_MS < app.seek_ms)
		return;
	/* The place to save. Right after a pause into the previous gapless track
	 * EV_STATE carries the newer index; the EV_TRACK that corrects it follows
	 * in the same drain. */
	playpoint_event(&app.pt, ev);
	if (ev->type == EV_STATE || ev->type == EV_TRACK || ev->type == EV_POSITION) app.heard_at = wall_ms();
	if (ev->speed_x100) app.heard_speed = ev->speed_x100;
	if (app.seek_pending && ev->index == app.seek_index) {
		if ((ev->type == EV_STATE || (ev->type == EV_TRACK && app.restoring)) && app.pt.current == ev->index)
			app.pt.pos_ms = app.seek_ms;
		else if (ev->type == EV_TRACK || ev->type == EV_POSITION) app.seek_pending = false;
	} else if (app.seek_pending && ev->type == EV_TRACK) {
		app.seek_pending = false;
	}
	if (ev->type == EV_QUEUE_END) app.seek_pending = false;
	start_event(ev);
	switch (ev->type) {
	case EV_STATE: {
		bool was_playing = app.state == ENGINE_PLAYING;
		set_state(ev->state);
		playcount_state(&app.pc, ev->state == ENGINE_PLAYING, wall_ms());
		listen_sync(ev->state == ENGINE_PLAYING);
		if (ev->state != ENGINE_PLAYING) listen_flush();
		app.resume_pending = false;
		if (ev->state != ENGINE_PAUSED) app.resume_queued = false;
		/* Stopped or paused, nothing is on its way: a play paused before its
		 * output opened announces its track only at the resume. */
		if (ev->state != ENGINE_PLAYING && !stale) app.open_pending = false;
		if (ev->state == ENGINE_STOPPED && app.sp_stopping) { /* (no EV_QUEUE_END comes) */
			app.sp_stopping = app.restoring = false;
			app.pt.resumable = true; /* Play tries again from the song asked for, or the last heard, not the queue's top */
		}
		if (ev->state == ENGINE_PLAYING && app.book[0] && !app.mark_guard) app.book_played = true;
		/* The mark's own PAUSED (the restore's comes before the resume: one is still queued then). */
		if (ev->state != ENGINE_PLAYING && !app.resume_queued) app.mark_guard = false;
		if (app.coming >= 0 && ev->state == ENGINE_STOPPED && !stale) set_current(ev->index); /* given up: no EV_TRACK comes */
		else if (shown_track() >= 0) show_now_playing();
		/* The place heard shows: with Now Playing closed or the screen off the last EV_POSITION is up to
		 * POSITION_SLOW_MS old, and none comes while paused. */
		if (ev->state == ENGINE_PAUSED && ev->index == app.current && app.current >= 0 && app.coming < 0)
			ui_position(app.pt.current == ev->index ? app.pt.pos_ms : ev->ms);
		if (was_playing && ev->state != ENGINE_PLAYING) app.save_due = true;
		if (app.book[0]) book_position();
		recapsound_event(ev); /* music started some other way while the stories play, or begin's pause heard */
		break;
	}
	case EV_TRACK: {
		const char *dsd = !ev->dsd ? "" : ev->format.dop ? " DoP" : " DSD as PCM";
		if (app.on_bt)
			printf("track: %ld on Bluetooth%s\n", ev->index, dsd);
		else if (ev->bit_perfect)
			printf("track: %ld bit-perfect%s\n", ev->index, dsd);
		else if (ev->depth_bits)
			printf("track: %ld dithered to %u bits%s\n", ev->index, (unsigned)ev->depth_bits, dsd);
		else
			printf("track: %ld dsp gain %.1f dB%s\n", ev->index, ev->gain_db, dsd);
		fflush(stdout);
		/* DSD gain compensation (D13): the offset while a DSD track plays,
		 * applied to the DAC's level in force, which a sleep fade may have
		 * lowered below app.volume (Bluetooth's is the headset's: bt.c
		 * sets the DAC's again on the way back). */
		int offset = volume_dsd_offset();
		volume_set_dsd_offset(ev->dsd && !usbdac_on() && !btdac_on() ? app.dsd_gain : 0);
		if (!app.on_bt && volume_dsd_offset() != offset && !volume_reapply())
			printf("koto: cannot set the hardware volume\n");
		/* Authoritative for which track is current. */
		app.track_index = ev->index;
		app.track_ms = ev->duration_ms;
		app.track_fmt = ev->format;
		app.track_factor = ev->factor;
		app.track_bit_perfect = ev->bit_perfect;
		app.track_depth_bits = ev->depth_bits;
		app.track_gain_db = ev->gain_db;
		app.track_dsd = ev->dsd;
		/* What was counted goes in under the key it was counted under: before episode_follow moves it on (an
		 * episode's EV_TRACK comes while the last of the one before is heard), or after it, back by itself to the
		 * one before, whose time it is (episode_leave). */
		if (!went_back) listen_flush();
		episode_follow(ev);
		set_current(ev->index);
		playcount_track(&app.pc, ev->index, ev->ms, ev->duration_ms, wall_ms());
		if (went_back) listen_flush();
		listen_sync(app.state == ENGINE_PLAYING);
		/* Repeat All can wrap without an EV_QUEUE. Keep newer local edits. */
		if (ev->next_cleared && ev->seq == app.q_sent) app.q.next_at = app.q.next_end = 0;
		q_sync_pos();
		undo_check();
		if (app.current >= 0 && spotify_path(app.paths[app.current])) {
			/* (lost as it opened: PAUSED, its length unknown) */
			spotify_track_started(app.paths[app.current], ev->state == ENGINE_PLAYING || ev->duration_ms > 0);
		}
		if (app.current >= 0 && ev->state == ENGINE_PLAYING && radio_path(app.paths[app.current]))
			radio_track_started(app.paths[app.current]);
		if (app.current >= 0) {
			if (app.open_pending) open_clock_report(app.paths[app.current]);
			/* A restored queue becomes ours once a track really loaded; if
			 * none does (files missing), the loaded state stays as it was. */
			if (app.restoring) {
				app.restoring = false;
				app.queued = true;
			}
			/* Loaded paused at a place (a restore's, or back in the track before after a pause in its tail): Now
			 * Playing and the lock screen show it (no EV_POSITION comes until a play), not 0:00. */
			if (ev->index == app.current && ev->state != ENGINE_PLAYING) ui_position(app.pt.pos_ms);
		}
		save_soon();
		if (episode_of(app.book)) book_track_length((size_t)ev->index, ev->duration_ms); /* (index checked there) */
		if (app.book[0]) book_position();
		break;
	}
	case EV_POSITION:
		if (playcount_position(&app.pc, ev->index, ev->ms, wall_ms())) record_play(ev->index);
		if (listen_due(&app.listen, wall_ms())) uiidle_when_still(listen_flush_still, NULL, STILL_MS, STILL_MAX_MS);
		if (ev->index == app.current && app.coming < 0) ui_position(ev->ms);
		if (app.book[0]) book_position();
		break;
	case EV_QUEUE: q_answered(ev->seq); break;
	case EV_ERROR:
		/* The headset went mid-write: the engine paused, and bt.c's drop
		 * (the policy's pause) says what happened. */
		if (strcmp(ev->message, "output device gone") == 0) {
			printf("player: the output device went: paused\n");
			break;
		}
		{ /* A station's (radio.c), Spotify's own: a refused song, a lost source (spotify.c has the toasts) */
			const char *epath = ev->index >= 0 && (size_t)ev->index < app.n ? app.paths[ev->index] : NULL;
			if (radio_engine_error(epath, ev->message)) break;
			if (spotify_path(epath) || strcmp(ev->message, "source gone") == 0) {
				if (app.sp_stopping) break;
				sp_err_t r = spotify_engine_error(epath, ev->message);
				if (r == SP_ERR_STOP) app.sp_stopping = send_cmd(CMD_STOP);
				if (r != SP_ERR_DEFAULT) break;
			}
		}
		if (ev->index < 0) {
			ui_toast_status(TOAST_ERROR, trn("%llu error while playing", "%llu errors while playing", (long)ev->ms), (unsigned long long)ev->ms);
		} else if ((size_t)ev->index < app.n) {
			char shown[256];
			ui_toast_status(TOAST_ERROR, "%s: %s", base_name(app.paths[ev->index]), engine_error_shown(ev->message, shown, sizeof shown));
		} else {
			char shown[256];
			ui_toast_status(TOAST_ERROR, "%s", engine_error_shown(ev->message, shown, sizeof shown));
		}
		break;
	case EV_QUEUE_END:
		/* Saved: the failed track's place after an error; else the queue's
		 * top at 0, which is shown, paused there as a restore leaves it, and
		 * Play plays the queue again from it, in the same order
		 * (playpoint_park; a show queue stays on the episode it ended on, at
		 * 0: those before it are played); an audiobook's top at 0, where Play starts it
		 * over (it is finished). A restore that loaded nothing is over too.
		 * The engine is then restored there (park_engine), as a restart
		 * leaves it, unless that cannot be done quietly now: it stays
		 * stopped on the track it ended on, and unpark takes it to the top
		 * before a command that needs it there. */
		set_state(ENGINE_STOPPED);
		listen_cut();
		if (!book_queue() && playpoint_park(&app.pt, &app.q, !episode_of(app.book))) {
			set_current((long)app.pt.index);
			ui_position(0);
		} else {
			set_current(-1);
			if (ev->played_out) ui_played_out(); /* after set_current: the layer keeps the last track */
		}
		radio_paused(); /* a station that ran stops with the queue */
		app.restoring = false;
		app.open_pending = false;
		app.resume_pending = false;
		app.resume_queued = false;
		app.mark_guard = false;
		/* A book is finished only when it drained on its last file. Ended
		 * any other way (files that would not open) its place is kept:
		 * an error's place is saved as usual, else nothing is written
		 * over the last save (the queue's place is track 0 at 0 now;
		 * Play and the next start go back to the book's place). */
		if (app.book[0] && app.book_played) {
			/* (An episode's is the episode playing: the show queue's last in play order.) */
			bool ends = episode_of(app.book) ? ev->played_out && !app.pt.failed
											 : bookmark_end_finishes(ev->played_out, app.pt.failed, ev->index, app.n);
			if (ends) app.book_ended = true;
			else if (!app.pt.failed) app.book_played = false;
		}
		app.ep_move_seq = 0; /* (Next on the last one: its place saved at the send) */
		app.save_due = true;
		park_engine();
		break;
	case EV_AMBIENT: ambient_event(ev); break;
	case EV_GAINS: ambient_gains(ev); break;
	}
	/* The sleep timer follows any queue's play (a book's place first, above), and an ambient off: the level it
	 * holds down after a fire comes back once neither plays. */
	if (ev->type == EV_STATE || ev->type == EV_TRACK || ev->type == EV_POSITION || ev->type == EV_AMBIENT)
		sleep_event(ev->type == EV_TRACK);
	else if (ev->type == EV_QUEUE_END) sleep_ended();
}

/* Drains until false (held events are only handed out that way), then saves
 * once if an event asked for it: the in-memory track and queue settle only
 * after the whole drain. */
static void drain_events(void) {
	engine_event_t ev;
	while (engine_poll_event(app.engine, &ev)) handle_event(&ev);
	if (app.save_due) {
		app.save_due = false;
		save_state(false);
	}
	report(false);
}

/* R1_DOP and R1_DSD_GAIN (D6, D13), at start-up beside R1_DSP: R1_DOP=0
 * plays DSD as PCM (CMD_SET_DOP 0; DoP is the engine's default), and
 * R1_DSD_GAIN is the attenuation, in dB, while a DSD track plays: one of 0,
 * -2 ... -12, anything else 0. */
static void send_dsd_settings(void) {
	const char *dop = getenv("R1_DOP");
	if (dop && strcmp(dop, "0") == 0) {
		engine_cmd_t c = {.type = CMD_SET_DOP, .value = 0};
		if (engine_cmd(app.engine, &c)) printf("dsd: DoP off\n");
		else fprintf(stderr, "koto: dsd: cannot send R1_DOP\n");
	}
	const char *gain = getenv("R1_DSD_GAIN");
	app.dsd_gain = 0;
	if (gain) {
		char *end;
		long db = strtol(gain, &end, 10);
		if (end == gain || *end || db > 0 || db < -12 || db % 2) printf("dsd: bad R1_DSD_GAIN\n");
		else app.dsd_gain = (int)db;
	}
	if (app.dsd_gain) printf("dsd: gain %d dB\n", app.dsd_gain);
	fflush(stdout);
}

static void on_engine_fd(int fd, short revents, void *ud) {
	(void)fd;
	(void)revents;
	(void)ud;
	drain_events();
}

/* ---- commands ------------------------------------------------------------ */

static bool send_cmd(engine_cmd_type_t type) {
	engine_cmd_t c = {.type = type};
	if (engine_cmd(app.engine, &c)) return true;
	ui_toast(tr("Busy"));
	return false;
}

/* A Spotify track is about to play (a play, a resume, a jump, a skip): its helper runs, or the toast says
 * why not; a station starts connecting (radio_gate). Any other path passes. */
static bool spotify_gate(const char *path) {
	if (!radio_gate(path)) return false;
	if (!spotify_path(path) || spotify_ensure(path)) return true;
	ui_toast_status(TOAST_ERROR, tr("No connection"));
	return false;
}

/* Every path of the queue is a station's: next and previous wrap (the engine has repeat all) and nothing shuffles,
 * whatever app.repeat says (kept for the next queue). */
static bool stations_only(char *const *paths, size_t n) {
	if (!paths || n == 0) return false;
	for (size_t i = 0; i < n; i++)
		if (!radio_path(paths[i])) return false;
	return true;
}

/* The repeat the queue plays with: a book's and a show queue's none, so that it can reach its end (finished), and
 * stations' all; app.repeat, the person's, is kept through both for the next music. */
static int queue_repeat(void) {
	if (app.book[0]) return REPEAT_OFF;
	return stations_only(app.paths, app.n) ? REPEAT_ALL : app.repeat;
}

/* The engine's repeat as the queue wants it (app.q's too): sent when it differs. False when the engine refused it. */
static bool repeat_sync(void) {
	int want = queue_repeat();
	if (want == app.engine_repeat) return true;
	engine_cmd_t c = {.type = CMD_SET_REPEAT, .value = want};
	if (!engine_cmd(app.engine, &c)) return false;
	app.engine_repeat = want;
	pq_set_repeat(&app.q, (repeat_t)want);
	return true;
}

/* Where a book resumes from pos_ms (spec 5: back a little for its pause, as
 * pause_rewind says; after the sleep timer, at least
 * rewind_next_ms); music, or a book never paused, resumes where it is. The
 * pause is used up: a second press before the engine answers does not
 * rewind again. */
static uint64_t resume_point(uint64_t pos_ms) {
	if (!app.book[0]) return pos_ms;
	int64_t now = (int64_t)time(NULL);
	int64_t paused_at = app.paused_at;
	uint64_t to = bookmark_resume_ms(pos_ms, paused_at, now, pause_rewind());
	uint64_t forced = pos_ms > app.rewind_next_ms ? pos_ms - app.rewind_next_ms : 0;
	if (forced < to) to = forced;
	app.rewind_next_ms = 0;
	if (to != pos_ms) {
		app.paused_at = 0;
		printf("book: resume rewound from %llu to %llu ms after a %lld s pause\n", (unsigned long long)pos_ms,
			   (unsigned long long)to, (long long)(now - paused_at));
		fflush(stdout);
	}
	return to;
}

/* The queue as it stands, compacted for handing back to the engine
 * (state_from_queue): s->paths are copies (owned: folder_free) of the tracks
 * still in it, in list order, s->order its play order when shuffled (free
 * it), s->index and s->position_ms the place to save in that numbering.
 * False, with a toast, when out of memory. */
static bool compact_queue(app_state_t *s) {
	memset(s, 0, sizeof *s);
	s->position_ms = app.pt.pos_ms;
	if (!state_from_queue(s, app.paths, &app.q, playpoint_save_track(&app.pt, &app.q))) {
		ui_toast_status(TOAST_ERROR, tr("Out of memory"));
		return false;
	}
	size_t made = 0;
	while (made < s->n && (s->paths[made] = strdup(s->paths[made]))) made++;
	if (made < s->n) {
		folder_free(s->paths, made); /* the copies made, and the array */
		free(s->order);
		ui_toast_status(TOAST_ERROR, tr("Out of memory"));
		return false;
	}
	return true;
}

/* The engine has the compacted queue: its paths become app.paths. Track
 * indices change with it, so nothing is current until its EV_TRACK. */
static void take_paths(char **paths, size_t n) {
	if (app.paths_owned) folder_free(app.paths, app.n);
	app.paths = paths;
	app.paths_owned = true;
	app.paths_gen++;
	app.n = n;
	app.current = app.coming = -1;
	app.track_index = -1;
	app.sp_stopping = false;
}

/* Whether paths are the queue's files, in the same order. */
static bool same_paths(char *const *paths, size_t n) {
	if (n != app.n || !app.paths) return false;
	for (size_t i = 0; i < n; i++)
		if (strcmp(paths[i], app.paths[i]) != 0) return false;
	return true;
}

/* Back to the saved place after an error stop: restored there (paused, as at
 * start-up) and resumed. Until its EV_TRACK, Play toggles (queued behind). */
static bool restore_saved(bool resume) {
	app_state_t s;
	if (!compact_queue(&s)) return false;
	struct timespec t0;
	open_clock_start(&t0);
	uint64_t pos = resume_point(s.position_ms);
	listen_cut();
	int repeat = queue_repeat();
	if (!engine_restore(app.engine, (const char *const *)s.paths, s.n, s.index, pos, s.shuffle, s.seed,
						s.shuffle_first, s.order, repeat)) {
		folder_free(s.paths, s.n);
		free(s.order);
		listen_sync(app.state == ENGINE_PLAYING); /* the old queue plays on */
		ui_toast(tr("Busy"));
		return false;
	}
	bool changed = episode_of(app.book) && !same_paths(s.paths, s.n);
	q_restored(s.n, s.index, s.shuffle, s.seed, s.shuffle_first, s.order, repeat);
	free(s.order);
	take_paths(s.paths, s.n);
	app.ep_move_seq = 0; /* the restore supersedes any unacknowledged skip */
	app.ep_at = s.index; /* (a show queue's key is the episode of the track saved) */
	app.seek_pending = false;
	playpoint_start(&app.pt, s.index, pos);
	if (changed) book_files_changed(true);
	crossfade_sync();
	repeat_sync();
	app.restoring = true;
	if (resume) {
		open_clock_arm(&t0);
		app.resume_queued = send_cmd(CMD_RESUME);
		if (app.resume_queued) start_asked(s.index < app.n ? app.paths[s.index] : NULL);
	}
	return true;
}

static void resume_saved(void) {
	restore_saved(true);
}

/* A queue that ended is shown on its top (playpoint_park) while the engine is still on the track it ended on: before
 * a command that works from the engine's current track (Next, Previous, a shuffle, Play next), the engine is restored
 * there, paused, as the app shows it. False: refused (toasted), the command is not to be sent. */
static bool unpark(void) {
	if (!app.pt.parked || app.state != ENGINE_STOPPED || app.restoring) return true;
	return restore_saved(false);
}

/* Right after the queue's end parked it on its top: the engine is restored there now, so the top shows as any paused
 * track does (its length, its format), unless a restore would be heard or fetch: it closes the output, under what
 * ambient or the recap's sound still plays (the music's tail too, which plays on under them), and a station or a
 * Spotify track would open its source. Those wait for unpark. */
static void park_engine(void) {
	if (!app.pt.parked || app.pt.index >= app.n || ambient_playing() || recapsound_active()) return;
	const char *top = app.paths[app.pt.index];
	if (radio_path(top) || spotify_path(top)) return;
	unpark();
}

static void ui_play_book(const char *key);

static void do_playpause(void) {
	if (app.n == 0) return;
	if (app.state != ENGINE_PLAYING && player_output_blocked(true)) return;
	if (app.state != ENGINE_PLAYING && !spotify_gate(app.pt.index < app.n ? app.paths[app.pt.index] : NULL)) return;
	switch (playpoint_play_action(&app.pt, app.state, app.restoring)) {
	case PLAY_TOGGLE:
		/* A resume (not a pause) of a book goes back a little first; the
		 * seek lands before playback continues (commands run in order, also
		 * behind a restore still on its way). */
		if (app.state != ENGINE_PLAYING) {
			uint64_t to = resume_point(app.pt.pos_ms);
			if (to != app.pt.pos_ms) {
				engine_cmd_t seek = {.type = CMD_SEEK, .ms = to};
				if (engine_cmd(app.engine, &seek)) {
					seek_sent(to);
					app.pt.pos_ms = to;
				}
			}
		}
		bool pausing = app.state == ENGINE_PLAYING;
		if (send_cmd(CMD_TOGGLE) && !pausing) {
			if (app.state == ENGINE_PAUSED) app.resume_pending = true;
			start_asked(app.pt.index < app.n ? app.paths[app.pt.index] : NULL);
		}
		if (pausing && radio_path(player_loaded_path())) radio_paused(); /* nothing is fetched while paused */
		break;
	case PLAY_RESUME_SAVED: resume_saved(); break;
	case PLAY_FROM_START: {
		/* A book starts again from its saved place (its start once
		 * finished), not from its first file. */
		if (app.book[0] && app.ud) {
			char key[sizeof app.book];
			snprintf(key, sizeof key, "%s", app.book);
			ui_play_book(key);
			break;
		}
		/* From the top of the queue as it now stands. */
		app_state_t s;
		if (!compact_queue(&s)) break;
		free(s.order); /* a play shuffles anew */
		struct timespec t0;
		open_clock_start(&t0);
		listen_cut();
		if (!engine_play(app.engine, (const char *const *)s.paths, s.n, 0)) {
			folder_free(s.paths, s.n);
			listen_sync(app.state == ENGINE_PLAYING); /* the old queue plays on */
			ui_toast(tr("Busy"));
			break;
		}
		q_played(s.n, 0);
		take_paths(s.paths, s.n);
		queue_started(0);
		crossfade_sync();
		repeat_sync();
		open_clock_arm(&t0);
		track_asked(0, true);
		break;
	}
	}
}

/* The person's Play/Pause: a station connecting or reconnecting (the engine paused while radio-play starts or waits)
 * stops, as a pause of it playing does; anything else toggles. */
static void toggle(void) {
	if (station_starting()) {
		radio_paused();
		return;
	}
	if (app.start != UI_START_NONE) {
		if (!(app.start == UI_START_HELD ? start_go_on() : start_hold())) ui_toast(tr("Busy"));
		return;
	}
	do_playpause();
}

/* app.volume saved once VOLUME_SAVE_MS pass without another change. */
static void volume_save_soon(void) {
	if (app.volume_timer) {
		lv_timer_reset(app.volume_timer);
	} else {
		app.volume_timer = lv_timer_create(volume_save_due, VOLUME_SAVE_MS, NULL);
		lv_timer_set_repeat_count(app.volume_timer, 1);
	}
}

/* No DAC mode owns the DAC: the jack's level, curve and filter are the player's. */
static bool jack_free(void) {
	return !usbdac_on() && !btdac_on();
}

/* The volume at v (clamped, on the jack and Bluetooth to volume.max), as the side keys set it.
 * The pop-up is theirs: popup is false for the Control Panel, which shows the level itself (a
 * failure is still toasted). */
static void set_volume_to(int v, bool popup) {
	if (usbdac_on()) { /* the USB DAC's level (or the host's, in One volume); the player's is kept */
		usbdac_volume_key(v - player_user_level(), popup);
		return;
	}
	if (btdac_on()) { /* One volume steps the sender; Independent sets btdac.volume */
		btdac_volume_key(v - player_user_level(), popup);
		return;
	}
	int cap = sound_max_volume();
	if (v > cap) v = cap; /* the held repeat stops here too */
	if (app.on_bt) { /* the device's own level; the DAC's is kept */
		bt_set_volume(v, popup);
		return;
	}
	app.volume = v < 0 ? 0 : v > 100 ? 100 : v;
	if (!volume_set(app.volume)) {
		ui_toast_icon(ICON_SPEAKER_HIGH, tr("Volume control unavailable")); /* still the volume pop-up */
	} else if (popup) {
		ui_volume_popup(app.volume, cap);
	}
	ui_status_volume(app.volume);
	volume_save_soon();
}

/* audio.high_gain on the DAC's curve, but not while a DAC mode owns the DAC
 * (it keeps the stock curve). The caller writes the level again. */
static void apply_high_gain(void) {
	ui_sound_t s;
	sound_get(&s);
	volume_set_high_gain(s.high_gain && jack_free());
}

/* volume.max lowered under a level: the level comes down to it and is saved,
 * as a key sets it (without the pop-up). The level in force is written only
 * when above the cap; a sleep fade is attenuation over it (volume_set_fade),
 * so the fade carries on from the cap and its restore is the cap. The level
 * of the output not in use comes down too; the DAC modes keep their own. */
static void cap_levels(void) {
	int cap = sound_max_volume();
	bool jack = !app.on_bt && jack_free();
	if (app.volume > cap) {
		if (jack && volume_level() > cap) {
			set_volume_to(cap, false);
		} else {
			app.volume = cap;
			if (jack) ui_status_volume(cap);
			volume_save_soon();
		}
	}
	bt_cap_volume(cap);
}

/* The crossfade the engine is to have: the setting's, but none for a book, Spotify or a station (their tracks are not
 * music's gapless pairs). Sent when it differs from the last sent, at start-up, on a Sound change and
 * wherever a queue starts or is restored. */
static void crossfade_sync(void) {
	static int sent = -1;
	const char *path = app.current >= 0 && (size_t)app.current < app.n ? app.paths[app.current]
					   : app.pt.index < app.n ? app.paths[app.pt.index] : NULL;
	int ms = app.book[0] || (path && (spotify_path(path) || radio_path(path))) ? 0 : sound_crossfade_ms();
	if (ms == sent || !app.engine) return;
	engine_cmd_t c = {.type = CMD_SET_CROSSFADE, .ms = (uint64_t)ms};
	if (engine_cmd(app.engine, &c)) sent = ms;
}

/* The Sound page's change: sound.c holds and saves it and sends the DSP; the
 * output's part is here: the curve on the jack (Bluetooth and the DAC modes
 * have it back when the jack does), the cap everywhere. */
static void act_sound_set(const ui_sound_t *in) {
	ui_sound_t was, now;
	sound_get(&was);
	sound_set(in);
	sound_get(&now);
	bool jack = !app.on_bt && jack_free();
	if (now.high_gain != was.high_gain) {
		apply_high_gain();
		if (jack && !volume_reapply()) printf("koto: cannot set the hardware volume\n");
	}
	if (now.max_volume < was.max_volume) cap_levels();
	crossfade_sync();
	if (now.require_output && !was.require_output && player_output_blocked(false)) {
		player_pause();
		ambient_off_now();
		recapsound_off_now();
	}
}

/* The equalizer's actions (step 6b-iii): the store's settings, eq.on and eq.active in sound.c. */

static void eq_save_failed(void) {
	ui_toast_status(TOAST_ERROR, "%s", tr("Couldn't save the equalizer"));
}

static size_t act_eq_list(ui_eq_item_t *out, size_t cap) {
	static eq_setting_t all[UI_EQ_MAX];
	size_t n = eqstore_list(all, cap < UI_EQ_MAX ? cap : UI_EQ_MAX);
	for (size_t i = 0; i < n; i++) {
		out[i].id = all[i].id;
		snprintf(out[i].name, sizeof out[i].name, "%s", all[i].name);
		out[i].graphic = all[i].kind == EQ_GRAPHIC;
	}
	return n;
}

static bool act_eq_get(int id, dsp_eq_settings_t *out) {
	const eq_setting_t *s = eqstore_get(id);
	if (!s) return false;
	*out = s->eq;
	out->enabled = true;
	return true;
}

/* A new setting's id, made active with the EQ on; -1 toasted. */
static int eq_added(int id, bool was_full) {
	if (id < 0 && was_full) ui_toast(tr("Equalizer list full"));
	else if (id < 0) eq_save_failed();
	else sound_eq_set(true, id);
	return id;
}

static int act_eq_create(bool graphic) {
	bool full = eqstore_count() >= UI_EQ_MAX;
	return eq_added(eqstore_create(graphic ? EQ_GRAPHIC : EQ_PARAMETRIC), full);
}

static int act_eq_duplicate(int id) {
	bool full = eqstore_count() >= UI_EQ_MAX;
	if (!eqstore_get(id)) return -1;
	ui_eq_state_t st;
	sound_eq_state(&st);
	int copy = eqstore_duplicate(id);
	/* Heard in its place, as the same sound; of one not in use, neither is. */
	return copy >= 0 && !(st.on && st.active == id) ? copy : eq_added(copy, full);
}

static void act_eq_delete(int id) {
	if (eqstore_get(id) && !sound_eq_delete(id)) eq_save_failed();
}

/* The picker toasts the reason of a -1. */
static int act_eq_import(const char *path, char *why, size_t n) {
	int id = eqstore_import(path, why, n);
	if (id >= 0) sound_eq_set(true, id);
	return id;
}

/* No pop-up while the Control Panel shows: its slider shows the step (D3). */
static void change_volume(int delta) {
	set_volume_to(player_user_level() + delta, !ui_control_panel_open());
}

static void act_set_volume(int step) {
	set_volume_to(step, false);
}

static void act_volume_nudge(int delta) {
	set_volume_to(player_user_level() + delta, false);
}

/* The USB DAC's page; Stop and the sheet's choice go through system.c (the cable's answer). Ambient goes off first:
 * a DAC mode owns the output. */
static void act_dac_start(void) {
	ambient_off_now();
	system_dac_start();
}

/* The Bluetooth DAC's page: one DAC mode at a time. Ambient goes off first, as for the USB DAC. */
static void act_btdac_start(void) {
	if (usbdac_on()) return;
	ambient_off_now();
	btdac_start(app.loop);
}

static void act_btdac_control(int cmd) {
	btdac_control((bt_player_cmd_t)cmd);
}

static bool q_guess_refuses(void);
static void act_seek(uint64_t ms);
static size_t act_queue_current(void);

/* Next or previous from a station: the queue's next or previous, wrapping at its ends, started as the person's (the
 * gate); a jump, so that Previous never restarts the station. From the position last moved to, so that quick presses
 * go on from each other. */
static void skip_station(bool next) {
	if (app.q.n <= 1 || q_guess_refuses()) return; /* a station alone: nothing to change to, and it is not restarted */
	size_t at = app.q.pos < app.q.n ? app.q.pos : 0;
	at = next ? (at + 1) % app.q.n : (at + app.q.n - 1) % app.q.n;
	size_t idx = app.q.order[at];
	if (idx >= app.n || !spotify_gate(app.paths[idx])) return;
	if (!radio_path(app.paths[idx])) radio_paused(); /* (a queue of stations and music): before the jump's load */
	engine_cmd_t c = {.type = CMD_JUMP, .pos = at};
	if (!engine_cmd(app.engine, &c)) {
		radio_paused(); /* the gate's start: the engine is not there */
		ui_toast(tr("Busy"));
		return;
	}
	pq_jump(&app.q, at);
	track_asked(idx, true);
	sleep_moved();
}

/* Next or previous track: the keys and Now Playing's buttons. In a book,
 * the next or previous chapter; in a show queue, the next or previous episode as music's (Previous a few seconds in
 * restarts it), the one left keeping its place. */
static bool send_skip(bool next, bool always) {
	engine_cmd_t c = {.type = next ? CMD_NEXT : CMD_PREV, .value = always};
	if (engine_cmd(app.engine, &c)) return true;
	ui_toast(tr("Busy"));
	return false;
}

/* The place heard by now, between the events that tell it. */
static uint64_t heard_ms(void) {
	return app.pt.pos_ms + (app.state == ENGINE_PLAYING ? wall_ms() - app.heard_at : 0);
}

/* A skip ended a wait for the connection (stream_waiting), the engine paused: what was skipped to plays. */
static void wait_play(void) {
	if (send_cmd(CMD_RESUME)) app.resume_pending = true;
	else player_set_start(UI_START_NONE);
}

/* From a streamed track: whether Previous restarts it or goes back is settled here, not by the engine, so that what
 * the UI shows at once is what plays. */
static void skip_streamed(bool next, bool always) {
	bool waited = stream_waiting();
	if (!next && !always && app.coming < 0 && heard_ms() > PREV_RESTART_MS) {
		act_seek(0);
		ui_position(0);
		if (waited) wait_play();
		return;
	}
	size_t at = act_queue_current(), idx = SIZE_MAX;
	if (!app.q_guessed && at < app.q.n) {
		size_t to = np_skip_to(at, app.q.n, queue_repeat(), next ? 1 : -1, false);
		if (to == SIZE_MAX && !next) to = at; /* the first one: from its start */
		if (to < app.q.n) idx = app.q.order[to];
	}
	if (!send_skip(next, !next)) return;
	track_asked(idx, (app.state == ENGINE_PLAYING || app.start == UI_START_LOADING) && app.start != UI_START_HELD);
	if (waited && idx != SIZE_MAX) wait_play();
	sleep_moved();
}

/* always: Previous goes back a track however far this one has played (a swipe), never restarts it. So does every Previous
 * with player.prev_restart off (Settings > Controls), for songs: a book's chapters and a show queue's episodes, long
 * enough to want the start of, are as ever. */
static void skip(bool next, bool always) {
	if (episode_of(app.book)) {
		if (app.state == ENGINE_STOPPED && player_output_blocked(true)) return;
		/* Stopped on the last episode, Next produces no engine event to
		 * acknowledge a move. Keep the current episode eligible for saves. */
		if (next && app.state == ENGINE_STOPPED && !app.restoring && !app.ep_move_seq) {
			q_sync_pos();
			if (app.q.pos + 1 >= app.q.n) return;
		}
		if (send_skip(next, always)) {
			episode_moving();
			sleep_moved();
		}
		return;
	}
	if (app.book[0]) {
		book_chapter(next ? 1 : -1);
		return;
	}
	if (!next && strcmp(prefs_get("player.prev_restart", "1"), "0") == 0) always = true;
	if (radio_path(player_loaded_path())) {
		if (player_output_blocked(true)) return;
		skip_station(next);
		return;
	}
	if (app.state != ENGINE_PLAYING &&
		(app.state == ENGINE_STOPPED || spotify_path(player_loaded_path())) &&
		player_output_blocked(true))
		return;
	if (app.state != ENGINE_PLAYING && !spotify_gate(player_loaded_path())) return;
	if (!unpark()) return;
	long cur = shown_track();
	if (cur >= 0 && spotify_path(app.paths[cur]) && (app.state != ENGINE_STOPPED || app.start != UI_START_NONE)) {
		skip_streamed(next, always);
		return;
	}
	if (send_skip(next, always)) sleep_moved();
}

/* Next skips on in the book or the episode (book.next_forward, Settings > Controls), not to the next chapter or
 * episode. In a show queue that is stopped (played out), or paused at its episode's end, it is Next as ever: a skip
 * would start the episode again, or go nowhere. */
static bool next_skips(void) {
	if (!app.book[0] || strcmp(prefs_get("book.next_forward", "0"), "1") != 0) return false;
	if (!episode_of(app.book) || app.state == ENGINE_PLAYING) return true;
	size_t file;
	uint64_t ms;
	if (app.state == ENGINE_STOPPED) return false;
	return !app.track_ms || !book_place_now(&file, &ms) || (long)file != app.track_index || ms + EPISODE_END_MS < app.track_ms;
}

/* held: a volume button's repeat (player_key_held). */
static void key(key_action_t a, bool held) {
	/* The USB DAC mode: no local playback; the play key and the skips are the host's media keys,
	 * before a book's sleep timer can take them (nothing plays here to extend). */
	if (usbdac_on() && (a == KEY_ACT_PLAYPAUSE || a == KEY_ACT_NEXT || a == KEY_ACT_PREV)) {
		usbdac_media_key(a == KEY_ACT_PLAYPAUSE ? HIDKEY_PLAYPAUSE : a == KEY_ACT_NEXT ? HIDKEY_NEXT : HIDKEY_PREV);
		return;
	}
	/* The Bluetooth DAC: the sender's player instead, before the sleep timer as above. */
	if (btdac_on() && (a == KEY_ACT_PLAYPAUSE || a == KEY_ACT_NEXT || a == KEY_ACT_PREV)) {
		btdac_control(a == KEY_ACT_PLAYPAUSE ? BT_CMD_PLAYPAUSE : a == KEY_ACT_NEXT ? BT_CMD_NEXT : BT_CMD_PREV);
		return;
	}
	/* The recap's stories: the play key stops or restarts the card's snippet (until the music starts some other way:
	 * then it is the music's), the skips step the cards; neither reaches the music otherwise. */
	if ((a == KEY_ACT_PLAYPAUSE && recapsound_owns_play_key()) ||
		((a == KEY_ACT_NEXT || a == KEY_ACT_PREV) && recapsound_active())) {
		if (a == KEY_ACT_PLAYPAUSE) recapsound_toggle();
		else ui_recap_key(a == KEY_ACT_NEXT);
		report(false);
		return;
	}
	sleep_key(a); /* in a timer's last minute it extends the timer too (and says so); the key still does its job */
	switch (a) {
	case KEY_ACT_VOL_UP: change_volume(held ? 1 : volstep_parse(prefs_get(VOLSTEP_PREF, NULL))); break;
	case KEY_ACT_VOL_DOWN: change_volume(held ? -1 : -volstep_parse(prefs_get(VOLSTEP_PREF, NULL))); break;
	case KEY_ACT_PLAYPAUSE: toggle(); break;
	case KEY_ACT_NEXT:
		if (next_skips()) player_skip_step(true);
		else skip(true, false);
		break;
	case KEY_ACT_PREV: skip(false, false); break;
	case KEY_ACT_POWER: /* duties.c's */
	case KEY_ACT_COUNT: /* not an action */
	case KEY_ACT_NONE: break;
	}
	report(false);
}

void player_key(key_action_t a) {
	key(a, false);
}

void player_key_held(key_action_t a) {
	key(a, true);
}

bool player_shuffle(void) {
	return app.q.shuffle;
}

int player_repeat(void) {
	return app.repeat;
}

static void ui_transport_seek(uint64_t ms);
static void ui_transport_next(void);
static void ui_transport_book_skip(int delta_ms);

void player_skip_by(int delta_ms) {
	if (app.book[0]) {
		ui_transport_book_skip(delta_ms);
		return;
	}
	if (shown_track() < 0 || app.coming >= 0 || app.start != UI_START_NONE || radio_path(player_loaded_path())) return;
	int64_t to = (int64_t)heard_ms() + delta_ms;
	if (to < 0) to = 0;
	if (app.track_ms && app.track_index == app.current && (uint64_t)to >= app.track_ms) {
		ui_transport_next();
		return;
	}
	ui_transport_seek((uint64_t)to);
	ui_position((uint64_t)to);
}

void player_skip_step(bool forward) {
	int ms = bookspeed_skip_s(prefs_get(forward ? "book.forward_s" : "book.back_s", NULL), forward) * 1000;
	player_skip_by(forward ? ms : -ms);
}

/* ---- UI actions ------------------------------------------------------------ */

static bool copy_paths(const char *const *paths, size_t n, char ***out) {
	char **c = calloc(n, sizeof *c);
	if (!c) return false;
	for (size_t i = 0; i < n; i++) {
		c[i] = strdup(paths[i]);
		if (!c[i]) {
			folder_free(c, n); /* frees the entries that were made, skips NULL */
			return false;
		}
	}
	*out = c;
	return true;
}

static uint32_t clock_seed(void) {
	struct timespec t;
	clock_gettime(CLOCK_REALTIME, &t);
	uint32_t v = (uint32_t)t.tv_nsec ^ (uint32_t)t.tv_sec * 2654435761u;
	return v ? v : 1;
}

/* The track to put first when shuffling (decision 5): the one loaded, else
 * the queue's current one. */
static size_t shuffle_anchor(void) {
	if (shown_track() >= 0) return (size_t)shown_track();
	return app.q.n ? pq_current(&app.q) : SIZE_MAX;
}

/* CMD_SET_SHUFFLE, applied to app.q too when the engine takes it. */
static bool send_shuffle(bool on) {
	q_sync_pos();
	uint32_t seed = on ? clock_seed() : 0; /* never 0 on: the engine would pick its own */
	size_t first = shuffle_anchor();
	engine_cmd_t c = {.type = CMD_SET_SHUFFLE, .value = on, .ms = seed, .pos = first};
	if (!engine_cmd(app.engine, &c)) return false;
	app.q_sent++;
	/* Built from the list (the same in both copies), an explicit first track
	 * and the tracks lined up (none in a guessed order: Play next waits for
	 * the engine's), so even a guessed order is the engine's from here. */
	pq_set_shuffle(&app.q, on, seed, first);
	app.q_guessed = false;
	return true;
}

/* False: not played (toasted, except for nothing to play or a Spotify gate). */
static bool ui_play(const char *const *paths, size_t n, size_t start, int shuffle, const char *label,
					const char *origin) {
	if (n == 0 || start >= n) return false;
	if (!spotify_gate(paths[start])) return false;
	if (stations_only((char *const *)paths, n)) shuffle = 0; /* stations play in their order */
	char **copy;
	if (!copy_paths(paths, n, &copy)) {
		if (radio_path(paths[start])) radio_paused(); /* the gate's start: the engine is not there */
		ui_toast_status(TOAST_ERROR, tr("Out of memory"));
		return false;
	}
	/* Queue explicit intent even if the UI snapshot agrees: an earlier
	 * shuffle command may still be pending on the engine's FIFO. */
	if (shuffle >= 0 && !send_shuffle(shuffle != 0)) {
		folder_free(copy, n);
		if (radio_path(paths[start])) radio_paused();
		ui_toast(tr("Busy"));
		return false;
	}
	/* Music plays at 1x from its first sample: the book's speed goes (and
	 * its timer and chapters) ahead of the play, not after it (a reload). */
	listen_cut();
	if (app.book[0]) book_left();
	struct timespec t0;
	open_clock_start(&t0);
	if (!engine_play(app.engine, (const char *const *)copy, n, start)) {
		folder_free(copy, n);
		if (radio_path(paths[start])) radio_paused(); /* the gate's start: the engine is not there */
		if (app.book[0]) book_queued(); /* the book plays on: its chapters, at its saved speed */
		listen_sync(app.state == ENGINE_PLAYING);
		ui_toast(tr("Busy"));
		return false;
	}
	printf("play: %zu files from %zu\n", n, start);
	fflush(stdout);
	q_played(n, start);
	sleep_moved();
	/* The engine has its own copy; the old queue's strings can go. */
	leave_book(false);
	size_t old_n = app.n;
	if (app.paths_owned) folder_free(app.paths, app.n);
	app.paths = copy;
	app.paths_owned = true;
	app.paths_gen++;
	app.n = n;
#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__)
	if (old_n >= 256) malloc_trim(0);
#else
	(void)old_n;
#endif
	app.current = app.coming = -1;
	snprintf(app.folder, sizeof app.folder, "%s", label ? label : "");
	snprintf(app.origin, sizeof app.origin, "%s", origin ? origin : "");
	queue_started(start);
	crossfade_sync();
	repeat_sync();
	if (!radio_path(copy[start])) radio_paused(); /* another queue replaces a station */
	open_clock_arm(&t0);
	track_asked(start, true);
	return true;
}

/* A book's files (n > 0) relative to the root, for bookmark_start: an entry
 * left NULL (outside the root, or out of memory) matches nothing. NULL when
 * out of memory; free with folder_free. */
static char **book_rels(char *const *paths, size_t n) {
	char **rels = calloc(n, sizeof *rels);
	if (!rels) return NULL;
	char rel[512];
	for (size_t i = 0; i < n; i++)
		if (library_rel(app.lib, paths[i], rel, sizeof rel)) rels[i] = strdup(rel);
	return rels;
}

/* The sleep timer fired in the book key, the queue: its rewind from the saved place (saved_ms) holds here too. */
static uint64_t sleep_rewound(const char *key, uint64_t saved_ms, uint64_t pos) {
	if (!app.rewind_next_ms || strcmp(app.book, key) != 0) return pos;
	uint64_t to = saved_ms > app.rewind_next_ms ? saved_ms - app.rewind_next_ms : 0;
	if (to < pos) pos = to;
	printf("book: sleep rewind to %llu ms\n", (unsigned long long)pos);
	return pos;
}

/* The book key (label its queue's) becomes the queue: paths (owned; taken, or freed when refused), unshuffled,
 * restored at file index, pos, and playing. rows: a show queue's episodes, n_rows of them (owned like paths: qeps),
 * NULL for a book. False when the engine refused it (toasted). */
static bool queue_book(const char *key, const char *label, char **paths, size_t n, size_t index, uint64_t pos,
					   ud_episode_t *rows, size_t n_rows) {
	/* Restored at the place (the engine positions it exactly), then resumed. */
	struct timespec t0;
	open_clock_start(&t0);
	/* Unshuffled and without repeat, so it can reach its end (finished). */
	listen_cut(); /* before app.book changes */
	if (!engine_restore(app.engine, (const char *const *)paths, n, index, pos, false, 0, 0, NULL, REPEAT_OFF)) {
		folder_free(paths, n);
		free(rows);
		listen_sync(app.state == ENGINE_PLAYING); /* the old queue plays on */
		ui_toast(tr("Busy"));
		return false;
	}
	q_restored(n, index, false, 0, 0, NULL, REPEAT_OFF);
	/* (A show queue made again from its episode is the same only with the same files: its list is theirs.) */
	bool same = app.queued && strcmp(app.book, key) == 0 && (!episode_of(key) || same_paths(paths, n));
	leave_book(same);
	if (app.paths_owned) folder_free(app.paths, app.n);
	app.paths = paths; /* the engine has its own copy */
	app.paths_owned = true;
	app.paths_gen++;
	app.n = n;
	app.current = app.coming = -1;
	app.track_index = -1;
	app.sp_stopping = false;
	snprintf(app.folder, sizeof app.folder, "%s", label);
	snprintf(app.book, sizeof app.book, "%s", key);
	app.ep_stranger = false;
	app.ep_at = index;
	qeps_take(rows, n_rows);
	memset(qshows, 0, sizeof qshows); /* read again: a refresh may have renamed a show */
	app.paused_at = 0; /* the rewind for its pause is in pos already */
	app.queued = true;
	app.restoring = true; /* Play toggles behind the restore until its EV_TRACK */
	playpoint_start(&app.pt, index, pos);
	if (!same) book_queued();
	crossfade_sync();
	radio_paused(); /* the book replaces a station */
	open_clock_arm(&t0);
	start_asked(NULL);
	app.resume_queued = send_cmd(CMD_RESUME);
	printf("book: %s file %zu at %llu ms\n", key, index, (unsigned long long)pos);
	fflush(stdout);
	return true;
}

/* The show queue of the downloaded episode e (pod_queue_build: e, then its show's later downloaded, unplayed ones,
 * oldest first) as absolute paths, malloc'd (folder_free), and their rows in the same order (*rows, malloc'd);
 * NULL (and *rows NULL) when out of memory. */
static char **show_queue(const ud_episode_t *e, size_t *n, ud_episode_t **rows) {
	ud_episode_t *eps = NULL;
	size_t neps = userdata_episodes(app.ud, e->show, &eps), k = 0;
	pod_qep_t *q = calloc(neps ? neps : 1, sizeof *q);
	int64_t *ids = calloc(SHOW_QUEUE_MAX, sizeof *ids);
	if (q && ids) {
		for (size_t i = 0; i < neps; i++)
			q[i] = (pod_qep_t){eps[i].id, eps[i].published, eps[i].file[0] != '\0', eps[i].played};
		k = pod_queue_build(q, neps, e->id, ids, SHOW_QUEUE_MAX);
	}
	if (!k && ids) ids[k++] = e->id; /* (its show's list not read) */
	char **paths = ids ? calloc(k, sizeof *paths) : NULL;
	*rows = paths ? malloc(k * sizeof **rows) : NULL;
	if (!*rows) {
		free(paths);
		paths = NULL;
	}
	const char *root = library_root(app.lib);
	for (size_t j = 0; paths && j < k; j++) {
		(*rows)[j] = *e;
		for (size_t i = 0; ids[j] != e->id && i < neps; i++)
			if (eps[i].id == ids[j]) (*rows)[j] = eps[i];
		const char *file = (*rows)[j].file;
		size_t len = strlen(root) + 1 + strlen(file) + 1;
		if (!(paths[j] = malloc(len))) {
			folder_free(paths, k); /* the entries made, and the array */
			paths = NULL;
			free(*rows);
			*rows = NULL;
			break;
		}
		snprintf(paths[j], len, "%s/%s", root, file);
	}
	free(eps);
	free(q);
	free(ids);
	*n = k;
	return paths;
}

/* A podcast episode in its show queue keyed "pod:<id>" (the key then follows the episode playing), from its place
 * (the book's rewind for its pause; a played one from its start). */
static void ui_play_episode(int64_t id) {
	char key[32];
	snprintf(key, sizeof key, EPISODE_PREFIX "%lld", (long long)id);
	/* Already the one playing: its place now, not the one saved up to 30 s ago. */
	ud_episode_t e;
	bool again = strcmp(app.book, key) == 0 && episode_row(id, &e);
	if (again) save_book(true);
	ud_show_t show;
	if (!app.ud || !app.lib || !userdata_episode_get(app.ud, id, &e) || !e.file[0]) {
		ui_toast_status(TOAST_ERROR, tr("Episode not found"));
		return;
	}
	size_t n;
	ud_episode_t *rows;
	char **paths = show_queue(&e, &n, &rows);
	if (!paths) {
		ui_toast_status(TOAST_ERROR, tr("Out of memory"));
		return;
	}
	if (!userdata_show_get(app.ud, e.show, &show)) memset(&show, 0, sizeof show);
	uint64_t pos = e.played ? 0 : bookmark_resume_ms(e.pos_ms, e.paused_at, (int64_t)time(NULL), pause_rewind());
	if (!e.played) pos = sleep_rewound(key, e.pos_ms, pos);
	bool stranger = !again && strcmp(app.book, key) == 0; /* the key is another file's queue (its id used again) */
	if (stranger) app.book[0] = '\0';                     /* so this is a new queue: its chapters, its speed */
	if (!queue_book(key, show.title, paths, n, 0, pos, rows, n)) {
		if (stranger) snprintf(app.book, sizeof app.book, "%s", key);
		return;
	}
	app.ep = e;
	app.ep_show = show;
	snprintf(app.origin, sizeof app.origin, "show %lld ", (long long)e.show);
}

/* A station's metadata (radio_meta), a Spotify path's (spotify_meta), or a show queue's file's: its episode's title,
 * the show as the artist, the show's cover and its length (the library does not index Podcasts/). */
static bool act_track_meta(const char *path, lib_track_t *out) {
	if (radio_meta(path, out) || spotify_meta(path, out)) return true;
	const ud_episode_t *e = queued_row(path);
	if (!e) return false;
	memset(out, 0, sizeof *out);
	snprintf(out->path, sizeof out->path, "%s", path);
	utf8_sanitize(e->title, sizeof e->title, out->title, sizeof out->title); /* cut on a character */
	const char *cover = "", *show = qshow(e->show, &cover);
	if (show) utf8_sanitize(show, strlen(show), out->artist, sizeof out->artist);
	snprintf(out->cover, sizeof out->cover, "%s", cover);
	out->duration_ms = e->duration_ms;
	return true;
}

/* The book with this key, from its saved place (bookmark_start), unshuffled
 * and playing; its queue is the book's files. An episode's key plays it
 * (ui_play_episode). */
static void ui_play_book(const char *key) {
	int64_t ep = key ? episode_of(key) : 0;
	if (ep) {
		ui_play_episode(ep);
		return;
	}
	lib_book_t book;
	if (!app.lib || !key || !library_book_by_key(app.lib, key, &book)) {
		ui_toast_status(TOAST_ERROR, tr("Book not found"));
		return;
	}
	lib_track_query_t q = {.scope = LIB_TRACKS_BOOK, .id = book.album_id};
	char **paths = NULL;
	size_t n = library_track_paths(app.lib, &q, &paths);
	if (n == 0) {
		ui_toast_status(TOAST_ERROR, tr("Book not found"));
		return;
	}
	char **rels = book_rels(paths, n);
	if (!rels) {
		library_free_paths(paths, n);
		ui_toast_status(TOAST_ERROR, tr("Out of memory"));
		return;
	}
	/* Already the queue: its place now, not the one saved up to 30 s ago. */
	if (strcmp(app.book, key) == 0) save_book(true);
	userdata_book_t saved;
	memset(&saved, 0, sizeof saved);
	bool have = app.ud && userdata_book_get(app.ud, key, &saved);
	size_t index;
	uint64_t pos;
	bookmark_start(&saved, have, rels, n, (int64_t)time(NULL), pause_rewind(), &index, &pos);
	folder_free(rels, n);
	/* (pos is 0 unless it is the saved place.) */
	if (have) pos = sleep_rewound(key, saved.pos_ms, pos);
	queue_book(key, book.title, paths, n, index, pos, NULL, 0);
}

/* The queue's (app.paths, a book's files) index and position of a book's
 * saved place (bookmark_start, not rewound: the resume rewinds); unchanged
 * when out of memory. */
static void book_place(const userdata_book_t *saved, size_t *index, uint64_t *pos_ms) {
	char **rels = app.n ? book_rels(app.paths, app.n) : NULL;
	if (!rels) return;
	bookmark_start(saved, true, rels, app.n, 0 /* no pause: not rewound */, BOOKMARK_REWIND_OFF, index, pos_ms);
	folder_free(rels, app.n);
}

/* The mark replaces the saved place even if the engine is stopped and
 * Play would restore the queue directly, bypassing the library row. */
static void marked_place(size_t file) {
	app.book_played = app.book_ended = false;
	if (app.state == ENGINE_STOPPED && !app.restoring && app.pt.resumable) {
		app.pt.index = file;
		app.pt.pos_ms = 0;
		app.paused_at = 0;
		app.rewind_next_ms = 0;
		ui_position(0);
		save_soon();
	}
}

/* A book's hold sheet: Mark as finished (finished) or Start again. The book
 * loaded is paused at the start of its first file (a stopped queue is left:
 * its next Play starts from the saved place, the start for both) and has not
 * played since, so no save writes its old place over the mark; a resume still
 * unanswered is held off by mark_guard (events come in command order). A
 * pause or move the engine refuses leaves everything as it was ("Busy, try
 * again"). */
static void act_book_mark(const char *key, bool finished) {
	if (!app.ud || !key || !key[0]) return;
	userdata_book_t b, saved;
	memset(&b, 0, sizeof b);
	if (finished && userdata_book_get(app.ud, key, &saved) && saved.file[0]) {
		snprintf(b.file, sizeof b.file, "%s", saved.file);
		b.pos_ms = saved.pos_ms;
	} else {
		snprintf(b.file, sizeof b.file, "%s", key); /* the key is its first file */
	}
	b.played_at = (int64_t)time(NULL);
	b.finished = finished;
	if (strcmp(app.book, key) == 0) {
		if (app.state != ENGINE_STOPPED || app.restoring) {
			bool resuming = app.resume_pending || app.resume_queued;
			if ((app.state == ENGINE_PLAYING || resuming) && !send_cmd(CMD_PAUSE)) return;
			if (!player_goto(0, 0)) return; /* toasted; behind the pause it stays paused */
			book_position();
			sleep_book_moved(0);
			if (resuming) app.mark_guard = true;
		}
		marked_place(0);
	}
	if (userdata_book_put(app.ud, key, &b)) ui_book_saved();
	else fprintf(stderr, "koto: cannot save the place in %s\n", key);
}

/* An episode's hold sheet: Mark as played (played) or as unplayed, its place 0 either way. The episode loaded
 * is paused at its start and has not played since, as act_book_mark's book, so no save writes a place over
 * the mark; a refused pause or move marks nothing ("Busy"). */
static void act_episode_mark(int64_t id, bool played) {
	if (!app.ud || id <= 0) return;
	ud_episode_t row;
	if (episode_of(app.book) == id && episode_row(id, &row)) { /* (not when the key is another file's queue) */
		if (app.state != ENGINE_STOPPED || app.restoring) {
			bool resuming = app.resume_pending || app.resume_queued;
			if ((app.state == ENGINE_PLAYING || resuming) && !send_cmd(CMD_PAUSE)) return;
			if (!player_goto(app.ep_at, 0)) return; /* toasted; behind the pause it stays paused */
			book_position();
			sleep_book_moved(pq_find(&app.q, app.ep_at)); /* (its chapter for the timer: book_sleep_place) */
			if (resuming) app.mark_guard = true;
		}
		marked_place(app.ep_at);
		if (app.ep.id == id) app.ep.played = played;
	}
	if (userdata_episode_set_played(app.ud, id, played, (int64_t)time(NULL))) ui_book_saved();
	else fprintf(stderr, "koto: cannot mark the episode %lld\n", (long long)id);
}

/* ---- Now Playing and the Queue's actions ------------------------------------ */

/* The place after a seek to ms in the track loaded (pt.index), or behind a
 * restore of it: paused, no event tells it; playing, the next one does. A
 * pause or restore event in flight does not take it back (seek_pending). */
static void seek_sent(uint64_t ms) {
	if ((app.pt.current < 0 || (size_t)app.pt.current != app.pt.index) && !app.restoring) return;
	app.pt.pos_ms = ms;
	app.heard_at = wall_ms();
	app.seek_pending = true;
	app.seek_index = (long)app.pt.index;
	app.seek_ms = ms;
}

bool player_book_end(size_t *file, uint64_t *ms) {
	if (!book_queue() || !app.pt.ended || app.state != ENGINE_STOPPED || app.restoring || app.pt.last < 0 ||
		(size_t)app.pt.last >= app.n || app.track_index != app.pt.last || !app.track_ms)
		return false;
	*file = (size_t)app.pt.last;
	*ms = app.track_ms;
	return true;
}

/* That book, back from its end at ms of a file: restored there, paused. False: refused (toasted), as it was. */
static bool book_back(size_t file, uint64_t ms) {
	playpoint_t was = app.pt;
	app.pt.index = file;
	app.pt.pos_ms = ms;
	app.pt.ended = false;
	app.paused_at = 0; /* the place chosen, not rewound for a pause */
	app.rewind_next_ms = 0;
	if (restore_saved(false)) return true;
	app.pt = was;
	return false;
}

/* An explicit choice supersedes both automatic rewinds. Paused seeks
 * have no position event, so persist them even on a freshly restored queue. */
static void place_chosen(void) {
	app.rewind_next_ms = 0;
	if (!app.book[0]) return;
	app.paused_at = app.state == ENGINE_PLAYING ? 0 : (int64_t)time(NULL);
	app.book_played = true;
	save_soon();
}

static void act_seek(uint64_t ms) {
	size_t end_file;
	uint64_t end_ms;
	if (player_book_end(&end_file, &end_ms)) {
		if (book_back(end_file, ms)) place_chosen();
		return;
	}
	/* Stopped on a place to go back to (the track a queue ended on, an error's): the engine has nothing loaded to
	 * seek in, so the place moves, and Play starts there (the UI shows it already). */
	if (app.state == ENGINE_STOPPED && !app.restoring && app.pt.resumable && app.current >= 0 &&
		(size_t)app.current == app.pt.index) {
		app.pt.pos_ms = ms;
		if (app.book[0]) place_chosen();
		else save_soon();
		return;
	}
	if (app.state == ENGINE_STOPPED && !app.restoring && !app.open_pending) return;
	engine_cmd_t c = {.type = CMD_SEEK, .ms = ms};
	if (!engine_cmd(app.engine, &c)) {
		ui_toast(tr("Busy"));
		return;
	}
	seek_sent(ms);
	place_chosen();
	sleep_seeked();
}

static void act_next(void) {
	skip(true, false);
}

static void act_prev(void) {
	skip(false, false);
}

static void act_back(void) {
	skip(false, true);
}

static void act_set_shuffle(bool on) {
	if (app.book[0] || stations_only(app.paths, app.n)) return; /* a book (decision 6) and stations stay in order */
	if (!unpark()) return; /* (the track put first is the one shown) */
	if (!send_shuffle(on)) {
		ui_toast(tr("Busy"));
		return;
	}
	save_soon();
	show_now_playing();
}

static void act_cycle_repeat(void) {
	if (app.book[0]) return; /* a book ends (finished) */
	int was = app.repeat;
	app.repeat = app.repeat == REPEAT_OFF ? REPEAT_ALL : app.repeat == REPEAT_ALL ? REPEAT_ONE : REPEAT_OFF;
	if (!repeat_sync()) { /* (stations keep the engine's repeat all: the person's waits for the next queue) */
		app.repeat = was;
		ui_toast(tr("Busy"));
		return;
	}
	save_soon();
	show_now_playing();
}

static void act_positions(bool fast) {
	engine_cmd_t c = {.type = CMD_POSITION_EVENTS, .value = 1, .ms = fast ? POSITION_FAST_MS : POSITION_SLOW_MS};
	if (!engine_cmd(app.engine, &c)) fprintf(stderr, "koto: cannot change the position events\n");
}

static size_t act_queue_count(void) {
	return app.q.n;
}

static const char *act_queue_path(size_t pos) {
	if (pos >= app.q.n || app.q.order[pos] >= app.n) return NULL;
	return app.paths[app.q.order[pos]];
}

/* pq_find gives q.n for a track not in the queue (an EV_QUEUE can stand for
 * a queue without the track last announced: engine.h). */
static size_t act_queue_current(void) {
	return shown_track() >= 0 ? pq_find(&app.q, (size_t)shown_track()) : app.q.n;
}

/* Undoes paths_grown: the strings it made, and the array. */
static void paths_drop(char **grown, size_t n) {
	for (size_t i = app.paths_owned ? app.n : 0; i < app.n + n; i++) free(grown[i]);
	free(grown);
}

/* app.paths, then copies of the n paths, in a new array for app.paths (*out):
 * the strings before them are app.paths' own when it owns them (its array
 * alone goes then), copies when borrowed. False when out of memory. */
static bool paths_grown(const char *const *paths, size_t n, char ***out) {
	char **g = calloc(app.n + n, sizeof *g);
	if (!g) return false;
	bool ok = true;
	for (size_t i = 0; ok && i < app.n; i++)
		ok = (g[i] = app.paths_owned ? app.paths[i] : strdup(app.paths[i])) != NULL;
	for (size_t i = 0; ok && i < n; i++) ok = (g[app.n + i] = strdup(paths[i])) != NULL;
	if (!ok) paths_drop(g, n);
	else *out = g;
	return ok;
}

/* While the order is a guess, a position may name another track in the
 * engine's queue: nothing is sent until its EV_QUEUE (a few ms). */
static bool q_guess_refuses(void) {
	if (!app.q_guessed) return false;
	ui_toast(tr("Busy"));
	return true;
}

static bool act_queue_jump(size_t pos) {
	if (pos >= app.q.n) return false;
	/* The playing track: a jump would reload it from 0 (in a book, losing the place). */
	if (shown_track() >= 0 && pos == act_queue_current()) return true;
	if (q_guess_refuses()) return false;
	const char *to = app.q.order[pos] < app.n ? app.paths[app.q.order[pos]] : NULL;
	if (to && !spotify_gate(to)) return false;
	if (!radio_path(to)) radio_paused(); /* a station left: before the jump's load */
	engine_cmd_t c = {.type = CMD_JUMP, .pos = pos};
	if (!engine_cmd(app.engine, &c)) {
		radio_paused(); /* the gate's start of a station: the engine is not there */
		ui_toast(tr("Busy"));
		return false;
	}
	pq_jump(&app.q, pos); /* not counted: no EV_QUEUE; its EV_TRACK follows */
	track_asked(app.q.order[pos], true);
	if (app.q.order[pos] != app.ep_at || app.ep_move_seq) episode_moving();
	sleep_moved();
	return true;
}

/* A show queue's order changed (a move, a remove): the playing episode's play-order position is its chapter for the
 * sleep timer, which follows it there. */
static void episode_renumbered(void) {
	if (episode_of(app.book)) sleep_book_renumbered(pq_find(&app.q, app.ep_at));
}

/* next: Play next's (pq_move_next), whatever to says. */
static bool queue_move(size_t from, size_t to, bool next) {
	if (book_queue() || from >= app.q.n || to >= app.q.n || q_guess_refuses()) return false;
	engine_cmd_t c = {.type = CMD_MOVE, .pos = from, .to = to, .value = next};
	if (!engine_cmd(app.engine, &c)) {
		ui_toast(tr("Busy"));
		return false;
	}
	app.q_sent++;
	q_sync_pos();
	if (next)
		pq_move_next(&app.q, from);
	else
		pq_move(&app.q, from, to);
	episode_renumbered();
	save_soon();
	return true;
}

static bool act_queue_move(size_t from, size_t to) {
	return queue_move(from, to, false);
}

/* Play next's toast for what went to queue position at: right after the track loaded, or behind others lined up. */
static const char *next_said(size_t at) {
	return at == app.q.pos + 1 ? tr("Playing next") : tr("Added to Up next");
}

static void episode_renumbered(void);

/* The toast's Undo. By track number, so neither a guessed order nor a move since matters; a track of it that plays
 * by now plays on and stays. */
static void queue_undo(void) {
	size_t first = undo.first, n = undo.n;
	undo.n = 0;
	if (!n) return;
	engine_cmd_t c = {.type = CMD_REMOVE, .value = 1, .pos = first, .n = n};
	if (!engine_cmd(app.engine, &c)) {
		ui_toast(tr("Busy"));
		return;
	}
	app.q_sent++;
	q_sync_pos();
	pq_remove_tracks(&app.q, first, n);
	episode_renumbered();
	save_soon();
	ui_toast(tr("Removed from queue"));
	ui_queue_changed();
}

/* paths (n, copied) into the queue: next after the track loaded and those Play next lined up before, else at its end;
 * nothing loaded, they play (as a tap on the first). Toasted either way. */
static bool queue_insert(const char *const *paths, size_t n, bool next, const char *title) {
	/* Next: after the track shown, where the engine must be too. */
	if (next && !unpark()) return false;
	/* The engine has the queue (given, or a restore on its way). */
	bool loaded = app.n > 0 && (app.queued || app.restoring);
	size_t had = loaded ? app.q.n : 0;
	if (had > QUEUE_MAX || n > QUEUE_MAX - had) {
		ui_toast(tr("The queue is full"));
		return false;
	}
	if (!loaded) return transport_play(paths, n, 0, 0, title, ""); /* the queue, as a tap on the first plays it */
	/* Next is after the track loaded, a position a guessed order may not have. */
	if (next && q_guess_refuses()) return false;
	char **grown;
	if (!paths_grown(paths, n, &grown)) {
		ui_toast_status(TOAST_ERROR, tr("Out of memory"));
		return false;
	}
	q_sync_pos();
	size_t at = next ? pq_next_pos(&app.q) : app.q.n;
	/* Next: by the engine's own current track (CMD_INSERT value 1); at is
	 * where it lands in our copy until the EV_QUEUE settles it. */
	engine_cmd_t c = {.type = CMD_INSERT, .paths = paths, .n = n, .value = next, .pos = at, .to = app.n};
	if (!engine_cmd(app.engine, &c)) {
		paths_drop(grown, n);
		ui_toast(tr("Busy"));
		return false;
	}
	app.q_sent++;
	if (app.paths_owned) free(app.paths); /* its strings are in grown */
	app.paths = grown;
	app.paths_owned = true;
	app.paths_gen++;
	/* Out of memory: the engine's copy brings them. */
	if (next)
		pq_insert_next(&app.q, app.n, n);
	else
		pq_insert(&app.q, app.n, n, at);
	undo.first = app.n;
	undo.n = n;
	app.n += n;
	save_soon();
	char count[48], what[256];
	fmt_tracks(count, sizeof count, n);
	if (n == 1) snprintf(what, sizeof what, "%s", title && *title ? title : base_name(paths[0]));
	else if (title && *title) snprintf(what, sizeof what, "%.180s \xc2\xb7 %s", title, count);
	else snprintf(what, sizeof what, "%s", count);
	ui_toast_undo(next ? next_said(at) : tr("Added to queue"), what, queue_undo);
	ui_queue_changed();
	return true;
}

static bool act_queue_add(const char *const *paths, size_t n, bool next, const char *title) {
	if (!paths || n == 0) return false;
	if (app.book[0]) {
		ui_toast(episode_of(app.book) ? tr("Not while a podcast plays") : tr("Not while a book plays"));
		return false;
	}
	return queue_insert(paths, n, next, title);
}

/* An episode's Play next / Add to queue: only into a show queue (which then mixes shows), never music or a book's.
 * One queued already moves there instead (as Play next puts it, or to the end); the playing one stays. */
static void act_episode_queue(int64_t id, bool next) {
	ud_episode_t e;
	bool loaded = app.n > 0 && (app.queued || app.restoring);
	if (!episode_of(app.book) || !loaded) {
		ui_toast(tr("Only while a podcast plays"));
		return;
	}
	if (!app.ud || !app.lib || !userdata_episode_get(app.ud, id, &e) || !e.file[0]) {
		ui_toast_status(TOAST_ERROR, tr("Episode not found"));
		return;
	}
	if (q_guess_refuses()) return;
	q_sync_pos();
	for (size_t i = 0; i < app.n; i++) {
		const char *rel = rel_of(app.paths[i]);
		size_t from = rel && strcmp(rel, e.file) == 0 ? pq_find(&app.q, i) : app.q.n;
		if (from >= app.q.n) continue; /* not this file, or removed from the queue */
		if (from == app.q.pos) {
			ui_toast(tr("Already playing"));
			return;
		}
		size_t to = app.q.n - 1;
		if ((!next && from == to) || queue_move(from, to, next)) {
			ui_toast("%s: %s", next ? next_said(pq_find(&app.q, i)) : tr("Moved to the end"), e.title);
			ui_queue_changed();
		}
		return;
	}
	const char *root = library_root(app.lib);
	size_t len = strlen(root) + 1 + strlen(e.file) + 1;
	char *path = malloc(len);
	if (!path || !qeps_add(&e)) { /* its row first: the queue's change reads its title */
		free(path);
		ui_toast_status(TOAST_ERROR, tr("Out of memory"));
		return;
	}
	snprintf(path, len, "%s/%s", root, e.file);
	const char *one = path;
	if (queue_insert(&one, 1, next, e.title)) book_files_changed(false);
	free(path);
}

static void ui_transport_episode_queue(int64_t id, bool next) {
	act_episode_queue(id, next);
	report(true);
}

typedef enum { RM_DONE, RM_REFUSED, RM_BUSY } rm_t;

/* CMD_REMOVE at pos, without a toast: REFUSED for a book (not a show queue), a position out of range or the playing
 * one; BUSY while the order is a guess or the engine's queue is full. */
static rm_t queue_remove(size_t pos) {
	q_sync_pos();
	if (book_queue() || pos >= app.q.n || pos == app.q.pos) return RM_REFUSED;
	if (app.q_guessed) return RM_BUSY;
	engine_cmd_t c = {.type = CMD_REMOVE, .pos = pos};
	if (!engine_cmd(app.engine, &c)) return RM_BUSY;
	app.q_sent++;
	pq_remove(&app.q, pos);
	episode_renumbered();
	save_soon();
	return RM_DONE;
}

static bool act_queue_remove(size_t pos) {
	if (!unpark()) return false; /* (the engine refuses its own current track) */
	q_sync_pos();
	if (book_queue() || pos >= app.q.n || pos == app.q.pos || q_guess_refuses()) return false;
	rm_t r = queue_remove(pos);
	if (r == RM_BUSY) ui_toast(tr("Busy"));
	return r == RM_DONE;
}

/* Everything but the playing track goes. */
static bool act_queue_clear(void) {
	if (!unpark()) return false;
	q_sync_pos();
	if (book_queue() || shown_track() < 0 || app.q.n < 2 || q_guess_refuses()) return false;
	engine_cmd_t c = {.type = CMD_CLEAR};
	if (!engine_cmd(app.engine, &c)) {
		ui_toast(tr("Busy"));
		return false;
	}
	app.q_sent++;
	pq_clear(&app.q);
	episode_renumbered();
	save_soon();
	ui_queue_changed();
	return true;
}

/* ---- Folders' Delete (fileop.c's worker) ------------------------------------- */

#define DROP_CHUNK 32    /* CMD_REMOVEs per turn: half the engine's command queue */
#define DROP_RETRY_MS 50 /* the next chunk's wait */
#define DROPS_MAX 8      /* deleted paths whose queued tracks are still going */
#define FORGETS_MAX 8    /* deletes the library forgets once a scan lets go of its database */

static struct {
	bool up;               /* the worker runs and its fd is in the loop */
	size_t deletes;        /* deletes asked for and not done yet */
	lv_timer_t *deleting;  /* "Deleting…" once a delete has run DELETING_TOAST_MS */
	char *drops[DROPS_MAX]; /* deleted paths (canonical) whose queued tracks go, a chunk a turn */
	size_t ndrops;
	lv_timer_t *drop_timer; /* the next chunk, while drops remain */
	char *forgets[FORGETS_MAX]; /* relative paths deleted while a scan held library.db, oldest first */
	size_t nforgets;
	bool followed; /* this scan's moved files were looked for */
	bool rescan; /* a copy under the root ended while a scan ran: another follows it */
} fop;

/* path is under a deleted path and really gone (lstat no longer finds it): a survivor of a partial delete stays
 * queued, as the library keeps it (library_forget_prefix). */
static bool dropped(const char *path) {
	for (size_t i = 0; i < fop.ndrops; i++)
		if (fileop_at_or_under(path, fop.drops[i])) {
			struct stat st;
			return lstat(path, &st) != 0 && (errno == ENOENT || errno == ENOTDIR);
		}
	return false;
}

static void drops_clear(void) {
	for (size_t i = 0; i < fop.ndrops; i++) free(fop.drops[i]);
	fop.ndrops = 0;
	if (fop.drop_timer) lv_timer_delete(fop.drop_timer);
	fop.drop_timer = NULL;
}

static void drop_due(lv_timer_t *t);

/* Up to DROP_CHUNK of the queued tracks under the deleted paths go, from the last position up (the playing one
 * never: a delete is refused then); the rest at the next turn. A book ends it (its queue is not edited; a show
 * queue's is); a full
 * engine queue or a guessed order waits. No toast: this is the app's own cleanup. */
static void drop_step(void) {
	bool any = false, more = false;
	size_t sent = 0;
	for (size_t pos = app.q.n; pos-- > 0;) {
		size_t t = app.q.order[pos];
		if (t >= app.n || !dropped(app.paths[t])) continue;
		q_sync_pos();
		if (pos == app.q.pos) continue;
		if (sent == DROP_CHUNK) {
			more = true;
			break;
		}
		rm_t r = queue_remove(pos);
		if (r == RM_BUSY) {
			more = true;
			break;
		}
		if (r == RM_REFUSED) break;
		sent++;
		any = true;
	}
	if (any) ui_queue_changed();
	if (!more)
		drops_clear();
	else if (!fop.drop_timer)
		fop.drop_timer = lv_timer_create(drop_due, DROP_RETRY_MS, NULL);
}

static void drop_due(lv_timer_t *t) {
	(void)t;
	drop_step();
}

static void queue_drop_under(const char *abs_path) {
	char *p = strdup(abs_path);
	if (!p) return;
	if (fop.ndrops == DROPS_MAX) { /* not reached (the worker takes 4 jobs): the oldest gives way */
		free(fop.drops[0]);
		memmove(fop.drops, fop.drops + 1, (DROPS_MAX - 1) * sizeof *fop.drops);
		fop.ndrops--;
	}
	fop.drops[fop.ndrops++] = p;
	drop_step();
}

void player_queue_drop(const char *abs_path) {
	if (abs_path) queue_drop_under(abs_path);
}

/* The library forgets rel (deleted; not tried unless library), then user.db (its albums the library deleted too).
 * With a scan holding library.db, false: user.db forgets the tracks now, and the library is asked again
 * (forgets_retry). */
static bool forget(const char *rel, bool library) {
	char **albums = NULL;
	size_t n = 0;
	bool busy = !library;
	bool ok = library && library_forget_prefix(app.lib, rel, &albums, &n, &busy);
	if (!ok && !busy) fprintf(stderr, "koto: the library could not forget %s (the next scan will)\n", rel);
	if (app.ud && !userdata_forget_prefix(app.ud, library_root(app.lib), rel, (const char *const *)albums, n))
		fprintf(stderr, "koto: user.db could not forget %s\n", rel);
	library_free_paths(albums, n);
	return ok || !busy;
}

/* The deletes the library could not forget while a scan ran, in order, stopping at the first still busy. */
static bool forgets_retry(void) {
	size_t done = 0;
	while (done < fop.nforgets && (!app.lib || forget(fop.forgets[done], true))) free(fop.forgets[done++]);
	memmove(fop.forgets, fop.forgets + done, (fop.nforgets - done) * sizeof *fop.forgets);
	fop.nforgets -= done;
	if (done && app.lib) ui_favourites_changed();
	return fop.nforgets == 0;
}

static void buttons_moved(void *ctx, const char *old_rel, const char *new_rel, const char *const *old_ids,
						  const char *const *new_ids, size_t n);

void player_library_event(const lib_event_t *ev) {
	/* What moved on a computer keeps its favourites and plays: as the covers begin, which can take minutes, and at the
	 * scan's end, when library.db is free again. */
	if (ev->type == LIB_SCAN_STARTED) fop.followed = false;
	bool end = ev->type == LIB_SCAN_DONE || ev->type == LIB_SCAN_FAILED;
	if (end || (ev->type == LIB_COVERS_PROGRESS && !fop.followed)) {
		fop.followed = true;
		if (filemove_follow_scan(app.lib, app.ud, buttons_moved, NULL)) ui_favourites_changed();
	}
	if (fop.nforgets && (ev->type == LIB_SCAN_DONE || ev->type == LIB_SCAN_FAILED || ev->type == LIB_COVERS_DONE))
		forgets_retry();
	if (fop.rescan && app.lib && (ev->type == LIB_SCAN_DONE || ev->type == LIB_SCAN_FAILED) &&
		library_scan_start(app.lib))
		fop.rescan = false;
}

static void forget_later(const char *rel) {
	if (fop.nforgets == FORGETS_MAX) { /* the oldest is left to the next scan */
		fprintf(stderr, "koto: the library could not forget %s (the next scan will)\n", fop.forgets[0]);
		free(fop.forgets[0]);
		memmove(fop.forgets, fop.forgets + 1, (FORGETS_MAX - 1) * sizeof *fop.forgets);
		fop.nforgets--;
	}
	char *p = strdup(rel);
	if (p) fop.forgets[fop.nforgets++] = p;
	else fprintf(stderr, "koto: the library could not forget %s (the next scan will)\n", rel);
}

/* A delete is done (what failed stays): the library and user.db forget what went, the queue drops it. r->path is
 * the canonical spelling act_fileop_delete gave the worker. The library waits only 100 ms for a scan's batch: else
 * it forgets at the scan's end. */
static void fileop_deleted(const fileop_result_t *r) {
	if (fop.deletes) fop.deletes--;
	if (!fop.deletes && fop.deleting) {
		lv_timer_delete(fop.deleting);
		fop.deleting = NULL;
	}
	char rel[FILEOP_PATH_MAX];
	if (app.lib && library_rel(app.lib, r->path, rel, sizeof rel)) {
		bool wait = !forgets_retry(); /* then this one waits too: in order */
		if (!forget(rel, !wait)) forget_later(rel);
	}
	queue_drop_under(r->path);
	ui_favourites_changed();
	ui_fileop_done(r->path, r->files, r->failed);
	if (r->failed) {
		ui_toast_status(TOAST_ERROR, trn("Couldn't delete %zu file", "Couldn't delete %zu files", (long)r->failed), r->failed);
	} else {
		const char *slash = strrchr(r->path, '/');
		ui_toast(tr("Deleted '%s'"), slash ? slash + 1 : r->path);
	}
}

/* A copy's progress, or its end: one under the root is scanned in (after the scan running, if one is), and Folders
 * shows it. The toast is the UI's. */
static void fileop_copied(const fileop_result_t *r) {
	if (r->progress) {
		ui_fileop_copy_progress(r->path, r->files, r->files_total, r->bytes_done, r->bytes_total);
		return;
	}
	if (r->ok && app.lib && fileop_at_or_under(r->dest, library_root(app.lib))) {
		if (!library_scan_start(app.lib)) fop.rescan = true;
		folders_refresh();
	}
	ui_fileop_copied(r->path, r->dest, r->ok, r->cancelled);
}

static void on_fileop_fd(int fd, short revents, void *ud) {
	(void)fd;
	(void)revents;
	(void)ud;
	static fileop_result_t r; /* 8 KB: off the stack */
	while (fileop_poll(&r)) {
		if (r.kind == FILEOP_COUNT)
			ui_fileop_counted(r.path, r.files, r.bytes, r.ok);
		else if (r.kind == FILEOP_DELETE)
			fileop_deleted(&r);
		else if (r.kind == FILEOP_COPY)
			fileop_copied(&r);
	}
}

/* The worker starts at the first Delete's count. */
static bool fileop_up(void) {
	if (fop.up) return true;
	if (!fileop_start()) return false;
	if (!loop_add(app.loop, fileop_event_fd(), POLLIN, on_fileop_fd, NULL)) {
		fileop_shutdown();
		return false;
	}
	fop.up = true;
	return true;
}

/* The one spelling of abs_path the worker, the playing check and the queue see (fileop_target: under the card's
 * root, never the root, no empty, "." or ".." component), into out; never .koto or anything under it
 * (fname_protected: the app's own files, read-only). False (logged, refusal toasted) for any other. */
static bool card_path(const char *abs_path, char *out, size_t cap, const char *refusal) {
	if (abs_path && app.lib && fileop_target(library_root(app.lib), abs_path, out, cap) &&
		!fname_protected(library_root(app.lib), out))
		return true;
	fprintf(stderr, "koto: refused %s: not a path under the library root, or under .koto\n",
			abs_path ? abs_path : "(null)");
	ui_toast("%s", tr(refusal)); /* every caller passes a TR_MARK literal */
	return false;
}

static bool fileop_path(const char *abs_path, char *out, size_t cap) {
	return card_path(abs_path, out, cap, TR_MARK("Can't delete that"));
}

/* Results come back under the canonical spelling (the same as Folders' paths). */
static void act_fileop_count(const char *abs_path) {
	char path[FILEOP_PATH_MAX];
	if (!fileop_path(abs_path, path, sizeof path)) {
		ui_fileop_counted(abs_path, 0, 0, false);
		return;
	}
	if (!fileop_up() || !fileop_count(path)) ui_fileop_counted(path, 0, 0, false);
}

static void deleting_due(lv_timer_t *t) {
	(void)t;
	fop.deleting = NULL; /* one-shot: LVGL deletes it */
	if (fop.deletes) ui_toast(tr("Deleting\xe2\x80\xa6"));
}

static bool act_fileop_delete(const char *abs_path) {
	char path[FILEOP_PATH_MAX];
	if (!fileop_path(abs_path, path, sizeof path)) return false;
	if (app.current >= 0 && (size_t)app.current < app.n && fileop_at_or_under(app.paths[app.current], path)) {
		ui_toast(tr("Can't delete what's playing"));
		return false;
	}
	if (!fileop_up() || !fileop_delete(path)) {
		ui_toast(tr("Busy"));
		return false;
	}
	fop.deletes++;
	if (!fop.deleting) {
		fop.deleting = lv_timer_create(deleting_due, DELETING_TOAST_MS, NULL);
		if (fop.deleting) lv_timer_set_repeat_count(fop.deleting, 1);
	}
	return true;
}

/* ---- Files' Rename, Move and Copy ------------------------------------------------ */

/* The strings of paths[0..n) (each malloc'd) at or under from rewritten to to: true when any was. One that cannot be
 * (out of memory) keeps its old path, logged. */
static bool repath_paths(char **paths, size_t n, const char *from, const char *to) {
	bool any = false;
	size_t fl = strlen(from), tl = strlen(to);
	for (size_t i = 0; paths && i < n; i++) {
		size_t len = strlen(paths[i]);
		if (len < fl || strncmp(paths[i], from, fl) != 0 || (paths[i][fl] != '\0' && paths[i][fl] != '/')) continue;
		char *p = malloc(len - fl + tl + 1);
		if (!p || !fs_repath(paths[i], from, to, p, len - fl + tl + 1)) {
			fprintf(stderr, "koto: out of memory to repath %s\n", paths[i]);
			free(p);
			continue;
		}
		free(paths[i]);
		paths[i] = p;
		any = true;
	}
	return any;
}

/* Right after the rename (filemove_run's renamed, before the library, user.db and the playlists follow): the queue's
 * paths (the app's, the state loaded at start-up, which it may borrow, the book's key, and the engine's) follow it,
 * so no track change opens a stale path, and the state file is written soon. */
static void queue_paths_moved(void *ctx, const char *from, const char *to) {
	(void)ctx;
	bool any = repath_paths(app.paths, app.n, from, to);
	if (app.loaded.paths != app.paths) repath_paths(app.loaded.paths, app.loaded.n, from, to);
	char old_rel[FILEOP_PATH_MAX], new_rel[FILEOP_PATH_MAX], book[sizeof app.book];
	bool relative = app.book[0] && library_rel(app.lib, from, old_rel, sizeof old_rel) &&
					library_rel(app.lib, to, new_rel, sizeof new_rel);
	bool book_moved = relative && book_queue() && fs_repath(app.book, old_rel, new_rel, book, sizeof book);
	if (book_moved) strcpy(app.book, book);
	if (relative && episode_of(app.book)) {
		/* Keep the file-to-episode lookup in step with the renamed queue and user.db. */
		char path[sizeof app.ep.file];
		for (size_t i = 0; i < app.n_qeps; i++)
			if (fs_repath(app.qeps[i].file, old_rel, new_rel, path, sizeof path)) strcpy(app.qeps[i].file, path);
		if (fs_repath(app.ep.file, old_rel, new_rel, path, sizeof path)) strcpy(app.ep.file, path);
	}
	if (any) {
		app.paths_gen++; /* strings were replaced: queue_key hashes again */
		const char *prefixes[] = {from, to};
		engine_cmd_t c = {.type = CMD_REPATH, .paths = prefixes, .n = 2};
		if (!engine_cmd(app.engine, &c)) fprintf(stderr, "koto: the engine's queue did not follow %s\n", to);
	}
	if (any || book_moved) save_soon();
}

static void buttons_moved(void *ctx, const char *old_rel, const char *new_rel, const char *const *old_ids,
						  const char *const *new_ids, size_t n) {
	(void)ctx;
	things_moved(old_rel, new_rel, old_ids, new_ids, n);
}

static bool act_file_move(const char *old_abs, const char *new_abs) {
	char from[FILEOP_PATH_MAX], to[FILEOP_PATH_MAX];
	if (!card_path(old_abs, from, sizeof from, TR_MARK("Can't move that")) ||
		!card_path(new_abs, to, sizeof to, TR_MARK("Can't move that")))
		return false;
	if (strcmp(from, to) == 0) return true; /* nothing to do */
	if (fileop_at_or_under(to, from)) {
		ui_toast(tr("Can't move a folder into itself"));
		return false;
	}
	/* rename(2) would replace what is there. The same file is a change of case alone (the card ignores case), which
	 * filemove_run makes through a temporary name. */
	struct stat st_from, st_to;
	if (lstat(to, &st_to) == 0 &&
		!(lstat(from, &st_from) == 0 && st_from.st_dev == st_to.st_dev && st_from.st_ino == st_to.st_ino)) {
		ui_toast(tr("'%s' is already here"), base_name(to));
		return false;
	}
	if (app.current >= 0 && (size_t)app.current < app.n && fileop_at_or_under(app.paths[app.current], from)) {
		ui_toast(tr("Playing now"));
		return false;
	}
	if (library_scan_running(app.lib)) {
		ui_toast(tr("Library scan running"));
		return false;
	}
	/* A count, delete or copy queued or running at, under or above either path: the rename would pull its tree from
	 * under it (or put one in its way). */
	if (fileop_busy_with(from) || fileop_busy_with(to)) {
		ui_toast(tr("Busy"));
		return false;
	}
	if (filemove_run(app.lib, app.ud, from, to, queue_paths_moved, buttons_moved, NULL) == FM_RENAME_FAILED) {
		ui_toast_status(TOAST_ERROR, tr("Couldn't move '%s'"), base_name(from));
		return false;
	}
	ui_favourites_changed();
	folders_refresh();
	ui_queue_changed();
	return true;
}

/* dst_dir_abs may be the root itself. */
static bool act_file_copy(const char *src_abs, const char *dst_dir_abs) {
	char src[FILEOP_PATH_MAX], dst[FILEOP_PATH_MAX];
	if (!card_path(src_abs, src, sizeof src, TR_MARK("Can't copy that"))) return false;
	const char *root = library_root(app.lib);
	size_t rn = strlen(root), dn = dst_dir_abs ? strlen(dst_dir_abs) : 0;
	while (dn > rn && dst_dir_abs[dn - 1] == '/') dn--;
	if (dst_dir_abs && dn == rn && strncmp(dst_dir_abs, root, rn) == 0)
		snprintf(dst, sizeof dst, "%s", root);
	else if (!card_path(dst_dir_abs, dst, sizeof dst, TR_MARK("Can't copy there")))
		return false;
	if (fileop_at_or_under(dst, src)) {
		ui_toast(tr("Can't copy a folder into itself"));
		return false;
	}
	if (!fileop_up() || !fileop_copy(src, dst)) {
		ui_toast(tr("Busy"));
		return false;
	}
	return true;
}

/* src_abs as file_copy took it: spelled as that gave it to the worker. */
static void act_file_copy_cancel(const char *src_abs) {
	char src[FILEOP_PATH_MAX];
	if (!fop.up || !src_abs || !app.lib) return;
	fileop_cancel_copy(fileop_target(library_root(app.lib), src_abs, src, sizeof src) ? src : src_abs);
}

/* ---- the transports, as the UI calls them ---------------------------------- */

/* A DAC mode holds the card: nothing plays here until it stops (reachable behind Home by the
 * Control Panel's Settings, ruling R12; the mini player is hidden and the play and skip keys go to
 * the host or the sender). */
static bool dac_holds(void) {
	if (usbdac_on()) ui_toast(tr("USB DAC is on"));
	else if (btdac_on()) ui_toast(tr("Bluetooth DAC is on"));
	else return false;
	return true;
}

/* The person played, paused or skipped from the UI: standby hears of it
 * (a replug no longer resumes) along with the state the action left.
 * transport_play: false when not played (toasted, but for nothing to play
 * or a Spotify gate). */
static bool transport_play(const char *const *paths, size_t n, size_t start, int shuffle, const char *label,
						   const char *origin) {
	if (dac_holds() || player_output_blocked(true)) return false;
	bool played = ui_play(paths, n, start, shuffle, label, origin);
	report(true);
	return played;
}

static void ui_transport_play(const char *const *paths, size_t n, size_t start, int shuffle, const char *label,
							  const char *origin) {
	transport_play(paths, n, start, shuffle, label, origin);
}

static void ui_transport_playpause(void) {
	if (dac_holds()) return;
	if (app.state != ENGINE_PLAYING && !station_starting() && app.start != UI_START_LOADING && player_output_blocked(true))
		return;
	toggle();
	report(true);
}

static void ui_transport_book(const char *key) {
	if (dac_holds() || player_output_blocked(true)) return;
	ui_play_book(key);
	report(true);
}

static void ui_transport_episode(int64_t id) {
	if (dac_holds() || player_output_blocked(true)) return;
	ui_play_episode(id);
	report(true);
}

static void ui_transport_episode_mark(int64_t id, bool played) {
	act_episode_mark(id, played);
	report(true);
}

static void ui_transport_book_mark(const char *key, bool finished) {
	act_book_mark(key, finished);
	report(true);
}

static void ui_transport_seek(uint64_t ms) {
	act_seek(ms);
	report(true);
}

static void ui_transport_next(void) {
	if (dac_holds()) return;
	act_next();
	report(true);
}

static void ui_transport_prev(void) {
	if (dac_holds()) return;
	act_prev();
	report(true);
}

static void ui_transport_back(void) {
	if (dac_holds()) return;
	act_back();
	report(true);
}

static bool ui_transport_jump(size_t pos) {
	if (dac_holds() || player_output_blocked(true)) return false;
	bool ok = act_queue_jump(pos);
	report(true);
	return ok;
}

static void ui_transport_book_skip(int delta_ms) {
	book_skip(delta_ms);
	report(true);
}

static void ui_transport_chapter(int dir) {
	book_chapter(dir);
	report(true);
}

static void ui_transport_goto_chapter(size_t i) {
	book_goto_chapter(i);
	report(true);
}

static void ui_transport_bookmark_goto(size_t i) {
	book_bookmark_goto(i);
	report(true);
}

static bool ui_transport_bookmark_delete(size_t i) {
	bool ok = book_bookmark_delete(i);
	report(true);
	return ok;
}

/* ---- the clock ------------------------------------------------------------- */

static bool pref_on(const char *key) {
	return strcmp(prefs_get(key, "1"), "0") != 0;
}

void player_time_refresh(void) {
	char text[64] = "";
	if (strcmp(prefs_get("setup.done", ""), "1") == 0 && pref_on("clock.show")) {
		time_t t = clock_now();
		struct tm lt;
		if (localtime_r(&t, &lt)) clock_format_hm(&lt, pref_on("clock.24h"), text, sizeof text);
	}
	ui_status_time(text);
}

static void act_get_clock(ui_clock_t *out) {
	time_t t = clock_now();
	struct tm lt;
	memset(out, 0, sizeof *out);
	if (localtime_r(&t, &lt)) {
		out->year = lt.tm_year + 1900;
		out->month = lt.tm_mon + 1;
		out->day = lt.tm_mday;
		out->hour = lt.tm_hour;
		out->minute = lt.tm_min;
	}
	out->offset_min = clock_pref_offset();
	const char *zone = prefs_get("clock.zone", "");
	if (zones_valid(zones_root(), zone)) snprintf(out->zone, sizeof out->zone, "%s", zone);
	out->h24 = pref_on("clock.24h");
	out->show = pref_on("clock.show");
}

/* c's date and time are the clock's (or were, up to late_s ago): read from it, not set by hand. */
static bool clock_unchanged(const ui_clock_t *c, int late_s) {
	struct tm tm = {.tm_year = c->year - 1900, .tm_mon = c->month - 1, .tm_mday = c->day, .tm_hour = c->hour,
					.tm_min = c->minute, .tm_isdst = -1};
	time_t t = mktime(&tm), now = clock_now();
	return t != (time_t)-1 && now >= t && now < t + 60 + late_s;
}

static bool act_set_clock(const ui_clock_t *c) {
	bool named = c->zone[0] && zones_valid(zones_root(), c->zone);
	bool same_zone = c->offset_min == clock_pref_offset() && strcmp(prefs_get("clock.zone", ""), named ? c->zone : "") == 0;
	/* Before the zone below changes. A synced clock only gets the zone: a second or two may have passed since c was read. */
	bool keep = same_zone ? clock_unchanged(c, 0) : wifi_clock_synced() && clock_unchanged(c, 5);
	if (named) clock_apply_zone(c->zone); /* before the time: it is local to this zone */
	else clock_apply_tz(c->offset_min);
	if (!keep && !clock_set_local(c->year, c->month, c->day, c->hour, c->minute)) {
		clock_apply_saved(); /* nothing changed: Setup stays open */
		fprintf(stderr, "koto: cannot set the clock\n");
		ui_toast_status(TOAST_ERROR, tr("Cannot set the clock"));
		return false;
	}
	char v[16];
	snprintf(v, sizeof v, "%d", c->offset_min);
	prefs_set("clock.offset_min", v);
	if (named) {
		prefs_set("clock.zone", c->zone);
		if (!clock_link_localtime(c->zone)) fprintf(stderr, "koto: cannot link the localtime for %s\n", c->zone);
	} else {
		prefs_set("clock.zone", ""); /* a fixed offset: no named zone */
	}
	prefs_set("clock.24h", c->h24 ? "1" : "0");
	prefs_set("clock.show", c->show ? "1" : "0");
	player_time_refresh();
	duties_clock_changed();
	return true;
}

static void act_setup_done(void) {
	prefs_set("setup.done", "1");
	player_time_refresh(); /* the bar's time shows from now (setup.done) */
	duties_clock_changed();
}

/* Settings' Library group. */
static bool act_rescan(void) {
	return app.lib && library_scan_start(app.lib);
}

/* The rule changes only between scans: a scan's writer keeps the one it opened with. The scan
 * started here re-keys the library to it first (library_writer_rekey). */
static bool act_set_strip_articles(bool on) {
	if (app.lib && library_scan_running(app.lib)) return false;
	prefs_set("library.strip_articles", on ? "1" : "0");
	lib_set_strip_articles(on);
	if (app.lib && !library_scan_start(app.lib)) fprintf(stderr, "koto: cannot start the library scan\n");
	return true;
}

static bool act_set_music_dir(const char *rel, bool rescan) {
	if (app.lib && library_scan_running(app.lib)) return false;
	lib_set_music_dir(rel ? rel : "");
	char norm[LIB_DIR_MAX];
	lib_music_dir(norm, sizeof norm);
	prefs_set("library.music_dir", norm);
	if (rescan && app.lib && !library_scan_start(app.lib)) fprintf(stderr, "koto: cannot start the library scan\n");
	return true;
}

static bool act_set_books_dir(const char *rel, bool rescan) {
	if (app.lib && library_scan_running(app.lib)) return false;
	lib_set_books_dir(rel);
	char norm[LIB_DIR_MAX];
	lib_books_dir(norm, sizeof norm);
	prefs_set("library.books_dir", norm);
	if (rescan && app.lib && !library_scan_start(app.lib)) fprintf(stderr, "koto: cannot start the library scan\n");
	return true;
}

/* The Wi-Fi switch (the page, the panel's tile, Spotify's button): the person's choice, so LocalSend no longer
 * turns Wi-Fi back off itself. */
static void act_wifi_set_on(bool on) {
	lsend_wifi_touched();
	pod_wifi_touched(); /* and the podcasts no longer turn it off after their work */
	radio_wifi_touched(); /* nor the radio after its station */
	wifi_set_on(on);
}

/* The Wi-Fi page shows (its scans start) or a network is joined: the person is using Wi-Fi now, so the podcasts
 * leave it as it is after their work, and Wi-Fi on for the app's work is theirs (saved as on). */
static void act_wifi_scan(bool on) {
	if (on) {
		pod_wifi_touched();
		radio_wifi_touched();
		wifi_touched();
	}
	wifi_scan(on);
}

static void act_wifi_join(const char *ssid, const char *pass) {
	pod_wifi_touched();
	radio_wifi_touched();
	wifi_touched();
	wifi_join(ssid, pass);
}

/* Night mode by hand or a new schedule: the indicator lights dim or brighten at once. */
static void night_on_action(bool on) {
	night_set_on(on);
	duties_indicator_lights_changed();
}

static void night_schedule_action(bool on, int from_min, int to_min) {
	night_set_schedule(on, from_min, to_min);
	duties_indicator_lights_changed();
}

static const ui_actions_t ui_actions_impl = {
	.get_clock = act_get_clock,
	.set_clock = act_set_clock,
	.setup_done = act_setup_done,
	.setup_loading = duties_setup_loading,
	.get_system = system_get,
	.set_usb_mode = system_set_usb_mode,
	.set_screen_timeout = system_set_screen_timeout,
	.set_indicator_lights = system_set_indicator_lights,
	.set_charge_limit = system_set_charge_limit,
	.set_standby = system_set_standby,
	.set_keys_screen_off = system_set_keys_screen_off,
	.set_button = system_set_button,
	.set_pause_on_unplug = system_set_pause_on_unplug,
	.set_resume_on_replug = system_set_resume_on_replug,
	.set_panel_rgb = system_set_panel_rgb,
	.set_panel_cal = system_set_panel_cal,
	.sound_get = sound_get,
	.sound_set = act_sound_set,
	.eq_list = act_eq_list,
	.eq_state = sound_eq_state,
	.eq_get = act_eq_get,
	.eq_create = act_eq_create,
	.eq_edit = sound_eq_edit,
	.eq_rename = eqstore_rename,
	.eq_duplicate = act_eq_duplicate,
	.eq_delete = act_eq_delete,
	.eq_import = act_eq_import,
	.eq_set = sound_eq_set,
	.eq_auto_preamp = sound_eq_auto_preamp,
	.night_get = night_get,
	.night_set_on = night_on_action,
	.night_set_warmth = night_set_warmth,
	.night_set_schedule = night_schedule_action,
	.boot_stock = system_boot_stock,
	.update_state = update_state,
	.update_check = update_check,
	.update_set_auto = update_set_auto,
	.update_download = update_download,
	.update_cancel = update_cancel,
	.update_install = update_install,
	.rescan = act_rescan,
	.set_strip_articles = act_set_strip_articles,
	.set_music_dir = act_set_music_dir,
	.set_books_dir = act_set_books_dir,
	.set_volume = act_set_volume,
	.volume_nudge = act_volume_nudge,
	.get_brightness = system_get_brightness,
	.set_brightness = system_set_brightness,
	.power_sheet = duties_power_sheet,
	.set_adb = system_set_adb,
	.update_from_sd = system_update_from_sd,
	.card_retry = system_card_retry,
	.usb_stop = system_usb_stop,
	.usb_connect = system_usb_connect,
	.listen_flush = listen_flush,
	.play = ui_transport_play,
	.playpause = ui_transport_playpause,
	.play_book = ui_transport_book,
	.play_episode = ui_transport_episode,
	.episode_mark = ui_transport_episode_mark,
	.episode_queue = ui_transport_episode_queue,
	.book_mark = ui_transport_book_mark,
	.seek = ui_transport_seek,
	.next = ui_transport_next,
	.prev = ui_transport_prev,
	.back = ui_transport_back,
	.set_shuffle = act_set_shuffle,
	.cycle_repeat = act_cycle_repeat,
	.positions = act_positions,
	.queue_count = act_queue_count,
	.queue_path = act_queue_path,
	.queue_current = act_queue_current,
	.queue_jump = ui_transport_jump,
	.queue_move = act_queue_move,
	.queue_remove = act_queue_remove,
	.queue_clear = act_queue_clear,
	.queue_add = act_queue_add,
	.fileop_count = act_fileop_count,
	.fileop_delete = act_fileop_delete,
	.file_move = act_file_move,
	.file_copy = act_file_copy,
	.file_copy_cancel = act_file_copy_cancel,
	.book_skip = ui_transport_book_skip,
	.book_chapter = ui_transport_chapter,
	.book_goto_chapter = ui_transport_goto_chapter,
	.book_chapter_count = book_chapter_count,
	.book_chapter_get = book_chapter_get,
	.book_set_speed = book_set_speed,
	.book_speed = book_speed,
	.book_bookmark_add = book_bookmark_add,
	.book_bookmark_count = book_bookmark_count,
	.book_bookmark_get = book_bookmark_get,
	.book_bookmark_goto = ui_transport_bookmark_goto,
	.book_bookmark_delete = ui_transport_bookmark_delete,
	.sleep_choose = sleep_choose,
	.sleep_state = sleep_state,
	.bt_set_on = bt_set_on,
	.bt_scan = bt_scan,
	.bt_pair = bt_pair,
	.bt_connect = bt_connect,
	.bt_disconnect = bt_disconnect,
	.bt_forget = bt_forget,
	.bt_rename = bt_rename,
	.bt_set_codec = bt_set_codec,
	.bt_devices = bt_devices,
	.bt_state = bt_state,
	.wifi_set_on = act_wifi_set_on,
	.wifi_scan = act_wifi_scan,
	.wifi_networks = wifi_networks,
	.wifi_state = wifi_state,
	.wifi_join = act_wifi_join,
	.wifi_join_cancel = wifi_join_cancel,
	.lastfm_state = lastfm_state,
	.lastfm_sign_in = lastfm_sign_in,
	.lastfm_send_now = lastfm_send_now,
	.lastfm_sign_out = lastfm_sign_out,
	.lastfm_set_auto = lastfm_set_auto,
	.lastfm_clear = lastfm_clear,
	.lastfm_clear_rejected = lastfm_clear_rejected,
	.wifi_forget = wifi_forget,
	.clock_auto = wifi_clock_auto,
	.set_clock_auto = wifi_set_clock_auto,
	.clock_synced = wifi_clock_synced,
	.dac_start = act_dac_start,
	.dac_stop = system_dac_stop,
	.dac_state = usbdac_state,
	.dac_set_charge = usbdac_set_charge,
	.dac_set_volume_mode = usbdac_set_volume_mode,
	.dac_set_limit = usbdac_set_limit,
	.btdac_start = act_btdac_start,
	.btdac_stop = btdac_stop,
	.btdac_state = btdac_state,
	.btdac_control = act_btdac_control,
	.btdac_set_volume_mode = btdac_set_volume_mode,
	.btdac_set_limit = btdac_set_limit,
	.btdac_set_level = btdac_set_level,
	.btdac_set_ldac = btdac_set_ldac,
	.ls_page = lsend_ui_page,
	.ls_state = lsend_ui_state,
	.ls_answer = lsend_ui_answer,
	.ls_cancel = lsend_ui_cancel,
	.ls_retry = lsend_ui_retry,
	.sp_state = spotify_ui_state,
	.sp_page = spotify_ui_page,
	.sp_retry = spotify_ui_retry,
	.sp_signin = spotify_ui_signin,
	.sp_sign_out = spotify_ui_sign_out,
	.sp_set_quality = spotify_ui_set_quality,
	.sp_list = spotify_ui_list,
	.sp_list_failed = spotify_ui_list_failed,
	.sp_track_place = spotify_ui_track_place,
	.sp_track = spotify_ui_track,
	.sp_queue_list = spotify_ui_queue_list,
	.sp_queue = spotify_ui_queue,
	.sp_saved = spotify_ui_saved,
	.sp_save = spotify_ui_save,
	.sp_play = spotify_ui_play,
	.sp_cover = spotify_ui_cover,
	.sp_refresh = spotify_ui_refresh,
	.sp_refreshing = spotify_ui_refreshing,
	.sp_liked = spotify_ui_liked,
	.sp_like = spotify_ui_like,
	.sp_pl_edit = spotify_ui_pl_edit,
	.sp_pl_create = spotify_ui_pl_create,
	.track_meta = act_track_meta,
	.radio_state = radio_ui_state,
	.radio_stations = radio_ui_stations,
	.radio_results = radio_ui_results,
	.radio_search = radio_ui_search,
	.radio_play = radio_ui_play,
	.radio_save = radio_ui_save,
	.radio_unsave = radio_ui_unsave,
	.radio_order = radio_ui_order,
	.amb_state = ambient_ui_state,
	.amb_refresh = ambient_ui_refresh,
	.amb_name = ambient_ui_name,
	.amb_choose = ambient_ui_choose,
	.amb_set_on = ambient_ui_set_on,
	.amb_set_level = ambient_ui_set_level,
	.amb_set_volume_mode = ambient_ui_set_volume_mode,
	.amb_set_volume = ambient_ui_set_volume,
	.recap_sound_begin = recapsound_begin,
	.recap_sound_play = recapsound_play,
	.recap_sound_quiet = recapsound_quiet,
	.recap_sound_end = recapsound_end,
};

const ui_actions_t *player_ui_actions(void) {
	return &ui_actions_impl;
}

/* ---- the device duties' calls ------------------------------------------------ */

static uint64_t mono_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

bool player_release_wait(int timeout_ms) {
	drain_events(); /* what came before: the answer is what follows the post */
	radio_paused(); /* nothing of a station runs through a suspend */
	engine_cmd_t c = {.type = CMD_RELEASE};
	if (!engine_cmd(app.engine, &c)) {
		fprintf(stderr, "koto: cannot release the output: the engine is busy\n");
		return false;
	}
	uint64_t until = mono_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0);
	struct pollfd p = {.fd = engine_event_fd(app.engine), .events = POLLIN};
	bool answered = false;
	for (;;) {
		engine_event_t ev;
		while (!answered && engine_poll_event(app.engine, &ev)) {
			handle_event(&ev);
			/* A Play still on its way would answer PLAYING first; the
			 * release's own (PAUSED or STOPPED) comes after it. */
			if (ev.type == EV_STATE && ev.state != ENGINE_PLAYING) answered = true;
		}
		if (answered) break;
		uint64_t now = mono_ms();
		if (now >= until) break;
		if (poll(&p, 1, (int)(until - now)) < 0 && errno != EINTR) break;
	}
	drain_events(); /* the rest of this drain, any save it asked for, and the report */
	if (!answered) fprintf(stderr, "koto: the engine did not answer the release in %d ms\n", timeout_ms);
	return answered;
}

void player_release_for_dac(void) {
	radio_paused();
	engine_cmd_t c = {.type = CMD_RELEASE};
	if (!engine_cmd(app.engine, &c)) fprintf(stderr, "koto: cannot release the output: the engine is busy\n");
}

/* Spotify's and the radio's: the helper went or stops, so the engine closes the track's stream (paused at the
 * place, playing or not); Play opens it again. */
void player_release_source(void) {
	engine_cmd_t c = {.type = CMD_RELEASE, .value = 1}; /* ambient plays on */
	if (!engine_cmd(app.engine, &c)) fprintf(stderr, "koto: cannot release the track: the engine is busy\n");
}

const char *player_origin(void) {
	return app.origin;
}

const char *player_loaded_path(void) {
	if (app.current >= 0 && (size_t)app.current < app.n) return app.paths[app.current];
	if ((app.queued || app.restoring) && app.pt.index < app.n) return app.paths[app.pt.index];
	return NULL;
}

const char *player_next_path(void) {
	if (app.current < 0 || app.q_guessed || app.q.n == 0) return NULL;
	q_sync_pos();
	size_t at = app.q.pos;
	if (app.engine_repeat != REPEAT_ONE) { /* the engine's: a queue of stations wraps */
		at++;
		if (at >= app.q.n) {
			if (app.engine_repeat != REPEAT_ALL) return NULL;
			at = 0;
		}
	}
	size_t idx = app.q.order[at];
	return idx < app.n ? app.paths[idx] : NULL;
}

void player_save_now(void) {
	listen_flush();
	save_state(true);
	prefs_flush(); /* a failure is logged */
	if (app.lib && !library_checkpoint(app.lib)) fprintf(stderr, "koto: library.db: no checkpoint\n");
	if (app.ud && !userdata_checkpoint(app.ud)) fprintf(stderr, "koto: user.db: no checkpoint\n");
}

void player_pause(void) {
	sb_play_t p = current_play();
	bool station = radio_path(player_loaded_path());
	if (app.start == UI_START_LOADING) {
		if (!start_hold()) fprintf(stderr, "koto: cannot pause: the engine is busy\n");
	} else if (p == SB_PLAY_PLAYING || p == SB_PLAY_LOADING) {
		engine_cmd_t c = {.type = CMD_PAUSE};
		if (!engine_cmd(app.engine, &c)) fprintf(stderr, "koto: cannot pause: the engine is busy\n");
	}
	if (station) radio_paused(); /* one connecting (the engine paused) stops too */
}

void player_resume(void) {
	if (usbdac_on() || btdac_on() || player_output_blocked(false)) return; /* a DAC mode holds the card, or output is required */
	if (app.start == UI_START_HELD) {
		start_go_on();
		return;
	}
	sb_play_t p = current_play();
	if (p == SB_PLAY_PLAYING || p == SB_PLAY_LOADING) return; /* (a station starting is loading) */
	do_playpause();
	report(false);
}

bool player_resume_station(void) {
	if (usbdac_on() || btdac_on()) return false;
	if (player_output_blocked(false)) {
		radio_paused();
		return false;
	}
	if (app.state == ENGINE_PLAYING || app.open_pending || app.restoring || app.resume_pending) return false;
	do_playpause();
	report(false);
	return true;
}

void player_positions(bool fast) {
	act_positions(fast);
}

int player_volume(void) {
	return app.volume;
}

bool player_on_bt(void) {
	return app.on_bt;
}

bool player_output_blocked(bool toast) {
	if (!sound_require_output()) return false;
	if (app.on_bt || duties_jack_plugged()) return false;
	if (toast) ui_toast(tr("No output"));
	return true;
}

int player_user_level(void) {
	if (usbdac_on()) return usbdac_level();
	if (btdac_on()) return btdac_level();
	return app.on_bt ? bt_volume() : app.volume;
}

/* A PCM DAC mode owns the hardware while on; a paused local DSD track keeps
 * its compensation for when the mode exits, even without another EV_TRACK. */
bool player_apply_dac_volume(int v) {
	volume_set_dsd_offset(app.track_dsd && !usbdac_on() && !btdac_on() ? app.dsd_gain : 0);
	apply_high_gain(); /* the same: the curve back with the player's level */
	return volume_set(v);
}

bool player_set_fade(int permille) {
	if (usbdac_on() || btdac_on()) return true; /* a DAC mode owns the DAC's level */
	int p = permille < 0 ? 0 : permille > 1000 ? 1000 : permille;
	if (app.on_bt) {
		volume_set_fade(0); /* the DAC's, for when the output comes back to it */
		bt_apply_level(player_user_level() * p / 1000);
		return true;
	}
	volume_set_fade((1000 - p) * 2 * PLAYER_FADE_DB / 1000);
	return volume_reapply();
}

bool player_playing_soon(void) {
	sb_play_t p = current_play();
	return p == SB_PLAY_PLAYING || p == SB_PLAY_LOADING;
}

void player_output(bool bt, const char *addr, uint32_t sink_rate) {
	if (!bt && !app.on_bt) return; /* on the DAC already */
	/* Leaving Bluetooth, the device goes first: an open still retrying ends. */
	if (app.bt_real) output_bt_set_device(app.bt_out, bt ? addr : NULL, bt ? sink_rate : 0);
	output_router_target(app.out, bt);
	app.on_bt = bt;
	printf("player: output to %s\n", bt ? "Bluetooth" : "the DAC");
	fflush(stdout);
	ambient_volume_changed(); /* the music's volume is now the other output's */
	engine_cmd_t c = {.type = CMD_REOPEN};
	if (!engine_cmd(app.engine, &c)) fprintf(stderr, "koto: cannot move the output: the engine is busy\n");
	show_now_playing(); /* bit-perfect does not apply on Bluetooth */
}

/* ---- sleep.c's and book.c's calls --------------------------------------------- */

void player_queue_play(player_play_t *out) {
	bool loaded = app.current >= 0;
	out->n = app.q.n;
	out->pos = loaded ? pq_find(&app.q, (size_t)app.current) : app.q.n;
	out->track = loaded ? (size_t)app.current : SIZE_MAX;
	out->repeat = app.engine_repeat;
	out->len_ms = loaded && app.track_index == app.current ? app.track_ms : 0;
	out->ms = loaded && app.pt.current == app.current ? app.pt.pos_ms : 0;
}

bool player_place(size_t *file, uint64_t *ms) {
	if (!app.book[0] || app.n == 0) return false;
	*file = app.pt.index < app.n ? app.pt.index : 0;
	*ms = app.pt.pos_ms;
	return true;
}

int player_heard_speed(void) {
	return app.heard_speed ? app.heard_speed : 100;
}

bool player_played_out(void) {
	return app.pt.ended;
}

bool player_goto(size_t file, uint64_t ms) {
	if (!app.book[0] || file >= app.n) return false;
	size_t end_file;
	uint64_t end_ms;
	if (player_book_end(&end_file, &end_ms)) {
		if (!book_back(file, ms)) return false;
		place_chosen();
		return true;
	}
	/* The file loaded, or the one a restore is opening: commands run in order. */
	bool here = file == app.pt.index && (app.pt.current >= 0 || app.restoring);
	if (here) {
		engine_cmd_t c = {.type = CMD_SEEK, .ms = ms};
		if (!engine_cmd(app.engine, &c)) {
			ui_toast(tr("Busy"));
			return false;
		}
		seek_sent(ms);
		/* Paused, no event tells it. (A book's comes with its chapter's: book_now_playing.) */
		if (episode_of(app.book)) ui_position(ms);
	} else {
		size_t pos = pq_find(&app.q, file);
		if (pos >= app.q.n || q_guess_refuses()) return false;
		engine_cmd_t c = {.type = CMD_JUMP, .pos = pos, .ms = ms, .value = 1}; /* a pause stays */
		if (!engine_cmd(app.engine, &c)) {
			ui_toast(tr("Busy"));
			return false;
		}
		pq_jump(&app.q, pos);
		if (file != app.ep_at || app.ep_move_seq) episode_moving(); /* before the place becomes the file's */
		/* Positions of the file before are ignored until its EV_TRACK. */
		playpoint_start(&app.pt, file, ms);
		app.seek_pending = false;
	}
	place_chosen();
	printf("book: to file %zu at %llu ms\n", file, (unsigned long long)ms);
	fflush(stdout);
	return true;
}

size_t player_play_pos(size_t file) {
	return pq_find(&app.q, file);
}

void player_book_paths(const char *const **paths, size_t *n) {
	*paths = (const char *const *)app.paths;
	*n = app.book[0] ? app.n : 0;
}

const char *player_book_key(void) {
	return app.book;
}

int64_t player_episode(void) {
	return episode_of(app.book);
}

void player_send_speed(int x100) {
	sound_send_dsp(x100);
}

/* Playing, or a resume on its way (the CMD_PAUSE follows it). */
bool player_pause_for_sleep(void) {
	bool station = radio_path(player_loaded_path());
	if (app.state != ENGINE_PLAYING && !app.resume_pending && !app.resume_queued) {
		if (station) radio_paused(); /* one connecting (the engine paused) stops too */
		if (stream_waiting()) player_set_start(UI_START_NONE); /* as does a wait for the connection */
		return false;
	}
	engine_cmd_t c = {.type = CMD_PAUSE};
	bool sent = engine_cmd(app.engine, &c);
	if (station) radio_paused(); /* its release follows the pause */
	app.ep_unheard = false;
	if (sent && app.ep_fresh && episode_of(app.book)) {
		/* The end of an episode, at the next one's start (its EV_TRACK comes while the last of the one before is
		 * heard): that one goes back to where it started (its place, or 0), paused, not begun: nothing saved, no
		 * time. */
		size_t pos = pq_find(&app.q, app.ep_at);
		engine_cmd_t j = {.type = CMD_JUMP, .pos = pos, .ms = app.ep_start_ms, .value = 1};
		if (pos < app.q.n && engine_cmd(app.engine, &j)) {
			pq_jump(&app.q, pos);
			playpoint_start(&app.pt, app.ep_at, app.ep_start_ms);
			app.seek_pending = false;
			app.ep_unheard = true; /* the person dozed through the one before's end, not this one */
		}
		app.book_played = false;
		listen_kind_t kind;
		listen_sync(false);
		listen_take(&app.listen, wall_ms(), &kind);
	}
	if (sent) return true;
	fprintf(stderr, "koto: sleep: cannot pause: the engine is busy\n");
	return false;
}

void player_rewind_next(uint64_t ms) {
	app.rewind_next_ms = app.ep_unheard ? 0 : ms;
	app.ep_unheard = false;
}

bool player_playing(void) {
	return app.state == ENGINE_PLAYING;
}

void player_refresh(void) {
	show_now_playing();
	report(false); /* a station's start began or ended: loading or not */
}

void player_set_listener(void (*fn)(sb_play_t play, bool transport, void *ud), void *ud) {
	app.listener = fn;
	app.listener_ud = ud;
	app.reported = -1;
	report(false);
}

/* ---- start-up and shutdown ------------------------------------------------- */

void player_load_state(const char *state_dir) {
	app.reported = -1;
	app.current = app.coming = -1;
	app.track_index = -1;
	srand((unsigned)clock_seed());
	playpoint_init(&app.pt);
	app.pc.index = -1;
	app.state_dir = state_dir;

	/* The volume comes from the state when valid; the saved queue is restored
	 * (paused) later. */
	app_state_t *saved = &app.loaded; /* kept for the whole run */
	bool have_state = state_load(app.state_dir, saved);
	app.saved_key = have_state ? state_queue_key(saved) : 0;
	if (!state_writer_start()) printf("koto: the place is saved on the UI thread\n");
	app.volume = have_state ? saved->volume : START_VOLUME;
	if (app.volume > sound_max_volume()) app.volume = sound_max_volume(); /* saved by player_restore */
	if (have_state) {
		printf("state: volume=%d queue=%zu\n", saved->volume, saved->n);
	} else {
		printf("state: none\n");
	}
	app.restore = have_state && saved->n > 0;
	if (app.restore) {
		snprintf(app.folder, sizeof app.folder, "%s", saved->folder);
		snprintf(app.origin, sizeof app.origin, "%s", saved->origin);
		snprintf(app.book, sizeof app.book, "%s", saved->book); /* its place saves once it plays */
	}

	const char *pcm = getenv("R1_PCM");
	if (!pcm || !*pcm) {
#if defined(R1_TARGET)
		pcm = "hw:0,0";
#else
		pcm = "default";
#endif
	}
	if (app.restore) {
		app.paths = saved->paths; /* borrowed: app.loaded keeps them */
		app.paths_gen++;
		app.n = saved->n;
	}
	printf("koto: queue %s (%zu files), pcm %s\n", app.folder, app.n, pcm);
	fflush(stdout);
}

/* The DAC and Bluetooth behind the router. On the host with btstack's fake
 * (R1_BT_FAKE=1) there is no bluealsa: a second DAC output, on R1_PCM as
 * well, stands in for the headset. */
static output_t *make_output(void) {
	output_t *dac = output_alsa_create(NULL);
	bool fake = false;
#if !defined(R1_TARGET)
	const char *f = getenv("R1_BT_FAKE");
	fake = f && strcmp(f, "1") == 0;
#endif
	output_t *bt = fake ? output_alsa_create(NULL) : output_bt_create();
	output_t *r = dac && bt ? output_router_create(dac, bt) : NULL;
	if (!r) {
		if (dac) dac->ops->destroy(dac);
		if (bt) bt->ops->destroy(bt);
		return NULL;
	}
	app.bt_out = bt;
	app.bt_real = !fake;
	return r;
}

bool player_start_engine(loop_t *loop) {
	app.loop = loop;
	app.out = make_output();
	/* About 23 ms a pass, with the ALSA period of 20 ms: the engine's work comes in pieces that fit
	 * beside a UI frame (docs/device-notes.md, "Scrolling smoothness"). */
	engine_config_t cfg = {.pause_close_ms = PAUSE_CLOSE_MS, .position_event_ms = POSITION_SLOW_MS, .pass_frames = 1024};
	app.engine = app.out ? engine_create(app.out, &cfg) : NULL;
	spstream_set_moot(open_moot);
	sound_init(app.engine);
	ambient_init(app.engine);
	recapsound_init(app.engine);
	eqstore_set_hooks(&(eqstore_hooks_t){.save_failed = eq_save_failed});
	eqstore_init(app.state_dir); /* the active setting is in the first send */
	if (!app.loop || !app.engine) {
		fprintf(stderr, "koto: cannot start the engine\n");
		return false;
	}
	sound_send_dsp(100); /* before the restore below, or any play; a book's speed follows (book_queued) */
	crossfade_sync(); /* the setting; a restored book or Spotify queue takes it back to 0 */
	send_dsd_settings();
	apply_high_gain(); /* the DAC modes start off: the jack's */
	if (!volume_set(app.volume)) printf("koto: cannot set the hardware volume\n");
	return true;
}

void player_attach(library_t *lib, userdata_t *ud) {
	app.lib = lib;
	app.ud = ud;
	if (!lib && app.restore) {
		/* No card means no queue (step 5b, decision 3): nothing is restored and the mini
		 * player stays empty, while every save writes the loaded state back with the
		 * volume of now (state_pick: this run never queues anything). */
		printf("koto: no card: the saved queue (%zu files) is kept, not restored\n", app.n);
		app.restore = false;
		app.paths = NULL;
		app.paths_gen++;
		app.n = 0;
		app.folder[0] = app.origin[0] = app.book[0] = '\0';
	}
	/* A book restored at start-up: its pause began when it was saved, so
	 * the first resume rewinds for the whole of it. It comes back at the
	 * state file's place, the newer of the two, except at track 0 at 0:
	 * that is what a queue end that did not finish the book (files that
	 * would not open) leaves there, and its place is the one in user.db.
	 * Not otherwise: a book saved finished (in the last 30 s) would come
	 * back at its start. */
	userdata_book_t restored;
	app.restore_index = app.restore ? app.loaded.index : 0;
	app.restore_ms = app.restore ? app.loaded.position_ms : 0;
	int64_t ep = app.restore && app.ud ? episode_of(app.book) : 0;
	if (ep) {
		/* A show queue: the key is the episode of the file restored (by file; a state of one file saved by an
		 * older build is the same), and its row's pause and place come back in the same way (a played one at 0),
		 * at any file: a state at 0 is one saved at a track change or at the queue's end. Its file without a row:
		 * the key stays, another's or none (the stranger rule). */
		app.ep_at = app.restore_index < app.n ? app.restore_index : 0;
		/* The show: the saved key's (by id, one of the queue's files), else the restored file's (by file: the key's
		 * row gone, or its id another's now). */
		ud_episode_t *row = malloc(sizeof *row);
		const char *rel = rel_of(app.paths[app.ep_at]);
		bool got = row && userdata_episode_get(app.ud, ep, row) && row->file[0] && queued_file(row->file);
		if (!got && row && rel) got = userdata_episode_by_file(app.ud, rel, row);
		if (got) qeps_load();
		free(row);
		const ud_episode_t *q = queued_row(app.paths[app.ep_at]);
		if (q) snprintf(app.book, sizeof app.book, EPISODE_PREFIX "%lld", (long long)q->id);
		if (episode_row(episode_of(app.book), &app.ep)) {
			if (!userdata_show_get(app.ud, app.ep.show, &app.ep_show)) memset(&app.ep_show, 0, sizeof app.ep_show);
			app.paused_at = app.ep.played ? 0 : app.ep.paused_at;
			if (app.restore_ms == 0 && !app.ep.played) app.restore_ms = app.ep.pos_ms;
		} else {
			memset(&app.ep, 0, sizeof app.ep); /* not another's title, show, cover or speed */
		}
	} else if (app.restore && app.book[0] && app.ud && userdata_book_get(app.ud, app.book, &restored)) {
		app.paused_at = restored.paused_at;
		if (app.restore_index == 0 && app.restore_ms == 0) book_place(&restored, &app.restore_index, &app.restore_ms);
	}
	if (app.lib && app.ud) library_attach_userdata(app.lib, app.ud);
}

void player_restore(void) {
	app_state_t *saved = &app.loaded;
	/* What a power cut left to follow, before a file is moved or played again. (The buttons need the UI made.) */
	if (filemove_follow_scan(app.lib, app.ud, buttons_moved, NULL)) ui_favourites_changed();
	ui_status_volume(app.volume); /* the bar shows the restored step */
	if (app.loaded.volume > app.volume) volume_save_soon(); /* lowered to volume.max */
	set_state(ENGINE_STOPPED);
	if (app.restore) {
		/* Paused, output closed; EV_TRACK then highlights the saved track.
		 * The saved order (a file from before it has none) is used as is. */
		struct timespec t0;
		open_clock_start(&t0);
		if (app.restore_index < app.n) spotify_restore_begin(app.paths[app.restore_index]);
		app.repeat = saved->repeat;
		int repeat = queue_repeat();
		if (engine_restore(app.engine, (const char *const *)app.paths, app.n, app.restore_index, app.restore_ms,
						   saved->shuffle, saved->seed, saved->shuffle_first, saved->order, repeat)) {
			q_restored(app.n, app.restore_index, saved->shuffle, saved->seed, saved->shuffle_first, saved->order, repeat);
			app.restoring = true;
			open_clock_arm(&t0);
			playpoint_start(&app.pt, app.restore_index, app.restore_ms);
			if (app.book[0]) book_queued();
			crossfade_sync();
		} else {
			fprintf(stderr, "koto: cannot restore the saved queue\n");
		}
	}

	player_time_refresh();
	act_positions(false);
	loop_add(app.loop, engine_event_fd(app.engine), POLLIN, on_engine_fd, NULL);
}

void player_last_save(void) {
	drain_events(); /* the last known position and queue */
	sound_flush(); /* the Sound page's last step, and the equalizer's */
	ambient_flush(); /* the Level slider's last step */
	book_shutdown(); /* a fade's volume back at the user's */
	app.quitting = true;
	uiidle_cancel(position_save_still, NULL); /* written here, as is the listening time */
	uiidle_cancel(listen_flush_still, NULL);
	listen_flush();
	save_state(true); /* and the book's place; any save_soon with it */
}

void player_shutdown(void) {
	if (fop.up) {
		loop_remove(app.loop, fileop_event_fd());
		fileop_shutdown(); /* a delete running stops at its next file */
		fop.up = false;
	}
	drops_clear();
	for (size_t i = 0; i < fop.nforgets; i++) free(fop.forgets[i]); /* the next scan removes those rows */
	fop.nforgets = 0;
	engine_destroy(app.engine);
	app.out->ops->destroy(app.out);
	state_writer_stop();
	if (app.paths_owned) folder_free(app.paths, app.n); /* else they are app.loaded's */
	pq_free(&app.q);
	free(app.qeps);
	state_free(&app.loaded);
}
