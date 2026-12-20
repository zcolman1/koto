/* Internet radio (radio.h): the stations, the search and the logos, radio-play's child and its lines, the start, the
 * prebuffer, the reconnects and the Wi-Fi the radio turns on. The pure rules are radiologic.c's; the stream source is
 * radiostream.c's. */
#include "src/app/radio.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "lvgl.h"
#include "src/app/lsend.h"
#include "src/app/player.h"
#include "src/app/podcasts.h"
#include "src/app/podlogic.h"
#include "src/app/podnet.h"
#include "src/app/radiologic.h"
#include "src/app/radiostream.h"
#include "src/app/spcovers.h"
#include "src/app/spotify.h"
#include "src/app/wifi.h"
#include "src/core/bgprio.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/core/utf8.h"
#include "src/device/child.h"

#if defined(R1_TARGET)
#define DEFAULT_BIN "/usr/bin/r1net"
#else
#define DEFAULT_BIN "build/host/r1net"
#endif
#define PREFIX "radio:"
#define PREFIX_LEN 6
#define LAST_PREF "radio.last"
#define RESULTS_MAX 50
#define LINE_BYTES 4096        /* radio-play's lines: a title is 256 bytes at most once read */
#define TICK_MS 100
#define WIFI_WAIT_MS 20000
#define FORMAT_WAIT_MS 20000
#define READY_WAIT_MS 8000     /* after the format line, sound starts on what is there (R) */
#define TITLE_UI_MS 250        /* a station's titles reach the screens (and Bluetooth) at most 4 times a second */
#define TITLE_LOG_MS 10000     /* and the log at most once in 10 s, after a few at once: the station picks the rate */
#define TITLE_LOG_BURST 4
#define RESUMES_MAX 5          /* resumes that found no stream to open, for one attach */
#define SOUND_WAIT_MS 10000    /* from the attach to the sound */
#define WIFI_LINGER_MS 30000
#define SWEEP_MS 8000 /* from the start to the sweep of the last run's files */
#define REAP_MAX 8
#define REAP_TICK_MS 50
#define KILL_AFTER_MS 1000
#define JOBS_MAX 64
#define MADE_MAX 32
#define BAD_MAX 32
#define LOGO_MAX_BYTES (2u * 1024 * 1024) /* r1net stops at it: a favicon can be the station's endless stream */
#define LOGO_DEADLINE_S 30                /* a logo's whole fetch: a trickling server is not waited for longer */
#define LOGO_STALL_S 15
#define SEARCH_LOGO 1 /* a logo job's tag: a search result's (dropped by the next search); 0 a saved station's */

#define COPY(dst, src) utf8_sanitize((src), strlen(src), (dst), sizeof(dst))

static struct {
	loop_t *loop;
	userdata_t *ud;
	char work_dir[1024];
	/* the station last started, and how it plays */
	ud_station_t st;
	int play;              /* UI_RADIO_* */
	int failures;          /* in a row, since the last sound */
	char title[256];       /* the song the stream names now, "" none */
	char format[8];        /* r1net's, "" before the format line */
	int kbps;              /* the stream's, 0 unknown */
	bool back_pending;     /* an error made the engine skip from the station: it is brought back */
	/* radio-play */
	pid_t pid;
	int out_fd, audio_fd;
	char rx[LINE_BYTES];
	size_t rx_len;
	bool skipping;         /* a line too long, dropped up to its newline */
	unsigned gen;          /* the connection's, for radiostream; bumped at every spawn and stop */
	uint64_t spawn_ms, format_ms, attach_ms;
	bool format_seen, attached;
	int resumes;
	/* the waits */
	bool wifi_wait;
	uint64_t wait_t0;
	lv_timer_t *tick, *retry, *linger, *reap_timer, *sweep;
	bool resuming;         /* the radio's own resume or jump: the gate lets it by */
	bool ours;             /* the radio turned Wi-Fi on, and the person has not used it since */
	bool connected;        /* as last told */
	/* A start's radio-play failed "clock" (its certificate's dates) with the clock still to be set: it connects again
	 * once the clock is (radio_clock_changed), once a start. clock_sets: wifi_clock_sets at the spawn. */
	bool clock_wait, clock_retried;
	int clock_sets;
	struct {
		pid_t pid;
		uint64_t t0;
		bool killed;
	} reap[REAP_MAX];
	/* the search */
	podnet_job_t *search;
	size_t nresults, npending;
	int search_state;      /* UI_RADIO_SEARCH_* */
	char search_msg[128];
	/* logos */
	podnet_job_t *jobs[JOBS_MAX]; /* ours that podnet holds */
	size_t njobs;
	char made[MADE_MAX][17];      /* being made by spcovers */
	size_t nmade;
	char bad[BAD_MAX][17];        /* could not be made: not fetched again this run */
	size_t nbad, next_bad;
	bool notify_pending;
	/* song titles: a station may change them many times a second */
	lv_timer_t *title_timer;  /* a title held back for the screens */
	uint64_t title_ui_ms;     /* when the screens last had one */
	radio_budget_t title_log;
	unsigned titles_unlogged; /* since the last title logged */
} rd = {.out_fd = -1, .audio_fd = -1};

static ud_station_t results[RESULTS_MAX], pending[RESULTS_MAX];

static uint64_t now_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

/* A wait of the device's, scaled on the host by R1_RADIO_WAIT_SCALE (0 to 1) for the checks. */
static uint32_t scaled(uint32_t ms) {
#if !defined(R1_TARGET)
	const char *v = getenv("R1_RADIO_WAIT_SCALE");
	double f = v && *v ? strtod(v, NULL) : 0;
	if (f > 0 && f < 1) return ms * f < 1 ? 1 : (uint32_t)(ms * f);
#endif
	return ms;
}

static void toast(const char *text) {
	printf("radio: toast: %s\n", text);
	ui_toast("%s", tr(text)); /* callers pass TR_MARK literals: the log keeps English */
}

static void notify_cb(void *ud) {
	(void)ud;
	rd.notify_pending = false;
	ui_radio_changed();
}

/* The screens read again: deferred and coalesced. */
static void notify(void) {
	if (rd.notify_pending) return;
	rd.notify_pending = true;
	if (lv_async_call(notify_cb, NULL) != LV_RESULT_OK) rd.notify_pending = false;
}

static bool connected(void) {
	ui_wifi_state_t w;
	wifi_state(&w);
	return w.on && w.conn == UI_WIFI_CONN_CONNECTED;
}

bool radio_path(const char *path) {
	return path && strncmp(path, PREFIX, PREFIX_LEN) == 0 && path[PREFIX_LEN];
}

static bool is_station(const char *path) {
	return radio_path(path) && rd.st.uuid[0] && strcmp(path + PREFIX_LEN, rd.st.uuid) == 0;
}

static void path_of(const char *uuid, char *out, size_t cap) {
	snprintf(out, cap, PREFIX "%s", uuid);
}

/* ---- the stations' details ------------------------------------------------------------------------------------- */

/* A JSON string's text (quotes and backslashes escaped, control characters as \u00XX). */
static size_t json_put(char *out, size_t cap, size_t at, const char *s) {
	for (; *s && at + 7 < cap; s++) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\') at += (size_t)snprintf(out + at, cap - at, "\\%c", c);
		else if (c < 0x20) at += (size_t)snprintf(out + at, cap - at, "\\u%04x", c);
		else out[at++] = (char)c;
	}
	out[at] = '\0';
	return at;
}

/* prefs' radio.last: the station started, as one {"station":{..}} line (radio-search's), for a restore of one that is
 * not saved. */
static void remember(const ud_station_t *s) {
	static char line[24576]; /* the texts at their longest, every byte escaped */
	const char *keys[] = {"uuid", "name", "url", "codec", "country", "favicon", "homepage"};
	const char *vals[] = {s->uuid, s->name, s->url, s->codec, s->country, s->favicon, s->homepage};
	size_t at = (size_t)snprintf(line, sizeof line, "{\"station\":{");
	for (size_t i = 0; i < 7; i++) {
		at += (size_t)snprintf(line + at, sizeof line - at, "%s\"%s\":\"", i ? "," : "", keys[i]);
		at = json_put(line, sizeof line, at, vals[i]);
		at += (size_t)snprintf(line + at, sizeof line - at, "\"");
	}
	snprintf(line + at, sizeof line - at, ",\"bitrate\":%d}}", s->bitrate);
	if (strcmp(prefs_get(LAST_PREF, ""), line) != 0) prefs_set(LAST_PREF, line);
}

static void from_line(ud_station_t *s, const pod_line_t *l) {
	memset(s, 0, sizeof *s);
	COPY(s->uuid, l->st_uuid);
	COPY(s->name, l->title);
	COPY(s->url, l->url);
	COPY(s->codec, l->st_codec);
	COPY(s->country, l->st_country);
	COPY(s->favicon, l->artwork);
	COPY(s->homepage, l->st_homepage);
	s->bitrate = l->st_bitrate;
}

/* A station by uuid: the one started, a saved one, a search result, or radio.last's. */
static bool station_by(const char *uuid, ud_station_t *out) {
	if (!uuid || !uuid[0]) return false;
	if (strcmp(rd.st.uuid, uuid) == 0) {
		*out = rd.st;
		return true;
	}
	if (rd.ud && userdata_station_get(rd.ud, uuid, out)) return true;
	for (size_t i = 0; i < rd.nresults; i++)
		if (strcmp(results[i].uuid, uuid) == 0) {
			*out = results[i];
			return true;
		}
	const char *last = prefs_get(LAST_PREF, "");
	static pod_line_t l; /* 8 KB: off the stack */
	if (last[0] && pod_line_parse(last, strlen(last), &l) && l.kind == POD_LINE_STATION &&
		strcmp(l.st_uuid, uuid) == 0) {
		from_line(out, &l);
		return true;
	}
	return false;
}

/* ---- logos ------------------------------------------------------------------------------------------------------ */

static void add_job(podnet_job_t *j) {
	if (rd.njobs == JOBS_MAX) {
		free(j);
		return;
	}
	rd.jobs[rd.njobs++] = j;
	podnet_add(j);
}

static void jobs_forget(podnet_job_t *j) {
	for (size_t i = 0; i < rd.njobs; i++)
		if (rd.jobs[i] == j) {
			rd.jobs[i] = rd.jobs[--rd.njobs];
			return;
		}
}

static bool logo_bad(const char *key) {
	for (size_t i = 0; i < rd.nbad; i++)
		if (strcmp(rd.bad[i], key) == 0) return true;
	return false;
}

static void logo_unmakeable(const char *key) {
	if (logo_bad(key)) return;
	snprintf(rd.bad[rd.next_bad], 17, "%s", key);
	rd.next_bad = (rd.next_bad + 1) % BAD_MAX;
	if (rd.nbad < BAD_MAX) rd.nbad++;
}

/* A station's logo addresses, in the order tried: the directory's favicon, then the touch icon on its website (many
 * favicons are web pages, SVG or gone). How many there are. */
static size_t logo_urls(const ud_station_t *s, char urls[2][1024]) {
	size_t n = 0;
	if (s->favicon[0]) snprintf(urls[n++], 1024, "%s", s->favicon);
	if (radio_touch_icon(s->homepage, urls[n], 1024)) n++;
	return n;
}

/* The station's logo thumbnail key, once one of its logos' thumbnails is there ("" before, and for none). */
static void logo_key(const ud_station_t *s, char out[17]) {
	char urls[2][1024];
	size_t n = logo_urls(s, urls);
	out[0] = '\0';
	for (size_t i = 0; i < n; i++) {
		pod_cover_key(urls[i], out);
		if (out[0] && spcovers_have(out)) return;
	}
	out[0] = '\0';
}

static void logos_again(void);

static void logo_end(podnet_job_t *j, podnet_end_t end, const pod_line_t *last) {
	jobs_forget(j);
	size_t bad = rd.nbad;
	char key[17], part[1110];
	pod_cover_key(j->arg, key);
	if (end == PODNET_DONE) {
		struct stat st = {0};
		if (stat(j->path, &st) != 0 || st.st_size <= 0 || (uint64_t)st.st_size > LOGO_MAX_BYTES) {
			printf("radio: logo %s: %s\n", key, st.st_size > 0 ? "too large" : "cannot read");
			logo_unmakeable(key);
		} else if (spcovers_want_file(key, j->path) && rd.nmade < MADE_MAX) {
			snprintf(rd.made[rd.nmade++], 17, "%s", key);
		}
	} else if (end == PODNET_FAILED && last && pod_cover_gone(last->error)) {
		logo_unmakeable(key);
	} else if (end == PODNET_FAILED) {
		spcovers_fail(key); /* the network, a timeout: not asked for again for a while */
	}
	if (end != PODNET_STOPPED) {
		unlink(j->path);
		snprintf(part, sizeof part, "%s.part", j->path);
		unlink(part);
	}
	if (rd.nbad != bad) logos_again(); /* a station whose logo that was tries its next */
	notify();
}

/* Fetches a logo unless it is there, being made or fetched, or failed lately. Never turns Wi-Fi on or waits for it
 * (no_wifi_up): a logo comes when the network is there. */
static void logo_get(const char *url, int64_t tag) {
	char key[17], path[1100];
	pod_cover_key(url, key);
	if (!key[0] || !rd.work_dir[0] || spcovers_event_fd() < 0) return;
	if (spcovers_have(key) || spcovers_busy(key) || spcovers_failed(key) || logo_bad(key)) return;
	for (size_t i = 0; i < rd.njobs; i++)
		if (rd.jobs[i]->kind == PODNET_GET && strcmp(rd.jobs[i]->arg, url) == 0) {
			if (!tag) rd.jobs[i]->tag = 0; /* a saved station's now: the next search leaves it */
			return;
		}
	snprintf(path, sizeof path, "%s/radiologo-%s", rd.work_dir, key);
	podnet_job_t *j = podnet_job(PODNET_GET, PODNET_COVER, url, path);
	if (!j) return;
	j->tag = tag;
	j->max_bytes = LOGO_MAX_BYTES;
	j->deadline_s = LOGO_DEADLINE_S;
	j->stall_s = LOGO_STALL_S;
	j->no_wifi_up = true;
	j->on_end = logo_end;
	add_job(j);
}

/* The station's first logo that is not known to be unmakeable, unless one is there already. */
static void logo_fetch(const ud_station_t *s, int64_t tag) {
	char urls[2][1024], key[17];
	size_t n = logo_urls(s, urls);
	for (size_t i = 0; i < n; i++) {
		pod_cover_key(urls[i], key);
		if (!key[0] || logo_bad(key)) continue;
		if (!spcovers_have(key)) logo_get(urls[i], tag);
		return;
	}
}

static void saved_logos(void) {
	if (!rd.ud) return;
	ud_station_t *all = malloc(UD_STATIONS_MAX * sizeof *all);
	size_t n = all ? userdata_stations(rd.ud, all, UD_STATIONS_MAX) : 0;
	for (size_t i = 0; i < n; i++) logo_fetch(&all[i], 0);
	free(all);
}

/* A logo turned out unmakeable: the stations that had it try their next (saved ones, then the search's). */
static void logos_again(void) {
	saved_logos();
	for (size_t i = 0; i < rd.nresults; i++) logo_fetch(&results[i], SEARCH_LOGO);
}

void radio_covers_made(void) {
	size_t kept = 0, done = 0, bad = 0;
	for (size_t i = 0; i < rd.nmade; i++) {
		if (spcovers_busy(rd.made[i])) {
			memmove(rd.made[kept++], rd.made[i], 17);
			continue;
		}
		if (!spcovers_have(rd.made[i])) {
			printf("radio: logo %s could not be made\n", rd.made[i]);
			logo_unmakeable(rd.made[i]);
			bad++;
		}
		done++;
	}
	rd.nmade = kept;
	if (bad) logos_again();
	if (done) {
		notify();
		player_refresh(); /* a station's logo may be the cover now */
	}
}

/* Files of logos being fetched when the app last stopped, deleted some seconds after the start, which has enough to
 * read from the card. Not those of this run's fetches (<path> and <path>.part). */
static void sweep_logos(lv_timer_t *t) {
	(void)t;
	rd.sweep = NULL; /* (it runs once: LVGL deletes it) */
	DIR *d = rd.work_dir[0] ? opendir(rd.work_dir) : NULL;
	struct dirent *de;
	while (d && (de = readdir(d))) {
		char path[1400];
		if (strncmp(de->d_name, "radiologo-", 10) != 0 ||
			snprintf(path, sizeof path, "%s/%s", rd.work_dir, de->d_name) >= (int)sizeof path)
			continue;
		bool ours = false;
		for (size_t i = 0; i < rd.njobs; i++)
			ours = ours || (rd.jobs[i]->kind == PODNET_GET && strncmp(path, rd.jobs[i]->path, strlen(rd.jobs[i]->path)) == 0);
		if (!ours) unlink(path);
	}
	if (d) closedir(d);
}

/* ---- radio-play: the child ------------------------------------------------------------------------------------- */

static size_t reap_poll(void) {
	size_t live = 0;
	for (size_t i = 0; i < REAP_MAX; i++) {
		if (rd.reap[i].pid <= 0) continue;
		if (waitpid(rd.reap[i].pid, NULL, WNOHANG) != 0) { /* gone (or not ours any more) */
			rd.reap[i].pid = 0;
			continue;
		}
		if (!rd.reap[i].killed && now_ms() - rd.reap[i].t0 >= KILL_AFTER_MS) {
			kill(rd.reap[i].pid, SIGKILL);
			rd.reap[i].killed = true;
		}
		live++;
	}
	return live;
}

static void reap_tick(lv_timer_t *t) {
	if (reap_poll()) return;
	lv_timer_delete(t);
	rd.reap_timer = NULL;
}

/* SIGTERM now, SIGKILL after 1 s, reaped by the timer. */
static void reap_add(pid_t pid) {
	kill(pid, SIGTERM);
	for (size_t i = 0; i < REAP_MAX; i++) {
		if (rd.reap[i].pid > 0) continue;
		rd.reap[i].pid = pid;
		rd.reap[i].t0 = now_ms();
		rd.reap[i].killed = false;
		if (!rd.reap_timer) rd.reap_timer = lv_timer_create(reap_tick, REAP_TICK_MS, NULL);
		return;
	}
	kill(pid, SIGKILL); /* too many at once: none is left running unseen */
	waitpid(pid, NULL, 0);
}

/* radio-play ends: its lines stop, the stream is detached (a read blocked on it returns lost), the pipes close and
 * the process goes to be reaped. */
static void child_stop(void) {
	if (rd.out_fd >= 0) {
		loop_remove(rd.loop, rd.out_fd);
		close(rd.out_fd);
		rd.out_fd = -1;
	}
	if (rd.attached) radiostream_detach();
	if (rd.audio_fd >= 0) close(rd.audio_fd);
	rd.audio_fd = -1;
	rd.attached = rd.format_seen = false;
	rd.rx_len = 0;
	rd.skipping = false;
	rd.gen++;
	if (rd.pid > 0) {
		reap_add(rd.pid);
		rd.pid = 0;
	}
}

static void tick_start(void);
static void on_out(int fd, short revents, void *ud);

/* r1net's: stdout the lines' pipe, fd 3 the audio's, stdin nothing, stderr ours. */
static void play_setup(void *arg) {
	const int *fds = arg; /* the audio's, the lines' */
	int a = fcntl(fds[0], F_DUPFD, 5), o = fcntl(fds[1], F_DUPFD, 5), in = open("/dev/null", O_RDONLY);
	if (a < 0 || o < 0 || in < 0 || dup2(in, STDIN_FILENO) < 0 || dup2(o, STDOUT_FILENO) < 0 || dup2(a, 3) < 0) _exit(127);
	child_close_from(4);
	setsid();
	bgprio_stream();
}

/* radio-play for the station; click: with its uuid, so that the directory counts the play (the person's start, not a
 * reconnect). */
static bool spawn(bool click) {
	const char *bin = getenv("R1_NET_BIN");
	if (!bin || !*bin) bin = DEFAULT_BIN;
	const char *argv[] = {"r1net", "radio-play", rd.st.url, click ? rd.st.uuid : NULL, NULL};
	int audio[2], out[2];
	if (!radiostream_pipe(audio)) {
		printf("radio: no pipe for radio-play: %s\n", strerror(errno));
		return false;
	}
	if (pipe(out) < 0) {
		printf("radio: no pipe for radio-play: %s\n", strerror(errno));
		close(audio[0]);
		close(audio[1]);
		return false;
	}
	fcntl(out[0], F_SETFD, FD_CLOEXEC); /* other helpers started later do not hold either end */
	fcntl(out[1], F_SETFD, FD_CLOEXEC);
	fflush(stdout);
	const int theirs[2] = {audio[1], out[1]};
	pid_t pid = child_start(bin, argv, play_setup, (void *)theirs);
	if (pid < 0) {
		printf("radio: cannot start radio-play: %s\n", strerror(errno));
		close(audio[0]), close(audio[1]), close(out[0]), close(out[1]);
		return false;
	}
	close(audio[1]);
	close(out[1]);
	fcntl(out[0], F_SETFL, fcntl(out[0], F_GETFL) | O_NONBLOCK);
	rd.pid = pid;
	rd.out_fd = out[0];
	rd.audio_fd = audio[0];
	rd.gen++;
	rd.spawn_ms = now_ms();
	rd.clock_sets = wifi_clock_sets();
	rd.format_seen = rd.attached = false;
	rd.resumes = 0;
	rd.format[0] = '\0';
	rd.kbps = 0;
	if (!loop_add(rd.loop, rd.out_fd, POLLIN, on_out, NULL)) {
		printf("radio: cannot watch radio-play's lines\n");
		child_stop();
		return false;
	}
	printf("radio: radio-play started (pid %d) for %s\n", (int)pid, rd.st.name);
	tick_start();
	return true;
}

/* ---- starting, stopping, reconnecting --------------------------------------------------------------------------- */

static void timer_stop(lv_timer_t **t) {
	if (*t) lv_timer_delete(*t);
	*t = NULL;
}

static unsigned linger_ms(void) {
#if !defined(R1_TARGET)
	const char *v = getenv("R1_RADIO_WIFI_LINGER_MS");
	if (v && *v) return (unsigned)atoi(v);
#endif
	return WIFI_LINGER_MS;
}

/* Wi-Fi the radio turned on goes back off, unless podcast work takes it over or another helper uses it (left on then,
 * the podcasts' to turn off once that helper stops: pod_wifi_take). It is not the radio's after this either way. */
static void wifi_back_off(void) {
	if (!rd.ours) return;
	rd.ours = false;
	if (pod_wifi_adopt()) return;
	ui_wifi_state_t w;
	wifi_state(&w);
	bool sp = spotify_helper_running(), ls = lsend_helper_running();
	if (!radio_wifi_back_off(true, w.on, false, sp, ls)) {
		if (w.on) printf("radio: Wi-Fi stays on while %s uses it\n", sp ? "Spotify" : "LocalSend");
		if (w.on && !pod_wifi_take()) printf("radio: nothing turns Wi-Fi off after it\n");
		return;
	}
	printf("radio: Wi-Fi back off\n");
	wifi_set_on(false);
}

static void linger_end(lv_timer_t *t) {
	(void)t;
	rd.linger = NULL;
	if (rd.play == UI_RADIO_IDLE) wifi_back_off();
}

static void linger_start(void) {
	if (!rd.ours || rd.linger) return;
	rd.linger = lv_timer_create(linger_end, linger_ms(), NULL);
	if (rd.linger) lv_timer_set_repeat_count(rd.linger, 1);
}

/* To idle: radio-play ended, the waits stopped, the engine's stream closed (a station loaded is released, paused),
 * Wi-Fi's linger begun. */
static void stop(void) {
	bool was = rd.play != UI_RADIO_IDLE;
	child_stop();
	timer_stop(&rd.retry);
	timer_stop(&rd.tick);
	timer_stop(&rd.title_timer);
	rd.wifi_wait = rd.clock_wait = false;
	rd.play = UI_RADIO_IDLE;
	rd.title[0] = '\0';
	if (radio_path(player_loaded_path())) player_release_source();
	if (was) {
		linger_start();
		pod_wifi_recheck(); /* Wi-Fi the podcasts left on for the radio goes off now */
	}
	notify();
	player_refresh();
}

static void give_up(const char *text) {
	toast(text);
	stop();
}

static void reconnect(lv_timer_t *t);

/* A drop or a failed reconnect: started again after the next wait, or lost after the last. */
static void failure(const char *why) {
	child_stop();
	timer_stop(&rd.retry);
	rd.failures++;
	int wait = radio_retry_wait_ms(rd.failures);
	if (wait < 0) {
		printf("radio: %s: %s, %d failures: lost\n", rd.st.name, why, rd.failures);
		give_up(TR_MARK("Lost the station"));
		return;
	}
	printf("radio: drop (%s): %s again in %u ms\n", why, rd.st.name, (unsigned)scaled((uint32_t)wait));
	int was = rd.play;
	rd.play = UI_RADIO_RECONNECTING;
	rd.title[0] = '\0';
	rd.retry = lv_timer_create(reconnect, scaled((uint32_t)wait), NULL);
	if (rd.retry) lv_timer_set_repeat_count(rd.retry, 1);
	tick_start();
	notify();
	if (was != UI_RADIO_RECONNECTING) player_refresh();
}

/* After a wait: never turns Wi-Fi on; no connection is another failure. */
static void reconnect(lv_timer_t *t) {
	(void)t;
	rd.retry = NULL;
	if (rd.play != UI_RADIO_RECONNECTING) return;
	if (!connected()) {
		failure("no connection");
		return;
	}
	if (!spawn(false)) failure("radio-play did not start");
}

static void wifi_wait_begin(bool turn_on) {
	ui_wifi_state_t w;
	wifi_state(&w);
	rd.wifi_wait = true;
	rd.wait_t0 = now_ms();
	if (!w.on && turn_on) {
		printf("radio: turning Wi-Fi on\n");
		rd.ours = true;
		wifi_set_on_for_work(); /* not saved as the person's wifi.on */
	} else {
		printf("radio: waiting for a Wi-Fi connection\n");
	}
	tick_start();
}

/* The person's start of s: radio-play now, or once Wi-Fi is connected. */
static void start(const ud_station_t *s) {
	child_stop();
	timer_stop(&rd.retry);
	timer_stop(&rd.linger);
	rd.wifi_wait = false;
	rd.clock_wait = rd.clock_retried = false;
	rd.st = *s;
	rd.play = UI_RADIO_CONNECTING;
	rd.failures = 0;
	rd.title[0] = '\0';
	rd.format[0] = '\0';
	rd.kbps = 0;
	rd.back_pending = false;
	remember(s);
	printf("radio: starting %s\n", s->name);
	if (!connected()) wifi_wait_begin(true);
	else if (!spawn(true)) give_up(TR_MARK("Couldn't play this station"));
	notify();
	player_refresh();
}

/* The engine resumes the station loaded (never another track: the person's music stays paused): the gate lets it by.
 * Counted when a resume was sent. */
static void resume(void) {
#if !defined(R1_TARGET)
	if (getenv("R1_RADIO_NO_RESUME")) return; /* host checks: the player never takes it */
#endif
	if (!is_station(player_loaded_path())) return;
	rd.resuming = true;
	if (player_resume_station()) rd.resumes++;
	rd.resuming = false;
}

/* The stream is ready: the pipe attached, and the player plays it. */
static void attach(size_t buffered) {
	char path[64];
	path_of(rd.st.uuid, path, sizeof path);
	radiostream_attach(rd.audio_fd, path, rd.format, rd.gen);
	rd.attached = true;
	rd.attach_ms = now_ms();
	rd.resumes = 0;
	printf("radio: %s: %zu bytes buffered, playing\n", rd.st.name, buffered);
	resume();
}

static void tick(lv_timer_t *t) {
	(void)t;
	uint64_t now = now_ms();
	if (rd.wifi_wait) {
		if (connected()) {
			printf("radio: Wi-Fi connected\n");
			rd.wifi_wait = false;
			if (!spawn(rd.play == UI_RADIO_CONNECTING)) give_up(TR_MARK("Couldn't play this station"));
		} else if (now - rd.wait_t0 >= scaled(WIFI_WAIT_MS)) {
			printf("radio: no Wi-Fi connection in %d s\n", WIFI_WAIT_MS / 1000);
			give_up(TR_MARK("No Wi-Fi"));
		}
		return;
	}
	if (rd.pid > 0 && !rd.format_seen && now - rd.spawn_ms >= scaled(FORMAT_WAIT_MS)) {
		printf("radio: no format line in %d s\n", FORMAT_WAIT_MS / 1000);
		if (rd.play == UI_RADIO_CONNECTING) give_up(TR_MARK("Couldn't play this station"));
		else failure("no answer");
		return;
	}
	if (rd.format_seen && !rd.attached) {
		int avail = 0;
		if (ioctl(rd.audio_fd, FIONREAD, &avail) < 0) avail = 0;
		size_t want = radio_prebuffer_bytes(rd.kbps > 0 ? rd.kbps : rd.st.bitrate);
		if ((size_t)avail >= want || now - rd.format_ms >= scaled(READY_WAIT_MS)) attach((size_t)avail);
		return;
	}
	/* Attached, no sound yet: a resume the player did not take is made again (none while one is on its way). After five
	 * that found no stream, or 10 s from the attach without sound, it has failed: a start can't play, a reconnect is a
	 * drop. */
	if (rd.attached && rd.play != UI_RADIO_PLAYING) {
		bool late = now - rd.attach_ms >= scaled(SOUND_WAIT_MS);
		if (rd.resumes < RESUMES_MAX && !late) {
			resume();
			return;
		}
		const char *why = late ? "no sound" : "the stream did not open";
		printf("radio: %s: %s\n", rd.st.name, why);
		if (rd.play == UI_RADIO_CONNECTING) give_up(TR_MARK("Couldn't play this station"));
		else failure(why);
	}
}

static void tick_start(void) {
	if (!rd.tick) rd.tick = lv_timer_create(tick, TICK_MS, NULL);
}

/* radio-play ended (its error code, NULL when it gave none). */
static void child_ended(const char *code, const char *detail) {
	printf("radio: radio-play ended: %s%s%s\n", code ? code : "no error line", detail && *detail ? ": " : "",
		   detail ? detail : "");
	/* A start refused on its certificate's dates while the clock may still be wrong: once more when it is set. */
	if (rd.play == UI_RADIO_CONNECTING && code && strcmp(code, "clock") == 0 && !rd.clock_retried &&
		(wifi_clock_sets() > rd.clock_sets || wifi_clock_coming())) {
		child_stop();
		rd.clock_wait = true;
		printf("radio: %s: again once the clock is set\n", rd.st.name);
		radio_clock_changed(); /* (set meanwhile: now) */
		return;
	}
	if (rd.play == UI_RADIO_CONNECTING) give_up(TR_MARK("Couldn't play this station"));
	else failure(code ? code : "radio-play ended");
}

static void title_show(void) {
	rd.title_ui_ms = now_ms();
	notify();
	player_refresh();
}

static void title_due(lv_timer_t *t) {
	(void)t;
	rd.title_timer = NULL; /* one shot: LVGL deletes it */
	title_show();
}

/* A new title (in rd.title already): logged and shown, each at most as often as its limit allows. */
static void title_changed(void) {
	uint64_t now = now_ms();
	if (radio_budget_take(&rd.title_log, now, TITLE_LOG_BURST, TITLE_LOG_MS)) {
		if (rd.titles_unlogged) printf("radio: %u titles not logged\n", rd.titles_unlogged);
		rd.titles_unlogged = 0;
		printf("radio: title: %s\n", rd.title);
	} else {
		rd.titles_unlogged++;
	}
	if (rd.title_timer) return; /* it shows the latest */
	uint64_t since = now - rd.title_ui_ms;
	if (since >= TITLE_UI_MS) {
		title_show();
		return;
	}
	rd.title_timer = lv_timer_create(title_due, (uint32_t)(TITLE_UI_MS - since), NULL);
	if (rd.title_timer) lv_timer_set_repeat_count(rd.title_timer, 1);
	else title_show();
}

static void on_line(const char *s, size_t len) {
	static radio_line_t l; /* 0.8 KB: off the stack */
	if (!radio_parse_line(s, len, &l)) {
		printf("radio: a line not understood: %.*s\n", (int)(len > 120 ? 120 : len), s);
		return;
	}
	switch (l.kind) {
	case RADIO_LINE_FORMAT:
		if (rd.format_seen) break;
		rd.format_seen = true;
		rd.format_ms = now_ms();
		snprintf(rd.format, sizeof rd.format, "%s", l.format);
		rd.kbps = l.bitrate;
		printf("radio: %s: %s, %d kbps\n", rd.st.name, l.format, l.bitrate);
		notify();
		break;
	case RADIO_LINE_TITLE:
		if (strcmp(rd.title, l.title) == 0) break;
		snprintf(rd.title, sizeof rd.title, "%s", l.title);
		title_changed();
		break;
	case RADIO_LINE_ERROR: child_ended(l.error, l.detail); break;
	case RADIO_LINE_JUNK: break;
	}
}

static void on_out(int fd, short revents, void *ud) {
	(void)revents;
	(void)ud;
	unsigned gen = rd.gen;
	for (;;) {
		ssize_t r = read(fd, rd.rx + rd.rx_len, sizeof rd.rx - rd.rx_len);
		if (r < 0 && errno == EINTR) continue;
		if (r < 0 && errno == EAGAIN) return;
		if (r <= 0) {
			child_ended(NULL, NULL);
			return;
		}
		rd.rx_len += (size_t)r;
		size_t at = 0;
		for (;;) {
			char *nl = memchr(rd.rx + at, '\n', rd.rx_len - at);
			if (!nl) break;
			size_t len = (size_t)(nl - (rd.rx + at));
			if (!rd.skipping) on_line(rd.rx + at, len);
			if (rd.gen != gen) return; /* the line ended the child */
			rd.skipping = false;
			at += len + 1;
		}
		memmove(rd.rx, rd.rx + at, rd.rx_len - at);
		rd.rx_len -= at;
		if (rd.rx_len == sizeof rd.rx) { /* no newline in 4 KB: dropped */
			rd.rx_len = 0;
			rd.skipping = true;
		}
	}
}

/* ---- radio.h: the player's ------------------------------------------------------------------------------------- */

const decoder_source_t *radio_source(void) {
	return radiostream_source();
}

bool radio_running(void) {
	return rd.play != UI_RADIO_IDLE;
}

bool radio_gate(const char *path) {
	if (!radio_path(path) || rd.resuming) return true;
	ud_station_t s;
	if (!rd.loop || !station_by(path + PREFIX_LEN, &s)) {
		printf("radio: %s: no such station\n", path);
		toast(TR_MARK("Couldn't play this station"));
		return false;
	}
	start(&s);
	return true;
}

/* The engine skipped from the station after an error: it goes back there (paused once it finds no stream), so that
 * the station shown is the one that failed. */
static void back_to_station(void) {
	char want[64];
	path_of(rd.st.uuid, want, sizeof want);
	const ui_actions_t *a = player_ui_actions();
	size_t n = a->queue_count();
	for (size_t i = 0; i < n; i++) {
		const char *p = a->queue_path(i);
		if (!p || strcmp(p, want) != 0) continue;
		rd.resuming = true;
		a->queue_jump(i);
		rd.resuming = false;
		return;
	}
}

bool radio_engine_error(const char *path, const char *message) {
	if (!radio_path(path)) return false;
	bool ours = is_station(path);
	if (strcmp(message, "source gone") == 0) {
		/* Quiet: connecting, reconnecting (the stream is not attached yet), a restored or paused station. */
		if (!ours && rd.back_pending) {
			rd.back_pending = false;
			back_to_station();
		} else if (!ours && rd.play == UI_RADIO_PLAYING) {
			/* The engine went on from the station playing by itself (its track ended): a drop, the station back. */
			failure("the station's track ended");
			back_to_station();
		} else if (ours && rd.play == UI_RADIO_PLAYING) {
			failure("the stream was lost");
		}
		return true;
	}
	bool read_error = strcmp(message, "read error") == 0 || strcmp(message, "seek failed") == 0;
	if (!read_error && strncmp(message, "cannot open: ", 13) != 0) return false;
	printf("radio: the engine: %s\n", message);
	if (!ours) return true;
	rd.back_pending = true; /* the engine goes on to the next track: the station is brought back */
	if (rd.play == UI_RADIO_CONNECTING) give_up(TR_MARK("Couldn't play this station"));
	else if (rd.play != UI_RADIO_IDLE) failure(message);
	return true;
}

void radio_paused(void) {
	if (rd.play == UI_RADIO_IDLE && rd.pid <= 0) return;
	printf("radio: stopped\n");
	stop();
}

void radio_track_started(const char *path) {
	if (!is_station(path) || rd.play == UI_RADIO_IDLE || !rd.attached) return;
	if (rd.play != UI_RADIO_PLAYING) printf("radio: %s: sound\n", rd.st.name);
	rd.play = UI_RADIO_PLAYING;
	rd.failures = 0;
	timer_stop(&rd.retry);
	timer_stop(&rd.tick); /* nothing to watch while it plays: a drop comes as a line, an error or Wi-Fi's change */
	notify();
	player_refresh();
}

/* The badge's format: the stream's, else the one the directory's codec says. */
static void badge_of(const ud_station_t *s, bool live, char *out, size_t cap) {
	const char *format = live && rd.format[0] ? rd.format : "";
	if (!format[0])
		format = strcasecmp(s->codec, "MP3") == 0 ? "mp3" : strncasecmp(s->codec, "AAC", 3) == 0 ? "aac"
				 : strcasecmp(s->codec, "OGG") == 0 || strcasecmp(s->codec, "OPUS") == 0 ? "ogg" : "";
	radio_badge(format, s->codec, live && rd.kbps > 0 ? rd.kbps : s->bitrate, out, cap);
}

bool radio_meta(const char *path, lib_track_t *out) {
	if (!radio_path(path)) return false;
	ud_station_t s;
	if (!station_by(path + PREFIX_LEN, &s)) {
		memset(&s, 0, sizeof s);
		snprintf(s.name, sizeof s.name, "%s", tr("Radio"));
	}
	bool live = is_station(path) && rd.play != UI_RADIO_IDLE;
	memset(out, 0, sizeof *out);
	snprintf(out->path, sizeof out->path, "%s", path);
	COPY(out->title, live && rd.title[0] ? rd.title : s.name);
	COPY(out->artist, s.name);
	logo_key(&s, out->cover);
	badge_of(&s, live, out->format, sizeof out->format);
	return true;
}

bool radio_badge_for(const char *path, char *out, size_t cap) {
	if (!radio_path(path)) return false;
	ud_station_t s;
	if (!station_by(path + PREFIX_LEN, &s)) memset(&s, 0, sizeof s);
	badge_of(&s, is_station(path) && rd.play != UI_RADIO_IDLE, out, cap);
	return true;
}

/* ---- Wi-Fi --------------------------------------------------------------------------------------------------- */

void radio_wifi_changed(bool conn) {
	if (!rd.loop) return;
	bool came = conn && !rd.connected;
	rd.connected = conn;
	if (came) saved_logos();
	if (conn || rd.pid <= 0) return; /* (a start waiting for it: the tick sees it come) */
	printf("radio: the Wi-Fi connection went\n");
	if (rd.play == UI_RADIO_CONNECTING) {
		child_stop();
		wifi_wait_begin(false);
	} else {
		failure("no connection");
	}
}

void radio_wifi_touched(void) {
	if (rd.ours) printf("radio: the person uses Wi-Fi now: it is left as it is\n");
	rd.ours = false;
}

void radio_drop_network(void) {
	if (rd.search) {
		rd.search_state = UI_RADIO_SEARCH_FAILED;
		snprintf(rd.search_msg, sizeof rd.search_msg, "%s", tr("No Wi-Fi"));
		podnet_job_t *j = rd.search;
		rd.search = NULL;
		podnet_cancel(j);
	}
	podnet_job_t *v[JOBS_MAX];
	size_t n = rd.njobs;
	memcpy(v, rd.jobs, n * sizeof *v);
	for (size_t i = 0; i < n; i++) podnet_cancel(v[i]);
	notify();
}

/* ---- the search ------------------------------------------------------------------------------------------------- */

static void search_line(podnet_job_t *j, const pod_line_t *l) {
	if (j != rd.search || l->kind != POD_LINE_STATION || rd.npending == RESULTS_MAX) return;
	from_line(&pending[rd.npending++], l);
}

static void search_end(podnet_job_t *j, podnet_end_t end, const pod_line_t *last) {
	jobs_forget(j);
	if (j != rd.search) return; /* one a newer search replaced, or the network's drop ended */
	rd.search = NULL;
	if (end == PODNET_DONE) {
		memcpy(results, pending, rd.npending * sizeof *results);
		rd.nresults = rd.npending;
		rd.search_state = UI_RADIO_SEARCH_DONE;
		printf("radio: %zu stations found\n", rd.nresults);
		for (size_t i = 0; i < rd.nresults; i++) logo_fetch(&results[i], SEARCH_LOGO);
	} else if (end != PODNET_STOPPED) {
		printf("radio: search failed: %s\n", last ? last->error : "cancelled");
		rd.search_state = UI_RADIO_SEARCH_FAILED;
		snprintf(rd.search_msg, sizeof rd.search_msg, "%s", tr("Search failed"));
	}
	rd.npending = 0;
	notify();
}

void radio_ui_search(const char *text) {
	if (!rd.loop || !text || !text[0]) return;
	podnet_job_t *old[JOBS_MAX];
	size_t n = 0;
	for (size_t i = 0; i < rd.njobs; i++) /* the search before and its logos still to come */
		if (rd.jobs[i] == rd.search || (rd.jobs[i]->kind == PODNET_GET && rd.jobs[i]->tag == SEARCH_LOGO))
			old[n++] = rd.jobs[i];
	rd.search = NULL;
	for (size_t i = 0; i < n; i++) podnet_cancel(old[i]);
	rd.nresults = rd.npending = 0;
	rd.search_msg[0] = '\0';
	podnet_job_t *j = podnet_job(PODNET_RADIO_SEARCH, PODNET_FIRST, text, NULL);
	if (!j) return;
	j->on_line = search_line;
	j->on_end = search_end;
	rd.search = j;
	rd.search_state = UI_RADIO_SEARCH_SEARCHING;
	printf("radio: searching for %s\n", text);
	add_job(j);
	notify();
}

/* ---- the UI's actions ------------------------------------------------------------------------------------------ */

static void to_ui(const ud_station_t *s, bool saved, ui_station_t *out) {
	memset(out, 0, sizeof *out);
	snprintf(out->uuid, sizeof out->uuid, "%s", s->uuid);
	COPY(out->name, s->name);
	radio_station_line(s->country, s->codec, s->bitrate, out->line, sizeof out->line);
	logo_key(s, out->logo);
	out->saved = saved;
}

/* The saved stations, malloc'd (free it); NULL with *n 0 when none or out of memory. */
static ud_station_t *saved_all(size_t *n) {
	*n = 0;
	ud_station_t *all = rd.ud ? malloc(UD_STATIONS_MAX * sizeof *all) : NULL;
	if (all) *n = userdata_stations(rd.ud, all, UD_STATIONS_MAX);
	return all;
}

void radio_ui_state(ui_radio_t *out) {
	memset(out, 0, sizeof *out);
	out->available = rd.ud != NULL;
	out->play = rd.play;
	if (rd.st.uuid[0]) {
		snprintf(out->uuid, sizeof out->uuid, "%s", rd.st.uuid);
		COPY(out->station, rd.st.name);
		logo_key(&rd.st, out->logo);
		badge_of(&rd.st, rd.play != UI_RADIO_IDLE, out->badge, sizeof out->badge);
		if (rd.st.country[0] && out->badge[0])
			snprintf(out->line, sizeof out->line, "%s \xC2\xB7 %s", rd.st.country, out->badge);
		else snprintf(out->line, sizeof out->line, "%s", rd.st.country[0] ? rd.st.country : out->badge);
	}
	if (rd.play != UI_RADIO_IDLE) COPY(out->title, rd.title);
	out->search = rd.search_state;
	snprintf(out->search_msg, sizeof out->search_msg, "%s", rd.search_msg);
}

size_t radio_ui_stations(ui_station_t *out, size_t cap) {
	size_t n;
	ud_station_t *all = saved_all(&n);
	if (n > cap) n = cap;
	for (size_t i = 0; i < n; i++) to_ui(&all[i], true, &out[i]);
	free(all);
	return n;
}

size_t radio_ui_results(ui_station_t *out, size_t cap) {
	size_t n = rd.nresults < cap ? rd.nresults : cap;
	ud_station_t s;
	for (size_t i = 0; i < n; i++)
		to_ui(&results[i], rd.ud && userdata_station_get(rd.ud, results[i].uuid, &s), &out[i]);
	return n;
}

void radio_ui_play(const char *uuid) {
	if (!rd.ud || !uuid) return;
	size_t n, at = SIZE_MAX;
	ud_station_t *all = saved_all(&n);
	for (size_t i = 0; i < n && at == SIZE_MAX; i++)
		if (strcmp(all[i].uuid, uuid) == 0) at = i;
	ud_station_t one;
	bool alone = at == SIZE_MAX && station_by(uuid, &one);
	if (at == SIZE_MAX && !alone) {
		free(all);
		printf("radio: %s: no such station\n", uuid);
		toast(TR_MARK("Couldn't play this station"));
		return;
	}
	size_t count = alone ? 1 : n;
	char (*paths)[64] = malloc(count * sizeof *paths);
	const char **list = malloc(count * sizeof *list);
	if (paths && list) {
		for (size_t i = 0; i < count; i++) {
			path_of(alone ? uuid : all[i].uuid, paths[i], sizeof paths[i]);
			list[i] = paths[i];
		}
		player_ui_actions()->play(list, count, alone ? 0 : at, 0, tr("Radio"), "");
	}
	free(list);
	free(paths);
	free(all);
}

void radio_ui_save(const char *uuid) {
	ud_station_t s;
	if (!rd.ud || !uuid || !station_by(uuid, &s)) return;
	if (!userdata_station_add(rd.ud, &s)) {
		printf("radio: %s: not saved (saved already, or %d saved)\n", s.name, UD_STATIONS_MAX);
		return;
	}
	printf("radio: %s saved\n", s.name);
	logo_fetch(&s, 0);
	notify();
}

void radio_ui_unsave(const char *uuid) {
	if (!rd.ud || !uuid || !userdata_station_remove(rd.ud, uuid)) return;
	printf("radio: %s removed\n", uuid);
	notify();
}

void radio_ui_order(const char *const *uuids, size_t n) {
	if (!rd.ud || !userdata_stations_order(rd.ud, uuids, n)) {
		printf("radio: the order was not taken\n");
		return;
	}
	notify();
}

void radio_verify(int *failures, bool *child, bool *wifi_ours) {
	*failures = rd.failures;
	*child = rd.pid > 0;
	*wifi_ours = rd.ours;
}

/* ---- start and stop -------------------------------------------------------------------------------------------- */

void radio_start(loop_t *loop, userdata_t *ud, const char *work_dir) {
	rd.loop = loop;
	rd.ud = ud;
	snprintf(rd.work_dir, sizeof rd.work_dir, "%s", work_dir ? work_dir : "");
	rd.sweep = lv_timer_create(sweep_logos, SWEEP_MS, NULL);
	if (rd.sweep) lv_timer_set_repeat_count(rd.sweep, 1);
	rd.connected = connected();
	if (rd.connected) saved_logos();
	player_refresh(); /* a station restored: its name, now that its row can be read */
}

void radio_shutdown(void) {
	if (!rd.loop) return;
	child_stop();
	while (reap_poll()) { /* SIGTERM sent; SIGKILL after 1 s */
		struct timespec ts = {0, 10 * 1000000L};
		nanosleep(&ts, NULL);
	}
	timer_stop(&rd.reap_timer);
	timer_stop(&rd.sweep);
	timer_stop(&rd.tick);
	timer_stop(&rd.retry);
	timer_stop(&rd.linger);
	timer_stop(&rd.title_timer);
	rd.play = UI_RADIO_IDLE;
	wifi_back_off(); /* Wi-Fi as it was before, for the next run too */
	rd.loop = NULL;
}

void radio_clock_changed(void) {
	if (!rd.clock_wait || rd.play != UI_RADIO_CONNECTING) return;
	if (wifi_clock_sets() > 0) {
		rd.clock_wait = false;
		rd.clock_retried = true;
		printf("radio: the clock is set: connecting to %s again\n", rd.st.name);
		if (!connected()) wifi_wait_begin(false);
		else if (!spawn(true)) give_up(TR_MARK("Couldn't play this station"));
	} else if (!wifi_clock_coming()) {
		rd.clock_wait = false;
		printf("radio: %s: the clock was not set\n", rd.st.name);
		give_up(TR_MARK("Couldn't play this station"));
	}
}
