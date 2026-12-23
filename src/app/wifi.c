/* The Wi-Fi glue (wifi.h): wifistack's events into the UI's state. What the UI reads (wifi_state,
 * wifi_networks) is wifistack's own, read when asked: wifi.c keeps only wifi.on, whether the radio is
 * up (POWERED), and what its own jobs need (the page's scans, the clock, the suspend). Passwords
 * pass through to wifistack and are never logged or kept here. */
#include "src/app/wifi.h"

#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "lvgl.h"
#include "src/app/clock.h"
#include "src/app/duties.h"
#include "src/app/lastfm.h"
#include "src/app/radio.h"
#include "src/app/player.h"
#include "src/app/lsend.h"
#include "src/app/podcasts.h"
#include "src/app/podnet.h"
#include "src/app/spotify.h"
#include "src/app/update.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/device/wifistack.h"

#define SCAN_EVERY_MS 15000 /* spec 4.4: while the page shows and the screen is on */
#define SUSPEND_DOWN_MS 3000 /* spec 4.7: the bound on the down before mem */
#define MAX_NETS 32
#define RELAUNCH_MS 2000 /* wpa_supplicant lost while on: the one bring-up again after this */
/* The rest: with the screen off this long and nothing using the network, the radio goes down (wifi.on kept) and
 * comes back with the screen. Measured on the R1 (docs/device-notes.md, "Wi-Fi and the battery"): staying
 * connected costs about a tenth of a busy CPU, a reconnect a burst of several seconds, so a short screen-off
 * (a glance, a pocket) keeps the connection and a long one saves. */
#define REST_AFTER_MS (5u * 60u * 1000u)
#define REST_RECHECK_MS 60000u /* something used the network when the rest was due: asked again after this */
#define REST_WAKE_MS 1000u     /* the screen came on: up after this, so the bring-up leaves the wake's frames alone */

/* The screens read wifistack's values through ui.h's names. */
_Static_assert((int)WIFI_CONN_IDLE == UI_WIFI_CONN_IDLE && (int)WIFI_CONN_CONNECTING == UI_WIFI_CONN_CONNECTING &&
				   (int)WIFI_CONN_ADDRESSING == UI_WIFI_CONN_ADDRESSING &&
				   (int)WIFI_CONN_CONNECTED == UI_WIFI_CONN_CONNECTED,
			   "wifi_conn_t is ui.h's UI_WIFI_CONN_*");
_Static_assert((int)WIFI_JOIN_OK == UI_WIFI_JOIN_OK && (int)WIFI_JOIN_WRONG_KEY == UI_WIFI_JOIN_WRONG_KEY &&
				   (int)WIFI_JOIN_TIMEOUT == UI_WIFI_JOIN_TIMEOUT && (int)WIFI_JOIN_CANCELLED == UI_WIFI_JOIN_CANCELLED &&
				   (int)WIFI_JOIN_FAILED == UI_WIFI_JOIN_FAILED,
			   "wifi_join_t is ui.h's UI_WIFI_JOIN_*");
_Static_assert((int)WPA_SEC_OPEN == UI_WIFI_SEC_OPEN && (int)WPA_SEC_PSK == UI_WIFI_SEC_SECURED &&
				   (int)WPA_SEC_UNSUPPORTED == UI_WIFI_SEC_UNSUPPORTED,
			   "wpa_security_t is ui.h's UI_WIFI_SEC_*");
/* A failed network set while still connected (udhcpc's script may not have written the route and
 * resolv.conf yet when the address shows): tried again after these, at most once each per entry
 * into connected. */
static const uint32_t clock_retry_ms[] = {10000, 30000, 120000};
#define CLOCK_RETRIES (sizeof clock_retry_ms / sizeof clock_retry_ms[0])

static struct {
	bool started; /* wifistack is running */
	loop_t *loop;
	bool on;	 /* wifi.on */
	bool for_work; /* on for the app's work (wifi_set_on_for_work): wifi.on not saved as on */
	bool up;	 /* POWERED ok seen, and no POWERED !ok or failure since */
	bool waking; /* wifi_woke's power-on: its POWERED is the wake's */
	wifi_conn_t conn; /* the connection as last heard (STATE), idle while off: entries into CONNECTED */
	bool scan_ui;	  /* the Wi-Fi page shows */
	bool screen_off;  /* nobody is looking: no scans */
	lv_timer_t *scan_timer; /* the 15 s scans while they run */
	uint64_t clock_last_ms; /* the last network set (boot_ms), 0 none this run */
	bool clock_busy;		/* a wifistack_set_clock is out */
	int clock_sets;			/* sets that succeeded this run */
	unsigned clock_retries; /* retries armed since this entry into connected */
	lv_timer_t *clock_retry; /* the next retry, NULL none */
	double retry_scale;		 /* R1_WIFI_RETRY_SCALE (host checks): the retries' waits times this */
	lv_timer_t *relaunch;	 /* the bring-up again after wpa_supplicant went, NULL none waiting */
	bool relaunching;		 /* that bring-up is out (or waits): its failure turns wifi.on off */
	uint64_t relaunch_ms;	 /* when the last one was armed (boot_ms), 0 none this run */
	int status;				/* what the status bar was last told, -1 nothing yet */
	bool resting;			/* down for the screen-off rest (wifi.on kept): up again with the screen */
	lv_timer_t *rest_timer;	/* the rest's wait while the screen is off, or the wake's short wait; NULL none */
	uint32_t rest_after_ms;	/* REST_AFTER_MS, or R1_WIFI_REST_MS (host checks) */
} w = {.status = -1, .retry_scale = 1.0, .rest_after_ms = REST_AFTER_MS};

/* The 12 h rule's clock: CLOCK_BOOTTIME counts the time suspended too (CLOCK_MONOTONIC stops). */
static uint64_t boot_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_BOOTTIME, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u + 1; /* never 0: 0 is "none" */
}

/* An SSID fit for the log: control bytes as '?'. */
static const char *loggable(const char *ssid, char out[33]) {
	size_t i = 0;
	for (; ssid[i] && i < 32; i++) out[i] = (unsigned char)ssid[i] < 0x20 || ssid[i] == 0x7f ? '?' : ssid[i];
	out[i] = '\0';
	return out;
}

/* wifi.on, the person's choice for the next run: on for the app's work alone, it is not. */
static void save_on(void) {
	w.for_work = w.for_work && w.on;
	if (!w.for_work) prefs_set("wifi.on", w.on ? "1" : "0");
}

static bool pref_clock_auto(void) {
	return strcmp(prefs_get("clock.auto", "1"), "0") != 0;
}

/* wifistack's connection, or idle while off (the stack is going down: what it still says is old). */
static void status_now(wifi_status_t *s) {
	memset(s, 0, sizeof *s);
	if (w.started && w.on) wifistack_status(s);
}

/* The status bar's glyph from wifi.on and the connection: told when it changes. */
static void tell_status(void) {
	wifi_status_t s;
	status_now(&s);
	int state = !w.on ? 0 : s.conn == WIFI_CONN_CONNECTED ? 2 : 1;
	if (state == w.status) return;
	w.status = state;
	ui_status_wifi(state);
}

/* The state changed: the bar, then the screens read it again. */
static void changed(void) {
	tell_status();
	ui_wifi_changed();
	wifi_status_t s;
	status_now(&s);
	spotify_wifi_changed(w.on && s.conn == WIFI_CONN_CONNECTED); /* the helper needs the connection */
	lsend_wifi_changed(w.on && s.conn == WIFI_CONN_CONNECTED, s.ip); /* LocalSend's too, and its address */
	lastfm_wifi_changed(w.on && s.conn == WIFI_CONN_CONNECTED); /* plays waiting go when it connects */
	radio_wifi_changed(w.on && s.conn == WIFI_CONN_CONNECTED); /* a station's connection gone: a drop */
	update_wifi_changed(w.on && s.conn == WIFI_CONN_CONNECTED); /* a moment to look for an update */
}

/* ---- the page's scans ----------------------------------------------------------- */

static void on_scan_tick(lv_timer_t *t) {
	(void)t;
	wifistack_scan();
}

/* Scans while the page asks, the radio is up and the screen is on: one now, then every 15 s. */
static void scan_send(void) {
	bool want = w.started && w.scan_ui && w.up && !w.screen_off;
	if (want == (w.scan_timer != NULL)) return;
	printf("wifi: scans %s\n", want ? "on" : "off");
	if (!want) {
		lv_timer_delete(w.scan_timer);
		w.scan_timer = NULL;
		return;
	}
	wifistack_scan();
	w.scan_timer = lv_timer_create(on_scan_tick, SCAN_EVERY_MS, NULL);
}

/* ---- the clock (spec 4.6) --------------------------------------------------------- */

/* On an entry into connected (or clock.auto turned on while connected): a network set when one is
 * due and none is out. */
static void clock_maybe(void) {
	if (!pref_clock_auto() || w.clock_busy) return;
	if (!clock_net_due(w.clock_last_ms, boot_ms())) {
		printf("wifi: the clock was set from the network less than 12 h ago\n");
		return;
	}
	printf("wifi: setting the clock from the network\n");
	w.clock_busy = true;
	wifistack_set_clock();
}

/* The clock was set, or may not come now (wifi_clock_coming): what waits for it goes, or fails. */
static void clock_changed(void) {
	podnet_clock_changed(); /* r1net's jobs held for the clock (wifi_clock_setting, or a certificate's dates) */
	radio_clock_changed();
	spotify_clock_changed();
}

/* The connection dropped, Wi-Fi went off, a suspend begins, or clock.auto went off: no retry. */
static void clock_retry_cancel(void) {
	if (!w.clock_retry) return;
	lv_timer_delete(w.clock_retry);
	w.clock_retry = NULL;
	printf("wifi: the clock's retry cancelled\n");
	clock_changed();
}

static void on_clock_retry(lv_timer_t *t) {
	(void)t;
	w.clock_retry = NULL; /* a repeat_count of 1 deletes the timer after this */
	if (w.on && w.conn == WIFI_CONN_CONNECTED) clock_maybe();
}

/* wifistack logs the outcome (set, or not set and why). */
static void clock_result(const wifi_event_t *ev) {
	if (!ev->ok) {
		if (!w.on || w.conn != WIFI_CONN_CONNECTED || !pref_clock_auto() || w.clock_retry) return;
		if (w.clock_retries >= CLOCK_RETRIES) {
			printf("wifi: the clock not set from the network: no more retries until the next connect\n");
			return;
		}
		uint32_t ms = (uint32_t)((double)clock_retry_ms[w.clock_retries++] * w.retry_scale) + 1;
		printf("wifi: the clock from the network again in %u ms\n", (unsigned)ms);
		w.clock_retry = lv_timer_create(on_clock_retry, ms, NULL);
		if (w.clock_retry) lv_timer_set_repeat_count(w.clock_retry, 1);
		return;
	}
	w.clock_last_ms = boot_ms();
	w.clock_sets++;
	clock_set_externally(); /* the host's stored offset goes: the fake's set is the true time */
	player_time_refresh(); /* the status bar's time */
	duties_clock_changed(); /* the minute tick realigns */
	ui_clock_changed();     /* an open Date & time page (ruling R11) */
}

static void clock_done(const wifi_event_t *ev) {
	w.clock_busy = false;
	clock_result(ev);
	clock_changed(); /* what waits for the clock goes now, set or not (a retry may still be armed) */
}

/* ---- wifistack's events ------------------------------------------------------------- */

static void state_changed(void) {
	wifi_status_t s;
	status_now(&s);
	wifi_conn_t was = w.conn;
	w.conn = s.conn;
	if (s.conn == WIFI_CONN_CONNECTED && was != WIFI_CONN_CONNECTED) {
		char log[33];
		printf("wifi: connected to %s, %s\n", loggable(s.ssid, log), s.ip);
		w.clock_retries = 0;
		clock_maybe();
	} else if (s.conn != WIFI_CONN_CONNECTED && was == WIFI_CONN_CONNECTED) {
		printf("wifi: not connected\n");
		clock_retry_cancel();
	}
	changed();
}

/* The relaunch's wait ends early: Wi-Fi went off, a suspend began, or the run ends. */
static void relaunch_cancel(void) {
	w.relaunching = false;
	if (!w.relaunch) return;
	lv_timer_delete(w.relaunch);
	w.relaunch = NULL;
}

static void on_relaunch(lv_timer_t *t) {
	(void)t;
	w.relaunch = NULL; /* a repeat_count of 1 deletes the timer after this */
	if (!w.started || !w.on || w.up) {
		w.relaunching = false;
		return;
	}
	printf("wifi: bringing it up again\n");
	wifistack_power(true); /* its POWERED, or its POWER_FAILED: power_failed turns wifi.on off */
}

/* wpa_supplicant went while up: once, the bring-up again after RELAUNCH_MS (a loss within a minute of
 * the last relaunch is not tried again: a daemon that keeps dying turns Wi-Fi off). */
static bool relaunch(const char *why) {
	uint64_t now = boot_ms();
	if (w.relaunch_ms && now - w.relaunch_ms < 60000) return false;
	uint32_t ms = (uint32_t)((double)RELAUNCH_MS * w.retry_scale) + 1;
	w.relaunch = lv_timer_create(on_relaunch, ms, NULL);
	if (!w.relaunch) return false;
	lv_timer_set_repeat_count(w.relaunch, 1);
	w.relaunch_ms = now;
	w.relaunching = true;
	printf("wifi: stopped: %s: up again in %u ms\n", why[0] ? why : "?", (unsigned)ms);
	return true;
}

/* Wi-Fi went off by itself: the start failed, or wpa_supplicant stopped. A lost daemon is brought up
 * once more (relaunch); otherwise, or when that fails too, wifi.on goes back off. */
static void power_failed(const char *why) {
	bool was_up = w.up, again = w.relaunching;
	w.up = w.waking = false;
	relaunch_cancel();
	if (!w.on || w.resting) { /* an off (or the rest) came first: nothing to undo */
		scan_send();
		changed();
		return;
	}
	w.conn = WIFI_CONN_IDLE;
	clock_retry_cancel();
	if (was_up && relaunch(why)) {
		scan_send();
		changed(); /* on, starting: the status bar dims, the screens say so */
		return;
	}
	bool stopped = was_up || again;
	printf("wifi: %s: %s\n", stopped ? "stopped" : "didn't start", why[0] ? why : "?");
	w.on = false;
	save_on();
	scan_send();
	ui_toast(stopped ? tr("Wi-Fi stopped") : tr("Wi-Fi didn't start"));
	changed();
}

static void handle(const wifi_event_t *ev) {
	static const char *const joins[] = {"ok", "wrong key", "timeout", "cancelled", "failed"};
	switch (ev->type) {
	case WIFI_EV_POWERED:
		if (!ev->ok) {
			w.up = false; /* the off is done */
		} else if (w.on && !w.resting) {
			if (w.waking) printf("wifi: up after the wake\n");
			else if (w.relaunching) printf("wifi: up again\n");
			else if (!w.up) printf("wifi: up\n");
			w.up = true;
			w.waking = w.relaunching = false;
		} else {
			/* Up while the switch is off: an off should follow, but a bring-up queued after a
			 * failure could leave the radio up unseen. Down again, to be sure (an extra off is
			 * harmless). */
			printf("wifi: up while %s: down again\n", w.on ? "resting" : "off");
			wifistack_power(false);
		}
		scan_send();
		changed();
		break;
	case WIFI_EV_POWER_FAILED: power_failed(ev->error); break;
	case WIFI_EV_STATE: state_changed(); break;
	case WIFI_EV_SCAN: ui_wifi_changed(); break;
	case WIFI_EV_JOIN_DONE:
		printf("wifi: join: %s\n", (unsigned)ev->join < sizeof joins / sizeof joins[0] ? joins[ev->join] : "?");
		ui_wifi_join_result((int)ev->join);
		changed();
		break;
	case WIFI_EV_CLOCK: clock_done(ev); break;
	}
}

static void on_events(int fd, short revents, void *ud) {
	(void)fd;
	(void)revents;
	(void)ud;
	wifi_event_t ev;
	while (wifistack_poll_event(&ev)) handle(&ev);
	fflush(stdout);
}

/* ---- the screen-off rest ------------------------------------------------------------ */

static bool network_path(const char *path) {
	return path && (spotify_path(path) || radio_path(path));
}

/* Something has the network in use: a Spotify session (its helper runs while Spotify is used, and stops after 5 min
 * of no use with no Spotify track playing), a LocalSend transfer (with the screen off its helper runs only for one),
 * a station, the podcasts' work, or an update's download. Or it may want it without the screen: the queue's track (or the next) is
 * Spotify's or a station, which the play key resumes in the dark. */
static bool network_in_use(void) {
	return spotify_helper_running() || lsend_helper_running() || radio_running() || pod_busy(NULL, NULL) != POD_IDLE || update_busy() ||
		   network_path(player_loaded_path()) || network_path(player_next_path());
}

static void rest_timer_stop(void) {
	if (!w.rest_timer) return;
	lv_timer_delete(w.rest_timer);
	w.rest_timer = NULL;
}

static void on_rest_due(lv_timer_t *t) {
	if (!w.started || !w.on || !w.screen_off || w.resting) {
		rest_timer_stop();
		return;
	}
	if (network_in_use()) {
		lv_timer_set_period(t, REST_RECHECK_MS); /* asked again until the work ends or the screen comes on */
		return;
	}
	rest_timer_stop();
	printf("wifi: resting: the screen has been off a while and nothing uses the network\n");
	w.resting = true;
	w.up = w.waking = false;
	w.conn = WIFI_CONN_IDLE;
	clock_retry_cancel();
	relaunch_cancel();
	wifistack_power(false); /* its POWERED !ok follows */
	scan_send();
	changed(); /* nothing listening loses anything: network_in_use() said so */
}

/* The screen went off with Wi-Fi on, or Wi-Fi came on with the screen off: the rest's wait starts. */
static void rest_arm(void) {
	if (!w.started || !w.on || !w.screen_off || w.resting || w.rest_timer) return;
	w.rest_timer = lv_timer_create(on_rest_due, w.rest_after_ms, NULL);
}

static void on_rest_wake(lv_timer_t *t) {
	(void)t;
	w.rest_timer = NULL; /* a repeat_count of 1 deletes the timer after this */
	if (!w.started || !w.resting || w.screen_off) return;
	w.resting = false;
	if (!w.on || w.up) return;
	printf("wifi: up again after the rest\n");
	wifistack_power(true);
}

/* The screen came on: the rest's wait ends, or the rest itself after REST_WAKE_MS. */
static void rest_end(void) {
	rest_timer_stop();
	if (!w.resting) return;
	w.rest_timer = lv_timer_create(on_rest_wake, REST_WAKE_MS, NULL);
	if (w.rest_timer) lv_timer_set_repeat_count(w.rest_timer, 1);
	else on_rest_wake(NULL);
}

/* ---- wifi.h ------------------------------------------------------------------------- */

void wifi_start(loop_t *loop) {
	w.loop = loop;
#if !defined(R1_TARGET)
	const char *scale = getenv("R1_WIFI_RETRY_SCALE");
	if (scale && *scale) {
		double s = strtod(scale, NULL);
		if (s > 0 && s <= 1) w.retry_scale = s;
	}
	const char *rest = getenv("R1_WIFI_REST_MS");
	if (rest && *rest) {
		long ms = strtol(rest, NULL, 10);
		if (ms > 0 && ms <= (long)REST_AFTER_MS) w.rest_after_ms = (uint32_t)ms;
	}
#endif
	w.on = strcmp(prefs_get("wifi.on", "0"), "1") == 0;
	if (!wifistack_start(loop) || !loop_add(loop, wifistack_event_fd(), POLLIN, on_events, NULL)) {
		printf("wifi: cannot start the Wi-Fi stack\n");
		wifistack_stop();
		w.on = false; /* wifi.on kept: the next run tries again */
		tell_status();
		return;
	}
	w.started = true;
	printf("wifi: %s, clock from the network %s\n", w.on ? "on" : "off", pref_clock_auto() ? "on" : "off");
	tell_status();
	if (w.on) wifistack_power(true);
}

void wifi_shutdown(void) {
	if (w.scan_timer) lv_timer_delete(w.scan_timer);
	w.scan_timer = NULL;
	if (w.clock_retry) lv_timer_delete(w.clock_retry);
	w.clock_retry = NULL;
	relaunch_cancel();
	rest_timer_stop();
	w.resting = false;
	if (!w.started) return;
	w.started = w.up = false;
	loop_remove(w.loop, wifistack_event_fd());
	wifistack_stop(); /* down: the next run (a re-exec too) starts clean */
}

void wifi_suspend(void) {
	if (!w.started || !w.on || w.resting) return; /* resting: down already, and the screen's wake brings it up */
	printf("wifi: down for the suspend\n");
	fflush(stdout);
	/* Its events (the join's end, idle, POWERED !ok) wait on the queue until after the wake, in
	 * order before wifi_woke's POWERED. */
	clock_retry_cancel();
	relaunch_cancel(); /* wifi_woke brings it up */
	wifistack_down_now(SUSPEND_DOWN_MS); /* it logs a down that took longer: the suspend goes ahead */
	w.up = w.waking = false;
	w.conn = WIFI_CONN_IDLE;
	scan_send();
	changed(); /* the status bar dims through the suspend */
}

void wifi_woke(void) {
	if (!w.started || !w.on || w.up || w.resting) return;
	w.waking = true;
	wifistack_power(true);
}

void wifi_screen(bool on) {
	w.screen_off = !on;
	scan_send();
	if (on) rest_end();
	else rest_arm();
}

/* ---- the UI's actions ------------------------------------------------------------------- */

static void set_on(bool on, bool for_work) {
	if (!w.started) {
		if (on) { /* no stack: as a start that failed (the switch goes back) */
			printf("wifi: not turned on: the Wi-Fi stack is not running\n");
			ui_toast(tr("Wi-Fi didn't start"));
		}
		changed();
		return;
	}
	if (on == w.on) {
		if (!for_work && w.for_work) { /* the person's now */
			w.for_work = false;
			save_on();
		}
		return;
	}
	printf("wifi: turned %s%s\n", on ? "on" : "off", for_work ? " for the app's work" : "");
	w.on = on;
	w.for_work = for_work;
	w.waking = false;
	relaunch_cancel();
	rest_timer_stop(); /* a rest (or its wait) belongs to the switch's old state */
	w.resting = false;
	save_on();
	if (on) {
		wifistack_power(true);
		rest_arm(); /* on with the screen off (the podcasts' work): it rests once the work is done */
	} else {
		w.up = false;
		w.conn = WIFI_CONN_IDLE;
		clock_retry_cancel();
		wifistack_power(false); /* a join waiting ends CANCELLED */
		scan_send();
	}
	changed();
}

void wifi_set_on(bool on) {
	set_on(on, false);
}

void wifi_set_on_for_work(void) {
	set_on(true, true);
}

void wifi_touched(void) {
	if (!w.for_work) return;
	w.for_work = false;
	save_on();
}

void wifi_scan(bool on) {
	w.scan_ui = on;
	scan_send();
}

size_t wifi_networks(ui_wifi_net_t *out, size_t cap) {
	if (!w.started || !w.on || !out) return 0;
	wifi_net_t nets[MAX_NETS];
	size_t n = wifistack_networks(nets, cap < MAX_NETS ? cap : MAX_NETS);
	for (size_t i = 0; i < n; i++) {
		ui_wifi_net_t *o = &out[i];
		memset(o, 0, sizeof *o);
		_Static_assert(sizeof o->ssid == sizeof nets[i].ssid, "the SSID sizes");
		memcpy(o->ssid, nets[i].ssid, sizeof o->ssid);
		o->ssid[sizeof o->ssid - 1] = '\0';
		o->arcs = wpa_arcs(nets[i].level); /* spec 4.4 */
		o->security = nets[i].sec == WPA_SEC_OPEN  ? UI_WIFI_SEC_OPEN
					  : nets[i].sec == WPA_SEC_PSK ? UI_WIFI_SEC_SECURED
												   : UI_WIFI_SEC_UNSUPPORTED;
		o->saved = nets[i].saved;
	}
	return n;
}

void wifi_state(ui_wifi_state_t *out) {
	memset(out, 0, sizeof *out);
	out->on = w.on;
	out->starting = w.on && !w.up;
	wifi_status_t s;
	status_now(&s);
	out->conn = (int)s.conn;
	snprintf(out->ssid, sizeof out->ssid, "%s", s.ssid);
	snprintf(out->ip, sizeof out->ip, "%s", s.ip);
	out->arcs = s.conn == WIFI_CONN_IDLE || s.level == 0 ? 0 : wpa_arcs(s.level); /* level 0: unknown */
}

void wifi_join(const char *ssid, const char *pass) {
	if (!ssid) return;
	if (!w.started) {
		ui_wifi_join_result(WIFI_JOIN_FAILED);
		return;
	}
	wifistack_join(ssid, pass); /* it logs the SSID, never the password */
}

void wifi_join_cancel(void) {
	if (w.started) wifistack_join_cancel();
}

void wifi_forget(const char *ssid) {
	if (!w.started || !ssid) return;
	wifistack_forget(ssid); /* it logs the SSID */
}

bool wifi_clock_auto(void) {
	return pref_clock_auto();
}

void wifi_set_clock_auto(bool on) {
	if (on == pref_clock_auto()) return;
	prefs_set("clock.auto", on ? "1" : "0");
	printf("wifi: the clock from the network %s\n", on ? "on" : "off");
	if (!on) clock_retry_cancel();
	else if (w.on && w.conn == WIFI_CONN_CONNECTED) {
		w.clock_retries = 0;
		clock_maybe();
	}
}

int wifi_clock_sets(void) {
	return w.clock_sets;
}

bool wifi_clock_synced(void) {
	return w.clock_sets > 0;
}

bool wifi_clock_setting(void) {
	return w.clock_busy && w.clock_sets == 0;
}

bool wifi_clock_coming(void) {
	return pref_clock_auto() && w.clock_sets == 0 && (w.clock_busy || w.clock_retry);
}
