/* The Spotify and TIDAL glue (spotify.h): the helper's lifecycle, the app channel, the lists, the queue's metadata,
 * and the toasts. The stream channel (fd 4) is spstream.c's; this file only hands it the fd. */
#include "src/app/spotify.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "lvgl.h"
#include "src/app/player.h"
#include "src/app/podcasts.h"
#include "src/app/spcovers.h"
#include "src/app/spstream.h"
#include "src/app/system.h"
#include "src/app/wifi.h"
#include "src/core/bgprio.h"
#include "src/core/fsutil.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/core/spproto.h"
#include "src/core/utf8.h"
#include "src/device/child.h"

#define APP_FD 3
#define STREAM_FD 4
#define KEY_MAX 48 /* a list's key without its service: "playlist:" and a UUID */
#define MAX_LISTS 64         /* slots; the items held are bounded by ITEM_BUDGET */
#define ITEM_BUDGET 1500     /* items cached across all lists (ui_sp_item_t is about 0.5 KB), LRU evicted */
#define MAX_ITEMS 5000 /* a list longer than this is cut */
#define MAX_PENDING 32
#define ADDED_MAX 16 /* songs added here held, for "Added to <name> again" */
#define COVERS_IN_FLIGHT 4 /* COVER requests out at once */
#define MAX_REAP 4
#define REFUSALS_STOP 3 /* refused songs in a row that stop playback (unplayable ones: only before the account has played any) */
#define TERM_AFTER_MS 2000
#define KILL_AFTER_MS 5000
#define REAP_TICK_MS 200
#define IDLE_TICK_MS 30000
#define WRITE_TRIES 4
#define ID_LEN 22 /* a Spotify id's base62 */
#define LIKES_RETRY_MS 60000 /* liked songs that failed to come are not asked for again before this */
#define RIDE_MS 60000 /* a connection gone while a track plays: the helper is kept this long, and as long again once it is back */
#define RIDE_RETRY_MS 1000
#define RIDE_TRIES 3 /* a track lost again with the connection back: so many resumes, then "No connection" */
#define HELLO_LIMIT_MS 5000 /* a helper that has not answered HELLO by then is stopped */

typedef struct {
	char key[KEY_MAX];
	ui_sp_list_t state;
	bool queue_wait, queue_next; /* queue the playable songs once the list comes */
	bool asked; /* a LIST for it is out */
	ui_sp_item_t *items;
	char (*cover_id)[41]; /* the items' full image ids (ui_sp_item_t.cover is a 16-char key) */
	size_t n;
	uint64_t fetched_ms; /* 0: never */
	uint64_t retry_ms;   /* a failed list is not asked for before this (a rate limit) */
	bool failed_seen;    /* sp_list has returned the failure once: the next call asks again (a screen's retry) */
	bool clock_wait;     /* failed "clock" with the clock still to be set: loading, asked again once it is */
	bool refreshing;     /* asked again by the page's refresh while its items show: a failure keeps them */
	uint64_t used;       /* for evicting */
	uint64_t asked_seq;  /* svc_t.seq as its last LIST was sent */
} list_t;

/* A song added to a playlist here (Add to playlist, New playlist): its next add says "again" till the playlist is
 * read again after the add, as the copy held (if any) is older. Both services keep a song added twice. */
typedef struct {
	char pl[40]; /* "": a free slot */
	char song[ID_LEN + 1];
	uint32_t req;     /* the PL_EDIT out */
	uint64_t ok_seq;  /* svc_t.seq as the add was answered; 0: still out */
	bool again;       /* the song was in already: a failure of this add leaves it in */
} added_t;

/* A save or removal until a newer LIST albums or artists arrives. A second tap changes the target of the write in flight. */
typedef struct {
	char id[KEY_MAX]; /* full album or artist key */
	bool wanted, artist;
	uint64_t answered; /* 0 while out */
} save_t;

/* PK_LIKES: the LIST of the liked songs' ids; PK_LIKE: a LIKE, its key "1<id>" (liked) or "0<id>"; PK_SAVE: save or follow, its key the flag and list key; PK_EDIT: a
 * PL_EDIT, its key "1<playlist id>" (added) or "0..."; PK_CREATE: a PL_CREATE, its key the song's id. */
typedef enum { PK_NONE, PK_HELLO, PK_LIST, PK_COVER, PK_LIKES, PK_LIKE, PK_SAVE, PK_EDIT, PK_CREATE, PK_OTHER } pend_kind_t;
typedef struct {
	uint32_t id;
	pend_kind_t kind;
	char key[KEY_MAX]; /* a LIST's; an other's name for the log */
	int clock_sets;    /* wifi_clock_sets as it was sent */
} pending_t;

typedef struct {
	pid_t pid;
	uint64_t t0;
	bool termed;
} reap_t;

/* What differs between the services. */
typedef struct {
	sp_service_t id;
	const char *log;     /* its log lines' start, its directory and its preferences' prefix */
	const char *name;    /* as the toasts and the badge say it */
	const char *helper, *bin, *bin_env;
	const char *fake_env; /* NULL: its helper has no --fake */
	int qualities[3];    /* kbps, the default first (1411: lossless) */
} service_t;

static const service_t services[SVC_COUNT] = {
	[SVC_SPOTIFY] = {SVC_SPOTIFY, "spotify", "Spotify", "r1spot", "/usr/bin/r1spot", "R1_SPOTIFY_BIN", "R1_SPOTIFY_FAKE", {320, 160, 96}},
	[SVC_TIDAL] = {SVC_TIDAL, "tidal", "TIDAL", "r1tidal", "/usr/bin/r1tidal", "R1_TIDAL_BIN", NULL, {1411, 320, 96}},
};

typedef struct {
	const service_t *d;
	loop_t *loop;
	char dir[600]; /* <state dir>/spotify */
	int quality;
	pid_t pid;
	int app_fd, stream_fd;
	bool hello_ok;
	bool clock_hold; /* a COVER failed "clock" with the clock still to be set: no cover is asked for till it is */
	uint8_t *rx;
	size_t rx_len, rx_cap;
	uint32_t next_id;
	pending_t pend[MAX_PENDING];
	ui_sp_account_t account; /* the helper's last ACCOUNT, while it runs */
	ui_sp_login_t login;     /* signed out: whether that was a refused login */
	char user[64];
	list_t lists[MAX_LISTS];
	uint64_t list_use;
	/* Spotify's liked songs' ids (sorted), for the hearts: in (likes_in) since likes_ms, kept while the helper stops
	 * and starts, gone with the account. */
	char (*likes)[ID_LEN + 1];
	size_t nlikes;
	bool likes_in, likes_asked;
	uint64_t likes_ms, likes_retry_ms;
	save_t saves[MAX_PENDING];
	added_t added[ADDED_MAX]; /* gone with the account */
	size_t added_next;
	uint64_t seq; /* orders an add's answer and a list's ask */
	sp_meta_t *meta; /* the queue's tracks (and the last list played) */
	size_t nmeta;
	char *saved_queue; /* the queue file as last written, to skip a write that would change nothing */
	bool advertise;    /* the sign-in card shows */
	char code[16], url[48]; /* TIDAL's sign-in: what to enter, and where; "" none yet */
	bool code_failed;  /* no code could be had, or the last ran out */
	bool page_shown;
	uint64_t last_use_ms;
	lv_timer_t *idle_timer;
	lv_timer_t *hello_timer; /* HELLO is out, unanswered */
	uint64_t last_loss_ms; /* the last unplanned loss, 0 none */
	bool blocked;          /* a second loss: no start but by the person's next action */
	int streak;            /* refusals in a row, */
	int streak_blocked, streak_busy; /* and how many of them were the account's block, or the rate limit */
	int unplayable;        /* unplayable songs in a row, on an account that has played none */
	bool restore_quiet;    /* the first "source gone" is the restore's: no toast */
	bool wifi_conn;        /* the connection as last told */
	lv_timer_t *ride;      /* the connection went while a track played: the end of the wait for it; NULL none */
	lv_timer_t *ride_retry; /* the next resume with the connection back */
	bool waiting;          /* (in a ride) the engine paused for the lost source: resumed when the connection is back */
	int ride_tries;
	unsigned gen;          /* bumped at every teardown: a loop over one helper's frames stops when it changes */
	bool dir_set;
} svc_t;

static svc_t svcs[SVC_COUNT] = {
	[SVC_SPOTIFY] = {.d = &services[SVC_SPOTIFY], .app_fd = -1, .stream_fd = -1, .quality = 320, .account = UI_SP_CONNECTING, .next_id = 1},
	[SVC_TIDAL] = {.d = &services[SVC_TIDAL], .app_fd = -1, .stream_fd = -1, .quality = 1411, .account = UI_SP_CONNECTING, .next_id = 1},
};
#define EACH_SERVICE(sp) for (svc_t *sp = svcs; sp < svcs + SVC_COUNT; sp++)

/* Shared: the helpers that are leaving, and the notice to the screens. */
static struct {
	reap_t reap[MAX_REAP];
	lv_timer_t *reap_timer;
	bool notify_pending; /* an lv_async_call for ui_spotify_changed is out */
} all;

/* A log line, "spotify: ..." or "tidal: ..." (in a function with the service's sp). */
#define LOG(...) (printf("%s: ", sp->d->log), printf(__VA_ARGS__))

static uint64_t now_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u + 1; /* never 0: 0 is "none" */
}

/* The screens read again: deferred and coalesced (never inside an action, so a screen's sp_list does not
 * re-enter). Every list evicted, helper start and stop, account and list change comes here. */
static void notify_cb(void *ud) {
	(void)ud;
	all.notify_pending = false;
	ui_spotify_changed();
}

static void notify(void) {
	if (all.notify_pending) return;
	all.notify_pending = true;
	if (lv_async_call(notify_cb, NULL) != LV_RESULT_OK) all.notify_pending = false; /* not queued: the next notice may try again */
}

static bool wifi_connected(void) {
	ui_wifi_state_t w;
	wifi_state(&w);
	return w.on && w.conn == UI_WIFI_CONN_CONNECTED;
}

static void copy_text(char *dst, size_t cap, const char *src, size_t len) {
	utf8_sanitize(src, len, dst, cap); /* valid UTF-8, cut on a character boundary */
}

/* The service of a queue path; NULL for any other path. */
static svc_t *svc_of(const char *path) {
	sp_service_t id = sp_service_of(path);
	return id < SVC_COUNT ? &svcs[id] : NULL;
}

/* The service of a list's key, and *rest the key as its helper knows it. */
static svc_t *svc_of_key(const char *key, const char **rest) {
	return &svcs[sp_key_service(key, rest)];
}

/* A track playing (or about to) that is the service's. */
static bool svc_playing(const svc_t *sp) {
	return player_playing_soon() && svc_of(player_loaded_path()) == sp;
}

/* ---- the helper's end: reaping ---------------------------------------------------------------- */

/* Reaps the helpers that left; SIGTERM to one 2 s after its sockets closed, SIGKILL after 5 s. Returns
 * how many still run. */
static size_t reap_poll(void) {
	uint64_t now = now_ms();
	size_t live = 0;
	for (size_t i = 0; i < MAX_REAP; i++) {
		reap_t *r = &all.reap[i];
		if (r->pid <= 0) continue;
		if (waitpid(r->pid, NULL, WNOHANG) != 0) { /* gone (or not ours any more) */
			r->pid = 0;
			continue;
		}
		if (now - r->t0 >= KILL_AFTER_MS) {
			kill(r->pid, SIGKILL);
		} else if (now - r->t0 >= TERM_AFTER_MS && !r->termed) {
			kill(r->pid, SIGTERM);
			r->termed = true;
			printf("streaming: helper %d did not exit: SIGTERM\n", (int)r->pid);
		}
		live++;
	}
	return live;
}

static void reap_tick(lv_timer_t *t) {
	if (reap_poll()) return;
	lv_timer_delete(t);
	all.reap_timer = NULL;
}

/* Waits for the helpers to exit now (their sockets are closed). */
static void reap_wait(void) {
	while (reap_poll()) {
		struct timespec ts = {0, 10 * 1000000L};
		nanosleep(&ts, NULL);
	}
}

static void reap_add(pid_t pid) {
	for (size_t i = 0; i < MAX_REAP; i++) {
		if (all.reap[i].pid > 0) continue;
		all.reap[i] = (reap_t){.pid = pid, .t0 = now_ms()};
		if (!all.reap_timer) all.reap_timer = lv_timer_create(reap_tick, REAP_TICK_MS, NULL);
		return;
	}
	kill(pid, SIGKILL); /* too many at once: do not leave one running unseen */
	waitpid(pid, NULL, 0);
}

/* ---- lists and the queue's metadata ------------------------------------------------------------- */

static void queue_load_failed(void) {
	/* TR: Play next or Add to queue could not load an album or playlist. */
	ui_toast(tr("Couldn't load the songs"));
}

static void list_clear(list_t *l) {
	if (l->queue_wait) queue_load_failed();
	free(l->items);
	free(l->cover_id);
	memset(l, 0, sizeof *l);
}

static void lists_free(svc_t *sp) {
	memset(sp->saves, 0, sizeof sp->saves);
	for (size_t i = 0; i < MAX_LISTS; i++) list_clear(&sp->lists[i]);
}

/* ---- songs added to playlists here ---- */

static added_t *added_find(svc_t *sp, const char *pl, const char *song) {
	for (size_t i = 0; i < ADDED_MAX; i++)
		if (sp->added[i].pl[0] && !strcmp(sp->added[i].pl, pl) && !strcmp(sp->added[i].song, song)) return &sp->added[i];
	return NULL;
}

static void added_put(svc_t *sp, const char *pl, const char *song, uint32_t req, uint64_t ok_seq, bool again) {
	if (strlen(pl) >= sizeof sp->added[0].pl || strlen(song) >= sizeof sp->added[0].song) return;
	added_t *a = added_find(sp, pl, song);
	if (!a) {
		a = &sp->added[sp->added_next];
		sp->added_next = (sp->added_next + 1) % ADDED_MAX; /* the oldest goes */
	}
	snprintf(a->pl, sizeof a->pl, "%s", pl);
	snprintf(a->song, sizeof a->song, "%s", song);
	a->req = req;
	a->ok_seq = ok_seq;
	a->again = again;
}

/* The playlist read again, asked at asked_seq: the adds answered before then are in what came. */
static void added_read(svc_t *sp, const char *pl, uint64_t asked_seq) {
	for (size_t i = 0; i < ADDED_MAX; i++)
		if (sp->added[i].pl[0] && sp->added[i].ok_seq && sp->added[i].ok_seq < asked_seq && !strcmp(sp->added[i].pl, pl))
			sp->added[i].pl[0] = '\0';
}

/* The helper gone: the adds still out may or may not have been made; the playlist, read again, says. */
static void added_unanswered_drop(svc_t *sp) {
	for (size_t i = 0; i < ADDED_MAX; i++)
		if (!sp->added[i].ok_seq) sp->added[i].pl[0] = '\0';
}

/* ---- the liked songs' ids ---- */

static int like_cmp(const void *a, const void *b) {
	return strcmp(a, b);
}

static void likes_free(svc_t *sp) {
	free(sp->likes);
	sp->likes = NULL;
	sp->nlikes = 0;
	sp->likes_in = sp->likes_asked = false;
	sp->likes_ms = sp->likes_retry_ms = 0;
	memset(sp->added, 0, sizeof sp->added); /* the account's too */
}

static bool likes_has(const svc_t *sp, const char *id) {
	return sp->nlikes && bsearch(id, sp->likes, sp->nlikes, sizeof *sp->likes, like_cmp);
}

static bool track_id_valid(const svc_t *sp, const char *id, size_t len) {
	if (sp->d->id == SVC_SPOTIFY) return len == ID_LEN;
	if (!len || len > 20) return false;
	for (size_t i = 0; i < len; i++)
		if (id[i] < '0' || id[i] > '9') return false;
	return true;
}

/* id put in (on) or taken out, the order kept. */
static void likes_set(svc_t *sp, const char *id, bool on) {
	if (!sp->likes_in || !track_id_valid(sp, id, strlen(id))) return;
	size_t lo = 0, hi = sp->nlikes;
	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		if (strcmp(sp->likes[mid], id) < 0) lo = mid + 1;
		else hi = mid;
	}
	bool has = lo < sp->nlikes && strcmp(sp->likes[lo], id) == 0;
	if (on == has) return;
	if (!on) {
		memmove(&sp->likes[lo], &sp->likes[lo + 1], (sp->nlikes - lo - 1) * sizeof *sp->likes);
		sp->nlikes--;
		return;
	}
	char(*m)[ID_LEN + 1] = realloc(sp->likes, (sp->nlikes + 1) * sizeof *m);
	if (!m) return;
	sp->likes = m;
	memmove(&m[lo + 1], &m[lo], (sp->nlikes - lo) * sizeof *m);
	strcpy(m[lo], id);
	sp->nlikes++;
}

/* The LIST likes reply: one id a record. The LIKEs still out are applied over it (it may have left before them). */
static void likes_fill(svc_t *sp, const uint8_t *p, size_t len) {
	size_t cap = 0;
	const uint8_t *q = p, *rec;
	size_t ql = len, rl;
	while (sp_next_record(&q, &ql, &rec, &rl)) cap++;
	char(*m)[ID_LEN + 1] = malloc((cap ? cap : 1) * sizeof *m);
	if (!m) {
		LOG("likes: no memory for %zu\n", cap);
		return;
	}
	size_t n = 0;
	while (sp_next_record(&p, &len, &rec, &rl))
		if (track_id_valid(sp, (const char *)rec, rl) && !memchr(rec, SP_FIELD_SEP, rl)) {
			memcpy(m[n], rec, rl);
			m[n++][rl] = '\0';
		}
	qsort(m, n, sizeof *m, like_cmp);
	free(sp->likes);
	sp->likes = m;
	sp->nlikes = n;
	sp->likes_in = true;
	sp->likes_ms = now_ms();
	for (size_t i = 0; i < MAX_PENDING; i++)
		if (sp->pend[i].kind == PK_LIKE) likes_set(sp, sp->pend[i].key + 1, sp->pend[i].key[0] == '1');
}

static list_t *list_find(svc_t *sp, const char *key) {
	for (size_t i = 0; i < MAX_LISTS; i++)
		if (sp->lists[i].key[0] && strcmp(sp->lists[i].key, key) == 0) return &sp->lists[i];
	return NULL;
}

/* Frees the least recently used lists (never keep) until the items held fit ITEM_BUDGET; a list bigger
 * than the budget is kept alone. The screens are told. */
static void lists_trim(svc_t *sp, const list_t *keep) {
	size_t sizes[MAX_LISTS];
	uint64_t used[MAX_LISTS];
	bool evict[MAX_LISTS];
	size_t keep_at = MAX_LISTS;
	for (size_t i = 0; i < MAX_LISTS; i++) {
		sizes[i] = sp->lists[i].n;
		used[i] = sp->lists[i].used;
		if (&sp->lists[i] == keep) keep_at = i;
	}
	if (!sp_cache_evict(sizes, used, MAX_LISTS, keep_at, ITEM_BUDGET, evict)) return;
	for (size_t i = 0; i < MAX_LISTS; i++)
		if (evict[i]) {
			LOG("list %s dropped (cache full)\n", sp->lists[i].key);
			list_clear(&sp->lists[i]);
		}
	notify();
}

/* A slot for key: a free one, else the least recently used. */
static list_t *list_add(svc_t *sp, const char *key) {
	list_t *pick = NULL;
	for (size_t i = 0; i < MAX_LISTS; i++) {
		list_t *l = &sp->lists[i];
		if (!l->key[0]) {
			pick = l;
			break;
		}
		if (!pick || l->used < pick->used) pick = l;
	}
	if (pick->key[0]) notify(); /* evicted: its items are gone */
	list_clear(pick);
	snprintf(pick->key, sizeof pick->key, "%s", key);
	pick->state = UI_SP_LOADING;
	pick->used = ++sp->list_use;
	return pick;
}

static bool is_track_list(const char *key) {
	return strcmp(key, "liked") == 0 || strncmp(key, "playlist:", 9) == 0 || strncmp(key, "album:", 6) == 0 ||
		strncmp(key, "mix:", 4) == 0 || strncmp(key, "artist:", 7) == 0 || strncmp(key, "radio:", 6) == 0;
}

static const char *field_text(const char *const *s, const size_t *len, size_t nf, size_t i, char *buf, size_t cap) {
	if (i >= nf || !len[i]) {
		buf[0] = '\0';
		return buf;
	}
	copy_text(buf, cap, s[i], len[i]);
	return buf;
}

/* Fills l from an OK reply's records. */
static void list_fill(svc_t *sp, list_t *l, const uint8_t *p, size_t len) {
	const uint8_t *q = p;
	size_t left = len, count = 0, rec_len;
	const uint8_t *rec;
	while (sp_next_record(&q, &left, &rec, &rec_len)) count++;
	if (count > MAX_ITEMS) {
		LOG("%s: %zu items, the first %d kept\n", l->key, count, MAX_ITEMS);
		count = MAX_ITEMS;
	}
	ui_sp_item_t *items = calloc(count ? count : 1, sizeof *items);
	char(*ids)[41] = calloc(count ? count : 1, sizeof *ids);
	if (!items || !ids) {
		free(items);
		free(ids);
		l->state = UI_SP_FAILED;
		return;
	}
	bool tracks = is_track_list(l->key), albums = strcmp(l->key, "artists") == 0 || strcmp(l->key, "albums") == 0 || strcmp(l->key, "mixes") == 0 || strcmp(l->key, "recent") == 0;
	size_t n = 0;
	q = p;
	left = len;
	while (n < count && sp_next_record(&q, &left, &rec, &rec_len)) {
		const char *s[9];
		size_t sl[9];
		size_t nf = sp_fields(rec, rec_len, s, sl, 9);
		ui_sp_item_t *it = &items[n];
		char b[128], c[128];
		if (nf < 2 || sl[0] == 0 || sl[0] >= sizeof it->id) continue;
		memcpy(it->id, s[0], sl[0]);
		copy_text(it->title, sizeof it->title, s[1], sl[1]);
		size_t cov = 0; /* the field holding the image id */
		/* Artist pages mix ordinary songs with headings, a portrait and links to other lists. */
		bool link = !strncmp(l->key, "artist:", 7) && (it->id[0] == '@' || strchr(it->id, ':'));
		it->playable = !link;
		if (tracks && !link) { /* id, title, artist, album, duration_ms, cover, playable, album id, artist id */
			field_text(s, sl, nf, 2, it->sub, sizeof it->sub);
			field_text(s, sl, nf, 3, it->album, sizeof it->album);
			it->duration_ms = strtoull(field_text(s, sl, nf, 4, c, sizeof c), NULL, 10);
			cov = 5;
			if (nf > 7 && track_id_valid(sp, s[7], sl[7])) field_text(s, sl, nf, 7, it->album_id, sizeof it->album_id);
			if (nf > 8 && track_id_valid(sp, s[8], sl[8])) field_text(s, sl, nf, 8, it->artist_id, sizeof it->artist_id);
			it->playable = nf > 6 && sl[6] == 1 && s[6][0] == '1';
		} else if (albums || link) { /* and mixes: id, title, artist (a mix's line), cover */
			field_text(s, sl, nf, 2, it->sub, sizeof it->sub);
			cov = 3;
		} else { /* playlists: id, name, count, owner, cover, editable ("1") */
			field_text(s, sl, nf, 2, b, sizeof b);
			field_text(s, sl, nf, 3, c, sizeof c);
			char songs[64];
			/* TR: %s is a number of songs written as text (a playlist's count): "12 songs". */
			snprintf(songs, sizeof songs, trn("%s song", "%s songs", atol(b)), b);
			if (c[0]) snprintf(it->sub, sizeof it->sub, "%s \xC2\xB7 %s", songs, c);
			else snprintf(it->sub, sizeof it->sub, "%s", songs);
			cov = 4;
			it->editable = nf > 5 && sl[5] == 1 && s[5][0] == '1';
		}
		if (cov < nf && sl[cov] > 0 && sl[cov] < sizeof ids[n]) {
			memcpy(ids[n], s[cov], sl[cov]);
			sp_cover_key(ids[n], it->cover); /* the thumbnails' key */
		}
		n++;
	}
	free(l->items);
	free(l->cover_id);
	l->items = items;
	l->cover_id = ids;
	l->n = n;
	l->state = UI_SP_READY;
	l->fetched_ms = now_ms();
}

/* A track list's item as queue metadata. */
static void meta_from_item(const svc_t *sp, sp_meta_t *m, const ui_sp_item_t *it, const char *cover_id) {
	memset(m, 0, sizeof *m);
	snprintf(m->path, sizeof m->path, "%s%s", sp_track_prefix(sp->d->id), it->id);
	snprintf(m->title, sizeof m->title, "%s", it->title);
	copy_text(m->artist, sizeof m->artist, it->sub, strlen(it->sub)); /* a track list's sub is its artist */
	snprintf(m->album, sizeof m->album, "%s", it->album);
	snprintf(m->artist_id, sizeof m->artist_id, "%s", it->artist_id);
	snprintf(m->album_id, sizeof m->album_id, "%s", it->album_id);
	m->duration_ms = it->duration_ms;
	snprintf(m->cover, sizeof m->cover, "%s", cover_id);
}

static int meta_cmp(const void *a, const void *b) {
	return strcmp(((const sp_meta_t *)a)->path, ((const sp_meta_t *)b)->path);
}

/* sp->meta is sorted by path. */
static const sp_meta_t *meta_find(const svc_t *sp, const char *path) {
	if (!sp->nmeta || strlen(path) >= sizeof sp->meta[0].path) return NULL;
	sp_meta_t key;
	snprintf(key.path, sizeof key.path, "%s", path);
	return bsearch(&key, sp->meta, sp->nmeta, sizeof *sp->meta, meta_cmp);
}

/* ---- the app channel ------------------------------------------------------------------------ */

static void teardown(svc_t *sp);
static void stop_helper(svc_t *sp, const char *why, bool release);
static void release_engine(svc_t *sp);
static void helper_lost(svc_t *sp, const char *why);

static bool pend_add(svc_t *sp, pend_kind_t kind, uint32_t id, const char *key) {
	for (size_t i = 0; i < MAX_PENDING; i++) {
		if (sp->pend[i].kind != PK_NONE) continue;
		sp->pend[i] = (pending_t){.id = id, .kind = kind, .clock_sets = wifi_clock_sets()};
		snprintf(sp->pend[i].key, sizeof sp->pend[i].key, "%s", key ? key : "");
		return true;
	}
	return false;
}

/* Writes all of buf to the app channel (non-blocking: a short wait if it is full). */
static bool write_all(svc_t *sp, const uint8_t *buf, size_t n) {
	size_t done = 0;
	for (int tries = 0; done < n && tries < WRITE_TRIES;) {
		ssize_t w = write(sp->app_fd, buf + done, n - done);
		if (w > 0) {
			done += (size_t)w;
			continue;
		}
		if (w < 0 && errno == EINTR) continue;
		if (w < 0 && errno == EAGAIN) {
			struct pollfd p = {.fd = sp->app_fd, .events = POLLOUT};
			poll(&p, 1, 50);
			tries++;
			continue;
		}
		return false;
	}
	return done == n;
}

/* A request of text fields; the reply is tracked as kind (PK_NONE: not at all). False: not sent. */
static bool request(svc_t *sp, uint8_t type, const char *const *fields, size_t nf, pend_kind_t kind, const char *key) {
	if (sp->app_fd < 0) return false;
	uint8_t buf[512];
	uint32_t id = sp->next_id++;
	if (!sp->next_id) sp->next_id = 1;
	size_t n = sp_encode_fields(buf, sizeof buf, type, id, fields, nf);
	if (!n) return false;
	if (kind != PK_NONE && !pend_add(sp, kind, id, key)) {
		LOG("too many requests out: %s not sent\n", key ? key : "?");
		return false;
	}
	if (!write_all(sp, buf, n)) {
		helper_lost(sp, "write failed");
		return false;
	}
	return true;
}

static bool request1(svc_t *sp, uint8_t type, const char *field, pend_kind_t kind, const char *key) {
	return request(sp, type, &field, 1, kind, key);
}

static void send_advertise(svc_t *sp, bool on) {
	LOG("ADVERTISE %d\n", on ? 1 : 0);
	request1(sp, SP_ADVERTISE, on ? "1" : "0", PK_OTHER, "ADVERTISE");
}

static void send_quality(svc_t *sp) {
	char q[8];
	snprintf(q, sizeof q, "%d", sp->quality);
	request1(sp, SP_QUALITY, q, PK_OTHER, "QUALITY");
}

/* Spotify's liked songs' ids are asked for (with the account signed in and the helper running) when there are none
 * yet (not again within LIKES_RETRY_MS of a failure), or they are 10 minutes old. TIDAL keeps none. */
static void likes_ask(svc_t *sp) {
	if (sp->likes_asked || sp->app_fd < 0 || sp->account != UI_SP_SIGNED_IN) return;
	uint64_t now = now_ms();
	if (sp->likes_in ? !sp_list_stale(sp->likes_ms, now) : now < sp->likes_retry_ms) return;
	sp->likes_asked = request1(sp, SP_LIST, "likes", PK_LIKES, "likes");
}

static void prepare_next(svc_t *sp) {
	if (sp->app_fd < 0) return;
	const char *next = player_next_path();
	if (svc_of(next) != sp) return;
	request1(sp, SP_PREPARE, next + strlen(sp_track_prefix(sp->d->id)), PK_OTHER, "PREPARE");
}

/* Online can show the last known name without starting a helper. Keep it separate
 * from the live account so it never implies a session is available. */
static const char *name_key(const svc_t *sp) {
	return sp->d->id == SVC_TIDAL ? "tidal.display_name" : "spotify.display_name";
}

/* "1" once the signed-in Spotify account has played a song. One that plays nothing (a free trial signs in as Premium) is
 * told apart by it from a paid one that meets a few unavailable songs. */
#define PLAYED_KEY "spotify.played"

static void forget_account(const svc_t *sp) {
	if (*prefs_get(name_key(sp), "")) prefs_set(name_key(sp), "");
	if (sp->d->id == SVC_SPOTIFY && *prefs_get(PLAYED_KEY, "")) prefs_set(PLAYED_KEY, "");
}

static void streaks_clear(svc_t *sp) {
	sp->streak = sp->streak_blocked = sp->streak_busy = sp->unplayable = 0;
}

static bool never_played(const svc_t *sp) {
	return sp->d->id == SVC_SPOTIFY && !*prefs_get(PLAYED_KEY, "");
}

/* It signed in, but none of its songs play. */
static void account_notice(void) {
	ui_notice(tr("Spotify won't play"),
		tr("You're signed in, but Spotify wouldn't play these songs. It needs a paid Premium plan. Free accounts don't work, and free trials may not.\n\n"
		   "If you already pay for Premium, please report it on koto's GitHub page."));
}

/* It signed in, but Spotify gives the account no audio keys. It happens in every player built on librespot (its
 * issue 1649), mostly to newer accounts, with Premium or without. */
static void blocked_notice(void) {
	ui_notice(tr("Spotify is blocking koto"),
		tr("Spotify won't let koto play music on this account (audio key error 1). This mostly happens to newer accounts, "
		   "even with paid Premium.\n\n"
		   "koto can't fix this. Another Spotify account may still work."));
}

static void account_event(svc_t *sp, const sp_frame_t *f) {
	const char *s[4];
	size_t sl[4];
	size_t nf = sp_fields(f->payload, f->len, s, sl, 4);
	if (nf < 1) return;
	char state[16];
	copy_text(state, sizeof state, s[0], sl[0]);
	ui_sp_account_t was = sp->account;
	sp->user[0] = '\0';
	if (nf > 1) copy_text(sp->user, sizeof sp->user, s[1], sl[1]);
	/* TIDAL's sign-in: the code to enter and where; an empty one: none could be had, or the last ran out. */
	sp->code[0] = sp->url[0] = '\0';
	if (nf > 3) {
		copy_text(sp->code, sizeof sp->code, s[2], sl[2]);
		copy_text(sp->url, sizeof sp->url, s[3], sl[3]);
	}
	sp->code_failed = nf > 3 && !sp->code[0];
	if (strcmp(state, "signed_in") == 0) sp->account = UI_SP_SIGNED_IN;
	else if (strcmp(state, "connecting") == 0) sp->account = UI_SP_CONNECTING;
	else if (strcmp(state, "signed_out") == 0 || strcmp(state, "rejected") == 0 || strcmp(state, "needs_premium") == 0)
		sp->account = UI_SP_SIGNED_OUT;
	else if (strcmp(state, "not_premium") == 0) sp->account = UI_SP_NOT_PREMIUM;
	else if (strcmp(state, "offline") == 0) sp->account = UI_SP_OFFLINE; /* the service unreachable: a request retries */
	else {
		LOG("account state \"%s\" not understood\n", state);
		return;
	}
	sp->login = strcmp(state, "rejected") == 0 ? UI_SP_LOGIN_REFUSED
				: strcmp(state, "needs_premium") == 0 ? UI_SP_LOGIN_NEEDS_PREMIUM : UI_SP_LOGIN_OK;
	LOG("account %s\n", state);
	if ((sp->account == UI_SP_SIGNED_IN || sp->account == UI_SP_NOT_PREMIUM) && sp->user[0])
		prefs_set(name_key(sp), sp->user);
	likes_ask(sp);
	if (sp->account == UI_SP_SIGNED_OUT) {
		streaks_clear(sp);
		forget_account(sp);
		lists_free(sp); /* they were the account's */
		likes_free(sp);
		if (was != UI_SP_SIGNED_OUT) release_engine(sp); /* a playing track pauses; its place is kept */
	}
	notify();
}

static void list_ask(svc_t *sp, list_t *l);

/* A reply that failed "clock" (a certificate refused for its dates) while the clock may be wrong: it was set since the
 * request went, or is still to be set from the network (then sp->clock_hold: no cover is asked for till it is). Not
 * after the clock was set before the request: that is a failure. */
static bool clock_wait(svc_t *sp, const pending_t *r, const char *code) {
	if (strcmp(code, "clock") != 0) return false;
	if (wifi_clock_sets() > r->clock_sets) return true;
	if (!wifi_clock_coming()) return false;
	sp->clock_hold = true;
	return true;
}

static void queue_loaded(svc_t *sp, list_t *l);

/* A list held for the clock: asked again once it is set; failed when it is not coming. */
static void list_clock_retry(svc_t *sp, list_t *l) {
	l->clock_wait = false;
	if (wifi_clock_sets() > 0) list_ask(sp, l);
	else l->state = UI_SP_FAILED;
	queue_loaded(sp, l);
}

static void save_failed(bool artist, bool on) {
	if (artist) {
		if (on) {
			/* TR: The streaming service refused a follow request. */
			ui_toast(tr("Couldn't follow the artist"));
		} else {
			/* TR: The streaming service refused an unfollow request. */
			ui_toast(tr("Couldn't unfollow the artist"));
		}
		return;
	}
	if (on) {
		/* TR: Spotify could not add an album to the library. */
		ui_toast(tr("Couldn't save the album"));
	} else {
		/* TR: Spotify could not remove an album from the library. */
		ui_toast(tr("Couldn't remove the album"));
	}
}

static save_t *save_find(svc_t *sp, const char *id) {
	for (size_t i = 0; i < MAX_PENDING; i++)
		if (!strcmp(sp->saves[i].id, id)) return &sp->saves[i];
	return NULL;
}

/* A reply to an older read may follow the write. Keep the override and ask again in that case. */
static void saved_read(svc_t *sp, list_t *l) {
	for (size_t i = 0; i < MAX_PENDING; i++) {
		save_t *a = &sp->saves[i];
		if (!a->id[0] || !a->answered || a->artist != (strcmp(l->key, "artists") == 0)) continue;
		if (a->answered < l->asked_seq) a->id[0] = '\0';
		else l->fetched_ms = 0;
	}
}

static void like_failed(svc_t *sp, bool on) {
	if (sp->d->id == SVC_TIDAL) {
		ui_toast(on ? tr("Couldn't add to Tracks") : tr("Couldn't remove from Tracks"));
		return;
	}
	ui_toast(on ? tr("Couldn't add to Liked Songs") : tr("Couldn't remove from Liked Songs"));
}

/* A playlist's name, from the playlists list held; "" when it is not there. */
static const char *playlist_name(svc_t *sp, const char *pl) {
	const list_t *l = list_find(sp, "playlists");
	for (size_t i = 0; l && i < l->n; i++)
		if (strcmp(l->items[i].id, pl) == 0) return l->items[i].title;
	return "";
}

static void edit_failed(bool add, const char *name) {
	if (!name[0]) ui_toast(add ? tr("Couldn't add to the playlist") : tr("Couldn't remove from the playlist"));
	/* TR: %s is a Spotify playlist's name. */
	else if (add) ui_toast(tr("Couldn't add to %s"), name);
	/* TR: %s is a Spotify playlist's name. */
	else ui_toast(tr("Couldn't remove from %s"), name);
}

/* Whether a list held has the song. */
static bool list_has(const list_t *l, const char *id) {
	for (size_t i = 0; i < l->n; i++)
		if (strcmp(l->items[i].id, id) == 0) return true;
	return false;
}

/* Takes the song out of a list held, every place it has. */
static void list_drop(list_t *l, const char *id) {
	size_t k = 0;
	for (size_t i = 0; i < l->n; i++) {
		if (strcmp(l->items[i].id, id) == 0) continue;
		if (k != i) {
			l->items[k] = l->items[i];
			memcpy(l->cover_id[k], l->cover_id[i], sizeof l->cover_id[k]);
		}
		k++;
	}
	l->n = k;
}

static void on_reply(svc_t *sp, const sp_frame_t *f) {
	pending_t *p = NULL;
	for (size_t i = 0; i < MAX_PENDING; i++)
		if (sp->pend[i].kind != PK_NONE && sp->pend[i].id == f->id) p = &sp->pend[i];
	if (!p) return;
	pending_t r = *p;
	p->kind = PK_NONE;
	bool ok = f->type == SP_OK;
	char code[24] = "", msg[64] = "";
	if (!ok) {
		const char *s[2];
		size_t sl[2];
		size_t nf = sp_fields(f->payload, f->len, s, sl, 2);
		if (nf > 0) copy_text(code, sizeof code, s[0], sl[0]);
		if (nf > 1) copy_text(msg, sizeof msg, s[1], sl[1]);
	}
	if (r.kind == PK_HELLO) {
		if (!ok) {
			LOG("the helper refused HELLO (%s): stopped\n", code);
			sp->blocked = true; /* an unusable helper is not started again by itself */
			stop_helper(sp, "HELLO refused", true);
			return;
		}
		sp->hello_ok = true;
		if (sp->hello_timer) lv_timer_delete(sp->hello_timer);
		sp->hello_timer = NULL;
		send_quality(sp);
		if (sp->advertise) send_advertise(sp, true);
		prepare_next(sp);
	} else if (r.kind == PK_LIST) {
		list_t *l = list_find(sp, r.key);
		if (!l) return;
		l->asked = false;
		bool refreshing = l->refreshing;
		l->refreshing = false;
		if (ok) {
			list_fill(sp, l, f->payload, f->len);
			if ((!strcmp(l->key, "albums") || !strcmp(l->key, "artists")) && l->state == UI_SP_READY) saved_read(sp, l);
			if (!strncmp(l->key, "playlist:", 9)) added_read(sp, l->key + 9, l->asked_seq);
			l->used = ++sp->list_use;
			lists_trim(sp, l);
			LOG("%s: %zu items\n", l->key, l->n);
		} else if (clock_wait(sp, &r, code)) {
			l->clock_wait = true; /* still loading */
			LOG("%s: again once the clock is set\n", l->key);
			if (!sp->clock_hold) list_clock_retry(sp, l); /* set meanwhile: now */
		} else if (refreshing && l->state == UI_SP_READY) {
			l->fetched_ms = now_ms(); /* the old list stays; asked again in 10 min or on the next refresh */
			ui_toast(tr("Couldn't refresh"));
			LOG("%s: refresh failed: %s\n", l->key, code);
		} else {
			l->state = UI_SP_FAILED;
			if (strcmp(code, "rate_limited") == 0) l->retry_ms = now_ms() + (uint64_t)strtoul(msg, NULL, 10) * 1000u;
			LOG("%s failed: %s\n", l->key, code);
		}
		queue_loaded(sp, l);
		notify();
	} else if (r.kind == PK_COVER) {
		if (ok) {
			spcovers_want(r.key, f->payload, f->len);
		} else if (clock_wait(sp, &r, code)) {
			/* Not failed: the screens ask for it again once the clock is set (none is asked for till then). */
			LOG("cover %s: again once the clock is set\n", r.key);
			if (!sp->clock_hold) notify(); /* set meanwhile: now */
		} else {
			LOG("cover %s failed: %s\n", r.key, code);
			spcovers_fail(r.key);
			notify(); /* the screens ask for the covers the four out kept them from */
		}
	} else if (r.kind == PK_LIKES) {
		sp->likes_asked = false;
		if (ok) {
			likes_fill(sp, f->payload, f->len);
			LOG("likes: %zu\n", sp->nlikes);
			notify();
		} else {
			sp->likes_retry_ms = now_ms() + LIKES_RETRY_MS;
			if (sp->likes_in) sp->likes_ms = now_ms(); /* the old ones stay, for another 10 minutes */
			LOG("likes failed: %s\n", code);
		}
	} else if (r.kind == PK_LIKE) {
		bool on = r.key[0] == '1';
		if (ok) {
			list_t *l = list_find(sp, "liked");
			if (l) l->fetched_ms = 0; /* old: asked again when next shown (now, if it shows) */
			LOG("%s\n", on ? "liked" : "unliked");
		} else {
			likes_set(sp, r.key + 1, !on);
			if (sp->d->id == SVC_TIDAL && !strcmp(msg, "write_scope")) ui_toast(tr("Sign in to TIDAL again to make changes"));
			else like_failed(sp, on);
			LOG("%s failed: %s\n", on ? "like" : "unlike", code);
		}
		notify();
	} else if (r.kind == PK_SAVE) {
		bool on = r.key[0] == '1';
		save_t *a = save_find(sp, r.key + 1);
		if (!a) return;
		bool again = ok && a->wanted != on;
		a->answered = ++sp->seq;
		list_t *l = list_find(sp, a->artist ? "artists" : "albums");
		if (l) l->fetched_ms = 0;
		if (again) {
			spotify_ui_save(r.key + 1, !on);
		} else if (ok) {
			if (!a->artist && on) {
				/* TR: Added to Spotify's saved albums. */
				ui_toast(tr("Album saved"));
			} else if (!a->artist) {
				/* TR: Removed from Spotify's saved albums. */
				ui_toast(tr("Album removed"));
			}
		} else {
			a->wanted = !on;
			if (sp->d->id == SVC_TIDAL && !strcmp(msg, "write_scope")) ui_toast(tr("Sign in to TIDAL again to make changes"));
			else save_failed(a->artist, on);
		}
		notify();
	} else if (r.kind == PK_EDIT) {
		bool add = r.key[0] == '1';
		const char *pl = r.key + 1;
		char key[KEY_MAX];
		snprintf(key, sizeof key, "playlist:%.36s", pl);
		list_t *l = list_find(sp, key);
		if (l) l->fetched_ms = 0; /* old: asked again when next shown (now, if it shows); a failed removal comes back */
		added_t *a = NULL;
		for (size_t i = 0; i < ADDED_MAX && add; i++)
			if (sp->added[i].pl[0] && sp->added[i].req == f->id && !sp->added[i].ok_seq) a = &sp->added[i];
		if (a && (ok || a->again)) a->ok_seq = ++sp->seq; /* in (a failed repeat: once, as before) */
		else if (a) a->pl[0] = '\0'; /* not in */
		if (ok) {
			list_t *all = list_find(sp, "playlists");
			if (all) all->fetched_ms = 0; /* its count */
			LOG("%s %s\n", add ? "added to" : "removed from", pl);
		} else {
			if (sp->d->id == SVC_TIDAL && !strcmp(msg, "write_scope")) ui_toast(tr("Sign in to TIDAL again to make changes"));
			else edit_failed(add, playlist_name(sp, pl));
			LOG("%s %s failed: %s\n", add ? "add to" : "remove from", pl, code);
		}
		notify();
	} else if (r.kind == PK_CREATE) {
		list_t *all = list_find(sp, "playlists");
		if (all) all->fetched_ms = 0; /* the new one (or one made without its song): asked again when next shown */
		const char *s[2];
		size_t sl[2];
		char name[128] = "";
		if (ok && sp_fields(f->payload, f->len, s, sl, 2) == 2) copy_text(name, sizeof name, s[1], sl[1]);
		if (ok && name[0]) {
			char pl[40];
			copy_text(pl, sizeof pl, s[0], sl[0]);
			added_put(sp, pl, r.key, 0, ++sp->seq, false); /* made with the song in it */
			/* TR: %s is a Spotify playlist's name. */
			ui_toast(tr("Added to %s"), name);
			LOG("created %.*s\n", (int)sl[0], s[0]);
		} else {
			ui_toast(tr("Couldn't create the playlist"));
			LOG("create failed: %s\n", ok ? "bad reply" : code);
		}
		notify();
	} else if (!ok) {
		LOG("%s failed: %s\n", r.key, code);
	}
}

static void on_frame(svc_t *sp, const sp_frame_t *f) {
	if (f->type == SP_ACCOUNT) account_event(sp, f);
	else if (f->type == SP_OK || f->type == SP_ERR) on_reply(sp, f);
}

static void on_app_fd(int fd, short revents, void *ud) {
	svc_t *sp = ud;
	(void)revents;
	unsigned gen = sp->gen; /* a teardown inside a frame's handling ends this loop, whatever fd a new helper gets */
	for (;;) {
		if (sp->rx_cap - sp->rx_len < 16384) {
			size_t cap = sp->rx_cap ? sp->rx_cap * 2 : 65536;
			uint8_t *n = realloc(sp->rx, cap);
			if (!n) {
				helper_lost(sp, "out of memory");
				return;
			}
			sp->rx = n;
			sp->rx_cap = cap;
		}
		ssize_t r = read(fd, sp->rx + sp->rx_len, sp->rx_cap - sp->rx_len);
		if (r == 0) {
			helper_lost(sp, "channel closed");
			return;
		}
		if (r < 0) {
			if (errno == EINTR) continue;
			if (errno == EAGAIN) break;
			helper_lost(sp, "channel broken");
			return;
		}
		sp->rx_len += (size_t)r;
		size_t at = 0;
		for (;;) {
			sp_frame_t f;
			int used = sp_decode(sp->rx + at, sp->rx_len - at, &f);
			if (used < 0) {
				helper_lost(sp, "channel out of step");
				return;
			}
			if (used == 0) break;
			on_frame(sp, &f);
			if (sp->gen != gen) return; /* the frame ended the helper */
			at += (size_t)used;
		}
		if (at) {
			memmove(sp->rx, sp->rx + at, sp->rx_len - at);
			sp->rx_len -= at;
		}
	}
	if (sp->rx_len == 0 && sp->rx_cap > 262144) { /* a big list came: give the room back */
		free(sp->rx);
		sp->rx = NULL;
		sp->rx_cap = 0;
	}
}

/* ---- starting and stopping ------------------------------------------------------------------ */

static void idle_tick(lv_timer_t *t) {
	svc_t *sp = lv_timer_get_user_data(t);
	bool playing = svc_playing(sp);
	if (playing) sp->last_use_ms = now_ms(); /* the idle time counts from the pause */
	if (sp_idle_stop_due(sp->last_use_ms, now_ms(), sp->page_shown, playing)) {
		LOG("idle: stopping the helper\n");
		teardown(sp);
		release_engine(sp);
		notify();
		pod_wifi_recheck(); /* Wi-Fi the podcasts turned on, left on for the helper, goes off now */
	}
}

static uint32_t idle_tick_ms(void) {
#if !defined(R1_TARGET)
	const char *v = getenv("R1_SPOTIFY_IDLE_MS");
	long ms = v ? strtol(v, NULL, 10) : 0;
	if (ms > 0) return ms / 3 < 100 ? 100 : ms / 3 < IDLE_TICK_MS ? (uint32_t)(ms / 3) : IDLE_TICK_MS;
#endif
	return IDLE_TICK_MS;
}

/* HELLO had no reply in time: a helper that cannot talk is stopped, and not started again by itself. */
static void hello_late(lv_timer_t *t) {
	svc_t *sp = lv_timer_get_user_data(t);
	lv_timer_delete(t);
	sp->hello_timer = NULL;
	LOG("no HELLO reply in %d s: stopping the helper\n", HELLO_LIMIT_MS / 1000);
	sp->blocked = true;
	stop_helper(sp, "no HELLO reply", true);
}

/* The helper's channels are fds 3 and 4, nothing else of ours. */
static void helper_setup(void *arg) {
	const int *fds = arg;
	int a = fcntl(fds[0], F_DUPFD, 5), b = fcntl(fds[1], F_DUPFD, 5);
	if (a < 0 || b < 0 || dup2(a, APP_FD) < 0 || dup2(b, STREAM_FD) < 0) _exit(127);
	child_close_from(5);
	setsid();
	bgprio_stream();
}

static bool spawn(svc_t *sp) {
	if (sp->pid > 0) return true;
	const char *bin = getenv(sp->d->bin_env);
	if (!bin || !*bin) bin = sp->d->bin;
	if (access(bin, X_OK) != 0) {
		LOG("no helper at %s\n", bin);
		return false;
	}
	const char *fake = sp->d->fake_env ? getenv(sp->d->fake_env) : NULL;
	const char *argv[10];
	char quality[8];
	snprintf(quality, sizeof quality, "%d", sp->quality);
	int n = 0;
	argv[n++] = sp->d->helper;
	argv[n++] = "--data";
	argv[n++] = sp->dir;
	/* The first OPEN may reach the helper before QUALITY, which goes after HELLO's reply. */
	argv[n++] = "--quality";
	argv[n++] = quality;
	if (fake && *fake) {
		argv[n++] = "--fake";
		argv[n++] = fake;
	}
	argv[n] = NULL;
	int app[2], st[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, app) < 0) return false;
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, st) < 0) {
		close(app[0]);
		close(app[1]);
		return false;
	}
	fs_make_dirs(sp->dir);
	fflush(stdout);
	const int theirs[2] = {app[1], st[1]};
	pid_t pid = child_start(bin, argv, helper_setup, (void *)theirs);
	if (pid < 0) {
		close(app[0]), close(app[1]), close(st[0]), close(st[1]);
		LOG("cannot start the helper: %s\n", strerror(errno));
		return false;
	}
	close(app[1]);
	close(st[1]);
	fcntl(app[0], F_SETFL, fcntl(app[0], F_GETFL) | O_NONBLOCK);
	sp->pid = pid;
	sp->app_fd = app[0];
	sp->stream_fd = st[0];
	sp->hello_ok = false;
	sp->account = UI_SP_CONNECTING;
	sp->user[0] = sp->code[0] = '\0';
	sp->code_failed = false;
	spstream_attach(sp->d->id, sp->stream_fd);
	if (!loop_add(sp->loop, sp->app_fd, POLLIN, on_app_fd, sp)) {
		stop_helper(sp, "cannot watch the channel", false);
		return false;
	}
	sp->idle_timer = lv_timer_create(idle_tick, idle_tick_ms(), sp);
	LOG("helper started (pid %d)\n", (int)pid);
	if (request1(sp, SP_HELLO, "1", PK_HELLO, "HELLO") && sp->pid > 0)
		sp->hello_timer = lv_timer_create(hello_late, HELLO_LIMIT_MS, sp);
	notify();
	return true;
}

static void timer_end(lv_timer_t **t) {
	if (*t) lv_timer_delete(*t);
	*t = NULL;
}

/* The service's track waits for the connection: the LOADING that ride_wait set still stands. */
static bool ride_waiting(const svc_t *sp) {
	return sp->waiting && player_start() == UI_START_LOADING && svc_of(player_loaded_path()) == sp;
}

/* No ride: the track loaded (paused, if it was waiting) stays so. */
static void ride_end(svc_t *sp) {
	timer_end(&sp->ride);
	timer_end(&sp->ride_retry);
	if (ride_waiting(sp)) player_set_start(UI_START_NONE);
	sp->waiting = false;
	spstream_set_away(sp->d->id, false);
}

/* The helper's channels closed and its process left to be reaped; the lists go with it. */
static void teardown(svc_t *sp) {
	ride_end(sp);
	if (sp->pid <= 0 && sp->app_fd < 0) return;
	sp->gen++;
	if (sp->app_fd >= 0) loop_remove(sp->loop, sp->app_fd);
	spstream_detach(sp->d->id); /* a read blocked on the channel returns lost; the fd is ours to close */
	if (sp->app_fd >= 0) close(sp->app_fd);
	if (sp->stream_fd >= 0) close(sp->stream_fd);
	sp->app_fd = sp->stream_fd = -1;
	if (sp->pid > 0) reap_add(sp->pid);
	sp->pid = 0;
	sp->rx_len = 0;
	sp->hello_ok = false;
	memset(sp->pend, 0, sizeof sp->pend);
	added_unanswered_drop(sp);
	sp->likes_asked = false; /* the ids stay: they are the account's, not the helper's */
	lists_free(sp);
	sp->account = UI_SP_CONNECTING;
	sp->user[0] = sp->code[0] = '\0';
	sp->code_failed = false;
	if (sp->idle_timer) lv_timer_delete(sp->idle_timer);
	sp->idle_timer = NULL;
	if (sp->hello_timer) lv_timer_delete(sp->hello_timer);
	sp->hello_timer = NULL;
	LOG("helper stopped\n");
}

/* The engine closes a Spotify track's stream: Play opens it again at its place. */
static void release_engine(svc_t *sp) {
	if (svc_of(player_loaded_path()) == sp) player_release_source();
}

/* The helper went by itself. The first loss is started again at the next request (a Spotify song playing
 * pauses with "No connection", whichever of this and the engine's "source gone" comes first); a second within
 * a minute pauses with "Spotify stopped" (or "TIDAL stopped") and waits for the person (as wifi.c's "Wi-Fi stopped"). */
static void helper_lost(svc_t *sp, const char *why) {
	if (sp->pid <= 0 && sp->app_fd < 0) return;
	bool playing = svc_playing(sp);
	LOG("helper lost: %s\n", why);
	teardown(sp);
	release_engine(sp);
	uint64_t now = now_ms();
	if (sp_second_loss(sp->last_loss_ms, now)) {
		sp->blocked = true;
		LOG("lost twice within a minute: not started again until asked\n");
		/* TR: %s is the service's name: "Spotify stopped". */
		ui_toast(tr("%s stopped"), sp->d->name);
	} else if (playing) {
		ui_toast(tr("No connection"));
	}
	sp->last_loss_ms = now;
	notify();
	if (!playing) pod_wifi_recheck(); /* (playing, the person uses it: Wi-Fi stays for the restart) */
}

/* The helper stopped on purpose (no network). The podcasts' Wi-Fi is looked at again only when Spotify is not in use
 * (playing, or a page shown) and the network is there: a drop is a moment's, and Spotify comes back on it. */
static void stop_helper(svc_t *sp, const char *why, bool release) {
	if (sp->pid <= 0 && sp->app_fd < 0) return;
	bool in_use = svc_playing(sp) || sp->page_shown;
	LOG("stopping the helper: %s\n", why);
	teardown(sp);
	if (release) release_engine(sp);
	notify();
	if (!in_use && wifi_connected()) pod_wifi_recheck();
}

/* A request that needs the helper: it runs, or starts if the network is there and it is not blocked. */
static bool helper_for_request(svc_t *sp) {
	if (sp->pid > 0) return true;
	if (sp->blocked || !wifi_connected()) return false;
	return spawn(sp);
}

/* ---- spotify.h ------------------------------------------------------------------------------ */

static void init_dir(svc_t *sp);

static void load_queue(svc_t *sp) {
	init_dir(sp);
	if (sp->meta) return;
	char path[700];
	snprintf(path, sizeof path, "%s/queue", sp->dir);
	FILE *f = fopen(path, "r");
	if (!f) return;
	char *line = NULL;
	size_t cap = 0;
	size_t n = 0, alloc = 0;
	sp_meta_t *m = NULL;
	ssize_t len;
	while (n < 20000 && (len = getline(&line, &cap, f)) > 0) {
		if (line[len - 1] == '\n') line[len - 1] = '\0';
		if (n == alloc) {
			size_t na = alloc ? alloc * 2 : 64;
			sp_meta_t *g = realloc(m, na * sizeof *m);
			if (!g) break;
			m = g;
			alloc = na;
		}
		if (sp_meta_parse(line, &m[n])) n++;
	}
	free(line);
	fclose(f);
	if (n) qsort(m, n, sizeof *m, meta_cmp);
	sp->meta = m;
	sp->nmeta = n;
	if (n) LOG("%zu queued tracks' titles read\n", n);
}

static void init_dir(svc_t *sp) {
	if (sp->dir_set) return;
	sp->dir_set = true;
	snprintf(sp->dir, sizeof sp->dir, "%s/%s", system_state_dir(), sp->d->log);
}

void spotify_load_queue(void) {
	EACH_SERVICE(sp) load_queue(sp);
}

/* kbps is one of the service's qualities. */
static bool quality_valid(const svc_t *sp, int kbps) {
	for (size_t i = 0; i < sizeof sp->d->qualities / sizeof sp->d->qualities[0]; i++)
		if (sp->d->qualities[i] == kbps) return true;
	return false;
}

static void quality_key(const svc_t *sp, char *out, size_t cap) {
	snprintf(out, cap, "%s.quality", sp->d->log);
}

/* The helper's saved login (both helpers name it so). */
static void login_path(const svc_t *sp, char *out, size_t cap) {
	snprintf(out, cap, "%s/credentials.json", sp->dir);
}

static bool login_saved(const svc_t *sp) {
	char path[700];
	login_path(sp, path, sizeof path);
	return access(path, F_OK) == 0;
}

void spotify_start(loop_t *loop) {
	EACH_SERVICE(sp) {
		sp->loop = loop;
		init_dir(sp);
		if (!login_saved(sp)) forget_account(sp);
		char key[32];
		quality_key(sp, key, sizeof key);
		int q = atoi(prefs_get(key, ""));
		sp->quality = quality_valid(sp, q) ? q : sp->d->qualities[0];
		sp->wifi_conn = wifi_connected();
	}
}

void spotify_shutdown(void) {
	EACH_SERVICE(sp) teardown(sp);
	reap_wait();
	if (all.reap_timer) lv_timer_delete(all.reap_timer);
	all.reap_timer = NULL;
	EACH_SERVICE(sp) {
		free(sp->rx);
		sp->rx = NULL;
		sp->rx_cap = 0;
		free(sp->meta);
		sp->meta = NULL;
		sp->nmeta = 0;
		free(sp->saved_queue);
		sp->saved_queue = NULL;
	}
}

void spotify_suspend(void) {
	bool any = false;
	EACH_SERVICE(sp) {
		if (sp->pid <= 0) continue;
		LOG("helper stopped for the suspend\n");
		teardown(sp);
		any = true;
	}
	if (any) reap_wait(); /* nothing of them runs through the suspend */
}

static void no_network(svc_t *sp) {
	bool playing = svc_playing(sp);
	stop_helper(sp, "no network", true);
	if (playing) ui_toast(tr("No connection"));
}

/* ---- a connection that goes for a moment while a track plays: the ride --------------------------------- */

static uint32_t ride_ms(void) {
#if !defined(R1_TARGET)
	const char *v = getenv("R1_SPOTIFY_RIDE_MS");
	if (v && atoi(v) > 0) return (uint32_t)atoi(v);
#endif
	return RIDE_MS;
}

static void ride_over(lv_timer_t *t) {
	svc_t *sp = lv_timer_get_user_data(t);
	bool waiting = ride_waiting(sp);
	if (!sp->wifi_conn) {
		no_network(sp); /* (ends the ride) */
	} else {
		ride_end(sp);
		if (waiting) ui_toast(tr("No connection"));
	}
	if (waiting) player_refresh();
}

/* The minute starts: at the drop, and again when the connection is back (a READ out since the drop may still fail). */
static bool ride_start(svc_t *sp) {
	timer_end(&sp->ride);
	sp->ride = lv_timer_create(ride_over, ride_ms(), sp);
	return sp->ride != NULL;
}

static void ride_resume(svc_t *sp) {
	LOG("playing on\n");
	sp->ride_tries++;
	sp->waiting = false;
	player_set_start(UI_START_NONE); /* (player_resume leaves one loading alone, and sets LOADING again) */
	player_resume();
	player_refresh();
}

static void ride_retry(lv_timer_t *t) {
	svc_t *sp = lv_timer_get_user_data(t);
	timer_end(&sp->ride_retry);
	if (ride_waiting(sp) && sp->wifi_conn) ride_resume(sp);
}

/* The engine's "source gone", paused at its place: true when the track waits for the connection instead. */
static bool ride_wait(svc_t *sp) {
	if (!sp->ride || sp->pid <= 0) return false;
	if (sp->wifi_conn) {
		if (sp->ride_tries >= RIDE_TRIES) {
			ride_end(sp);
			return false;
		}
		if (!sp->ride_retry) sp->ride_retry = lv_timer_create(ride_retry, RIDE_RETRY_MS, sp);
		if (!sp->ride_retry) return false;
	}
	LOG("waiting for the connection\n");
	sp->waiting = true;
	player_set_start(UI_START_LOADING);
	player_refresh();
	return true;
}

/* on: Wi-Fi is on (off is the person's, or a suspend's: nothing to wait for). */
static void wifi_moved(svc_t *sp, bool on, bool connected) {
	if (!connected && !on && sp->ride) {
		sp->wifi_conn = false;
		no_network(sp);
		return;
	}
	if (connected == sp->wifi_conn) return;
	sp->wifi_conn = connected;
	if (!connected) {
		sp->ride_tries = 0;
		if (on && sp->pid > 0 && svc_playing(sp) && ride_start(sp)) {
			LOG("the connection went: playing what is read ahead\n");
			spstream_set_away(sp->d->id, true);
		} else {
			no_network(sp);
		}
		return;
	}
	if (sp->ride) {
		spstream_set_away(sp->d->id, false);
		ride_start(sp);
		if (ride_waiting(sp)) ride_resume(sp);
		else LOG("the connection is back\n");
	}
	if (sp->page_shown && !sp->blocked) spawn(sp);
}

void spotify_wifi_changed(bool connected) {
	notify();
	ui_wifi_state_t w;
	wifi_state(&w);
	EACH_SERVICE(sp) wifi_moved(sp, w.on, connected);
}

bool spotify_ensure(const char *path) {
	svc_t *sp = svc_of(path);
	if (!sp || !wifi_connected()) return false;
	sp->blocked = false;
	sp->restore_quiet = false;
	sp->waiting = false; /* the person plays */
	sp->last_use_ms = now_ms();
	return spawn(sp);
}

bool spotify_meta(const char *path, lib_track_t *out) {
	svc_t *sp = svc_of(path);
	if (!sp) return false;
	const sp_meta_t *m = meta_find(sp, path);
	sp_meta_t tmp;
	if (!m) { /* listed, not queued */
		const char *id = path + strlen(sp_track_prefix(sp->d->id));
		for (size_t i = 0; i < MAX_LISTS && !m; i++) {
			const list_t *l = &sp->lists[i];
			if (l->state != UI_SP_READY || !is_track_list(l->key)) continue;
			for (size_t k = 0; k < l->n; k++)
				if (strcmp(l->items[k].id, id) == 0) {
					meta_from_item(sp, &tmp, &l->items[k], l->cover_id[k]);
					m = &tmp;
					break;
				}
		}
	}
	if (!m) return false;
	memset(out, 0, sizeof *out);
	snprintf(out->path, sizeof out->path, "%s", path);
	snprintf(out->title, sizeof out->title, "%s", m->title);
	snprintf(out->artist, sizeof out->artist, "%s", m->artist);
	snprintf(out->album, sizeof out->album, "%s", m->album);
	out->duration_ms = m->duration_ms;
	/* The cover's key, though its thumbnails may not exist yet; the binds that show it ask for it (sp_cover) and load
	 * it when it arrives (ui_spotify_changed). Empty without a card. */
	if (spcovers_event_fd() >= 0) sp_cover_key(m->cover, out->cover);
	spotify_badge(path, out->format, sizeof out->format);
	return true;
}

/* The image id of a cover key seen in one of the service's lists or its queue. */
static bool cover_id(svc_t *sp, const char *key, char out[41]) {
	for (size_t i = 0; i < MAX_LISTS; i++) {
		const list_t *l = &sp->lists[i];
		for (size_t k = 0; k < l->n; k++)
			if (strcmp(l->items[k].cover, key) == 0 && l->cover_id[k][0]) {
				memcpy(out, l->cover_id[k], 41);
				return true;
			}
	}
	for (size_t i = 0; i < sp->nmeta; i++) {
		char k[17];
		sp_cover_key(sp->meta[i].cover, k);
		if (k[0] && strcmp(k, key) == 0) {
			memcpy(out, sp->meta[i].cover, 41);
			return true;
		}
	}
	return false;
}

void spotify_track_started(const char *path, bool opened) {
	svc_t *sp = svc_of(path);
	if (!sp) return;
	if (opened) {
		streaks_clear(sp);
		if (never_played(sp)) prefs_set(PLAYED_KEY, "1");
	}
	sp->last_use_ms = now_ms();
	spotify_prepare_next();
}

void spotify_restore_begin(const char *path) {
	svc_t *sp = svc_of(path);
	if (sp) sp->restore_quiet = true;
}

sp_err_t spotify_engine_error(const char *path, const char *message) {
	svc_t *sp = svc_of(path);
	if (!sp) sp = svc_of(player_loaded_path()); /* a lost source names no track */
	if (!sp) return SP_ERR_DEFAULT;
	char refused[48], unplayable[48], blocked[48], busy[48];
	snprintf(refused, sizeof refused, "cannot open: %s: refused", sp->d->log);
	snprintf(unplayable, sizeof unplayable, "cannot open: %s: unplayable", sp->d->log);
	snprintf(blocked, sizeof blocked, "cannot open: %s: blocked", sp->d->log);
	snprintf(busy, sizeof busy, "cannot open: %s: rate_limited", sp->d->log);
	bool is_blocked = strcmp(message, blocked) == 0, is_busy = strcmp(message, busy) == 0;
	if (is_blocked || is_busy || strcmp(message, refused) == 0) {
		sp->streak = sp_refusal_streak(sp->streak, true);
		sp->streak_blocked += is_blocked;
		sp->streak_busy += is_busy;
		LOG("a song was refused%s (%d in a row)\n", is_blocked ? ", the account blocked" : is_busy ? ", too many asked for" : "", sp->streak);
		/* A blocked account that has never played gets no song at all: said at the first. On one that has, a lone song may be at fault. */
		if (sp->streak >= REFUSALS_STOP || (is_blocked && never_played(sp))) {
			/* Mixed, they are not the account's block; with the rate limit among them, a wait may be all it takes. */
			bool all_blocked = sp->streak_blocked == sp->streak || (is_blocked && never_played(sp)), any_busy = sp->streak_busy > 0;
			streaks_clear(sp);
			if (all_blocked) blocked_notice();
			else if (any_busy) {
				/* TR: %s is the service's name: Spotify or TIDAL. */
				ui_toast(tr("%s is busy. Wait a minute, then try again"), sp->d->name);
			} else {
				/* TR: %s is the service's name, here and below: Spotify or TIDAL. */
				ui_toast(tr("%s refused this account"), sp->d->name);
			}
			return SP_ERR_STOP;
		}
		/* TR: %s is the service's name: Spotify or TIDAL. It limits how fast songs load: this one is skipped. */
		if (is_busy) ui_toast(tr("%s is busy"), sp->d->name);
		else ui_toast(tr("%s refused this song"), sp->d->name);
		return SP_ERR_HANDLED;
	}
	if (strcmp(message, unplayable) == 0) {
		LOG("an unplayable song was skipped\n");
		if (!never_played(sp)) return SP_ERR_HANDLED;
		if (++sp->unplayable >= REFUSALS_STOP) {
			streaks_clear(sp);
			LOG("none of %d songs played on this account: stopped\n", REFUSALS_STOP);
			account_notice();
			return SP_ERR_STOP;
		}
		ui_toast(tr("Couldn't play this song"));
		return SP_ERR_HANDLED;
	}
	if (strcmp(message, "source gone") == 0) {
		if (sp->restore_quiet) {
			sp->restore_quiet = false;
			LOG("the restored queue waits for the helper\n");
			return SP_ERR_HANDLED;
		}
		/* A helper that died has its own toast (helper_lost); an account no longer signed in (credentials
		 * rejected, or without Premium) says so; no network, or a helper that cannot reach its service, is "No connection". */
		bool account = sp->account != UI_SP_SIGNED_OUT && sp->account != UI_SP_NOT_PREMIUM && !spstream_no_premium(sp->d->id);
		if (account && ride_wait(sp)) return SP_ERR_HANDLED;
		if (sp->pid > 0 && sp->account == UI_SP_SIGNED_OUT) ui_toast(tr("Not signed in to %s"), sp->d->name);
		else if (sp->pid > 0 && (sp->account == UI_SP_NOT_PREMIUM || spstream_no_premium(sp->d->id))) ui_toast(tr("Spotify needs Premium"));
		else if (sp->pid > 0 || !wifi_connected()) ui_toast(tr("No connection"));
		return SP_ERR_HANDLED;
	}
	if (spotify_path(path) && (strncmp(message, "cannot open: ", 13) == 0 || strcmp(message, "read error") == 0 ||
							   strcmp(message, "seek failed") == 0)) {
		LOG("%s\n", message);
		ui_toast(tr("Couldn't play this song"));
		return SP_ERR_HANDLED;
	}
	return SP_ERR_DEFAULT;
}

bool spotify_badge(const char *path, char *out, size_t cap) {
	const svc_t *sp = svc_of(path);
	if (!sp) return false;
	int kbps = spstream_kbps(path);
	if (kbps > 320) snprintf(out, cap, "%s FLAC", sp->d->name);
	else if (kbps > 0) snprintf(out, cap, "%s %d", sp->d->name, kbps);
	else snprintf(out, cap, "%s", sp->d->name);
	return true;
}

void spotify_prepare_next(void) {
	svc_t *sp = svc_of(player_next_path());
	if (sp) prepare_next(sp);
}

/* The queue file: the queued tracks' lines, through a .tmp and a rename; nothing written when it would
 * not change. */
static void save_queue(svc_t *sp, char *const *paths, size_t n) {
	if (!sp->dir[0]) return;
	size_t cap = 1024, len = 0;
	char *buf = malloc(cap);
	if (!buf) return;
	buf[0] = '\0';
	size_t found = 0;
	for (size_t i = 0; i < n; i++) {
		const sp_meta_t *m = svc_of(paths[i]) == sp ? meta_find(sp, paths[i]) : NULL;
		if (!m) continue;
		char line[700];
		size_t ll = sp_meta_format(m, line, sizeof line);
		if (!ll) continue;
		if (len + ll + 1 > cap) {
			while (len + ll + 1 > cap) cap *= 2;
			char *g = realloc(buf, cap);
			if (!g) {
				free(buf);
				return;
			}
			buf = g;
		}
		memcpy(buf + len, line, ll + 1);
		len += ll;
		found++;
	}
	if (sp->saved_queue && strcmp(sp->saved_queue, buf) == 0) {
		free(buf);
		return;
	}
	if (!sp->saved_queue && !found) { /* nothing to write, and none was: leave the file alone (a restored one is kept) */
		free(buf);
		return;
	}
	char path[700], tmp[710];
	snprintf(path, sizeof path, "%s/queue", sp->dir);
	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	if (!found) {
		unlink(path);
	} else if (fs_make_dirs(sp->dir)) {
		FILE *f = fopen(tmp, "w");
		bool ok = f && fwrite(buf, 1, len, f) == len && fflush(f) == 0 && fsync(fileno(f)) == 0;
		if (f && fclose(f) != 0) ok = false;
		if (ok) ok = rename(tmp, path) == 0;
		if (!ok) {
			unlink(tmp);
			LOG("cannot write the queue file\n");
			free(buf);
			return;
		}
	}
	free(sp->saved_queue);
	sp->saved_queue = buf;
}

void spotify_save_queue(char *const *paths, size_t n) {
	EACH_SERVICE(sp) save_queue(sp, paths, n);
}

bool sp_helper_running(sp_service_t id) {
	return svcs[id].pid > 0;
}

bool spotify_helper_running(void) {
	EACH_SERVICE(sp)
		if (sp->pid > 0) return true;
	return false;
}

bool spotify_fake(const char *line) {
	svc_t *sp = &svcs[SVC_SPOTIFY];
	if (sp->app_fd < 0) {
		LOG("fake \"%s\": the helper is not running\n", line);
		return false;
	}
	return request1(sp, SP_FAKE, line, PK_OTHER, "FAKE");
}

/* ---- the UI's actions ---------------------------------------------------------------------- */

void spotify_ui_state(sp_service_t id, ui_sp_state_t *out) {
	svc_t *sp = &svcs[id];
	memset(out, 0, sizeof *out);
	ui_wifi_state_t w;
	wifi_state(&w);
	if (!w.on) out->state = UI_SP_WIFI_OFF;
	else if (w.conn != UI_WIFI_CONN_CONNECTED) out->state = UI_SP_NO_NETWORK;
	else if (sp->pid <= 0) out->state = UI_SP_STOPPED;
	else out->state = sp->account;
	const char *cached = prefs_get(name_key(sp), "");
	copy_text(out->cached_user, sizeof out->cached_user, cached, strlen(cached));
	out->saved = login_saved(sp);
	if (out->state == UI_SP_SIGNED_IN || out->state == UI_SP_NOT_PREMIUM) snprintf(out->user, sizeof out->user, "%s", sp->user);
	if (out->state == UI_SP_SIGNED_OUT) {
		snprintf(out->code, sizeof out->code, "%s", sp->code);
		snprintf(out->url, sizeof out->url, "%s", sp->url);
		out->code_failed = sp->code_failed;
		out->login = sp->login;
	}
	out->quality = sp->quality;
	out->liked = -1;
	const list_t *liked = list_find(sp, "liked");
	if (liked && liked->state == UI_SP_READY) out->liked = (int)liked->n;
}

static void ask_again(svc_t *sp);

void spotify_ui_page(sp_service_t id, bool shown) {
	svc_t *sp = &svcs[id];
	sp->page_shown = shown;
	sp->last_use_ms = now_ms();
	if (!shown) return;
	sp->blocked = false;
	if (!wifi_connected()) return;
	spawn(sp);
	if (sp->account == UI_SP_OFFLINE) ask_again(sp); /* a page shown, or its retry tapped */
}

/* Only a tap looks an account without Premium up again: each time is a login, and the pages show often. */
void spotify_ui_retry(sp_service_t id) {
	svc_t *sp = &svcs[id];
	spotify_ui_page(id, true);
	if (sp->pid > 0 && sp->account == UI_SP_NOT_PREMIUM) ask_again(sp);
}

void spotify_ui_signin(sp_service_t id, bool on) {
	svc_t *sp = &svcs[id];
	sp->code[0] = '\0';
	sp->code_failed = false;
	sp->advertise = on;
	if (on) {
		sp->last_use_ms = now_ms();
		if (!helper_for_request(sp)) return;
		if (sp->hello_ok) send_advertise(sp, true); /* else HELLO's reply sends it */
	} else if (sp->app_fd >= 0 && sp->hello_ok) {
		send_advertise(sp, false);
	}
}

void spotify_ui_sign_out(sp_service_t id) {
	svc_t *sp = &svcs[id];
	forget_account(sp);
	if (sp->pid <= 0) { /* it stopped, maybe over this very login: forgotten here, and the helper starts without it */
		char path[700];
		login_path(sp, path, sizeof path);
		LOG("signing out, the helper stopped\n");
		if (unlink(path) != 0 && errno != ENOENT) LOG("cannot remove the login: %s\n", strerror(errno));
		sp->blocked = false;
		helper_for_request(sp);
		notify();
		return;
	}
	LOG("signing out\n");
	lists_free(sp);
	likes_free(sp);
	request(sp, SP_SIGN_OUT, NULL, 0, PK_OTHER, "SIGN_OUT");
	notify();
}

void spotify_ui_set_quality(sp_service_t id, int kbps) {
	svc_t *sp = &svcs[id];
	if (!quality_valid(sp, kbps)) return;
	sp->quality = kbps;
	char key[32], v[8];
	quality_key(sp, key, sizeof key);
	snprintf(v, sizeof v, "%d", kbps);
	prefs_set(key, v);
	LOG("quality %d\n", kbps);
	if (sp->app_fd >= 0) {
		send_quality(sp);
		prepare_next(sp);
	}
	notify();
}

static void list_ask(svc_t *sp, list_t *l) {
	if (l->asked) return;
	l->failed_seen = false;
	if (!helper_for_request(sp)) {
		l->state = UI_SP_FAILED;
		return;
	}
	l->asked = true;
	l->asked_seq = ++sp->seq;
	if (l->state != UI_SP_READY) l->state = UI_SP_LOADING;
	if (!request1(sp, SP_LIST, l->key, PK_LIST, l->key) && l->key[0]) { /* not sent (a lost helper cleared the lists) */
		l->asked = false;
		l->state = UI_SP_FAILED;
	}
}

/* The helper could not reach its service (Wi-Fi is up), or the account had no Premium: it looks again only on a request
 * (no polling), so a cheap one goes, Liked Songs (its count shows on the page); its answer comes with an ACCOUNT event. */
static void ask_again(svc_t *sp) {
	list_t *l = list_find(sp, "liked");
	if (!l) l = list_add(sp, "liked");
	if (l->asked) return; /* one is out */
	LOG("%s: asking again\n", sp->account == UI_SP_OFFLINE ? "offline" : "no Premium");
	list_ask(sp, l);
}

ui_sp_list_t spotify_ui_list(const char *key, const ui_sp_item_t **items, size_t *n) {
	*items = NULL;
	*n = 0;
	svc_t *sp = svc_of_key(key, &key);
	sp->last_use_ms = now_ms();
	list_t *l = list_find(sp, key);
	if (!l) {
		if (strlen(key) >= KEY_MAX) return UI_SP_FAILED; /* not a key we can keep */
		l = list_add(sp, key);
		list_ask(sp, l);
		l = list_find(sp, key); /* a lost helper cleared the lists */
	} else if (l->state == UI_SP_READY && sp_list_stale(l->fetched_ms, now_ms())) {
		list_ask(sp, l); /* the old list shows meanwhile */
	} else if (l->state == UI_SP_FAILED && l->failed_seen && now_ms() >= l->retry_ms) {
		list_ask(sp, l); /* the failure was shown: this call is the person asking again */
	}
	if (!l) return UI_SP_FAILED;
	if (l->state == UI_SP_FAILED) l->failed_seen = true;
	l->used = ++sp->list_use;
	*items = l->items;
	*n = l->n;
	return l->state;
}

bool spotify_ui_refresh(const char *key) {
	svc_t *sp = svc_of_key(key, &key);
	sp->last_use_ms = now_ms();
	for (size_t i = 0; i < MAX_LISTS; i++)
		if (sp->lists[i].key[0]) sp->lists[i].fetched_ms = 0; /* every list is old: asked again when next shown */
	list_t *l = list_find(sp, key);
	if (l && l->state == UI_SP_READY && !l->asked) {
		if (!helper_for_request(sp)) { /* the list stays as it is */
			ui_toast(tr("Couldn't refresh"));
			return false;
		}
		l->refreshing = true;
		list_ask(sp, l);
		LOG("%s: refresh\n", l->key);
	}
	notify();
	return true;
}

ui_sp_like_t spotify_ui_liked(const char *path) {
	svc_t *sp = svc_of(path);
	if (!sp) return UI_SP_LIKE_NONE;
	likes_ask(sp); /* none yet, or 10 minutes old (they answer meanwhile) */
	if (!sp->likes_in) return UI_SP_LIKE_NONE;
	return likes_has(sp, path + strlen(sp_track_prefix(sp->d->id))) ? UI_SP_LIKE_YES : UI_SP_LIKE_NO;
}

/* Saved albums and followed artists: the latest tap wins until a newer read arrives. */
ui_sp_like_t spotify_ui_saved(const char *key) {
	const char *own;
	svc_t *sp = svc_of_key(key, &own);
	bool artist = !strncmp(own, "artist:", 7);
	const char *id = own + (artist ? 7 : 6);
	list_t *l = list_find(sp, artist ? "artists" : "albums");
	if (l && l->state == UI_SP_READY && sp_list_stale(l->fetched_ms, now_ms())) list_ask(sp, l);
	save_t *a = save_find(sp, key);
	if (a) return a->wanted ? UI_SP_LIKE_YES : UI_SP_LIKE_NO;
	if (!l || l->state != UI_SP_READY) return UI_SP_LIKE_NONE;
	for (size_t i = 0; i < l->n; i++)
		if (!strcmp(l->items[i].id, id)) return UI_SP_LIKE_YES;
	return UI_SP_LIKE_NO;
}

void spotify_ui_save(const char *key, bool on) {
	const char *own;
	svc_t *sp = svc_of_key(key, &own);
	bool artist = !strncmp(own, "artist:", 7);
	if (!artist && strncmp(key, "album:", 6)) return;
	const char *id = own + (artist ? 7 : 6);
	if (!track_id_valid(sp, id, strlen(id)) || strlen(key) + 1 >= KEY_MAX) return;
	save_t *a = save_find(sp, key);
	if (a && !a->answered) {
		a->wanted = on;
		notify();
		return;
	}
	if (!a) a = save_find(sp, "");
	if (!a) {
		ui_toast(tr("Busy"));
		return;
	}
	sp->last_use_ms = now_ms();
	char pending[KEY_MAX];
	snprintf(pending, sizeof pending, "%c%s", on ? '1' : '0', key);
	const char *f[2] = {id, on ? "1" : "0"};
	if (helper_for_request(sp) && request(sp, artist ? SP_FOLLOW : SP_SAVE_ALBUM, f, 2, PK_SAVE, pending)) {
		snprintf(a->id, sizeof a->id, "%s", key);
		a->artist = artist;
		a->wanted = on;
		a->answered = 0;
	} else {
		a->wanted = !on;
		save_failed(artist, on);
	}
	notify();
}

bool spotify_ui_like(const char *path, bool on) {
	svc_t *sp = svc_of(path);
	if (!sp || !sp->likes_in) return false;
	const char *id = path + strlen(sp_track_prefix(sp->d->id));
	if (!track_id_valid(sp, id, strlen(id))) return false;
	sp->last_use_ms = now_ms();
	char key[KEY_MAX];
	snprintf(key, sizeof key, "%c%s", on ? '1' : '0', id);
	const char *f[2] = {id, on ? "1" : "0"};
	if (!helper_for_request(sp) || !request(sp, SP_LIKE, f, 2, PK_LIKE, key)) {
		like_failed(sp, on);
		return false;
	}
	LOG("%s\n", on ? "LIKE" : "UNLIKE");
	likes_set(sp, id, on);
	notify();
	return true;
}

bool spotify_ui_pl_edit(const char *path, const char *pl, bool add) {
	svc_t *sp = svc_of(path);
	if (!sp || !pl) return false;
	const char *id = path + strlen(sp_track_prefix(sp->d->id));
	if (!track_id_valid(sp, id, strlen(id)) || strlen(pl) != (sp->d->id == SVC_TIDAL ? 36 : ID_LEN)) return false;
	sp->last_use_ms = now_ms();
	const char *name = playlist_name(sp, pl);
	char key[KEY_MAX];
	snprintf(key, sizeof key, "playlist:%s", pl);
	list_t *l = list_find(sp, key);
	if (l && l->state != UI_SP_READY) l = NULL;
	added_t *a = added_find(sp, pl, id);
	bool again = add && (a || (l && list_has(l, id))); /* it goes anyway: a playlist may hold a song twice */
	char pk[KEY_MAX];
	snprintf(pk, sizeof pk, "%c%s", add ? '1' : '0', pl);
	const char *f[3] = {pl, id, add ? "1" : "0"};
	if (!helper_for_request(sp)) {
		edit_failed(add, name);
		return false;
	}
	uint32_t req = sp->next_id; /* the id request() gives it */
	if (!request(sp, SP_PL_EDIT, f, 3, PK_EDIT, pk)) {
		edit_failed(add, name);
		return false;
	}
	LOG("%s %s\n", add ? "ADD to" : "REMOVE from", pl);
	if (a && !add) a->pl[0] = '\0'; /* taken out here */
	if (add) {
		added_put(sp, pl, id, req, 0, again);
		/* TR: %s is a Spotify playlist's name; the song was in it already, and is in it twice now. */
		if (again && name[0]) ui_toast(tr("Added to %s again"), name);
		else if (again) ui_toast(tr("Added to the playlist again"));
		else if (name[0]) ui_toast(tr("Added to %s"), name);
		else ui_toast(tr("Added to the playlist"));
		return true;
	}
	if (l) list_drop(l, id);
	/* TR: %s is a Spotify playlist's name. */
	if (name[0]) ui_toast(tr("Removed from %s"), name);
	else ui_toast(tr("Removed from the playlist"));
	notify();
	return true;
}

bool spotify_ui_pl_create(const char *path, const char *name) {
	svc_t *sp = svc_of(path);
	if (!sp || !name || !name[0]) return false;
	const char *id = path + strlen(sp_track_prefix(sp->d->id));
	if (sp->d->id == SVC_SPOTIFY ? strlen(id) != ID_LEN : !id[0] || strlen(id) >= KEY_MAX) return false;
	sp->last_use_ms = now_ms();
	const char *f[2] = {name, id};
	if (!helper_for_request(sp) || !request(sp, SP_PL_CREATE, f, 2, PK_CREATE, id)) {
		ui_toast(tr("Couldn't create the playlist"));
		return false;
	}
	LOG("CREATE playlist\n");
	/* TR: %s is the name of a Spotify playlist being made. */
	ui_toast(tr("Creating %s\xe2\x80\xa6"), name);
	return true;
}

bool spotify_ui_refreshing(const char *key) {
	svc_t *sp = svc_of_key(key, &key);
	const list_t *l = list_find(sp, key);
	return l && l->asked && l->state == UI_SP_READY;
}

/* The name a list plays under: Liked Songs (TIDAL's Tracks), its playlist's, album's or mix's; a song's radio
 * "<song> Radio" (the song found in the radio, which starts with it, or among the queued tracks). */
static void list_label(svc_t *sp, const list_t *l, char *out, size_t cap) {
	if (strcmp(l->key, "liked") == 0) {
		snprintf(out, cap, "%s", sp->d->id == SVC_TIDAL ? tr("Tracks") : tr("Liked Songs"));
		return;
	}
	if (strncmp(l->key, "radio:", 6) == 0) {
		const char *seed = l->key + 6, *title = NULL;
		for (size_t i = 0; i < l->n && !title; i++)
			if (strcmp(l->items[i].id, seed) == 0) title = l->items[i].title;
		char path[96];
		snprintf(path, sizeof path, "%s%s", sp_track_prefix(sp->d->id), seed);
		const sp_meta_t *m = title ? NULL : meta_find(sp, path);
		if (m) title = m->title;
		/* TR: a song's radio, named after the song: "Yesterday Radio". */
		if (title && title[0]) snprintf(out, cap, tr("%s Radio"), title);
		else snprintf(out, cap, "%s", tr("Song Radio"));
		return;
	}
	if (!strncmp(l->key, "artist:", 7) && l->n) {
		snprintf(out, cap, "%s", l->items[0].title);
		return;
	}
	const list_t *recent = list_find(sp, "recent");
	for (size_t i = 0; recent && i < recent->n; i++)
		if (strcmp(recent->items[i].id, l->key) == 0) {
			snprintf(out, cap, "%s", recent->items[i].title);
			return;
		}
	bool playlist = strncmp(l->key, "playlist:", 9) == 0, album = strncmp(l->key, "album:", 6) == 0;
	const list_t *r = list_find(sp, playlist ? "playlists" : album ? "albums" : "mixes");
	const char *id = strchr(l->key, ':') + 1; /* is_track_list: all but liked have one */
	for (size_t i = 0; r && i < r->n; i++)
		if (strcmp(r->items[i].id, id) == 0) {
			snprintf(out, cap, "%s", r->items[i].title);
			return;
		}
	if (album && l->n && l->items[0].album[0]) snprintf(out, cap, "%s", l->items[0].album);
	else snprintf(out, cap, "%s", playlist ? tr("Playlist") : sp->d->name);
}

/* Now Playing's title hold, even after the list it played from has gone. */
bool spotify_ui_track_place(const char *path, ui_sp_item_t *out) {
	svc_t *sp = svc_of(path);
	const sp_meta_t *m = sp ? meta_find(sp, path) : NULL;
	if (!m) return false;
	memset(out, 0, sizeof *out);
	if (track_id_valid(sp, m->artist_id, strlen(m->artist_id))) snprintf(out->artist_id, sizeof out->artist_id, "%s", m->artist_id);
	snprintf(out->sub, sizeof out->sub, "%s", m->artist);
	if (track_id_valid(sp, m->album_id, strlen(m->album_id))) snprintf(out->id, sizeof out->id, "%s", m->album_id);
	snprintf(out->title, sizeof out->title, "%s", m->album);
	sp_cover_key(m->cover, out->cover);
	return true;
}

bool spotify_ui_track(const char *key, size_t i, sp_meta_t *out) {
	svc_t *sp = svc_of_key(key, &key);
	list_t *l = list_find(sp, key);
	if (!l || !is_track_list(key) || i >= l->n || !l->items[i].playable) return false;
	meta_from_item(sp, out, &l->items[i], l->cover_id[i]);
	return true;
}

/* Keep the paths in play order and the titles sorted. Repeated songs share one metadata entry. */
static void queue_tracks(svc_t *sp, const sp_meta_t *tracks, size_t n, bool next, const char *title) {
	const char **paths = malloc(n * sizeof *paths);
	sp_meta_t *m = malloc((sp->nmeta + n) * sizeof *m);
	if (!paths || !m) {
		free(paths);
		free(m);
		ui_toast(tr("Out of memory"));
		return;
	}
	for (size_t i = 0; i < n; i++) paths[i] = tracks[i].path;
	sp_meta_t *old = sp->meta;
	size_t had = sp->nmeta;
	if (had) memcpy(m, old, had * sizeof *m);
	memcpy(m + had, tracks, n * sizeof *m);
	qsort(m, had + n, sizeof *m, meta_cmp);
	size_t kept = 0;
	for (size_t i = 0; i < had + n; i++)
		if (!kept || meta_cmp(&m[i], &m[kept - 1])) m[kept++] = m[i];
	sp->meta = m;
	sp->nmeta = kept;
	if (player_ui_actions()->queue_add(paths, n, next, title)) free(old);
	else {
		sp->meta = old;
		sp->nmeta = had;
		free(m);
	}
	free(paths);
}

void spotify_ui_queue(const sp_meta_t *track, bool next) {
	svc_t *sp = svc_of(track->path);
	if (sp) queue_tracks(sp, track, 1, next, track->title);
}

static void queue_loaded(svc_t *sp, list_t *l) {
	if (!l->queue_wait || l->state == UI_SP_LOADING) return;
	l->queue_wait = false;
	if (l->state != UI_SP_READY) {
		l->failed_seen = true; /* the toast shows the failure: the next hold retries */
		queue_load_failed();
		return;
	}
	sp_meta_t *tracks = calloc(l->n ? l->n : 1, sizeof *tracks);
	if (!tracks) {
		ui_toast(tr("Out of memory"));
		return;
	}
	size_t n = 0;
	for (size_t i = 0; i < l->n; i++)
		if (l->items[i].playable) meta_from_item(sp, &tracks[n++], &l->items[i], l->cover_id[i]);
	if (n) {
		char label[128];
		list_label(sp, l, label, sizeof label);
		queue_tracks(sp, tracks, n, l->queue_next, n == 1 ? tracks[0].title : label);
	} else {
		/* TR: An album or playlist has nothing available to queue. */
		ui_toast(tr("No playable songs"));
	}
	free(tracks);
}

void spotify_ui_queue_list(const char *key, bool next) {
	const ui_sp_item_t *items;
	size_t n;
	ui_sp_list_t state = spotify_ui_list(key, &items, &n);
	svc_t *sp = svc_of_key(key, &key);
	list_t *l = list_find(sp, key);
	if (!l || !is_track_list(key) || state == UI_SP_FAILED) {
		queue_load_failed();
		return;
	}
	l->queue_next = next;
	l->queue_wait = true;
	if (state == UI_SP_LOADING) ui_toast(tr("Loading\xe2\x80\xa6"));
	else queue_loaded(sp, l);
}

void spotify_ui_play(const char *key, size_t start, int shuffle, const char *origin) {
	svc_t *sp = svc_of_key(key, &key);
	list_t *l = list_find(sp, key);
	if (!l || l->state != UI_SP_READY || !l->n || !is_track_list(l->key)) return;
	size_t playable = 0, first = 0;
	for (size_t i = 0; i < l->n; i++) {
		if (i == start) first = playable;
		if (l->items[i].playable) playable++;
	}
	if (start >= l->n) first = playable;
	if (first >= playable) return; /* nothing playable from there */
	char **paths = calloc(playable, sizeof *paths);
	sp_meta_t *meta = calloc(playable, sizeof *meta);
	if (!paths || !meta) {
		free(paths);
		free(meta);
		ui_toast(tr("Out of memory"));
		return;
	}
	size_t k = 0;
	for (size_t i = 0; i < l->n && k < playable; i++) {
		if (!l->items[i].playable) continue;
		meta_from_item(sp, &meta[k], &l->items[i], l->cover_id[i]);
		paths[k] = meta[k].path;
		k++;
	}
	/* The queue's tracks are the ones the table keeps (sorted for lookups): swapped in for the play, kept
	 * only if the player took the queue. */
	sp_meta_t *sorted = malloc(playable * sizeof *sorted);
	if (!sorted) {
		free(paths);
		free(meta);
		ui_toast(tr("Out of memory"));
		return;
	}
	memcpy(sorted, meta, playable * sizeof *sorted);
	qsort(sorted, playable, sizeof *sorted, meta_cmp);
	sp_meta_t *old = sp->meta;
	size_t old_n = sp->nmeta;
	sp->meta = sorted;
	sp->nmeta = playable;
	sp->last_use_ms = now_ms();
	char label[128];
	list_label(sp, l, label, sizeof label);
	const ui_actions_t *act = player_ui_actions();
	act->play((const char *const *)paths, playable, first, shuffle, label, origin);
	const char *q0 = act->queue_count() == playable ? act->queue_path(0) : NULL;
	if (q0 && meta_find(sp, q0)) {
		free(old);
	} else { /* refused: the queue that was keeps its titles */
		free(sp->meta);
		sp->meta = old;
		sp->nmeta = old_n;
	}
	free(meta);
	free(paths);
}

/* A COVER for the key is out. */
static bool cover_pending(svc_t *sp, const char *key, size_t *count) {
	bool found = false;
	*count = 0;
	for (size_t i = 0; i < MAX_PENDING; i++)
		if (sp->pend[i].kind == PK_COVER) {
			(*count)++;
			if (strcmp(sp->pend[i].key, key) == 0) found = true;
		}
	return found;
}

void spotify_ui_cover(const char *cover_key) {
	size_t out;
	if (!cover_key || !cover_key[0] || spcovers_have(cover_key) || spcovers_failed(cover_key)) return;
	if (spcovers_busy(cover_key)) return; /* the reply is queued or being made into thumbnails */
	char id[41] = "";
	svc_t *sp = svcs;
	while (sp < svcs + SVC_COUNT && !cover_id(sp, cover_key, id)) sp++;
	if (sp == svcs + SVC_COUNT) return;
	if (sp->clock_hold) return; /* a cover failed on its certificate's dates: none till the clock is set */
	if (sp->app_fd < 0 || !sp->hello_ok || cover_pending(sp, cover_key, &out) || out >= COVERS_IN_FLIGHT) return;
	sp->last_use_ms = now_ms();
	request1(sp, SP_COVER, id, PK_COVER, cover_key); /* asked again at a later bind if it did not arrive */
}

void spotify_clock_changed(void) {
	bool waited = false;
	if (wifi_clock_sets() == 0 && wifi_clock_coming()) return;
	EACH_SERVICE(sp) {
		waited |= sp->clock_hold;
		sp->clock_hold = false;
		for (size_t i = 0; i < MAX_LISTS; i++)
			if (sp->lists[i].key[0] && sp->lists[i].clock_wait) {
				list_clock_retry(sp, &sp->lists[i]);
				waited = true;
			}
	}
	if (waited) notify(); /* the screens ask for their covers (and show the lists) again */
}
