/* The USB DAC mode (usbdac.h). The mode's thread enters, runs the pump and leaves; the UI
 * thread starts and stops it, reads its state and owns the volume and the prefs.
 *
 * Shared state: `mu` guards what the thread reports (on, starting, the pump's status, the
 * error) and the stop request; `dev_mu` guards the device calls both threads make (the media
 * keys, the charge bit). The pump's loop never takes dev_mu, so the charge bit's write on the UI
 * thread cannot hold up the audio, and neither lock is taken with the other held. A key press
 * only queues: hidkeys' own thread waits for the host. */
#include "src/app/usbdac.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

#include "lvgl.h"
#include "src/app/bt.h"
#include "src/app/duties.h"
#include "src/app/player.h"
#include "src/app/sound.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/device/charger.h"
#include "src/device/hidkeys.h"
#include "src/device/otgnak.h"
#include "src/device/uacnode.h"
#include "src/device/usbgadget.h"
#include "src/device/volume.h"
#include "src/engine/output.h"
#include "src/ui/fonts/icons.h"

#define DEFAULT_LEVEL 25    /* dac.volume's and dac.volume_limit's (provisional: the device session sets it) */
#define VOLUME_SAVE_MS 2000 /* as the player's: quiet time after the last change before saving */
#define NODE_WAIT_MS 2000   /* /dev/uac_sa appears at the bind: this long is allowed */
#define NODE_WAIT_STEP_MS 50
#define PCM_BUFFER_US 80000 /* the pump's ALSA buffer and period */
#define PCM_PERIOD_US 20000
#define LEVEL_WAIT_MS 10    /* the thread's look for the mode's level, before the pump's first step */
#define BOOT_ROLE "NormalDRP" /* the role the boot sets: what a crash in the mode is put back to */

static struct {
	/* The thread's report, under mu. */
	pthread_mutex_t mu;
	pthread_cond_t cv; /* wakes the thread's waits for a stop */
	bool on, starting, stop;
	bool level_set; /* the UI thread has put the DAC at the mode's level: the pump may open the PCM */
	uint64_t ended; /* when the thread last ended (mono_ms), 0 never */
	dacpump_status_t st;
	char error[128];
	/* The device calls, under dev_mu. */
	pthread_mutex_t dev_mu;
	hidkeys_t *hid;
	bool charge;     /* dac.charge (the UI thread writes it) */
	bool dev_active; /* between the entry's charge step and the leaving's: the charge bit is the mode's */
	bool held;       /* charging is held off by the mode */
	/* The UI thread's. */
	bool ready; /* the eventfd on the loop, the cond on CLOCK_MONOTONIC */
	loop_t *loop;
	int efd;
	pthread_t thread;
	bool joinable;
	bool applied; /* the DAC is at the mode's level (from the start's end until the stop) */
	bool host;    /* the UDC reads configured */
	bool prefs_read;
	ui_dac_volume_mode_t mode;
	int volume, limit;
	lv_timer_t *save_timer;
} u = {.mu = PTHREAD_MUTEX_INITIALIZER, .dev_mu = PTHREAD_MUTEX_INITIALIZER, .efd = -1, .volume = DEFAULT_LEVEL,
	.limit = DEFAULT_LEVEL};

static uint64_t mono_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static const char *phase_name(dacpump_phase_t p) {
	return p == DP_STREAMING ? "streaming" : p == DP_HELD ? "held" : "idle";
}

/* ---- the mode's thread ------------------------------------------------------------ */

/* Whether the UI thread has put the DAC at the mode's level (on_event). Until then the hardware is at the
 * jack's level, with high gain if the user has it on. */
static bool level_set(void) {
	pthread_mutex_lock(&u.mu);
	bool set = u.level_set;
	pthread_mutex_unlock(&u.mu);
	return set;
}

/* What one run of the mode holds, for the leaving. */
typedef struct {
	char role[32]; /* the USB-C role found, put back at the end; "" not read */
	bool gadget;   /* usbg_dac_up succeeded */
	uacnode_t *node;
	dacpump_src_t src;
	output_t *out;
	dacpump_t *pump;
} dac_run_t;

/* The UI thread's on_event reads the state again. */
static void post(void) {
	uint64_t one = 1;
	ssize_t n = write(u.efd, &one, sizeof one);
	(void)n; /* only fails at a count of 2^64 - 1 */
}

/* Waits ms, or until usbdac_stop asks: true when it has. */
static bool wait_ms(uint32_t ms) {
	struct timespec dl;
	clock_gettime(CLOCK_MONOTONIC, &dl);
	dl.tv_sec += (time_t)(ms / 1000u);
	dl.tv_nsec += (long)(ms % 1000u) * 1000000L;
	if (dl.tv_nsec >= 1000000000L) {
		dl.tv_sec++;
		dl.tv_nsec -= 1000000000L;
	}
	pthread_mutex_lock(&u.mu);
	while (!u.stop && pthread_cond_timedwait(&u.cv, &u.mu, &dl) != ETIMEDOUT) {
	}
	bool stop = u.stop;
	pthread_mutex_unlock(&u.mu);
	return stop;
}

/* usbg_dac_up's: the media keys on functionfs, before the bind. */
static bool hid_ready(const char *ffs_dir, void *ud) {
	(void)ud;
	hidkeys_t *h = hidkeys_start(ffs_dir);
	if (!h) return false;
	pthread_mutex_lock(&u.dev_mu);
	u.hid = h;
	pthread_mutex_unlock(&u.dev_mu);
	return true;
}

/* usbg_dac_up's on a failure, and usbg_dac_down's: called with adbd stopped and the gadget
 * unbound, before the umount (functionfs can be unmounted once its files close). */
static void hid_stop(void *ud) {
	(void)ud;
	pthread_mutex_lock(&u.dev_mu);
	hidkeys_t *h = u.hid;
	u.hid = NULL; /* no press after this; one under way finished before the lock was ours */
	pthread_mutex_unlock(&u.dev_mu);
	hidkeys_stop(h);
}

/* Under dev_mu: charging held off (hold) or on again. A bit that cannot be cleared leaves the
 * battery charging, which is harmless: only the power light then shows external power. */
static void set_hold_locked(bool hold) {
	bool ok = charger_hold(CHARGER_HOLD_DAC, hold);
	if (!ok) printf("dac: cannot %s charging\n", hold ? "hold off" : "resume");
	u.held = hold && ok;
}

static long src_read(void *ud, int32_t *frames, long max_frames) {
	return uacnode_read(ud, frames, max_frames);
}

static uint32_t src_rate(void *ud) {
	return uacnode_rate(ud);
}

/* The entry (spec §3), in order: false at the first step that fails, with why (why "": a stop
 * came first). What was done is in r, for leave. The gadget carries the media keys in both
 * volume modes. */
static bool enter(dac_run_t *r, char *why, size_t cap) {
	if (!usbg_role_get(r->role, sizeof r->role)) {
		r->role[0] = '\0';
		snprintf(why, cap, "cannot read the USB-C role");
		return false;
	}
	if (!usbg_role_set("Sink")) {
		snprintf(why, cap, "cannot set the USB-C role to Sink");
		return false;
	}
	pthread_mutex_lock(&u.dev_mu);
	u.dev_active = true;
	if (!u.charge) set_hold_locked(true);
	pthread_mutex_unlock(&u.dev_mu);
	char err[48];
	if (!usbg_dac_up(hid_ready, hid_stop, NULL, err, sizeof err)) {
		snprintf(why, cap, "the gadget: %s", err);
		return false;
	}
	r->gadget = true;
	for (int waited = 0; !(r->node = uacnode_open()); waited += NODE_WAIT_STEP_MS) {
		if (waited >= NODE_WAIT_MS) {
			snprintf(why, cap, "no /dev/uac_sa after %d ms", NODE_WAIT_MS);
			return false;
		}
		if (wait_ms(NODE_WAIT_STEP_MS)) return false;
	}
	r->src = (dacpump_src_t){.read = src_read, .rate = src_rate, .ud = r->node};
	r->out = output_alsa_create_latency(NULL, PCM_BUFFER_US, PCM_PERIOD_US);
	if (!r->out || !(r->pump = dacpump_create(&r->src, r->out))) {
		snprintf(why, cap, "out of memory");
		return false;
	}
	return true;
}

/* The leaving (spec §3), also after a failed entry: each step whatever the last one did. */
static void leave(dac_run_t *r) {
	if (r->pump) dacpump_destroy(r->pump); /* the PCM closes */
	if (r->out) r->out->ops->destroy(r->out);
	uacnode_close(r->node);
	/* The media keys' files close inside usbg_dac_down, after adbd's SIGSTOP and the unbind: their
	 * last close unregisters the gadget on 4.4's f_fs, and adbd, running, would bind adb_demo again
	 * at once with the half-removed links (the device's bind failures until a reboot). A failed
	 * start's usbg_dac_up has closed them already. */
	if (!r->gadget) hid_stop(NULL);
	else if (!usbg_dac_down(hid_stop, NULL) && !usbg_dac_down(NULL, NULL))
		printf("dac: the gadget did not all go back (its steps are logged above)\n");
	if (r->role[0] && !usbg_role_set(r->role)) printf("dac: cannot put the USB-C role back to %s\n", r->role);
	pthread_mutex_lock(&u.dev_mu);
	if (u.dev_active) set_hold_locked(false);
	u.dev_active = false;
	pthread_mutex_unlock(&u.dev_mu);
}

static void *run(void *arg) {
	(void)arg;
	if (!dacpump_raise_priority()) printf("dac: cannot raise the pump's priority\n");
	dac_run_t r = {.node = NULL};
	char why[96] = "";
	bool up = enter(&r, why, sizeof why);
	if (up) {
		pthread_mutex_lock(&u.mu);
		u.starting = false;
		u.on = true;
		pthread_mutex_unlock(&u.mu);
		printf("dac: on (role was %s)\n", r.role);
		/* The controller's IN NAK interrupt, off once the feedback endpoint has its frame
		 * (otgnak.h): each pass, so a stream start's storm lasts one wait at most. */
#if defined(R1_TARGET)
		if (!otgnak_open()) printf("dac: cannot map the USB controller; its NAK interrupt stays on\n");
#endif
		fflush(stdout);
		post();
		for (;;) {
			/* The pump reads and writes nothing before the UI thread has put the mode's level on the DAC. */
			bool stepped = level_set();
			uint32_t wait = stepped ? dacpump_step(r.pump, mono_ms()) : LEVEL_WAIT_MS;
			dacpump_status_t st;
			dacpump_status(r.pump, &st);
			/* Only after a step this pass (before one the status says nothing) and while a host has the gadget configured
			 * (the node answered): the driver rewrites DIEPMSK at a reset and an enumeration, when a read-modify-write from
			 * here could drop a bit it has just set, and with no host the controller's clock may be gated. A reset inside the
			 * few instructions between the read and the write remains possible. */
			uint32_t was, now;
			if (stepped && !st.no_host && otgnak_tick(&was, &now)) {
				printf("dac: IN NAK interrupt %s (DIEPMSK 0x%x -> 0x%x)\n", now & OTG_DIEPMSK_NAK ? "on" : "off",
					(unsigned)was, (unsigned)now);
				fflush(stdout);
			}
			if (dacpump_changed(r.pump)) {
				pthread_mutex_lock(&u.mu);
				u.st = st;
				pthread_mutex_unlock(&u.mu);
				printf("dac: %s %u Hz%s%s\n", phase_name(st.phase), (unsigned)st.rate, st.refused ? " refused" : "",
					st.no_host ? " (no host)" : "");
				fflush(stdout);
				post();
			}
			if (wait_ms(wait)) break;
		}
	} else if (why[0]) {
		printf("dac: cannot start: %s\n", why);
	}
	otgnak_close();
	leave(&r);
	pthread_mutex_lock(&u.mu);
	u.on = u.starting = false;
	u.ended = mono_ms();
	u.st = (dacpump_status_t){.phase = DP_IDLE};
	if (why[0]) snprintf(u.error, sizeof u.error, "%s", tr("Couldn't start USB DAC"));
	pthread_mutex_unlock(&u.mu);
	printf("dac: off\n");
	fflush(stdout);
	post();
	return NULL;
}

/* ---- the UI thread ------------------------------------------------------------------ */

static int pref_level(const char *key) {
	const char *s = prefs_get(key, "");
	char *end;
	long v = strtol(s, &end, 10);
	return *s && !*end && v >= 0 && v <= 100 ? (int)v : DEFAULT_LEVEL;
}

static void read_prefs(void) {
	if (u.prefs_read) return;
	u.prefs_read = true;
	u.volume = pref_level("dac.volume");
	u.limit = pref_level("dac.volume_limit");
	u.mode = strcmp(prefs_get("dac.volume_mode", "independent"), "host") == 0 ? UI_DAC_HOST : UI_DAC_INDEPENDENT;
	bool charge = strcmp(prefs_get("dac.charge", "0"), "1") == 0;
	pthread_mutex_lock(&u.dev_mu);
	u.charge = charge;
	pthread_mutex_unlock(&u.dev_mu);
}

static void save_level(const char *key, int v) {
	char s[16];
	snprintf(s, sizeof s, "%d", v);
	prefs_set(key, s);
}

static void save_volume_due(lv_timer_t *t) {
	(void)t;
	u.save_timer = NULL; /* a repeat count of 1: LVGL deletes it after this */
	save_level("dac.volume", u.volume);
}

/* The DAC at the mode's level, and the bar to match. */
static void apply_level(void) {
	u.applied = true;
	if (!player_apply_dac_volume(usbdac_level())) printf("dac: cannot set the hardware volume\n");
	ui_status_volume_host(u.mode == UI_DAC_HOST);
	if (u.mode == UI_DAC_INDEPENDENT) ui_status_volume(u.volume);
}

/* Standby, the power light and the page, from the thread's report. */
static void report(void) {
	pthread_mutex_lock(&u.mu);
	bool busy = u.on && u.st.phase != DP_IDLE; /* streaming, or the PCM in its 30 s */
	pthread_mutex_unlock(&u.mu);
	pthread_mutex_lock(&u.dev_mu);
	bool held = u.held;
	pthread_mutex_unlock(&u.dev_mu);
	duties_set_dac(busy);
	duties_set_dac_charging(held);
	ui_dac_changed();
}

static void join(void) {
	pthread_join(u.thread, NULL);
	u.joinable = false;
}

static void on_event(int fd, short revents, void *ud) {
	(void)revents;
	(void)ud;
	uint64_t n;
	ssize_t got = read(fd, &n, sizeof n);
	(void)got; /* only this reads it: a count of posts, any number of them */
	pthread_mutex_lock(&u.mu);
	bool on = u.on, starting = u.starting;
	pthread_mutex_unlock(&u.mu);
	if (on && !u.applied) {
		apply_level();
		pthread_mutex_lock(&u.mu);
		u.level_set = true; /* the thread's pump may start */
		pthread_mutex_unlock(&u.mu);
	}
	if (!on && !starting && u.joinable) join(); /* a failed start: the thread has ended */
	report();
}

/* Once: the eventfd on the loop, and the cond's clock. */
static bool ready(loop_t *loop) {
	if (u.ready) return true;
	if (!loop) return false;
	pthread_condattr_t a;
	pthread_condattr_init(&a);
	pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
	bool ok = pthread_cond_init(&u.cv, &a) == 0;
	pthread_condattr_destroy(&a);
	if (!ok) return false;
	u.efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (u.efd < 0 || !loop_add(loop, u.efd, POLLIN, on_event, NULL)) {
		if (u.efd >= 0) close(u.efd);
		u.efd = -1;
		pthread_cond_destroy(&u.cv);
		return false;
	}
	u.ready = true;
	u.loop = loop;
	return true;
}

void usbdac_boot_cleanup(void) {
	char role[32];
	/* A run killed while its gadget work held adbd stopped (deploy.sh's kill -9 mid-teardown): ADB
	 * comes back whatever else is found. */
	usbg_adbd_continue();
	bool sink = usbg_role_get(role, sizeof role) && strcmp(role, "Sink") == 0;
	if (sink || usbg_dac_leftovers()) {
		printf("dac: the last run left the mode on; putting the USB back\n");
		if (!usbg_dac_down(NULL, NULL)) printf("dac: the gadget did not all go back (its steps are logged above)\n");
		if (sink && !usbg_role_set(BOOT_ROLE)) printf("dac: cannot put the USB-C role back to %s\n", BOOT_ROLE);
	}
}

bool usbdac_start(loop_t *loop) {
	if (u.joinable) {
		if (usbdac_on()) return false;
		join(); /* a failed start whose report has not come yet */
	}
	read_prefs();
	bool ok = ready(loop);
	if (ok) {
		player_release_for_dac(); /* the pump retries a busy card for 2 s: no wait for the engine */
		u.host = usbg_state() == UDC_CONFIGURED;
		pthread_mutex_lock(&u.mu);
		u.on = false;
		u.starting = true;
		u.stop = false;
		u.level_set = false;
		u.error[0] = '\0';
		u.st = (dacpump_status_t){.phase = DP_IDLE, .no_host = true}; /* until the pump's first read */
		pthread_mutex_unlock(&u.mu);
		ok = pthread_create(&u.thread, NULL, run, NULL) == 0;
		u.joinable = ok;
	}
	if (!ok) {
		printf("dac: cannot start the thread\n");
		pthread_mutex_lock(&u.mu);
		u.starting = false;
		snprintf(u.error, sizeof u.error, "%s", tr("Couldn't start USB DAC"));
		pthread_mutex_unlock(&u.mu);
	} else {
		printf("dac: starting (%s volume)\n", u.mode == UI_DAC_HOST ? "one" : "independent");
	}
	ui_dac_changed();
	return ok;
}

void usbdac_stop(void) {
	if (!u.joinable) return;
	pthread_mutex_lock(&u.mu);
	u.stop = true;
	pthread_cond_signal(&u.cv);
	pthread_mutex_unlock(&u.mu);
	join();
	if (u.save_timer) {
		lv_timer_delete(u.save_timer);
		u.save_timer = NULL;
		save_level("dac.volume", u.volume);
	}
	if (u.applied) { /* the player's level back on the DAC */
		u.applied = false;
		ui_status_volume_host(false);
		if (!player_apply_dac_volume(player_volume())) printf("dac: cannot set the hardware volume\n");
		ui_status_volume(player_user_level());
	}
	sound_output_jack(); /* the filter the mode may have left (one DAC mode at a time: the jack's again) */
	report();
}

bool usbdac_rebinding(uint32_t ms) {
	pthread_mutex_lock(&u.mu);
	bool r = u.starting || (u.ended && mono_ms() < u.ended + ms);
	pthread_mutex_unlock(&u.mu);
	return r;
}

bool usbdac_on(void) {
	pthread_mutex_lock(&u.mu);
	bool on = u.on || u.starting;
	pthread_mutex_unlock(&u.mu);
	return on;
}

void usbdac_state(ui_dac_state_t *out) {
	read_prefs();
	memset(out, 0, sizeof *out);
	pthread_mutex_lock(&u.mu);
	out->on = u.on;
	out->starting = u.starting;
	dacpump_status_t st = u.st;
	snprintf(out->error, sizeof out->error, "%s", u.error);
	pthread_mutex_unlock(&u.mu);
	/* The node answers a read while a host has the gadget configured, and the pump reads it every
	 * 100 ms: the UDC's uevent can be missed across the gadget's rebind. */
	out->host = u.host || (out->on && !st.no_host);
	out->playing = out->on && st.phase == DP_STREAMING;
	out->rate = out->playing ? st.rate : 0;
	out->refused = out->on && st.refused;
	ui_bt_state_t bs;
	memset(&bs, 0, sizeof bs);
	bt_state(&bs);
	out->bt_connected = bs.audio;
	out->mode = u.mode;
	out->volume = u.volume;
	out->limit = u.limit;
	out->charge = u.charge; /* only this thread writes it */
}

/* hidkeys_press only queues it (its thread waits for the host to poll the keys), and only while
 * the host has the function enabled and the bus awake: f_fs's own events, which a missed UDC
 * uevent (u.host) cannot get wrong. */
static void press(hidkeys_key_t key) {
	pthread_mutex_lock(&u.dev_mu);
	bool sent = u.hid && hidkeys_press(u.hid, key);
	pthread_mutex_unlock(&u.dev_mu);
	if (!sent) printf("dac: key %s not sent: no host, or it takes no media keys now\n", hidkeys_key_word(key));
}

void usbdac_volume_key(int delta, bool popup) {
	if (!usbdac_on()) return;
	if (u.mode == UI_DAC_HOST) {
		if (delta == 0) return;
		press(delta > 0 ? HIDKEY_VOL_UP : HIDKEY_VOL_DOWN);
		return;
	}
	int v = u.volume + delta;
	u.volume = v < 0 ? 0 : v > 100 ? 100 : v;
	/* While starting the level waits for the start's end (apply_level). */
	if (u.applied && !player_apply_dac_volume(u.volume)) ui_toast_icon(ICON_SPEAKER_HIGH, tr("Volume control unavailable"));
	else if (popup) ui_volume_popup(u.volume, 100);
	ui_status_volume(u.volume);
	if (u.save_timer) {
		lv_timer_reset(u.save_timer);
	} else {
		u.save_timer = lv_timer_create(save_volume_due, VOLUME_SAVE_MS, NULL);
		lv_timer_set_repeat_count(u.save_timer, 1);
	}
}

void usbdac_media_key(hidkeys_key_t key) {
	if (!usbdac_on()) return;
	press(key);
}

void usbdac_set_charge(bool on) {
	read_prefs();
	prefs_set("dac.charge", on ? "1" : "0");
	pthread_mutex_lock(&u.dev_mu);
	u.charge = on;
	if (u.dev_active) set_hold_locked(!on);
	bool held = u.held;
	pthread_mutex_unlock(&u.dev_mu);
	duties_set_dac_charging(held);
	ui_dac_changed();
}

void usbdac_set_volume_mode(ui_dac_volume_mode_t m) {
	read_prefs();
	prefs_set("dac.volume_mode", m == UI_DAC_HOST ? "host" : "independent");
	u.mode = m;
	/* The media keys are in the gadget in both modes: only the level and the bar change. While
	 * starting, the start's end applies it. */
	if (u.applied) apply_level();
	ui_dac_changed();
}

void usbdac_set_limit(int level) {
	read_prefs();
	u.limit = level < 0 ? 0 : level > 100 ? 100 : level;
	save_level("dac.volume_limit", u.limit);
	if (u.applied && u.mode == UI_DAC_HOST && !player_apply_dac_volume(u.limit)) printf("dac: cannot set the hardware volume\n");
	ui_dac_changed();
}

int usbdac_level(void) {
	read_prefs();
	return u.mode == UI_DAC_HOST ? u.limit : u.volume;
}

dacpump_phase_t usbdac_phase(void) {
	pthread_mutex_lock(&u.mu);
	dacpump_phase_t p = u.on ? u.st.phase : DP_IDLE;
	pthread_mutex_unlock(&u.mu);
	return p;
}

void usbdac_usb_event(void) {
	bool host = usbg_state() == UDC_CONFIGURED;
	if (host == u.host) return;
	u.host = host;
	if (usbdac_on()) ui_dac_changed();
}
