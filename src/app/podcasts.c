/* The podcasts' work (podcasts.h): searches, feeds, imports and downloads as r1net jobs (podnet.c), their answers
 * into user.db and the results, the Wi-Fi rule, the busy flag and the covers. The pure rules are podlogic.c's. */
#include "src/app/podcasts.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "lvgl.h"
#include "src/app/duties.h"
#include "src/app/lastfm.h"
#include "src/app/lsend.h"
#include "src/app/lsrules.h"
#include "src/app/player.h"
#include "src/app/podlogic.h"
#include "src/app/podnet.h"
#include "src/app/radio.h"
#include "src/app/spcovers.h"
#include "src/app/spotify.h"
#include "src/app/update.h"
#include "src/app/wifi.h"
#include "src/core/fsutil.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/core/utf8.h"
#include "src/library/library.h"
#include "src/ui/ui.h"

#define RESULTS_MAX 25
#define EPISODES_MAX 300  /* a feed's newest episodes kept (the rest are not listed) */
#define DOWNLOADS_MAX 64  /* queued or running */
#define JOBS_MAX 128      /* jobs of ours that podnet holds */
#define LISTENERS_MAX 8
#define MADE_MAX 32       /* covers spcovers is making for us */
#define BAD_COVERS_MAX 32 /* covers that could not be made, not fetched again this run */
#define COVER_MAX_BYTES (32u * 1024 * 1024) /* larger is refused (r1net stops at it): a 3000 px PNG may be 20 MB. The file is
                                             * on the card, and spcovers reads a PNG from it as it decodes */
#define CLOCK_WAIT_MS 12000 /* the longest an r1net job waits for the clock on a connect (ntpdate: 10 s at most) */
#define COVER_DEADLINE_S 120 /* a cover's whole fetch (32 MB at 270 KB/s): a trickling server is not waited for longer */
#define COVER_STALL_S 15
#define WIFI_WAIT_MS 20000
#define WIFI_TICK_MS 250
#define WIFI_LINGER_MS 30000
#define SWEEP_MS 8000 /* from the start to the sweep of the last run's files */
#define SEARCH_COVER (-1) /* a cover job's tag: one of the results' (dropped by the next search); else a show's id */
#define APPLE_MAX 64
#define OPML_DIRS 3

typedef enum { FEED_SUBSCRIBE, FEED_REFRESH, FEED_IMPORT, FEED_PREVIEW } feed_why_t;

/* A feed job's answer, kept until its done line: lines before an error are dropped with it. */
typedef struct {
	feed_why_t why;
	int64_t show;              /* refresh: the show checked */
	char feed[1024];
	char name[256];            /* for the toast: the show's title as known before the feed is read */
	bool got_show;
	char title[256], author[256], artwork[1024];
	ud_episode_t *eps;
	size_t n, cap;
	podnet_job_t *job;         /* while it is read */
} feed_t;

typedef struct {
	int64_t id;
	char rel[600];             /* where it goes, relative to the card root */
	uint64_t size;             /* the feed's (0 unknown) */
	uint64_t have, total;
	bool total_checked;        /* the server's size was checked against the floor */
	bool cancelling;           /* the person cancelled it: its .part goes */
	bool dropping;             /* dropped with the work (no Wi-Fi): its .part stays */
	podnet_job_t *job;
} dl_t;

static struct {
	loop_t *loop;
	userdata_t *ud;
	char work_dir[1024];
	podnet_job_t *jobs[JOBS_MAX]; /* ours that podnet holds */
	size_t njobs;
	/* the search */
	podnet_job_t *search;
	pod_result_t results[RESULTS_MAX], pending[RESULTS_MAX];
	size_t nresults, npending;
	bool search_ok; /* the last search was answered */
	unsigned results_version; /* pod_results_version */
	/* subscribes */
	int subscribing;
	/* the preview: its feed read (preview->job while it runs), or that read failed */
	feed_t *preview;
	bool preview_failed;
	char preview_cover[17];
	/* the refresh: the shows' ids, checked in turn (NULL: none runs) */
	int64_t *refresh;
	size_t refresh_n, refresh_at;
	/* the import: the OPML file's feeds, then each read in turn */
	bool importing, import_reading;
	char **import_feeds, **import_names;
	size_t import_n, import_cap, import_at;
	int import_ok, import_failed;
	/* downloads, in the order asked */
	dl_t dl[DOWNLOADS_MAX];
	size_t ndl;
	/* Wi-Fi */
	bool ours;                 /* the podcasts turned Wi-Fi on */
	bool wifi_tried;           /* the work (from idle to idle) has asked for the network */
	bool waiting;              /* for a connection, since wait_t0 */
	uint64_t wait_t0;
	uint64_t clock_t0;         /* connected, waiting for the clock (wifi_clock_setting) since; 0 not */
	lv_timer_t *clock_timer;   /* the end of that wait */
	lv_timer_t *wifi_timer, *linger_timer, *sweep;
	bool busy;                 /* as duties was told */
	/* covers */
	struct made_t {
		char key[17], url[1024];
		int64_t show; /* SEARCH_COVER: a search result's */
	} made[MADE_MAX];             /* being made by spcovers */
	size_t nmade;
	int64_t apple[APPLE_MAX];     /* the shows whose cover was looked for at Apple this run */
	size_t napple;
	char bad[BAD_COVERS_MAX][17];
	size_t nbad, next_bad;
	/* listeners */
	void (*listeners[LISTENERS_MAX])(void);
	size_t nlisteners;
	bool notify_pending;
} pc;

static uint64_t now_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

/* Text copied whole or cut on a character boundary (titles are longer in r1net's lines than in user.db). */
static void copy_text(char *dst, size_t cap, const char *src) {
	utf8_sanitize(src ? src : "", src ? strlen(src) : 0, dst, cap);
}
#define COPY(dst, src) copy_text(dst, sizeof dst, src)

static const char *card_root(void) {
	library_t *l = ui_library();
	return l ? library_root(l) : NULL;
}

/* fmt is English: the log gets it, the screen gets its translation (same arguments). */
static void toast(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void toast(const char *fmt, ...) {
	char text[256], shown[256];
	va_list ap, ap2;
	va_start(ap, fmt);
	va_copy(ap2, ap);
	vsnprintf(text, sizeof text, fmt, ap);
	va_end(ap);
	vsnprintf(shown, sizeof shown, tr(fmt), ap2);
	va_end(ap2);
	printf("podcasts: toast: %s\n", text);
	ui_toast("%s", shown);
}

/* ---- listeners and the busy flag ------------------------------------------------------------------------------ */

static void notify_cb(void *ud) {
	(void)ud;
	pc.notify_pending = false;
	for (size_t i = 0; i < pc.nlisteners; i++) pc.listeners[i]();
}

/* Standby's busy flag: the queue's work (Last.fm's too) or the wait for its connection. */
static void busy_sync(void) {
	bool busy = pc.loop && (!podnet_idle() || pc.waiting);
	if (busy != pc.busy) {
		pc.busy = busy;
		duties_set_podcasts(busy);
	}
}

/* Something changed: standby's busy flag now, the listeners soon (deferred and coalesced). */
static void changed(void) {
	busy_sync();
	if (pc.notify_pending || !pc.nlisteners) return;
	pc.notify_pending = true;
	if (lv_async_call(notify_cb, NULL) != LV_RESULT_OK) pc.notify_pending = false;
}

/* ---- our jobs ------------------------------------------------------------------------------------------------- */

static void jobs_forget(podnet_job_t *j) {
	for (size_t i = 0; i < pc.njobs; i++)
		if (pc.jobs[i] == j) {
			pc.jobs[i] = pc.jobs[--pc.njobs];
			return;
		}
}

/* Hands j to podnet, keeping it in our list until it ends (with the list full, it runs unlisted: nothing but its end
 * can stop it). */
static void add_job(podnet_job_t *j) {
	if (pc.njobs < JOBS_MAX) pc.jobs[pc.njobs++] = j;
	else printf("podcasts: too many jobs: one runs unlisted\n");
	if (pc.linger_timer) { /* work again: Wi-Fi stays */
		lv_timer_delete(pc.linger_timer);
		pc.linger_timer = NULL;
	}
	podnet_add(j);
	changed();
}

/* ---- shows in user.db ----------------------------------------------------------------------------------------- */

/* Whether user.db has a show of feed, subscribed or kept for its downloads; *id (may be NULL) gets its id and
 * *subscribed (may be NULL) whether it is subscribed. */
static bool show_by_feed(const char *feed, int64_t *id, bool *subscribed) {
	if (!pc.ud) return false;
	ud_show_t *v;
	size_t n = userdata_shows(pc.ud, &v);
	bool found = false;
	for (size_t i = 0; i < n && !found; i++)
		if (strcmp(v[i].feed, feed) == 0) {
			found = true;
			if (id) *id = v[i].id;
			if (subscribed) *subscribed = v[i].subscribed;
		}
	free(v);
	return found;
}

/* Whether a show subscribed follows feed (one kept for its downloads alone does not). */
static bool followed(const char *feed) {
	bool on;
	return show_by_feed(feed, NULL, &on) && on;
}

static pod_result_t *result_by_feed(const char *feed) {
	for (size_t i = 0; i < pc.nresults; i++)
		if (strcmp(pc.results[i].feed, feed) == 0) return &pc.results[i];
	return NULL;
}

/* The results' ticks, after a show came, went or was unsubscribed. */
static void results_followed(void) {
	if (!pc.ud) return;
	pc.results_version++;
	ud_show_t *v;
	size_t n = userdata_shows(pc.ud, &v);
	for (size_t r = 0; r < pc.nresults; r++) {
		pc.results[r].followed = false;
		for (size_t i = 0; i < n; i++)
			if (v[i].subscribed && strcmp(v[i].feed, pc.results[r].feed) == 0) pc.results[r].followed = true;
	}
	free(v);
}

/* ---- covers ------------------------------------------------------------------------------------------------------ */

/* A show's cover is its feed's artwork when that can be made into thumbnails; else (too large, not an image: kept as
 * shows.cover_failed, never fetched again until the feed's artwork address changes) Apple's 100 px artwork of the
 * show, found by a search for its title whose result has the show's feed. A cover that works is never replaced by
 * one that does not: a show's key changes only once the new thumbnails are there. */

static bool cover_bad(const char *key) {
	for (size_t i = 0; i < pc.nbad; i++)
		if (strcmp(pc.bad[i], key) == 0) return true;
	return false;
}

/* A show's cover is there now (key made): it becomes the show's, unless the show has its feed's own already. */
static void cover_ok(int64_t show, const char *key) {
	ud_show_t s;
	if (show <= 0 || !userdata_show_get(pc.ud, show, &s) || strcmp(s.cover_key, key) == 0) return;
	char own[17];
	pod_cover_key(s.cover_url, own);
	if (strcmp(s.cover_key, own) == 0 && strcmp(key, own) != 0 && spcovers_have(own)) return;
	COPY(s.cover_key, key);
	if (userdata_show_put(pc.ud, &s) >= 0) printf("podcasts: %s: cover %s\n", s.title, key);
	changed();
}

static void apple_end(podnet_job_t *j, podnet_end_t end, const pod_line_t *last);

static void apple_line(podnet_job_t *j, const pod_line_t *l) {
	pod_result_t *want = j->ud; /* feed: the show's; artwork: the match's */
	if (l->kind == POD_LINE_RESULT && !want->artwork[0] && strcmp(l->feed, want->feed) == 0)
		COPY(want->artwork, l->artwork);
}

/* The show has no cover that can be made: Apple's, once a run. */
static void cover_from_apple(const ud_show_t *s) {
	for (size_t i = 0; i < pc.napple; i++)
		if (pc.apple[i] == s->id) return;
	if (pc.napple == APPLE_MAX || !s->title[0]) return;
	pod_result_t *want = calloc(1, sizeof *want);
	podnet_job_t *j = want ? podnet_job(PODNET_SEARCH, PODNET_COVER, s->title, NULL) : NULL;
	if (!j) {
		free(want);
		return;
	}
	pc.apple[pc.napple++] = s->id;
	COPY(want->feed, s->feed);
	j->ud = want;
	j->tag = s->id;
	j->on_line = apple_line;
	j->on_end = apple_end;
	printf("podcasts: %s: its artwork cannot be made: Apple's is looked for\n", s->title);
	add_job(j);
}

static void cover_fetch(const char *url, int64_t show);

static void apple_end(podnet_job_t *j, podnet_end_t end, const pod_line_t *last) {
	(void)last;
	jobs_forget(j);
	pod_result_t *want = j->ud;
	if (end == PODNET_DONE && want->artwork[0]) cover_fetch(want->artwork, j->tag);
	else if (end == PODNET_DONE) printf("podcasts: Apple has no artwork for show %lld\n", (long long)j->tag);
	free(want);
	changed();
}

/* url's cover cannot be made: not fetched again this run; for a show, its feed's artwork is marked so in user.db and
 * Apple's is looked for when the show has no cover that works. */
static void cover_unmakeable(int64_t show, const char *url, const char *key) {
	if (!cover_bad(key)) {
		snprintf(pc.bad[pc.next_bad], 17, "%s", key);
		pc.next_bad = (pc.next_bad + 1) % BAD_COVERS_MAX;
		if (pc.nbad < BAD_COVERS_MAX) pc.nbad++;
	}
	ud_show_t s;
	if (show <= 0 || !userdata_show_get(pc.ud, show, &s)) return;
	if (strcmp(url, s.cover_url) == 0 && strcmp(s.cover_failed, url) != 0) {
		COPY(s.cover_failed, url);
		userdata_show_put(pc.ud, &s);
	}
	if (!spcovers_have(s.cover_key) && !spcovers_busy(s.cover_key)) cover_from_apple(&s);
}

static void cover_end(podnet_job_t *j, podnet_end_t end, const pod_line_t *last) {
	jobs_forget(j);
	char key[17], part[1110];
	pod_cover_key(j->arg, key);
	if (end == PODNET_DONE) {
		struct stat st = {0};
		if (stat(j->path, &st) != 0 || st.st_size <= 0 || (uint64_t)st.st_size > COVER_MAX_BYTES) {
			printf("podcasts: cover %s: %s\n", key, st.st_size > 0 ? "too large" : "cannot read");
			cover_unmakeable(j->tag, j->arg, key);
		} else if (spcovers_want_file(key, j->path) && pc.nmade < MADE_MAX) { /* pod_covers_made learns how it went */
			snprintf(pc.made[pc.nmade].key, 17, "%s", key);
			COPY(pc.made[pc.nmade].url, j->arg);
			pc.made[pc.nmade++].show = j->tag;
		}
	} else if (end == PODNET_FAILED && last && pod_cover_gone(last->error)) {
		cover_unmakeable(j->tag, j->arg, key); /* not there: as good as not an image */
	} else if (end == PODNET_FAILED) {
		spcovers_fail(key); /* the network, a timeout, a rate limit: not asked for again for a minute */
	}
	unlink(j->path);
	snprintf(part, sizeof part, "%s.part", j->path);
	unlink(part);
	changed();
}

/* Fetches url's cover for show (SEARCH_COVER: a search result's) unless it is there (then it is the show's at once),
 * being made, fetched already, or failed lately. */
static void cover_fetch(const char *url, int64_t show) {
	char key[17], path[1100];
	pod_cover_key(url, key);
	if (!key[0] || !pc.work_dir[0]) return;
	if (spcovers_have(key)) {
		cover_ok(show, key);
		return;
	}
	if (spcovers_busy(key) || spcovers_failed(key) || cover_bad(key)) return;
	for (size_t i = 0; i < pc.njobs; i++)
		if (pc.jobs[i]->kind == PODNET_GET && pc.jobs[i]->order == PODNET_COVER && strcmp(pc.jobs[i]->arg, url) == 0) {
			if (show > 0) pc.jobs[i]->tag = show; /* a show's now: the next search leaves it */
			return;
		}
	snprintf(path, sizeof path, "%s/podcover-%s", pc.work_dir, key);
	podnet_job_t *j = podnet_job(PODNET_GET, PODNET_COVER, url, path);
	if (!j) return;
	j->tag = show;
	j->max_bytes = COVER_MAX_BYTES;
	j->deadline_s = COVER_DEADLINE_S;
	j->stall_s = COVER_STALL_S;
	j->on_end = cover_end;
	add_job(j);
}

/* Whether a cover job (a fetch, or Apple's search) for show is queued or runs. */
static bool cover_queued_for(int64_t show) {
	for (size_t i = 0; i < pc.njobs; i++)
		if (pc.jobs[i]->order == PODNET_COVER && pc.jobs[i]->tag == show) return true;
	for (size_t i = 0; i < pc.nmade; i++)
		if (pc.made[i].show == show) return true;
	return false;
}

/* The show's cover after its feed was read (artwork: the feed's address now, "" none). */
static void show_cover(int64_t id, const char *artwork) {
	ud_show_t s;
	if (!userdata_show_get(pc.ud, id, &s)) return;
	if (artwork[0] && strcmp(artwork, s.cover_url) != 0) { /* a new address: tried again */
		COPY(s.cover_url, artwork);
		userdata_show_put(pc.ud, &s);
	}
	char own[17];
	pod_cover_key(s.cover_url, own);
	bool works = s.cover_key[0] && (spcovers_have(s.cover_key) || spcovers_busy(s.cover_key));
	if (s.cover_url[0] && strcmp(s.cover_url, s.cover_failed) != 0) {
		if (strcmp(own, s.cover_key) != 0 || !works) cover_fetch(s.cover_url, id);
	} else if (!works && !cover_queued_for(id)) {
		cover_from_apple(&s);
	}
}

void pod_covers_made(void) {
	size_t kept = 0, n = pc.nmade;
	pc.nmade = 0;
	static struct made_t done[MADE_MAX]; /* 33 KB: off the stack */
	size_t ndone = 0;
	for (size_t i = 0; i < n; i++) {
		if (spcovers_busy(pc.made[i].key)) pc.made[kept++] = pc.made[i];
		else done[ndone++] = pc.made[i];
	}
	pc.nmade = kept;
	for (size_t i = 0; i < ndone; i++) {
		if (spcovers_have(done[i].key)) {
			cover_ok(done[i].show, done[i].key);
		} else if (spcovers_unmakeable(done[i].key)) {
			printf("podcasts: cover %s could not be made\n", done[i].key);
			cover_unmakeable(done[i].show, done[i].url, done[i].key);
		} else {
			printf("podcasts: cover %s not made this time\n", done[i].key); /* the card, the memory: tried again later */
		}
	}
	if (ndone) {
		pc.results_version++; /* a result's cover may be one of them */
		changed();
	}
}

/* ---- feeds ---------------------------------------------------------------------------------------------------- */

static void feed_free(feed_t *f) {
	if (!f) return;
	free(f->eps);
	free(f);
}

/* An episode line into f: the newest EPISODES_MAX are kept. */
static void feed_episode(feed_t *f, const pod_line_t *l) {
	ud_episode_t *e;
	if (f->n < EPISODES_MAX) {
		if (f->n == f->cap) {
			size_t cap = f->cap ? f->cap * 2 : 16;
			if (cap > EPISODES_MAX) cap = EPISODES_MAX;
			ud_episode_t *v = realloc(f->eps, cap * sizeof *v);
			if (!v) return;
			f->eps = v;
			f->cap = cap;
		}
		e = &f->eps[f->n++];
	} else {
		size_t oldest = 0;
		for (size_t i = 1; i < f->n; i++)
			if (f->eps[i].published < f->eps[oldest].published) oldest = i;
		if (l->published <= f->eps[oldest].published) return;
		e = &f->eps[oldest];
	}
	memset(e, 0, sizeof *e);
	COPY(e->guid, l->guid);
	COPY(e->title, l->title);
	COPY(e->url, l->url);
	e->published = l->published;
	e->duration_ms = l->duration_ms;
	e->size = l->size;
}

static void feed_line(podnet_job_t *j, const pod_line_t *l) {
	feed_t *f = j->ud;
	if (l->kind == POD_LINE_SHOW) {
		f->got_show = true;
		COPY(f->title, l->title);
		COPY(f->author, l->author);
		COPY(f->artwork, l->artwork);
	} else if (l->kind == POD_LINE_EP) {
		feed_episode(f, l);
	}
}

/* A show kept for its downloads, subscribed again from its feed read: its title and author the feed's, the episodes
 * merged in as a subscribe's (none "new"; the downloaded ones keep their places and state). Its id, -1 when user.db
 * refused it (it is then kept for its downloads as before). */
static int64_t show_again(int64_t id, const feed_t *f) {
	ud_show_t s;
	if (!userdata_show_get(pc.ud, id, &s)) return -1;
	if (f->title[0]) COPY(s.title, f->title);
	if (f->author[0]) COPY(s.author, f->author);
	if (userdata_show_put(pc.ud, &s) < 0 || !userdata_show_subscribe(pc.ud, id) ||
		!userdata_episodes_merge(pc.ud, id, f->eps, f->n, (int64_t)time(NULL), true)) {
		printf("podcasts: %s: user.db refused the show\n", f->feed);
		userdata_show_unsubscribe(pc.ud, id, NULL);
		return -1;
	}
	printf("podcasts: subscribed to %s again (%zu episodes)\n", s.title, f->n);
	show_cover(id, f->artwork);
	results_followed();
	return id;
}

/* A new show from a feed that was read: added with its episodes (none "new"), its cover fetched; one kept for its
 * downloads is subscribed again. Its id, -1 when user.db refused it. */
static int64_t show_add(const feed_t *f) {
	int64_t id;
	bool subscribed;
	if (show_by_feed(f->feed, &id, &subscribed)) /* added meanwhile (an import and a search, say), or kept */
		return subscribed ? id : show_again(id, f);
	ud_show_t s;
	memset(&s, 0, sizeof s);
	COPY(s.feed, f->feed);
	COPY(s.title, f->title[0] ? f->title : f->name);
	COPY(s.author, f->author);
	COPY(s.cover_url, f->artwork);
	/* The search's cover first (a small one, there already or on its way), until the feed's own is made. */
	const pod_result_t *r = result_by_feed(f->feed);
	if (r) COPY(s.cover_key, r->cover_key);
	int64_t now = (int64_t)time(NULL);
	s.added = now;
	id = userdata_show_put(pc.ud, &s);
	if (id < 0 || !userdata_episodes_merge(pc.ud, id, f->eps, f->n, now, true)) {
		printf("podcasts: %s: user.db refused the show\n", f->feed);
		if (id >= 0) userdata_show_delete(pc.ud, id);
		return -1;
	}
	printf("podcasts: subscribed to %s (%zu episodes)\n", s.title, f->n);
	if (r && r->artwork[0]) cover_fetch(r->artwork, id); /* the show's now */
	show_cover(id, f->artwork);
	results_followed();
	return id;
}

static void feed_end(podnet_job_t *j, podnet_end_t end, const pod_line_t *last);

static bool feed_start(feed_t *f) {
	podnet_job_t *j = podnet_job(PODNET_FEED, PODNET_FIRST, f->feed, NULL);
	if (!j) {
		feed_free(f);
		return false;
	}
	j->ud = f;
	j->tag = f->show;
	j->on_line = feed_line;
	j->on_end = feed_end;
	f->job = j;
	add_job(j);
	return true;
}

static void refresh_next(void);
static void import_next(void);

static void refresh_feed_end(feed_t *f, podnet_end_t end) {
	if (end == PODNET_DONE) {
		ud_show_t s;
		if (userdata_show_get(pc.ud, f->show, &s)) {
			if (f->title[0]) COPY(s.title, f->title);
			if (f->author[0]) COPY(s.author, f->author);
			int64_t now = (int64_t)time(NULL);
			if (userdata_show_put(pc.ud, &s) < 0 || !userdata_episodes_merge(pc.ud, f->show, f->eps, f->n, now, false))
				printf("podcasts: %s: user.db refused the check\n", s.title);
			else
				printf("podcasts: checked %s (%zu episodes)\n", s.title, f->n);
			show_cover(f->show, f->artwork);
		}
	} else if (end == PODNET_FAILED) {
		/* TR: %s is a podcast's title; its feed could not be read: "Serial: couldn't check". */
		toast(TR_MARK("%s: couldn't check"), f->name);
	}
	if (end != PODNET_STOPPED) refresh_next();
}

static int newest_episode_first(const void *a, const void *b) {
	const ud_episode_t *x = a, *y = b;
	return x->published < y->published ? 1 : x->published > y->published ? -1 : 0;
}

/* The preview's read ended: kept, read or failed, until it is dropped. */
static void preview_feed_end(feed_t *f, podnet_end_t end) {
	if (end == PODNET_DONE) {
		qsort(f->eps, f->n, sizeof *f->eps, newest_episode_first);
		printf("podcasts: previewing %s (%zu episodes)\n", f->title[0] ? f->title : f->name, f->n);
		return;
	}
	if (end == PODNET_FAILED) toast(TR_MARK("%s: couldn't check"), f->name);
	pc.preview_failed = true;
	f->n = 0;
}

static void feed_end(podnet_job_t *j, podnet_end_t end, const pod_line_t *last) {
	(void)last;
	jobs_forget(j);
	feed_t *f = j->ud;
	f->job = NULL;
	if (f == pc.preview) {
		preview_feed_end(f, end);
		changed();
		return;
	}
	switch (f->why) {
	case FEED_SUBSCRIBE:
		pc.subscribing--;
		if (end == PODNET_DONE && show_add(f) >= 0) toast(TR_MARK("Subscribed"));
		else if (end == PODNET_DONE || end == PODNET_FAILED) toast(TR_MARK("%s: couldn't check"), f->name);
		break;
	case FEED_REFRESH: refresh_feed_end(f, end); break;
	case FEED_IMPORT:
		if (end == PODNET_DONE && show_add(f) >= 0) pc.import_ok++;
		else if (end == PODNET_DONE || end == PODNET_FAILED) pc.import_failed++;
		if (end != PODNET_STOPPED) import_next();
		break;
	case FEED_PREVIEW: break; /* dropped while read */
	}
	feed_free(f);
	changed();
}

static feed_t *feed_new(feed_why_t why, const char *feed, const char *name) {
	feed_t *f = calloc(1, sizeof *f);
	if (!f) return NULL;
	f->why = why;
	COPY(f->feed, feed);
	COPY(f->name, name && *name ? name : feed);
	return f;
}

/* ---- search ------------------------------------------------------------------------------------------------------ */

static void search_line(podnet_job_t *j, const pod_line_t *l) {
	if (j != pc.search) return;
	if (l->kind != POD_LINE_RESULT || pc.npending == RESULTS_MAX) return;
	pod_result_t *r = &pc.pending[pc.npending++];
	memset(r, 0, sizeof *r);
	COPY(r->title, l->title);
	COPY(r->author, l->author);
	COPY(r->artwork, l->artwork);
	COPY(r->feed, l->feed);
	pod_cover_key(r->artwork, r->cover_key);
}

static void search_end(podnet_job_t *j, podnet_end_t end, const pod_line_t *last) {
	jobs_forget(j);
	if (j != pc.search) return; /* one a newer search replaced */
	pc.search = NULL;
	if (end == PODNET_DONE) {
		memcpy(pc.results, pc.pending, pc.npending * sizeof *pc.results);
		pc.nresults = pc.npending;
		pc.search_ok = true;
		pc.results_version++;
		results_followed();
		printf("podcasts: %zu shows found\n", pc.nresults);
		for (size_t i = 0; i < pc.nresults; i++) cover_fetch(pc.results[i].artwork, SEARCH_COVER);
	} else if (end == PODNET_FAILED) {
		printf("podcasts: search failed: %s\n", last ? last->error : "?");
		toast(TR_MARK("Search failed"));
	}
	pc.npending = 0;
	changed();
}

void pod_search(const char *words) {
	if (!pc.ud || !words) return;
	podnet_job_t *old[JOBS_MAX];
	size_t n = 0;
	for (size_t i = 0; i < pc.njobs; i++) /* the search before and its covers still to come */
		if (pc.jobs[i] == pc.search || (pc.jobs[i]->order == PODNET_COVER && pc.jobs[i]->tag == SEARCH_COVER))
			old[n++] = pc.jobs[i];
	for (size_t i = 0; i < n; i++) podnet_cancel(old[i]);
	pc.search = NULL;
	pc.search_ok = false;
	pc.nresults = pc.npending = 0;
	pc.results_version++;
	podnet_job_t *j = podnet_job(PODNET_SEARCH, PODNET_FIRST, words, NULL);
	if (!j) return;
	j->on_line = search_line;
	j->on_end = search_end;
	pc.search = j;
	printf("podcasts: searching for %s\n", words);
	add_job(j);
	changed();
}

bool pod_search_ok(void) {
	return pc.search_ok;
}

unsigned pod_results_version(void) {
	return pc.results_version;
}

size_t pod_results(const pod_result_t **out) {
	if (out) *out = pc.results;
	return pc.nresults;
}

/* ---- subscribe, refresh, import ------------------------------------------------------------------------------ */

/* Whether a feed job for feed, to follow it or to check it, is queued or runs (not a preview's). */
static bool feed_queued(const char *feed) {
	for (size_t i = 0; i < pc.njobs; i++)
		if (pc.jobs[i]->kind == PODNET_FEED && strcmp(pc.jobs[i]->arg, feed) == 0 &&
			((const feed_t *)pc.jobs[i]->ud)->why != FEED_PREVIEW)
			return true;
	return false;
}

bool pod_subscribing(const char *feed) {
	return feed && feed_queued(feed);
}

bool pod_show_of(const char *feed, int64_t *id) {
	return feed && show_by_feed(feed, id, NULL);
}

void pod_subscribe(const char *feed) {
	if (!pc.ud || !feed || !*feed) return;
	if (followed(feed) || feed_queued(feed)) {
		printf("podcasts: %s is followed already\n", feed);
		return;
	}
	feed_t *p = pc.preview && strcmp(pc.preview->feed, feed) == 0 ? pc.preview : NULL;
	if (p && p->job) { /* its preview's read goes on as the subscribe's */
		pc.preview = NULL;
		p->why = FEED_SUBSCRIBE;
		pc.subscribing++;
		changed();
		return;
	}
	if (p && !pc.preview_failed) { /* its preview read it: added from that */
		pc.preview = NULL;
		if (show_add(p) >= 0) toast(TR_MARK("Subscribed"));
		else toast(TR_MARK("%s: couldn't check"), p->name);
		feed_free(p);
		changed();
		return;
	}
	if (p) pod_preview_drop(); /* it failed: read again */
	const pod_result_t *r = result_by_feed(feed);
	ud_show_t kept; /* a show kept for its downloads: its title for the toasts */
	int64_t id;
	bool had = !r && show_by_feed(feed, &id, NULL) && userdata_show_get(pc.ud, id, &kept);
	feed_t *f = feed_new(FEED_SUBSCRIBE, feed, r ? r->title : had ? kept.title : NULL);
	if (!f) return;
	pc.subscribing++;
	if (!feed_start(f)) pc.subscribing--;
}

void pod_preview(const char *feed) {
	if (!pc.ud || !feed || !*feed) return;
	if (pc.preview && strcmp(pc.preview->feed, feed) == 0 && !pc.preview_failed) return; /* read, or being read */
	pod_preview_drop();
	if (show_by_feed(feed, NULL, NULL) || feed_queued(feed)) return; /* (one kept for its downloads has its page) */
	const pod_result_t *r = result_by_feed(feed);
	feed_t *f = feed_new(FEED_PREVIEW, feed, r ? r->title : NULL);
	if (!f) return;
	if (r) COPY(f->author, r->author); /* until the feed's own comes */
	snprintf(pc.preview_cover, sizeof pc.preview_cover, "%s", r ? r->cover_key : "");
	pc.preview = f;
	pc.preview_failed = false;
	printf("podcasts: reading %s for its preview\n", feed);
	if (!feed_start(f)) pc.preview = NULL; /* (freed) */
}

pod_preview_state_t pod_preview_get(const char *feed, pod_preview_t *out) {
	const feed_t *f = pc.preview;
	if (!f || !feed || strcmp(f->feed, feed) != 0) return POD_PREVIEW_NONE;
	pod_preview_state_t st = f->job ? POD_PREVIEW_LOADING : pc.preview_failed ? POD_PREVIEW_FAILED : POD_PREVIEW_READY;
	if (out) {
		COPY(out->title, f->title[0] ? f->title : f->name);
		COPY(out->author, f->author);
		snprintf(out->cover_key, sizeof out->cover_key, "%s", pc.preview_cover);
		out->eps = st == POD_PREVIEW_READY ? f->eps : NULL;
		out->n = st == POD_PREVIEW_READY ? f->n : 0;
	}
	return st;
}

void pod_preview_drop(void) {
	feed_t *f = pc.preview;
	if (!f) return;
	pc.preview = NULL;
	pc.preview_failed = false;
	if (f->job) podnet_cancel(f->job); /* feed_end frees it */
	else feed_free(f);
	changed();
}

static void refresh_next(void) {
	while (pc.refresh && pc.refresh_at < pc.refresh_n) {
		ud_show_t s;
		int64_t id = pc.refresh[pc.refresh_at++];
		if (!userdata_show_get(pc.ud, id, &s) || !s.subscribed) continue; /* unsubscribed meanwhile */
		feed_t *f = feed_new(FEED_REFRESH, s.feed, s.title);
		if (!f) continue;
		f->show = id;
		if (feed_start(f)) return;
	}
	if (pc.refresh) printf("podcasts: every show checked\n");
	free(pc.refresh);
	pc.refresh = NULL;
	pc.refresh_n = pc.refresh_at = 0;
	changed();
}

void pod_refresh(void) {
	if (!pc.ud || pc.refresh) return;
	ud_show_t *v;
	size_t n = userdata_shows(pc.ud, &v), k = 0;
	pc.refresh = n ? malloc(n * sizeof *pc.refresh) : NULL;
	for (size_t i = 0; pc.refresh && i < n; i++) /* those kept for their downloads alone are not checked */
		if (v[i].subscribed) pc.refresh[k++] = v[i].id;
	free(v);
	if (!k) {
		free(pc.refresh);
		pc.refresh = NULL;
		return;
	}
	pc.refresh_n = k;
	pc.refresh_at = 0;
	printf("podcasts: checking %zu shows\n", k);
	refresh_next();
}

static void import_clear(void) {
	for (size_t i = 0; i < pc.import_n; i++) {
		free(pc.import_feeds[i]);
		free(pc.import_names[i]);
	}
	free(pc.import_feeds);
	free(pc.import_names);
	pc.import_feeds = pc.import_names = NULL;
	pc.import_n = pc.import_cap = pc.import_at = 0;
	pc.importing = pc.import_reading = false;
}

/* The import's result as the log says it (English; the screen's text is translated). */
static void log_import(int ok, int failed) {
	printf("podcasts: toast: Subscribed to %d %s", ok, ok == 1 ? "show" : "shows");
	if (failed > 0) printf(", %d failed", failed);
	printf("\n");
}

static void import_next(void) {
	while (pc.importing && pc.import_at < pc.import_n) {
		size_t i = pc.import_at++;
		if (followed(pc.import_feeds[i])) continue; /* followed meanwhile */
		feed_t *f = feed_new(FEED_IMPORT, pc.import_feeds[i], pc.import_names[i]);
		if (f && feed_start(f)) return;
		pc.import_failed++;
	}
	if (!pc.importing) return;
	char text[96];
	pod_import_text(pc.import_ok, pc.import_failed, text, sizeof text);
	log_import(pc.import_ok, pc.import_failed);
	ui_toast("%s", text);
	import_clear();
	changed();
}

static void opml_line(podnet_job_t *j, const pod_line_t *l) {
	(void)j;
	if (l->kind != POD_LINE_RESULT || !l->feed[0]) return;
	for (size_t i = 0; i < pc.import_n; i++)
		if (strcmp(pc.import_feeds[i], l->feed) == 0) return;
	if (pc.import_n == pc.import_cap) {
		size_t cap = pc.import_cap ? pc.import_cap * 2 : 32;
		char **f = realloc(pc.import_feeds, cap * sizeof *f);
		if (f) pc.import_feeds = f;
		char **t = realloc(pc.import_names, cap * sizeof *t);
		if (t) pc.import_names = t;
		if (!f || !t) return;
		pc.import_cap = cap;
	}
	char *feed = strdup(l->feed), *name = strdup(l->title);
	if (!feed || !name) {
		free(feed);
		free(name);
		return;
	}
	pc.import_feeds[pc.import_n] = feed;
	pc.import_names[pc.import_n++] = name;
}

static void opml_end(podnet_job_t *j, podnet_end_t end, const pod_line_t *last) {
	jobs_forget(j);
	pc.import_reading = false;
	if (end != PODNET_DONE) {
		if (end == PODNET_FAILED) {
			printf("podcasts: the OPML file could not be read: %s\n", last ? last->error : "?");
			char text[96];
			pod_import_text(0, 0, text, sizeof text);
			log_import(0, 0);
			ui_toast("%s", text);
		}
		import_clear();
		changed();
		return;
	}
	/* Those followed already are left out of the count (one kept for its downloads is subscribed again). */
	size_t kept = 0;
	for (size_t i = 0; i < pc.import_n; i++) {
		if (followed(pc.import_feeds[i])) {
			free(pc.import_feeds[i]);
			free(pc.import_names[i]);
			continue;
		}
		pc.import_feeds[kept] = pc.import_feeds[i];
		pc.import_names[kept++] = pc.import_names[i];
	}
	pc.import_n = kept;
	printf("podcasts: importing %zu shows\n", kept);
	import_next();
	changed();
}

void pod_import(const char *opml_path) {
	if (!pc.ud || !opml_path || pc.importing) return;
	podnet_job_t *j = podnet_job(PODNET_OPML, PODNET_FIRST, opml_path, NULL);
	if (!j) return;
	import_clear();
	pc.importing = pc.import_reading = true;
	pc.import_ok = pc.import_failed = 0;
	j->on_line = opml_line;
	j->on_end = opml_end;
	add_job(j);
}

/* ---- downloads ---------------------------------------------------------------------------------------------- */

static uint64_t free_bytes(const char *root) {
#if !defined(R1_TARGET)
	const char *e = getenv("R1_POD_FREE_BYTES");
	if (e && *e) return strtoull(e, NULL, 10);
#endif
	struct statvfs v;
	return statvfs(root, &v) == 0 ? (uint64_t)v.f_bavail * v.f_frsize : 0;
}

static dl_t *dl_find(int64_t id) {
	for (size_t i = 0; i < pc.ndl; i++)
		if (pc.dl[i].id == id) return &pc.dl[i];
	return NULL;
}

static dl_t *dl_of(const podnet_job_t *j) {
	for (size_t i = 0; i < pc.ndl; i++)
		if (pc.dl[i].job == j) return &pc.dl[i];
	return NULL;
}

static void dl_remove(dl_t *d) {
	size_t i = (size_t)(d - pc.dl);
	memmove(&pc.dl[i], &pc.dl[i + 1], (pc.ndl - i - 1) * sizeof *pc.dl);
	pc.ndl--;
}

/* Whether dir (absolute) holds name or name.part, ignoring case as exFAT does. */
static bool in_folder(const char *dir, const char *name) {
	DIR *d = opendir(dir);
	struct dirent *de;
	size_t n = strlen(name);
	bool found = false;
	while (d && !found && (de = readdir(d)))
		found = strcasecmp(de->d_name, name) == 0 ||
				(strlen(de->d_name) == n + 5 && strncasecmp(de->d_name, name, n) == 0 &&
				 strcasecmp(de->d_name + n, ".part") == 0);
	if (d) closedir(d);
	return found;
}

static int64_t naming; /* the episode name_taken names a file for */

/* For pod_file_name: the name is taken by a file or a .part on the card, by another episode's file or download (in
 * user.db), or by another queued download; case is ignored throughout, as exFAT ignores it. */
static bool name_taken(const char *rel) {
	const char *root = card_root();
	char dir[1700];
	const char *slash = strrchr(rel, '/');
	if (root && slash && snprintf(dir, sizeof dir, "%s/%.*s", root, (int)(slash - rel), rel) < (int)sizeof dir &&
		in_folder(dir, slash + 1))
		return true;
	if (userdata_path_taken(pc.ud, rel, naming)) return true;
	for (size_t i = 0; i < pc.ndl; i++)
		if (strcasecmp(pc.dl[i].rel, rel) == 0) return true;
	return false;
}

/* Removes a download's .part, and its file when user.db does not have it (r1net may have renamed it as it was
 * killed). */
static void dl_remove_files(const dl_t *d) {
	const char *root = card_root();
	char path[1700];
	if (!root) return;
	snprintf(path, sizeof path, "%s/%s.part", root, d->rel);
	unlink(path);
	ud_episode_t e;
	if (userdata_episode_get(pc.ud, d->id, &e) && strcmp(e.file, d->rel) == 0) return;
	snprintf(path, sizeof path, "%s/%s", root, d->rel);
	unlink(path);
}

static void dl_line(podnet_job_t *j, const pod_line_t *l) {
	dl_t *d = dl_of(j);
	if (!d || l->kind != POD_LINE_PROGRESS) return;
	d->have = l->have;
	if (l->total) d->total = l->total;
	if (!d->total_checked && l->total) { /* the server's size: the floor again */
		d->total_checked = true;
		const char *root = card_root();
		if (root && l->total > l->have && !pod_space_ok(free_bytes(root), l->total - l->have)) {
			toast(TR_MARK("Not enough space on the card"));
			d->cancelling = true;
			dl_remove_files(d);
			podnet_cancel(j);
			return;
		}
	}
	changed();
}

static void dl_end(podnet_job_t *j, podnet_end_t end, const pod_line_t *last) {
	jobs_forget(j);
	dl_t *d = dl_of(j);
	if (!d) return;
	if (end == PODNET_DONE) {
		if (userdata_episode_set_file(pc.ud, d->id, d->rel)) printf("podcasts: downloaded %s\n", d->rel);
		else printf("podcasts: %s: user.db refused the file\n", d->rel);
	} else if (end == PODNET_FAILED) {
		printf("podcasts: download of %s failed: %s\n", d->rel, last ? last->error : "?");
		/* too-big: it would have eaten into the floor (r1net removed the part) */
		toast(last && strcmp(last->error, "too-big") == 0 ? TR_MARK("Not enough space on the card") : TR_MARK("Download failed"));
	} else if (end == PODNET_CANCELLED && !d->dropping) {
		dl_remove_files(d);
		userdata_episode_set_partial(pc.ud, d->id, "");
		printf("podcasts: download of %s cancelled\n", d->rel);
	}
	dl_remove(d);
	changed();
}

bool pod_download(int64_t episode) {
	const char *root = card_root();
	ud_episode_t e;
	ud_show_t s;
	if (!pc.ud || !root || !userdata_episode_get(pc.ud, episode, &e) || !userdata_show_get(pc.ud, e.show, &s) ||
		!s.subscribed)
		return false;
	if (e.file[0] || !e.url[0] || dl_find(episode) || pc.ndl == DOWNLOADS_MAX) return false;
	if (!pod_space_ok(free_bytes(root), e.size)) {
		toast(TR_MARK("Not enough space on the card"));
		return false;
	}
	dl_t *d = &pc.dl[pc.ndl];
	memset(d, 0, sizeof *d);
	if (e.partial[0]) { /* begun before: its .part is resumed where it is */
		COPY(d->rel, e.partial);
	} else {
		naming = episode;
		if (!pod_file_name(d->rel, sizeof d->rel, s.title, e.published, e.title, e.url, name_taken) ||
			!userdata_episode_set_partial(pc.ud, episode, d->rel)) {
			printf("podcasts: no file name for episode %lld\n", (long long)episode);
			return false;
		}
	}
	char abs[1100], dir[1100];
	if (snprintf(abs, sizeof abs, "%s/%s", root, d->rel) >= (int)sizeof abs) return false;
	snprintf(dir, sizeof dir, "%s", abs);
	*strrchr(dir, '/') = '\0';
	if (!fs_make_dirs(dir)) {
		printf("podcasts: cannot make %s\n", dir);
		toast(TR_MARK("Download failed"));
		return false;
	}
	podnet_job_t *j = podnet_job(PODNET_GET, PODNET_LAST, e.url, abs);
	if (!j) return false;
	d->id = episode;
	d->size = d->total = e.size;
	d->job = j;
	j->tag = episode;
	j->on_line = dl_line;
	j->on_end = dl_end;
	pc.ndl++;
	printf("podcasts: downloading %s\n", d->rel);
	add_job(j);
	return true;
}

void pod_cancel(int64_t episode) {
	dl_t *d = dl_find(episode);
	if (!d || d->cancelling) return;
	d->cancelling = true;
	dl_remove_files(d); /* now, and again once r1net is gone */
	podnet_cancel(d->job);
	changed();
}

bool pod_downloading(int64_t episode, uint64_t *have, uint64_t *total) {
	const dl_t *d = dl_find(episode);
	bool on = d && !d->cancelling && !d->dropping;
	if (have) *have = on ? d->have : 0;
	if (total) *total = on ? d->total : 0;
	return on;
}

/* Removes the folder of rel's file when nothing is left in it. */
static void remove_empty_folder(const char *root, const char *rel) {
	char dir[1700];
	snprintf(dir, sizeof dir, "%s/%s", root, rel);
	char *slash = strrchr(dir, '/');
	if (slash) *slash = '\0';
	rmdir(dir); /* only when empty */
}

/* The show's jobs dropped: its check, if it is on now (the refresh goes on with the next), and when covers, its cover's
 * fetch or Apple's search (an id must not take another show's; files made before AUTOINCREMENT use ids again). */
static void show_jobs_drop(int64_t show, bool covers) {
	podnet_job_t *old[JOBS_MAX];
	size_t nold = 0;
	for (size_t i = 0; i < pc.njobs; i++)
		if ((pc.jobs[i]->kind == PODNET_FEED || (covers && pc.jobs[i]->order == PODNET_COVER)) && pc.jobs[i]->tag == show)
			old[nold++] = pc.jobs[i];
	for (size_t i = 0; i < nold; i++) podnet_cancel(old[i]);
	if (!covers) return;
	for (size_t i = 0; i < pc.nmade; i++) /* a cover being made is nobody's now */
		if (pc.made[i].show == show) pc.made[i].show = 0;
	for (size_t i = 0; i < pc.napple; i++)
		if (pc.apple[i] == show) pc.apple[i] = 0;
}

bool pod_delete_download(int64_t episode) {
	const char *root = card_root();
	ud_episode_t e;
	ud_show_t s;
	if (!pc.ud || !root || !userdata_episode_get(pc.ud, episode, &e) || !e.file[0]) return false;
	char path[1700];
	snprintf(path, sizeof path, "%s/%s", root, e.file);
	if (unlink(path) != 0 && errno != ENOENT) {
		printf("podcasts: cannot delete %s: %s\n", path, strerror(errno));
		return false;
	}
	player_queue_drop(path); /* a show queue's file (not the one playing: podhold.c refuses that) */
	bool ok = userdata_episode_set_file(pc.ud, episode, ""), kept = true;
	remove_empty_folder(root, e.file);
	printf("podcasts: deleted %s\n", e.file);
	/* A show kept for its downloads keeps only those: the episode goes, and the show with its last one. */
	if (ok && userdata_show_get(pc.ud, e.show, &s) && !s.subscribed) {
		ok = userdata_show_unsubscribe(pc.ud, e.show, &kept);
		if (ok && !kept) {
			show_jobs_drop(e.show, true);
			printf("podcasts: %s went with its last download\n", s.title);
		}
	}
	changed();
	return ok;
}

bool pod_unsubscribe(int64_t show, bool delete_files) {
	const char *root = card_root();
	ud_show_t s;
	if (!pc.ud || !userdata_show_get(pc.ud, show, &s)) return false;
	ud_episode_t *v;
	size_t n = userdata_episodes(pc.ud, show, &v);
	for (size_t i = 0; i < n; i++) {
		pod_cancel(v[i].id); /* a .part would be nobody's */
		char path[1700];
		if (root && v[i].partial[0]) { /* one begun before, not queued now */
			snprintf(path, sizeof path, "%s/%s.part", root, v[i].partial);
			unlink(path);
			remove_empty_folder(root, v[i].partial);
		}
		if (delete_files && root && v[i].file[0]) {
			snprintf(path, sizeof path, "%s/%s", root, v[i].file);
			if (unlink(path) != 0 && errno != ENOENT) printf("podcasts: cannot delete %s: %s\n", path, strerror(errno));
			remove_empty_folder(root, v[i].file);
		}
	}
	free(v);
	bool kept = false; /* kept for its downloads */
	bool ok = delete_files ? userdata_show_delete(pc.ud, show) : userdata_show_unsubscribe(pc.ud, show, &kept);
	show_jobs_drop(show, !kept);
	printf("podcasts: unsubscribed from %s%s\n", s.title,
		   delete_files ? ", its downloads deleted" : kept ? ", its downloads kept" : "");
	results_followed();
	changed();
	return ok;
}

/* ---- the OPML files ---------------------------------------------------------------------------------------- */

typedef struct {
	char path[512];
	time_t mtime;
} opml_file_t;

static int newest_first(const void *a, const void *b) {
	const opml_file_t *x = a, *y = b;
	return x->mtime < y->mtime ? 1 : x->mtime > y->mtime ? -1 : strcmp(x->path, y->path);
}

size_t pod_opml_files(char (**paths)[512]) {
	*paths = NULL;
	const char *root = card_root();
	if (!root) return 0;
	char dirs[OPML_DIRS][512];
	snprintf(dirs[0], sizeof dirs[0], "%s", root);
	snprintf(dirs[1], sizeof dirs[1], "%s/" POD_DIR, root);
	if (!ls_folder_abs(root, prefs_get("localsend.dir", "LocalSend"), dirs[2], sizeof dirs[2]))
		snprintf(dirs[2], sizeof dirs[2], "%s/LocalSend", root);
	opml_file_t *v = NULL;
	size_t n = 0, cap = 0;
	for (int k = 0; k < OPML_DIRS; k++) {
		bool seen = false; /* LocalSend's folder may be the root or Podcasts/ */
		for (int m = 0; m < k; m++) seen = seen || strcmp(dirs[m], dirs[k]) == 0;
		DIR *d = seen ? NULL : opendir(dirs[k]);
		struct dirent *de;
		while (d && (de = readdir(d))) {
			size_t len = strlen(de->d_name);
			if (len < 6 || strcasecmp(de->d_name + len - 5, ".opml") != 0 || de->d_name[0] == '.') continue;
			opml_file_t f;
			struct stat st;
			if (snprintf(f.path, sizeof f.path, "%s/%s", dirs[k], de->d_name) >= (int)sizeof f.path) continue;
			if (stat(f.path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
			f.mtime = st.st_mtime;
			if (n == cap) { /* cap grows only with v: out of memory, the files found so far are the answer */
				size_t grown = cap ? cap * 2 : 8;
				opml_file_t *nv = realloc(v, grown * sizeof *v);
				if (!nv) break;
				v = nv;
				cap = grown;
			}
			v[n++] = f;
		}
		if (d) closedir(d);
	}
	if (n) qsort(v, n, sizeof *v, newest_first);
	char(*out)[512] = n ? malloc(n * sizeof *out) : NULL;
	for (size_t i = 0; out && i < n; i++) memcpy(out[i], v[i].path, sizeof out[i]);
	free(v);
	*paths = out;
	return out ? n : 0;
}

/* ---- busy, listeners ------------------------------------------------------------------------------------------ */

pod_busy_t pod_busy(int *i, int *n) {
	int ii = 0, nn = 0;
	pod_busy_t b = POD_IDLE;
	bool dl = false;
	for (size_t k = 0; k < pc.ndl; k++) dl = dl || (!pc.dl[k].cancelling && !pc.dl[k].dropping);
	if (pc.search) {
		b = POD_SEARCHING;
	} else if (pc.importing) {
		b = POD_IMPORTING;
		ii = (int)pc.import_at;
		nn = pc.import_reading ? 0 : (int)pc.import_n;
	} else if (pc.refresh) {
		b = POD_CHECKING;
		ii = (int)pc.refresh_at;
		nn = (int)pc.refresh_n;
	} else if (pc.subscribing > 0) {
		b = POD_CHECKING;
		ii = nn = 1;
	} else if (dl) {
		b = POD_DOWNLOADING;
	}
	if (i) *i = ii;
	if (n) *n = nn;
	return b;
}

void pod_listen(void (*cb)(void)) {
	if (!cb || pc.nlisteners == LISTENERS_MAX) return;
	for (size_t i = 0; i < pc.nlisteners; i++)
		if (pc.listeners[i] == cb) return;
	pc.listeners[pc.nlisteners++] = cb;
}

/* ---- Wi-Fi ------------------------------------------------------------------------------------------------------- */

static bool connected(void) {
	ui_wifi_state_t w;
	wifi_state(&w);
	return w.on && w.conn == UI_WIFI_CONN_CONNECTED;
}

static void wait_stop(void) {
	pc.waiting = false;
	if (pc.wifi_timer) lv_timer_delete(pc.wifi_timer);
	pc.wifi_timer = NULL;
}

/* No connection came: the work that needs one goes ("No Wi-Fi"); a download's .part stays. */
static void drop_network_work(void) {
	toast(TR_MARK("No Wi-Fi"));
	free(pc.refresh);
	pc.refresh = NULL;
	pc.refresh_n = pc.refresh_at = 0;
	if (!pc.import_reading) import_clear();
	for (size_t i = 0; i < pc.ndl; i++) pc.dl[i].dropping = true;
	podnet_job_t *v[JOBS_MAX];
	size_t n = 0;
	for (size_t i = 0; i < pc.njobs; i++)
		if (pc.jobs[i]->kind != PODNET_OPML) v[n++] = pc.jobs[i];
	for (size_t i = 0; i < n; i++) podnet_cancel(v[i]);
	lastfm_drop_network();
	radio_drop_network();
	update_drop_network();
	changed();
}

static void wifi_tick(lv_timer_t *t) {
	(void)t;
	if (connected()) {
		printf("podcasts: Wi-Fi connected\n");
		wait_stop();
		podnet_kick();
	} else if (now_ms() - pc.wait_t0 >= WIFI_WAIT_MS) {
		printf("podcasts: no Wi-Fi connection in %d s\n", WIFI_WAIT_MS / 1000);
		wait_stop();
		drop_network_work();
	}
	changed();
}

static void clock_wait_end(lv_timer_t *t) {
	(void)t;
	pc.clock_timer = NULL; /* one shot: LVGL deletes it */
	podnet_kick();
}

/* Connected: whether the clock lets HTTPS work. While it is being set from the network on a connect (ntpdate takes
 * seconds) and has not been this run, a job waits for it, at most CLOCK_WAIT_MS (the end kicks podnet): certificates
 * are checked against the clock, and the R1's may be far off until then. */
static bool clock_ready(void) {
	if (!wifi_clock_setting()) {
		pc.clock_t0 = 0;
		return true;
	}
	uint64_t now = now_ms();
	if (!pc.clock_t0) {
		pc.clock_t0 = now;
		printf("podcasts: waiting for the clock before the network\n");
		if (!pc.clock_timer && (pc.clock_timer = lv_timer_create(clock_wait_end, CLOCK_WAIT_MS, NULL)))
			lv_timer_set_repeat_count(pc.clock_timer, 1);
	}
	return now - pc.clock_t0 >= CLOCK_WAIT_MS;
}

/* podnet's gate: a job that needs the network waits for a connection. Wi-Fi is turned on if it is off at the work's
 * first such job; off later in the same work, the person turned it off: not on again (the wait runs out). */
static bool gate(const podnet_job_t *j) {
	if (j->kind == PODNET_OPML) return true;
	if (j->no_wifi_up && !connected()) { /* an automatic send: the next moment tries again */
		podnet_cancel((podnet_job_t *)j);
		return false;
	}
	busy_sync(); /* a job that is not ours (add_job's changed() is not called for it) */
	dl_t *d = j->order == PODNET_LAST ? dl_of(j) : NULL;
	const char *root = card_root();
	if (d && root) { /* the floor again, now that it starts: other downloads may have filled the card meanwhile */
		uint64_t need = !d->size ? POD_UNKNOWN_SIZE : d->size > d->have ? d->size - d->have : 1;
		uint64_t room = free_bytes(root);
		if (!pod_space_ok(room, need)) {
			printf("podcasts: %s: not enough space to start\n", d->rel);
			toast(TR_MARK("Not enough space on the card"));
			d->dropping = true; /* its .part, if any, stays for a later tap */
			podnet_cancel(d->job);
			return false;
		}
		/* r1net stops the file where it would eat into the floor: a body without a length can be endless. */
		char part[1110];
		struct stat st;
		snprintf(part, sizeof part, "%s.part", j->path);
		((podnet_job_t *)j)->max_bytes = pod_download_max(stat(part, &st) == 0 ? (uint64_t)st.st_size : 0, room);
	}
	bool first = !pc.wifi_tried;
	pc.wifi_tried = true;
	if (connected()) {
		if (pc.waiting) wait_stop();
		return clock_ready();
	}
	if (!pc.waiting) {
		pc.waiting = true;
		pc.wait_t0 = now_ms();
		pc.wifi_timer = lv_timer_create(wifi_tick, WIFI_TICK_MS, NULL);
		ui_wifi_state_t w;
		wifi_state(&w);
		if (!w.on && first) {
			printf("podcasts: turning Wi-Fi on\n");
			pc.ours = true;
			wifi_set_on_for_work(); /* not saved as the person's wifi.on */
		} else {
			if (!w.on) pc.ours = false; /* the person turned it off */
			printf("podcasts: waiting for a Wi-Fi connection\n");
		}
	}
	return false;
}

void pod_wifi_touched(void) {
	if (pc.ours) printf("podcasts: the person uses Wi-Fi now: it is left as it is\n");
	pc.ours = false;
}

/* The work ended: Wi-Fi back off if the podcasts turned it on and nothing else uses it. While Spotify's or LocalSend's
 * helper or a station does, it stays the podcasts' to turn off when that stops (pod_wifi_recheck). */
static void wifi_back_off(void) {
	if (!pc.ours) return;
	ui_wifi_state_t w;
	wifi_state(&w);
	bool sp = spotify_helper_running(), ls = lsend_helper_running(), radio = radio_running();
	bool off = pod_wifi_back_off(pc.ours, w.on, sp, ls, radio);
	pc.ours = pod_wifi_still_ours(pc.ours, w.on, sp, ls, radio);
	if (pc.ours) printf("podcasts: Wi-Fi stays on while %s uses it\n", sp ? "Spotify" : ls ? "LocalSend" : "the radio");
	if (!off) return;
	printf("podcasts: Wi-Fi back off\n");
	wifi_set_on(false);
}

bool pod_wifi_adopt(void) {
	ui_wifi_state_t w;
	wifi_state(&w);
	if (!pc.loop || !w.on || (podnet_idle() && !pc.waiting)) return false;
	printf("podcasts: Wi-Fi is the podcasts' now, for their work\n");
	pc.ours = true;
	return true;
}

bool pod_wifi_take(void) {
	ui_wifi_state_t w;
	wifi_state(&w);
	if (!pc.loop || !w.on) return false;
	if (!pc.ours) printf("podcasts: Wi-Fi is the podcasts' now, to turn off after the helper using it\n");
	pc.ours = true;
	return true;
}

void pod_wifi_recheck(void) {
	if (!pc.loop || !pc.ours || pc.linger_timer || !podnet_idle() || pc.waiting) return; /* the work, or its linger */
	wifi_back_off();
}

static void linger_end(lv_timer_t *t) {
	lv_timer_delete(t);
	pc.linger_timer = NULL;
	if (podnet_idle() && !pc.waiting) wifi_back_off();
}

static unsigned linger_ms(void) {
#if !defined(R1_TARGET)
	const char *v = getenv("R1_POD_WIFI_LINGER_MS");
	if (v && *v) return (unsigned)atoi(v);
#endif
	return WIFI_LINGER_MS;
}

/* podnet's idle: the work has ended. */
static void idle(void) {
	if (pc.waiting) wait_stop();
	pc.wifi_tried = false;
	if (pc.ours && !pc.linger_timer) {
		pc.linger_timer = lv_timer_create(linger_end, linger_ms(), NULL);
		lv_timer_set_repeat_count(pc.linger_timer, 1);
	}
	changed();
}

/* ---- start and stop ------------------------------------------------------------------------------------------ */

/* Covers being fetched when the app last stopped (podcover-<key> and its .part), deleted some seconds after the start,
 * which has enough to read from the card. Not those of this run's fetches. */
static void sweep_covers(lv_timer_t *t) {
	(void)t;
	pc.sweep = NULL; /* (it runs once: LVGL deletes it) */
	DIR *d = pc.work_dir[0] ? opendir(pc.work_dir) : NULL;
	struct dirent *de;
	while (d && (de = readdir(d))) {
		char path[1400];
		if (strncmp(de->d_name, "podcover-", 9) != 0 ||
			snprintf(path, sizeof path, "%s/%s", pc.work_dir, de->d_name) >= (int)sizeof path)
			continue;
		bool ours = false;
		for (size_t i = 0; i < pc.njobs; i++)
			ours = ours || (pc.jobs[i]->order == PODNET_COVER &&
							strncmp(path, pc.jobs[i]->path, strlen(pc.jobs[i]->path)) == 0);
		if (!ours) unlink(path);
	}
	if (d) closedir(d);
}

void pod_start(loop_t *loop, userdata_t *ud, const char *work_dir) {
	pc.loop = loop;
	pc.ud = ud;
	snprintf(pc.work_dir, sizeof pc.work_dir, "%s", work_dir ? work_dir : "");
	pc.sweep = lv_timer_create(sweep_covers, SWEEP_MS, NULL);
	if (pc.sweep) lv_timer_set_repeat_count(pc.sweep, 1);
	podnet_start(loop, gate, idle);
}

void pod_shutdown(void) {
	if (!pc.loop) return;
	free(pc.refresh);
	pc.refresh = NULL;
	podnet_shutdown(); /* every job ends as stopped: the files stay */
	feed_free(pc.preview); /* its read ended above */
	pc.preview = NULL;
	import_clear();
	pc.ndl = 0;
	pc.njobs = 0;
	wait_stop();
	if (pc.linger_timer) lv_timer_delete(pc.linger_timer);
	pc.linger_timer = NULL;
	if (pc.sweep) lv_timer_delete(pc.sweep);
	pc.sweep = NULL;
	if (pc.clock_timer) lv_timer_delete(pc.clock_timer);
	pc.clock_timer = NULL;
	pc.clock_t0 = 0;
	wifi_back_off(); /* Wi-Fi as it was before the work, for the next run too */
	if (pc.busy) duties_set_podcasts(false);
	pc.busy = false;
	pc.loop = NULL;
}
