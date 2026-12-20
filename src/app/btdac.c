/* The Bluetooth DAC mode (btdac.h). The pump's thread reads the sender's sink PCM through a source
 * that reopens it when the UI thread names another; the UI thread follows bt.c's events, starts and
 * stops the thread, and owns the volume and the prefs.
 *
 * Shared state, under `mu`: what the thread reports (the pump's status, a sink that would not open,
 * a failed set-up), the stop request, and the sink the pump is to read (an address and a rate, with
 * a generation number that each change bumps). The thread opens and closes the sink itself: btsink
 * is not shared. */
#include "src/app/btdac.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

#include "lvgl.h"
#include "src/app/bt.h"
#include "src/app/btdacvol.h"
#include "src/app/duties.h"
#include "src/app/player.h"
#include "src/app/sound.h"
#include "src/app/usbdac.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/device/btsink.h"
#include "src/device/volume.h"
#include "src/engine/output.h"
#include "src/ui/fonts/icons.h"

#define DEFAULT_LIMIT 25     /* btdac.volume_limit's (provisional, as dac.volume's: the device session sets it) */
#define VOLUME_SAVE_MS 2000  /* as the player's: quiet time after the last change before saving */
#define CONTROL_WAIT_MS 3000 /* bound optimistic playback state while awaiting the phone's Status */
#define SINK_RETRY_MS 1000   /* a sink PCM that would not open, or went, is tried again after this */
#define SINK_TRIES 4         /* failed opens SINK_RETRY_MS apart (3 s) before the sink is refused */
#define SINK_SLOW_MS 10000   /* a refused sink is tried again this often (and logs no more than that) */
#define PCM_BUFFER_US 80000  /* the pump's ALSA buffer and period, as the USB DAC's */
#define PCM_PERIOD_US 20000
#define MAX_DEVICES 32
#define MAX_PAIRED 3

static struct {
	/* Shared with the thread, under mu. */
	pthread_mutex_t mu;
	pthread_cond_t cv; /* wakes the thread's waits for a stop */
	bool stop;
	bool failed; /* the thread could not set the pump up */
	dacpump_status_t st;
	bool sink_refused; /* the sink PCM would not open in SINK_TRIES: "Format not supported" */
	char want[18]; /* the sender whose sink PCM the pump reads, "" none */
	uint32_t want_rate;
	unsigned gen; /* bumped at each change of want */
	/* The UI thread's. */
	bool ready; /* the eventfd on the loop, the cond on CLOCK_MONOTONIC */
	loop_t *loop;
	int efd;
	pthread_t thread;
	bool joinable;
	bool on, starting; /* on: the receiver is up */
	char error[128];
	bool applied; /* the DAC is at the mode's level (from the receiver's answer until the stop) */
	char sender[18]; /* connected for audio, or in its BTDAC_REOPEN_MS; "" none */
	char codec[8];
	uint32_t rate;
	bool sender_playing, has_player;
	bool reported_playing; /* last phone status; sender_playing may be the latest local request */
	char title[128], artist[128];
	btdacvol_t vol;
	bool prefs_read;
	ui_dac_volume_mode_t mode;
	int volume, limit;
	lv_timer_t *save_timer, *reopen_timer, *control_timer;
} b = {.mu = PTHREAD_MUTEX_INITIALIZER, .efd = -1, .volume = DEFAULT_LIMIT, .limit = DEFAULT_LIMIT};

static uint64_t mono_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static bool same(const char *a, const char *b) {
	return a[0] && b[0] && strcasecmp(a, b) == 0;
}

static const char *phase_name(dacpump_phase_t p) {
	return p == DP_STREAMING ? "streaming" : p == DP_HELD ? "held" : "idle";
}

/* ---- the pump's thread ------------------------------------------------------------ */

/* The pump's source: the sink PCM the UI thread names, opened on this thread. */
typedef struct {
	btsink_t *sink;
	char addr[18];
	unsigned gen;      /* the generation open (or tried) */
	uint64_t retry_at; /* no sink: when to try the open again */
	int fails;         /* opens failed in a row */
} sink_src_t;

/* The UI thread's on_event reads the state again. */
static void post(void) {
	uint64_t one = 1;
	ssize_t n = write(b.efd, &one, sizeof one);
	(void)n; /* only fails at a count of 2^64 - 1 */
}

/* Waits ms, or until btdac_stop asks: true when it has. */
static bool wait_ms(uint32_t ms) {
	struct timespec dl;
	clock_gettime(CLOCK_MONOTONIC, &dl);
	dl.tv_sec += (time_t)(ms / 1000u);
	dl.tv_nsec += (long)(ms % 1000u) * 1000000L;
	if (dl.tv_nsec >= 1000000000L) {
		dl.tv_sec++;
		dl.tv_nsec -= 1000000000L;
	}
	pthread_mutex_lock(&b.mu);
	while (!b.stop && pthread_cond_timedwait(&b.cv, &b.mu, &dl) != ETIMEDOUT) {
	}
	bool stop = b.stop;
	pthread_mutex_unlock(&b.mu);
	return stop;
}

/* The sink refused, or no longer: the page's error follows. */
static void set_refused(bool refused) {
	pthread_mutex_lock(&b.mu);
	bool changed = b.sink_refused != refused;
	b.sink_refused = refused;
	pthread_mutex_unlock(&b.mu);
	if (changed) post();
}

static void open_sink(sink_src_t *s, uint32_t rate, uint64_t now) {
	s->sink = btsink_open(s->addr, rate);
	if (s->sink) {
		printf("btdac: reading %s at %u Hz\n", s->addr, (unsigned)rate);
		s->fails = 0;
		set_refused(false);
	} else { /* btsink printed why */
		if (++s->fails == SINK_TRIES) {
			printf("btdac: %s's sink PCM would not open in %d tries: refused\n", s->addr, SINK_TRIES);
			set_refused(true);
		}
		s->retry_at = now + (s->fails >= SINK_TRIES ? SINK_SLOW_MS : SINK_RETRY_MS);
	}
	fflush(stdout);
}

/* As dacpump_src_t's read: another sink named closes the old one and opens it (0 this time); none
 * named, -1. A sink that went (-1) or would not open is tried again SINK_RETRY_MS later, or SINK_SLOW_MS
 * once it is refused. */
static long src_read(void *ud, int32_t *frames, long max_frames) {
	sink_src_t *s = ud;
	pthread_mutex_lock(&b.mu);
	unsigned gen = b.gen;
	uint32_t rate = b.want_rate;
	char addr[18];
	memcpy(addr, b.want, sizeof addr);
	pthread_mutex_unlock(&b.mu);
	uint64_t now = mono_ms();
	if (gen != s->gen) {
		btsink_close(s->sink);
		s->sink = NULL;
		s->gen = gen;
		memcpy(s->addr, addr, sizeof s->addr);
		s->fails = 0;
		set_refused(false);
		if (!s->addr[0]) return -1;
		open_sink(s, rate, now);
		return s->sink ? 0 : -1;
	}
	if (!s->sink) {
		if (!s->addr[0] || now < s->retry_at) return -1;
		open_sink(s, rate, now);
		return s->sink ? 0 : -1;
	}
	long n = btsink_read(s->sink, frames, max_frames);
	if (n < 0) {
		printf("btdac: %s's sink PCM went\n", s->addr);
		fflush(stdout);
		btsink_close(s->sink);
		s->sink = NULL;
		s->retry_at = now + SINK_RETRY_MS;
	}
	return n;
}

static uint32_t src_rate(void *ud) {
	const sink_src_t *s = ud;
	return s->sink ? btsink_rate(s->sink) : 0;
}

static void *run(void *arg) {
	(void)arg;
	if (!dacpump_raise_priority()) printf("btdac: cannot raise the pump's priority\n");
	sink_src_t s = {.sink = NULL};
	pthread_mutex_lock(&b.mu);
	s.gen = b.gen;
	memcpy(s.addr, b.want, sizeof s.addr);
	pthread_mutex_unlock(&b.mu);
	dacpump_src_t src = {.read = src_read, .rate = src_rate, .ud = &s};
	output_t *out = output_alsa_create_latency(NULL, PCM_BUFFER_US, PCM_PERIOD_US);
	dacpump_t *pump = out ? dacpump_create(&src, out) : NULL;
	if (pump) {
		for (;;) {
			uint32_t wait = dacpump_step(pump, mono_ms());
			if (dacpump_changed(pump)) {
				dacpump_status_t st;
				dacpump_status(pump, &st);
				pthread_mutex_lock(&b.mu);
				/* no_host is the source's -1 (no sender): nothing the page shows */
				bool shown = st.phase != b.st.phase || st.rate != b.st.rate || st.refused != b.st.refused;
				b.st = st;
				pthread_mutex_unlock(&b.mu);
				if (shown) {
					printf("btdac: %s %u Hz%s\n", phase_name(st.phase), (unsigned)st.rate, st.refused ? " refused" : "");
					fflush(stdout);
					post();
				}
			}
			if (wait_ms(wait)) break;
		}
		dacpump_destroy(pump); /* the PCM closes */
	} else {
		printf("btdac: cannot start: out of memory\n");
	}
	if (out) out->ops->destroy(out);
	btsink_close(s.sink);
	pthread_mutex_lock(&b.mu);
	b.st = (dacpump_status_t){.phase = DP_IDLE};
	b.sink_refused = false;
	b.failed = !pump;
	pthread_mutex_unlock(&b.mu);
	fflush(stdout);
	post();
	return NULL;
}

/* ---- the UI thread ------------------------------------------------------------------ */

static int pref_level(const char *key, int dflt) {
	const char *s = prefs_get(key, "");
	char *end;
	long v = strtol(s, &end, 10);
	return *s && !*end && v >= 0 && v <= 100 ? (int)v : dflt;
}

static void read_prefs(void) {
	if (b.prefs_read) return;
	b.prefs_read = true;
	b.limit = pref_level("btdac.volume_limit", DEFAULT_LIMIT);
	b.volume = pref_level("btdac.volume", DEFAULT_LIMIT);
	b.mode = strcmp(prefs_get("btdac.volume_mode", "independent"), "host") == 0 ? UI_DAC_HOST : UI_DAC_INDEPENDENT;
}

static bool ldac_pref(void) {
	return strcmp(prefs_get("btdac.ldac", "0"), "1") == 0;
}

static void save_level(const char *key, int v) {
	char s[16];
	snprintf(s, sizeof s, "%d", v);
	prefs_set(key, s);
}

static void save_volume_due(lv_timer_t *t) {
	(void)t;
	b.save_timer = NULL; /* a repeat count of 1: LVGL deletes it after this */
	save_level("btdac.volume", b.volume);
}

static void save_volume_soon(void) {
	if (b.save_timer) {
		lv_timer_reset(b.save_timer);
		return;
	}
	b.save_timer = lv_timer_create(save_volume_due, VOLUME_SAVE_MS, NULL);
	if (b.save_timer) lv_timer_set_repeat_count(b.save_timer, 1);
	else save_level("btdac.volume", b.volume);
}

/* The pump reads addr's sink PCM at rate from its next read ("" none). */
static void want(const char *addr, uint32_t rate) {
	pthread_mutex_lock(&b.mu);
	snprintf(b.want, sizeof b.want, "%s", addr);
	b.want_rate = rate;
	b.gen++;
	pthread_mutex_unlock(&b.mu);
}

/* The DAC at the mode's level, and the bar to match. */
static void apply_level(void) {
	b.applied = true;
	int level = btdac_level();
	if (!player_apply_dac_volume(level)) printf("btdac: cannot set the hardware volume\n");
	ui_status_volume_host(b.mode == UI_DAC_HOST);
	if (b.mode == UI_DAC_INDEPENDENT) ui_status_volume(level);
}

/* Standby and the page, from the thread's report. */
static void report(void) {
	pthread_mutex_lock(&b.mu);
	bool busy = b.st.phase != DP_IDLE; /* streaming, or the PCM in its 30 s */
	pthread_mutex_unlock(&b.mu);
	duties_set_dac(b.on && busy);
	ui_btdac_changed();
}

static void reopen_timer_stop(void) {
	if (b.reopen_timer) lv_timer_delete(b.reopen_timer);
	b.reopen_timer = NULL;
}

static void control_timer_stop(void) {
	if (b.control_timer) lv_timer_delete(b.control_timer);
	b.control_timer = NULL;
}

/* A command with no matching Status must not leave the UI in an assumed state forever. */
static void control_due(lv_timer_t *t) {
	(void)t;
	b.control_timer = NULL;
	b.sender_playing = b.reported_playing;
	ui_btdac_changed();
}

static void control_timer_start(void) {
	if (b.control_timer) {
		lv_timer_reset(b.control_timer);
		return;
	}
	b.control_timer = lv_timer_create(control_due, CONTROL_WAIT_MS, NULL);
	if (b.control_timer) lv_timer_set_repeat_count(b.control_timer, 1);
	else b.sender_playing = b.reported_playing;
}

/* The sender gone, or let go: Waiting. The DAC stays at its level until the next. */
static void sender_clear(void) {
	b.sender[0] = b.codec[0] = b.title[0] = b.artist[0] = '\0';
	b.rate = 0;
	b.sender_playing = b.reported_playing = b.has_player = false;
	control_timer_stop();
	reopen_timer_stop();
	want("", 0);
}

/* The sender's sink PCM did not come back: it has gone. */
static void reopen_due(lv_timer_t *t) {
	(void)t;
	b.reopen_timer = NULL; /* a repeat count of 1: LVGL deletes it after this */
	printf("btdac: %s did not come back: waiting\n", b.sender);
	sender_clear();
	ui_btdac_changed();
}

/* BT_EV_DEVICES while the sender's sink PCM is away: its device disconnected is no codec change, so
 * Waiting now rather than at the window's end. */
static void sender_left(void) {
	if (!b.reopen_timer) return;
	bt_device_t d[MAX_DEVICES];
	size_t n = btstack_devices(d, MAX_DEVICES);
	for (size_t i = 0; i < n; i++) {
		if (same(d[i].addr, b.sender) && d[i].connected) return;
	}
	printf("btdac: %s disconnected: waiting\n", b.sender);
	sender_clear();
	ui_btdac_changed();
}

static void end_mode(const char *error);

/* The thread's eventfd: its status, or a set-up that failed (the mode ends). */
static void on_event(int fd, short revents, void *ud) {
	(void)revents;
	(void)ud;
	uint64_t n;
	ssize_t got = read(fd, &n, sizeof n);
	(void)got; /* only this reads it: a count of posts, any number of them */
	pthread_mutex_lock(&b.mu);
	bool failed = b.failed;
	pthread_mutex_unlock(&b.mu);
	if (failed && btdac_on()) {
		end_mode(TR_MARK("Couldn't start Bluetooth DAC"));
		return;
	}
	report();
}

/* Once: the eventfd on the loop, and the cond's clock. */
static bool ready(loop_t *loop) {
	if (b.ready) return true;
	if (!loop) return false;
	pthread_condattr_t a;
	pthread_condattr_init(&a);
	pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
	bool ok = pthread_cond_init(&b.cv, &a) == 0;
	pthread_condattr_destroy(&a);
	if (!ok) return false;
	b.efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (b.efd < 0 || !loop_add(loop, b.efd, POLLIN, on_event, NULL)) {
		if (b.efd >= 0) close(b.efd);
		b.efd = -1;
		pthread_cond_destroy(&b.cv);
		return false;
	}
	b.ready = true;
	b.loop = loop;
	return true;
}

/* The mode down (btdac_stop, or a failure with error): the receiver off, the thread joined, the
 * player's level back on the DAC. */
static void end_mode(const char *error) {
	if (!btdac_on()) return;
	b.on = b.starting = false;
	if (error) snprintf(b.error, sizeof b.error, "%s", tr(error)); /* callers pass TR_MARK literals */
	bt_receiver(false); /* the sender let go; the stack as bt.on says */
	if (b.joinable) {
		pthread_mutex_lock(&b.mu);
		b.stop = true;
		pthread_cond_signal(&b.cv);
		pthread_mutex_unlock(&b.mu);
		pthread_join(b.thread, NULL);
		b.joinable = false;
	}
	sender_clear();
	if (b.save_timer) {
		lv_timer_delete(b.save_timer);
		b.save_timer = NULL;
		save_level("btdac.volume", b.volume);
	}
	if (b.applied) { /* the player's level back on the DAC */
		b.applied = false;
		ui_status_volume_host(false);
		if (!player_apply_dac_volume(player_volume())) printf("btdac: cannot set the hardware volume\n");
		ui_status_volume(player_user_level());
	}
	sound_output_jack(); /* the filter the mode may have left (one DAC mode at a time: the jack's again) */
	printf("btdac: off%s%s\n", error ? ": " : "", error ? error : "");
	fflush(stdout);
	report();
}

bool btdac_start(loop_t *loop) {
	if (btdac_on()) return false;
	if (usbdac_on()) { /* one DAC mode at a time */
		printf("btdac: not started: the USB DAC is on\n");
		return false;
	}
	read_prefs();
	b.error[0] = '\0';
	bool ok = ready(loop);
	if (ok) {
		player_release_for_dac(); /* the pump retries a busy card for 2 s: no wait for the engine */
		sender_clear();
		btdacvol_connected(&b.vol, -1); /* the initial sender step until its PCM appears */
		pthread_mutex_lock(&b.mu);
		b.stop = b.failed = b.sink_refused = false;
		b.st = (dacpump_status_t){.phase = DP_IDLE};
		pthread_mutex_unlock(&b.mu);
		ok = pthread_create(&b.thread, NULL, run, NULL) == 0;
		b.joinable = ok;
	}
	if (!ok) {
		printf("btdac: cannot start the thread\n");
		snprintf(b.error, sizeof b.error, "%s", tr("Couldn't start Bluetooth DAC"));
		ui_btdac_changed();
		return false;
	}
	b.starting = true;
	printf("btdac: starting\n");
	ui_btdac_changed();
	bt_receiver(true); /* its answer comes to btdac_event (at once, when the stack is not running) */
	return btdac_on();
}

void btdac_stop(void) {
	end_mode(NULL);
}

bool btdac_on(void) {
	return b.on || b.starting;
}

/* BT_EV_RECEIVER: the mode is on, or it ends with the error. */
static void receiver_answer(const bt_event_t *ev) {
	if (!ev->ok) {
		printf("btdac: the receiver: %s\n", ev->error);
		end_mode(TR_MARK("Couldn't start Bluetooth DAC"));
		return;
	}
	if (b.on) return; /* up again after a wake */
	b.starting = false;
	b.on = true;
	printf("btdac: on\n");
	apply_level();
	report();
}

static void sink_up(const bt_event_t *ev) {
	/* Its PCM back within BTDAC_REOPEN_MS (a codec change): the same sender, the volume as it was. */
	bool back = same(b.sender, ev->addr) && b.reopen_timer;
	reopen_timer_stop();
	if (!back) {
		b.title[0] = b.artist[0] = '\0';
		b.sender_playing = b.reported_playing = b.has_player = false;
		control_timer_stop();
		btdacvol_connected(&b.vol, ev->raw);
	}
	snprintf(b.sender, sizeof b.sender, "%s", ev->addr);
	snprintf(b.codec, sizeof b.codec, "%s", ev->codec);
	b.rate = ev->sink_rate;
	printf("btdac: %s %s, %s %u Hz, volume %d\n", ev->addr, back ? "back" : "up", ev->codec, (unsigned)ev->sink_rate,
		   ev->raw);
	want(ev->addr, ev->sink_rate);
	if (b.applied) apply_level();
	ui_btdac_changed();
}

static void sink_down(const bt_event_t *ev) {
	if (!same(b.sender, ev->addr) || b.reopen_timer) return;
	printf("btdac: %s's sink PCM went: it may come back for %d ms\n", ev->addr, BTDAC_REOPEN_MS);
	want("", 0);      /* nothing to open meanwhile: sink_up names it again */
	b.reopen_timer = lv_timer_create(reopen_due, BTDAC_REOPEN_MS, NULL);
	if (b.reopen_timer) lv_timer_set_repeat_count(b.reopen_timer, 1);
	else sender_clear();
	ui_btdac_changed();
}

void btdac_event(const bt_event_t *ev) {
	if (!btdac_on()) return;
	switch (ev->type) {
	case BT_EV_RECEIVER: receiver_answer(ev); break;
	case BT_EV_SINK_UP: sink_up(ev); break;
	case BT_EV_SINK_DOWN: sink_down(ev); break;
	case BT_EV_SINK_VOLUME:
		if (!same(b.sender, ev->addr)) break;
		btdacvol_sender(&b.vol, ev->raw);
		printf("btdac: the sender's volume %d\n", ev->raw);
		if (b.applied) apply_level();
		ui_btdac_changed();
		break;
	case BT_EV_SINK_PLAYER:
		if (!same(b.sender, ev->addr)) break;
		snprintf(b.title, sizeof b.title, "%s", ev->title);
		snprintf(b.artist, sizeof b.artist, "%s", ev->artist);
		b.has_player = ev->has_player;
		if (!ev->has_player) {
			control_timer_stop();
			b.sender_playing = b.reported_playing = false;
		} else {
			if (ev->status_reported) {
				b.reported_playing = ev->playing;
				if (b.control_timer && ev->playing == b.sender_playing) control_timer_stop();
			}
			/* Metadata echoes and older intermediate Status updates cannot undo the latest request. */
			if (!b.control_timer) b.sender_playing = b.reported_playing = ev->playing;
		}
		ui_btdac_changed();
		break;
	case BT_EV_DEVICES: /* the names, the paired senders */
		sender_left();
		ui_btdac_changed();
		break;
	default: break;
	}
}

/* The device's name from the stack's list, else its address. */
static void name_of(const bt_device_t *d, size_t n, const char *addr, char *out, size_t cap) {
	for (size_t i = 0; i < n; i++) {
		if (same(d[i].addr, addr) && d[i].name[0]) {
			snprintf(out, cap, "%s", d[i].name);
			return;
		}
	}
	snprintf(out, cap, "%s", addr);
}

void btdac_state(ui_btdac_state_t *out) {
	read_prefs();
	memset(out, 0, sizeof *out);
	out->on = b.on;
	out->starting = b.starting;
	pthread_mutex_lock(&b.mu);
	dacpump_status_t st = b.st;
	bool refused = st.refused || b.sink_refused;
	pthread_mutex_unlock(&b.mu);
	out->playing = b.on && st.phase == DP_STREAMING;
	bt_device_t d[MAX_DEVICES];
	size_t n = btstack_devices(d, MAX_DEVICES); /* none while the stack is down */
	out->connected = b.sender[0] != '\0';
	if (out->connected) {
		name_of(d, n, b.sender, out->sender, sizeof out->sender);
		snprintf(out->codec, sizeof out->codec, "%s", b.codec);
		out->rate = b.rate;
		snprintf(out->title, sizeof out->title, "%s", b.title);
		snprintf(out->artist, sizeof out->artist, "%s", b.artist);
		out->sender_playing = b.sender_playing;
		out->has_player = b.has_player;
	}
	out->mode = b.mode;
	out->independent = b.mode == UI_DAC_INDEPENDENT;
	out->level = btdac_level();
	out->limit = b.limit;
	out->ldac = ldac_pref();
	/* The stack's order: connected first, then paired, each as found. */
	for (size_t i = 0; i < n && out->npaired < MAX_PAIRED; i++) {
		if (!d[i].paired || !d[i].sender) continue;
		const bt_device_t *p = &d[i];
		/* %.63s: name is a char[64], which GCC's truncation check does not see through p */
		snprintf(out->paired[out->npaired++], sizeof out->paired[0], "%.63s", p->name[0] ? p->name : p->addr);
	}
	const char *error = b.error[0] ? b.error : b.on && refused ? tr("Format not supported") : "";
	snprintf(out->error, sizeof out->error, "%s", error);
}

void btdac_volume_key(int delta, bool popup) {
	if (!btdac_on() || delta == 0) return;
	if (b.mode == UI_DAC_HOST && (!b.on || !b.sender[0] || b.reopen_timer)) return;
	if (b.mode == UI_DAC_INDEPENDENT) {
		int v = b.volume + delta;
		b.volume = v < 0 ? 0 : v > 100 ? 100 : v;
		save_volume_soon();
	} else {
		int raw = btdacvol_step(&b.vol, delta > 0 ? 1 : -1);
		btstack_sink_volume(raw); /* the sender's slider follows; its echo is not its change */
	}
	if (b.mode == UI_DAC_HOST) return; /* the phone owns the level and its feedback */
	int level = btdac_level();
	if (b.applied && !player_apply_dac_volume(level)) ui_toast_icon(ICON_SPEAKER_HIGH, tr("Volume control unavailable"));
	else if (popup) ui_volume_popup(level, 100);
	ui_status_volume(level);
	ui_btdac_changed();
}

void btdac_control(bt_player_cmd_t c) {
	if (!b.on || !b.sender[0] || !b.has_player) return; /* a sender without a player: nothing */
	if (c != BT_CMD_PLAYPAUSE && c != BT_CMD_NEXT && c != BT_CMD_PREV) return;
	if (c == BT_CMD_PLAYPAUSE) {
		b.sender_playing = !b.sender_playing;
		c = b.sender_playing ? BT_CMD_PLAY : BT_CMD_PAUSE;
		control_timer_start();
		ui_btdac_changed();
	}
	btstack_sink_control(c);
}

void btdac_set_ldac(bool on) {
	if (on == ldac_pref()) return;
	prefs_set("btdac.ldac", on ? "1" : "0");
	printf("btdac: LDAC %s\n", on ? "on" : "off");
	if (btdac_on()) bt_receiver_restart();
	report();
}

void btdac_set_limit(int level) {
	read_prefs();
	b.limit = level < 0 ? 0 : level > 100 ? 100 : level;
	save_level("btdac.volume_limit", b.limit);
	if (b.applied) apply_level();
	ui_btdac_changed();
}

void btdac_set_volume_mode(ui_dac_volume_mode_t mode) {
	read_prefs();
	if (mode != UI_DAC_INDEPENDENT && mode != UI_DAC_HOST) return;
	b.mode = mode;
	prefs_set("btdac.volume_mode", mode == UI_DAC_HOST ? "host" : "independent");
	if (b.applied) apply_level();
	ui_btdac_changed();
}

void btdac_set_level(int level) {
	if (!btdac_on() || b.mode != UI_DAC_INDEPENDENT) return;
	b.volume = level < 0 ? 0 : level > 100 ? 100 : level;
	save_volume_soon();
	if (b.applied) apply_level();
	ui_btdac_changed();
}

int btdac_level(void) {
	read_prefs();
	return b.mode == UI_DAC_HOST ? b.limit : b.volume;
}

dacpump_phase_t btdac_phase(void) {
	pthread_mutex_lock(&b.mu);
	dacpump_phase_t p = b.on ? b.st.phase : DP_IDLE;
	pthread_mutex_unlock(&b.mu);
	return p;
}
