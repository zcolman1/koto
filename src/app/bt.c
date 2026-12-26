/* The Bluetooth glue (bt.h): btstack's events and the player into btpolicy,
 * and its BTP_ACT_* bits carried out. The policy has no device identity, so
 * the glue tracks two: `audio`, the device whose PCM the output follows, and
 * `want`, a connect in flight (the person's, or a try of bt.last); the
 * stack's events for other devices are not the policy's. While the receiver
 * is on (btdac's, step 5e) the policy is off and the stack is btdac's. */
#include "src/app/bt.h"

#include <ctype.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "lvgl.h"
#include "src/app/ambient.h"
#include "src/app/btdac.h"
#include "src/app/btpolicy.h"
#include "src/app/duties.h"
#include "src/app/player.h"
#include "src/app/radio.h"
#include "src/app/recapsound.h"
#include "src/app/sound.h"
#include "src/app/usbdac.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/core/utf8.h"
#include "src/device/btstack.h"
#include "src/device/volume.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/trackmeta.h"

#define FIRST_VOLUME 30 /* a device's first level (its own when lower): bt.volume.<addr> from then on */
#define VOLUME_SAVE_MS 2000 /* as the DAC's: quiet time after the last change before saving */
#define MAX_DEVICES 32
/* A codec switch waits this long after the audio comes up, and for a connect in flight to end: bluealsa reports the
 * audio as soon as the stream is configured, before it is open, and bluetoothd 5.54 crashes (a use after free in
 * avdtp.c) when a SelectCodec aborts a stream still opening (docs/device-notes.md, "A codec switch crashed bluez"). */
#define CODEC_SETTLE_MS 1000
#define CODEC_POLL_MS 100

typedef struct {
	char path[512];
	char title[128], artist[128], album[128];
	uint64_t len_ms;
	bool playing;
} meta_t;

static struct {
	bool started; /* btstack is running */
	loop_t *loop;
	btpolicy_t pol;
	double scale; /* R1_BT_WINDOW_SCALE: a real ms is 1/scale of the policy's */
	uint64_t t0;
	bool on;       /* bt.on */
	bool up;       /* the stack is powered */
	bool resuming; /* btstack_resume sent: its POWERED is a wake */
	char last[18]; /* bt.last, "" none */
	bool held;     /* bt.held: the policy's held, as last saved */
	char letgo[18]; /* the person disconnected it and its link has not gone yet: its PCM is not taken, "" none */
	char forgot[18]; /* forgotten, its removal under way: its PCM and reports ignored until connected again */
	bt_event_t early; /* a PCM that came while Bluetooth came up (the policy still off): taken once it is up */
	bool have_early;
	int volume;    /* bt.volume.<vol_addr>: the device's own level */
	char vol_addr[18]; /* the device bt.volume is the level of: the one with the audio, else bt.last; "" none */
	char audio[18]; /* connected for audio and followed by the output, "" none */
	uint32_t rate;
	char codec[8];
	char codec_tried[18]; /* switched to its chosen codec in this connection (once: no loop), "" none */
	char codec_addr[18];  /* a codec switch waiting for the connection to settle, "" none */
	char codec_want[8];   /* ... to this codec */
	uint64_t audio_at;    /* mono_ms when bt.audio's PCM last came up */
	lv_timer_t *codec_timer;
	int applied; /* the level the device was last set to: below bt.volume in a fade */
	char want[18]; /* a connect in flight, "" none */
	bool want_user; /* the person's: its failure is a toast */
	char finishing[18]; /* a device that linked by itself with no audio: its audio asked for, "" none */
	char finished[18];  /* ... and tried once for this link (cleared when the link goes) */
	lv_timer_t *tick, *volume_timer;
	meta_t sent; /* what the device's player was last told */
	bool sent_any;
	bool scan_ui;    /* the scan list asks for discovery */
	bool screen_off; /* nobody is watching it: no discovery, not discoverable */
	bool scanning;   /* what the stack was last told */
	bool receiver;   /* btdac's receiver is wanted: the policy off, the stack up for it */
	int receiver_calls; /* btstack_receiver calls not answered yet (BT_EV_RECEIVER) */
	int status; /* what the status bar was last told: 0 off, 1 on, 2 a device connected for audio */
} bt = {.scale = 1.0, .volume = FIRST_VOLUME};

static bool same(const char *a, const char *b) {
	return a[0] && b[0] && strcasecmp(a, b) == 0;
}

static uint64_t mono_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

/* The policy's clock: never 0, scaled for the host checks. */
static uint64_t pnow(void) {
	return (uint64_t)((double)(mono_ms() - bt.t0) / bt.scale) + 1;
}

/* The device's name from the stack's list, else its address. */
static void name_of(const char *addr, char *out, size_t cap) {
	bt_device_t d[MAX_DEVICES];
	size_t n = btstack_devices(d, MAX_DEVICES);
	for (size_t i = 0; i < n; i++) {
		if (same(d[i].addr, addr) && d[i].name[0]) {
			snprintf(out, cap, "%s", d[i].name);
			return;
		}
	}
	snprintf(out, cap, "%s", addr);
}

/* ---- the prefs --------------------------------------------------------------- */

static void save_on(void) {
	prefs_set("bt.on", bt.on ? "1" : "0");
}

/* bt.last on each connect, written only when it changes. */
static void remember(const char *addr) {
	if (strcasecmp(bt.last, addr) == 0) return;
	snprintf(bt.last, sizeof bt.last, "%s", addr);
	prefs_set("bt.last", bt.last);
}

/* bt.held (the held device's address, "" none), written when the policy's changes. An address, not a flag: a
 * restart between this and bt.last's write never holds another device. */
static void save_held(void) {
	if (bt.pol.held == bt.held) return;
	bt.held = bt.pol.held;
	printf("bt: %s %s\n", bt.held ? "held" : "no longer held", bt.last[0] ? bt.last : "none");
	prefs_set("bt.held", bt.held ? bt.last : "");
}

static void volume_key(const char *addr, char *key, size_t cap) {
	snprintf(key, cap, "bt.volume.%.17s", addr);
}

/* bt.volume.<addr>: the device's own level, -1 when it has none. */
static int saved_level(const char *addr) {
	char key[40], *end;
	volume_key(addr, key, sizeof key);
	const char *vol = prefs_get(key, "");
	long v = strtol(vol, &end, 10);
	return *vol && !*end && v >= 0 && v <= 100 ? (int)v : -1;
}

static void save_level(const char *addr, int level) {
	char key[40], v[8];
	volume_key(addr, key, sizeof key);
	snprintf(v, sizeof v, "%d", level);
	prefs_set(key, v);
}

static void save_volume(void) {
	if (bt.vol_addr[0]) save_level(bt.vol_addr, bt.volume); /* no device yet: nothing to keep it for */
}

/* bt.volume becomes addr's level ("" none); the stack's level changes go to its PCM alone. */
static void own_volume(const char *addr) {
	snprintf(bt.vol_addr, sizeof bt.vol_addr, "%.17s", addr);
	btstack_set_volume_device(bt.vol_addr);
}

/* A device the stack has paired: a late report from one being forgotten is not kept. */
static bool paired(const char *addr) {
	bt_device_t d[MAX_DEVICES];
	size_t n = btstack_devices(d, MAX_DEVICES);
	for (size_t i = 0; i < n; i++)
		if (same(d[i].addr, addr)) return d[i].paired;
	return false;
}

static void volume_save_due(lv_timer_t *t) {
	(void)t;
	bt.volume_timer = NULL; /* a repeat_count of 1 deletes the timer after this */
	save_volume();
}

static void save_volume_soon(void) {
	if (bt.volume_timer) {
		lv_timer_reset(bt.volume_timer);
		return;
	}
	bt.volume_timer = lv_timer_create(volume_save_due, VOLUME_SAVE_MS, NULL);
	if (bt.volume_timer) lv_timer_set_repeat_count(bt.volume_timer, 1);
	else save_volume();
}

/* A save still waiting goes now (its device's, before bt.volume becomes another's). */
static void save_volume_now(void) {
	if (!bt.volume_timer) return;
	lv_timer_delete(bt.volume_timer);
	bt.volume_timer = NULL;
	save_volume();
}

/* The level addr's PCM is set to as it appears (btstack_set_volume_for): the level in force for the device bt.volume
 * is already (a codec switch, a return within the grace; a fade's level while one runs), else its own, else
 * FIRST_VOLUME or the device's reported level when that is lower. Never above volume.max. */
static int level_for(const char *addr, int reported) {
	if (same(addr, bt.vol_addr)) return bt.applied;
	int v = saved_level(addr);
	if (v < 0) v = reported >= 0 && reported < FIRST_VOLUME ? reported : FIRST_VOLUME;
	int cap = sound_max_volume();
	return v > cap ? cap : v;
}

/* ---- the policy ----------------------------------------------------------------- */

static void feed(btp_event_t ev);

static void on_tick(lv_timer_t *t) {
	(void)t;
	feed(BTP_EV_TICK);
}

/* The timer at the policy's next deadline; none while it has none. */
static void arm(void) {
	uint64_t dl = bt.receiver ? 0 : btp_next_deadline(&bt.pol); /* the receiver: nothing reconnects */
	if (!dl) {
		if (bt.tick) lv_timer_delete(bt.tick);
		bt.tick = NULL;
		return;
	}
	uint64_t now = pnow();
	uint32_t ms = dl > now ? (uint32_t)((double)(dl - now) * bt.scale) + 1 : 0;
	if (!bt.tick) {
		bt.tick = lv_timer_create(on_tick, ms, NULL);
		return;
	}
	lv_timer_set_period(bt.tick, ms);
	lv_timer_reset(bt.tick);
}

/* The status bar's glyph from bt.on and the audio device: told when it changes. */
static void tell_status(void) {
	int state = !bt.on ? 0 : bt.audio[0] ? 2 : 1;
	if (state == bt.status) return;
	bt.status = state;
	ui_status_bt(state);
}

/* The state changed: the bar, then the screens read it again. */
static void changed(void) {
	tell_status();
	ui_bt_changed();
}

/* Output to the device whose PCM came up. */
static void to_device(void) {
	if (bt.receiver) { /* the policy is off meanwhile: never asked */
		printf("bt: output to %s refused: the receiver is on\n", bt.audio);
		return;
	}
	printf("bt: output to %s (%s, %u Hz)\n", bt.audio, bt.codec, (unsigned)bt.rate);
	player_output(true, bt.audio, bt.rate);
	if (!usbdac_on()) ui_status_volume(bt.volume); /* the USB DAC's mode owns the bar while on */
	tell_status();
}

/* Output back on the DAC. loss: the device went by itself (out of range,
 * switched off), which is told; a choice of the person's is not. */
static void to_dac(bool loss) {
	bool had = bt.audio[0] != '\0';
	bool was_bt = player_on_bt();
	char name[64] = "";
	if (had && loss) name_of(bt.audio, name, sizeof name);
	bt.audio[0] = '\0';
	player_output(false, NULL, 0);
	/* The DAC at its level: a fade begun on Bluetooth carries on from here,
	 * and the next device to connect gets bt.volume, not the faded level.
	 * Already on the DAC its level stays (a fade there keeps its step). While
	 * a DAC mode is on (the USB DAC's, the receiver's), the DAC and the bar
	 * are its own. */
	bool dac_mode = usbdac_on() || bt.receiver;
	if (was_bt && !dac_mode) {
		printf("bt: the DAC at %d\n", player_volume());
		if (!volume_set(player_volume())) printf("bt: cannot set the hardware volume\n");
	}
	if (bt.applied != bt.volume) {
		bt.applied = bt.volume;
		btstack_set_volume(bt.volume);
	}
	if (!dac_mode) ui_status_volume(player_volume());
	tell_status();
	/* TR: %s is a Bluetooth device's name: "Headphones disconnected". */
	if (had && loss) ui_toast(tr("%s disconnected"), name);
}

/* A try of bt.last: always answered (CONNECT_DONE, or at once with no device). */
static void connect_last(void) {
	if (bt.receiver) return; /* the policy is off meanwhile: never asked */
	if (!bt.last[0]) {
		feed(BTP_EV_CONNECT_FAILED);
		return;
	}
	printf("bt: reconnect %s\n", bt.last);
	snprintf(bt.want, sizeof bt.want, "%s", bt.last);
	bt.want_user = false;
	btstack_connect(bt.last);
}

/* One event; its bits carried out: the pause first (at the point heard on
 * the device), then the switch, then a try. */
static void feed(btp_event_t ev) {
	/* The person leaving a device for another is no loss to tell of; nor is a wake's: standby took the radio down
	 * with nothing playing, the stack's teardown before the bring-up again (bt.resuming) drops the device, and
	 * bt.last is tried again at once. */
	bool loss = (ev == BTP_EV_TICK || ev == BTP_EV_DISCONNECTED) && !(bt.want[0] && bt.want_user) && !bt.resuming;
	unsigned act = btp_feed(&bt.pol, ev, pnow(), player_playing_soon());
	if (ev != BTP_EV_PCM_UP) save_held(); /* pcm_up saves it after bt.last */
	if (act & BTP_ACT_PAUSE) {
		printf("bt: pause: the device went\n");
		player_pause();
	}
	/* A device that went by itself takes ambient with it: on the DAC it would play to nothing all night. A person's own
	 * disconnect or Bluetooth off carries it to the DAC (CMD_REOPEN), unless output is required and no headphones are in. */
	if ((act & BTP_ACT_SWITCH_TO_DAC) && player_on_bt() &&
		(loss || (sound_require_output() && !duties_jack_plugged()))) {
		ambient_off_now();
		recapsound_off_now(); /* the recap's snippet too, and the close does not resume the music on the DAC */
	}
	if (act & BTP_ACT_SWITCH_TO_DAC) to_dac(loss);
	if (act & BTP_ACT_SWITCH_TO_BT) to_device();
	if (act & BTP_ACT_CONNECT_LAST) connect_last();
	arm();
	if (act) changed();
}

/* ---- the stack's events --------------------------------------------------------- */

/* Bluetooth went off by itself: the start failed, or a daemon stopped. */
static void power_failed(const char *why) {
	bool was_up = bt.up;
	if (bt.receiver) {
		/* The receiver's stack went: the mode ends (its bt_receiver(false) finds the stack down). */
		printf("bt: the receiver's stack %s: %s\n", was_up ? "stopped" : "didn't start", why);
		bt.up = bt.resuming = false;
		bt_event_t ev = {.type = BT_EV_RECEIVER, .ok = false};
		snprintf(ev.error, sizeof ev.error, "%s", why);
		btdac_event(&ev);
	}
	if (!bt.on) return; /* an off came first: nothing to undo */
	printf("bt: %s: %s\n", was_up ? "stopped" : "didn't start", why);
	/* Bluetooth went by itself, as a lost device does (feed): ambient goes with it rather than on to the DAC. */
	if (player_on_bt()) {
		ambient_off_now();
		recapsound_off_now();
	}
	feed(BTP_EV_OFF); /* paused, back on the DAC */
	bt.on = bt.up = bt.resuming = bt.have_early = false;
	bt.want[0] = bt.letgo[0] = '\0';
	save_on();
	duties_set_bt(false);
	ui_toast(was_up ? tr("Bluetooth stopped") : tr("Bluetooth didn't start"));
	changed();
}

/* bt.codec.<addr>: the codec chosen on the device's page, "" for Automatic. */
static const char *codec_pref(const char *addr) {
	char key[40];
	snprintf(key, sizeof key, "bt.codec.%.17s", addr);
	return prefs_get(key, "");
}

static void codec_stop(void) {
	if (bt.codec_timer) lv_timer_delete(bt.codec_timer);
	bt.codec_timer = NULL;
	bt.codec_addr[0] = bt.codec_want[0] = '\0';
}

/* The waiting switch is asked for once the device has had the audio CODEC_SETTLE_MS and no connect to it is in flight;
 * given up when the device lost the audio meanwhile or came back with the codec. */
static void codec_due(lv_timer_t *t) {
	(void)t;
	if (!same(bt.audio, bt.codec_addr) || strcmp(bt.codec, bt.codec_want) == 0) {
		codec_stop();
		return;
	}
	if (same(bt.want, bt.codec_addr) || same(bt.finishing, bt.codec_addr) || mono_ms() < bt.audio_at + CODEC_SETTLE_MS)
		return;
	printf("bt: %s settled with %s: switching to %s\n", bt.codec_addr, bt.codec, bt.codec_want);
	btstack_select_codec(bt.codec_addr, bt.codec_want);
	codec_stop();
}

static void codec_switch_soon(const char *addr, const char *codec) {
	snprintf(bt.codec_addr, sizeof bt.codec_addr, "%.17s", addr);
	snprintf(bt.codec_want, sizeof bt.codec_want, "%s", codec);
	if (!bt.codec_timer) bt.codec_timer = lv_timer_create(codec_due, CODEC_POLL_MS, NULL);
	if (!bt.codec_timer) codec_stop(); /* no timer: no switch, never one too early */
}

static void pcm_up(const bt_event_t *ev) {
	if (same(bt.letgo, ev->addr) && !same(bt.want, ev->addr)) {
		printf("bt: %s audio up, ignored: disconnected, its link going\n", ev->addr);
		return;
	}
	if (same(bt.forgot, ev->addr) && !same(bt.want, ev->addr)) {
		printf("bt: %s audio up, ignored: forgotten\n", ev->addr);
		return;
	}
	if (bt.audio[0] && !same(bt.audio, ev->addr)) {
		if (!same(bt.want, ev->addr)) {
			printf("bt: %s audio up, ignored: %s has the output\n", ev->addr, bt.audio);
			return;
		}
		/* The device the person chose came before bluez said the old one left. */
		feed(BTP_EV_DISCONNECTED);
	}
	if (bt.want[0] && !bt.want_user && !same(bt.want, ev->addr)) {
		/* Another device came by itself: the try of bt.last would take the
		 * output from it (one audio device at a time). */
		printf("bt: %s came by itself: the try of %s is given up\n", ev->addr, bt.want);
		btstack_disconnect(bt.want);
		bt.want[0] = '\0';
	}
	bool again = same(bt.audio, ev->addr); /* back within the grace */
	uint32_t old_rate = bt.rate;
	snprintf(bt.audio, sizeof bt.audio, "%s", ev->addr);
	bt.rate = ev->sink_rate;
	snprintf(bt.codec, sizeof bt.codec, "%s", ev->codec);
	bt.audio_at = mono_ms();
	/* The device's own level, as the stack set it (level_for), before the output moves to it. */
	char was_addr[18];
	int was_volume = bt.volume, was_applied = bt.applied;
	snprintf(was_addr, sizeof was_addr, "%s", bt.vol_addr);
	bool adopted = !same(bt.vol_addr, ev->addr);
	if (adopted) {
		save_volume_now();
		own_volume(ev->addr);
		int v = ev->volume < 0 ? 0 : ev->volume > 100 ? 100 : ev->volume;
		int cap = sound_max_volume(); /* lowered since the stack set it (an event queued, or take_early's) */
		bt.volume = bt.applied = v > cap ? cap : v;
		printf("bt: %s at its level %d\n", ev->addr, bt.volume);
		ambient_volume_changed();
	}
	/* The PCM at the level shown, whatever came between the stack's setting it and this (a cap lowered, a report
	 * of the old PCM taken after a codec switch's new one was set): nothing is sent when it is there already. */
	btstack_set_volume(bt.applied);
	feed(BTP_EV_PCM_UP);
	if (!bt.pol.audio) {
		/* Not taken (Bluetooth went off meanwhile): the output stays on the DAC, bt.volume as it was. */
		printf("bt: %s audio up, ignored: Bluetooth is off\n", ev->addr);
		bt.audio[0] = '\0';
		own_volume(was_addr);
		bt.volume = was_volume;
		bt.applied = was_applied;
		ambient_volume_changed();
		if (bt.on && !bt.up && !bt.receiver) { /* coming up: taken when it is (take_early) */
			bt.early = *ev;
			bt.have_early = true;
		}
		return;
	}
	if (adopted) save_volume(); /* its first level, before it is bt.last: a restart with it as bt.last starts there */
	remember(ev->addr);
	save_held();
	/* The codec chosen on the device's page, once a connection: bluez picked its own. */
	const char *want = codec_pref(ev->addr);
	if (want[0] && strcmp(want, ev->codec) != 0 && !same(bt.codec_tried, ev->addr)) {
		snprintf(bt.codec_tried, sizeof bt.codec_tried, "%s", ev->addr);
		printf("bt: %s came with %s: %s once it settles\n", ev->addr, ev->codec, want);
		codec_switch_soon(ev->addr, want);
	}
	if (again && bt.rate != old_rate && player_on_bt()) {
		printf("bt: %s back at %u Hz\n", ev->addr, (unsigned)bt.rate);
		player_output(true, bt.audio, bt.rate); /* the output converts to the new rate */
	}
	changed();
}

/* A PCM that came while Bluetooth came up (the policy still off): taken now that it is up, if it is still there and
 * nothing has the audio. Else a device that came by itself in the bring-up would keep its PCM with the output on
 * the DAC: no try of bt.last (held, or within the grace), and finish_self_links skips a link with audio. */
static void take_early(void) {
	if (!bt.have_early) return;
	bt.have_early = false;
	if (bt.audio[0]) return;
	bt_device_t d[MAX_DEVICES];
	size_t n = btstack_devices(d, MAX_DEVICES);
	for (size_t i = 0; i < n; i++) {
		if (!same(d[i].addr, bt.early.addr) || !d[i].audio) continue;
		bt_event_t ev = bt.early;
		printf("bt: %s audio came while Bluetooth came up: taken\n", ev.addr);
		pcm_up(&ev);
		return;
	}
}

/* A cancelled job's answer is no one's: whatever cancelled it answered the
 * policy itself (let_go feeds CONNECT_FAILED, Bluetooth off resets it, a
 * device that came by itself takes the link), and bt.want may be a newer
 * connect to the same device. */
static bool cancelled(const bt_event_t *ev) {
	return !ev->ok && strcmp(ev->error, "cancelled") == 0;
}

/* A paired device that linked by itself (headphones out of their case, a car at the ignition) but
 * opened no audio: the source finishes it, once per link, through the usual connect (which skips
 * Connect on a link that is up, waits for the audio, then asks for the A2DP profile). Not a
 * reconnect: the device chose the R1. Nothing is asked while a connect is in flight or another
 * device has the audio. */
static void finish_self_links(void) {
	bt_device_t d[MAX_DEVICES];
	size_t n = bt.up ? btstack_devices(d, MAX_DEVICES) : 0;
	bool seen = false, going = false;
	for (size_t i = 0; i < n; i++) {
		if (same(d[i].addr, bt.finished) && d[i].connected) seen = true;
		if (same(d[i].addr, bt.letgo) && d[i].connected) going = true;
	}
	if (!seen) bt.finished[0] = '\0'; /* its link went: a new one may be finished again */
	if (!going) bt.letgo[0] = '\0';    /* ... and a new link's PCM is taken (or it never had one: a try cancelled) */
	/* The receiver's senders link with no audio of ours: never asked for it. */
	/* Nor while the stack comes up again after a wake: the old stack's list still shows the link it lost. */
	if (!bt.up || bt.resuming || bt.receiver || bt.want[0] || bt.audio[0] || bt.finishing[0]) return;
	for (size_t i = 0; i < n; i++) {
		if (!d[i].paired || !d[i].connected || d[i].audio || same(d[i].addr, bt.finished)) continue;
		snprintf(bt.finishing, sizeof bt.finishing, "%.17s", d[i].addr);
		snprintf(bt.finished, sizeof bt.finished, "%.17s", d[i].addr);
		printf("bt: %s linked by itself with no audio: asking for it\n", d[i].addr);
		btstack_connect(d[i].addr);
		return;
	}
}

static void connect_done(const bt_event_t *ev) {
	if (same(bt.finishing, ev->addr)) {
		if (ev->ok) printf("bt: %s's audio came\n", ev->addr);
		else printf("bt: %s's audio did not come: %s\n", ev->addr, ev->error);
		bt.finishing[0] = '\0';
		changed();
		return; /* its PCM_UP (if any) takes the output as a device that came by itself */
	}
	if (cancelled(ev)) {
		printf("bt: connect %s cancelled\n", ev->addr);
		changed();
		return;
	}
	if (!same(bt.want, ev->addr)) return; /* a try given up for another */
	bool user = bt.want_user;
	bt.want[0] = '\0';
	if (ev->ok) {
		remember(ev->addr);
		feed(BTP_EV_CONNECT_OK);
		changed();
		return;
	}
	printf("bt: connect %s failed: %s\n", ev->addr, ev->error);
	feed(BTP_EV_CONNECT_FAILED);
	if (user) {
		char name[64];
		name_of(ev->addr, name, sizeof name);
		/* TR: %s is a Bluetooth device's name. */
		ui_toast(tr("Couldn't connect to %s"), name);
	}
	changed(); /* the page's "Connecting…" ends */
}

static void pair_done(const bt_event_t *ev) {
	if (ev->ok) return; /* its CONNECT_DONE follows */
	printf("bt: pair %s failed: %s\n", ev->addr, ev->error);
	if (!cancelled(ev) && same(bt.want, ev->addr)) {
		bt.want[0] = '\0';
		feed(BTP_EV_CONNECT_FAILED);
	}
	if (!cancelled(ev)) {
		char name[64];
		name_of(ev->addr, name, sizeof name);
		/* TR: %s is a Bluetooth device's name. */
		ui_toast(tr("Couldn't pair with %s"), name);
	}
	changed(); /* the page's "Pairing…" ends */
}

/* Spec 7: Play resumes (the car sends one at connect: never a pause), Pause
 * and Stop pause, PlayPause toggles, Next and Previous skip (by chapter in a
 * book, or Next by book.forward_s with book.next_forward on), as the keys do. In the USB DAC mode Play, Pause and PlayPause are the
 * host's Play/Pause (a toggle: the R1 cannot know the host's state), and Next
 * and Previous its skips (player_key's); Stop pauses nothing there. */
static void button(bt_player_cmd_t c) {
	static const char *const names[] = {"playpause", "play", "pause", "stop", "next", "prev"};
	printf("bt: button %s\n", (unsigned)c < 6 ? names[c] : "?");
	if (usbdac_on() && (c == BT_CMD_PLAY || c == BT_CMD_PAUSE || c == BT_CMD_PLAYPAUSE)) {
		usbdac_media_key(HIDKEY_PLAYPAUSE);
		return;
	}
	switch (c) {
	case BT_CMD_PLAYPAUSE: player_key(KEY_ACT_PLAYPAUSE); break;
	case BT_CMD_PLAY:
		if (!player_playing_soon()) player_key(KEY_ACT_PLAYPAUSE);
		break;
	case BT_CMD_PAUSE:
	case BT_CMD_STOP: player_pause(); break;
	case BT_CMD_NEXT: player_key(KEY_ACT_NEXT); break;
	case BT_CMD_PREV: player_key(KEY_ACT_PREV); break;
	}
}

/* ---- the receiver (step 5e) ------------------------------------------------------ */

static void receiver_send(bool on) {
	bt.receiver_calls++;
	if (on) btstack_receiver_ldac(strcmp(prefs_get("btdac.ldac", "0"), "1") == 0); /* the Bluetooth DAC page's switch */
	btstack_receiver(on);
}

/* The receiver's off is done: the stack as bt.on says (off; or on, and 5c's reconnect rules as
 * after a Bluetooth on). */
static void receiver_left(void) {
	printf("bt: the receiver is off\n");
	if (!bt.on) {
		if (bt.up) btstack_power(false);
		bt.up = bt.resuming = false;
	} else if (bt.up) {
		feed(BTP_EV_ON);
	}
	changed();
}

static void handle(const bt_event_t *ev) {
	switch (ev->type) {
	case BT_EV_POWERED:
		if (!ev->ok) {
			bt.up = false; /* the off is done */
		} else if (bt.on || bt.receiver) {
			bool was_up = bt.up, woke = bt.resuming;
			bt.up = true;
			bt.resuming = false;
			if (bt.receiver) {
				/* Up for the receiver, or again after a wake (it comes back with 5c's bluealsa,
				 * the receiver off: ruling R4). */
				if (!was_up || woke) {
					printf("bt: up%s: the receiver\n", woke ? " again after the wake" : "");
					receiver_send(true);
				}
			} else if (woke) {
				printf("bt: up again after the wake\n");
				feed(BTP_EV_WAKE);
			} else if (!was_up) {
				printf("bt: up\n");
				feed(BTP_EV_ON);
				take_early();
			}
		}
		changed();
		break;
	case BT_EV_POWER_FAILED: power_failed(ev->error); break;
	case BT_EV_DEVICES:
		finish_self_links();
		if (bt.receiver) btdac_event(ev);
		changed();
		break;
	case BT_EV_PCM_UP: pcm_up(ev); break;
	case BT_EV_PCM_DOWN:
		if (bt.have_early && same(bt.early.addr, ev->addr)) bt.have_early = false;
		if (same(bt.audio, ev->addr)) feed(BTP_EV_PCM_DOWN);
		break;
	case BT_EV_DISCONNECTED:
		if (same(bt.letgo, ev->addr)) bt.letgo[0] = '\0';
		if (bt.have_early && same(bt.early.addr, ev->addr)) bt.have_early = false;
		if (same(bt.codec_tried, ev->addr)) bt.codec_tried[0] = '\0'; /* the next connection switches again */
		if (same(bt.codec_addr, ev->addr)) codec_stop();
		/* The wake's teardown is the R1's own drop (bt.last tried at the POWERED); any other the device leaving. */
		if (same(bt.audio, ev->addr) || (!bt.audio[0] && same(bt.last, ev->addr)))
			feed(bt.resuming ? BTP_EV_STANDBY_DROP : BTP_EV_DISCONNECTED);
		break;
	case BT_EV_CONNECT_DONE: connect_done(ev); break;
	case BT_EV_PAIR_DONE: pair_done(ev); break;
	case BT_EV_VOLUME:
		/* The device's own buttons: adopted (the stack remembers it too),
		 * except in a fade, when it may be the echo of the faded level. */
		if (ev->addr[0] && !same(bt.vol_addr, ev->addr)) {
			/* Another device's (one whose audio was not taken): its own level, kept for its next connect. */
			printf("bt: %s's volume %d, kept for it\n", ev->addr, ev->volume);
			if (paired(ev->addr) && !same(bt.forgot, ev->addr))
				save_level(ev->addr, ev->volume < 0 ? 0 : ev->volume > 100 ? 100 : ev->volume);
			break;
		}
		if (bt.applied != bt.volume) {
			printf("bt: the device's volume %d, not adopted in a fade\n", ev->volume);
			break;
		}
		int was = bt.volume;
		bt.volume = bt.applied = ev->volume < 0 ? 0 : ev->volume > 100 ? 100 : ev->volume;
		printf("bt: the device's volume %d\n", bt.volume);
		ambient_volume_changed();
		if (bt_on_device() && !usbdac_on() && !bt.receiver) {
			ui_status_volume(bt.volume);
			/* As the side keys show it; the echo of our own setting changes nothing and shows nothing. */
			if (bt.volume != was) ui_volume_popup(bt.volume, sound_max_volume());
		}
		save_volume_soon();
		break;
	case BT_EV_PLAYER_CMD: button(ev->cmd); break;
	case BT_EV_RECEIVER:
		if (bt.receiver_calls > 0) bt.receiver_calls--;
		if (bt.receiver_calls > 0) break; /* a later call's answer is the one that counts */
		if (bt.receiver) btdac_event(ev); /* on, or it failed (everything put back) */
		else receiver_left();
		break;
	case BT_EV_SINK_UP:
	case BT_EV_SINK_DOWN:
	case BT_EV_SINK_VOLUME:
	case BT_EV_SINK_PLAYER:
		if (bt.receiver) btdac_event(ev);
		break;
	}
}

static void on_events(int fd, short revents, void *ud) {
	(void)fd;
	(void)revents;
	(void)ud;
	bt_event_t ev;
	while (btstack_poll_event(&ev)) handle(&ev);
	fflush(stdout);
}

/* ---- bt.h ------------------------------------------------------------------------ */

void bt_start(loop_t *loop) {
	bt.loop = loop;
	bt.t0 = mono_ms();
#if !defined(R1_TARGET)
	const char *scale = getenv("R1_BT_WINDOW_SCALE");
	if (scale && *scale) {
		double s = strtod(scale, NULL);
		if (s > 0 && s <= 1) bt.scale = s;
	}
#endif
	bt.on = strcmp(prefs_get("bt.on", "0"), "1") == 0;
	const char *last = prefs_get("bt.last", "");
	if (strlen(last) == 17) snprintf(bt.last, sizeof bt.last, "%s", last);
	/* bt.volume is bt.last's level until a device connects. Once: bt.volume, the one level every device had before
	 * each had its own, becomes bt.last's own, and goes once that is saved. bt.last with no level of its own and none
	 * to take starts at FIRST_VOLUME, as a new device. */
	int own = bt.last[0] ? saved_level(bt.last) : -1;
	char *end;
	const char *vol = prefs_get("bt.volume", "");
	long v = strtol(vol, &end, 10);
	bool kept = true;
	if (own < 0 && bt.last[0] && *vol && !*end && v >= 0 && v <= 100) {
		own = (int)v;
		char key[40], val[8];
		volume_key(bt.last, key, sizeof key);
		snprintf(val, sizeof val, "%d", own);
		kept = prefs_set(key, val);
	}
	if (*vol && kept) prefs_set("bt.volume", "");
	own_volume(own >= 0 ? bt.last : "");
	bt.volume = own >= 0 ? own : FIRST_VOLUME;
	if (bt.volume > sound_max_volume()) { /* volume.max: a level above it is the cap, saved */
		bt.volume = sound_max_volume();
		save_volume();
	}
	bt.held = same(prefs_get("bt.held", ""), bt.last);
	btp_init(&bt.pol, bt.last[0] != '\0', bt.held);
	save_held(); /* a held with no bt.last is dropped */
	if (!btstack_start(loop) || !loop_add(loop, btstack_event_fd(), POLLIN, on_events, NULL)) {
		printf("bt: cannot start the Bluetooth stack\n");
		btstack_stop();
		bt.on = false;
		duties_set_bt(false);
		return;
	}
	bt.started = true;
	bt.applied = bt.volume;
	btstack_set_volume(bt.volume);
	btstack_set_volume_for(level_for); /* each PCM that appears is set to its device's own level */
	if (bt.sent_any) /* the restore's, from before the stack ran */
		btstack_player_update(bt.sent.title, bt.sent.artist, bt.sent.album, bt.sent.len_ms, bt.sent.playing);
	printf("bt: %s, volume %d, last %s%s\n", bt.on ? "on" : "off", bt.volume, bt.last[0] ? bt.last : "none",
	       bt.held ? " (held)" : "");
	duties_set_bt(bt.on);
	if (bt.on) btstack_power(true);
	tell_status();
}

void bt_shutdown(void) {
	save_volume_now();
	if (bt.tick) lv_timer_delete(bt.tick);
	bt.tick = NULL;
	codec_stop();
	if (!bt.started) return;
	bt.started = false;
	if (player_on_bt()) {
		/* Off the device before the stack goes, paused so the jack plays nothing. */
		player_pause();
		player_output(false, NULL, 0);
	}
	loop_remove(bt.loop, btstack_event_fd());
	btstack_stop(); /* powers off: the next run (a re-exec too) starts clean */
}

bool bt_on_device(void) {
	return player_on_bt();
}

void bt_apply_level(int step) {
	bt.applied = step < 0 ? 0 : step > 100 ? 100 : step;
	printf("bt: level %d\n", bt.applied);
	btstack_set_volume(bt.applied);
}

void bt_cap_volume(int cap) {
	if (bt.volume <= cap) return;
	bt.volume = cap;
	if (bt.applied > cap) {
		bt.applied = cap;
		if (bt.started) btstack_set_volume(cap);
	}
	printf("bt: volume %d (volume.max)\n", cap);
	ambient_volume_changed();
	if (player_on_bt() && !usbdac_on()) ui_status_volume(cap); /* the USB DAC's mode owns the bar while on */
	save_volume_soon();
}

void bt_set_volume(int step, bool popup) {
	bt.volume = bt.applied = step < 0 ? 0 : step > 100 ? 100 : step;
	btstack_set_volume(bt.volume);
	ambient_volume_changed();
	if (popup) ui_volume_popup(bt.volume, sound_max_volume());
	ui_status_volume(bt.volume);
	save_volume_soon();
}

int bt_volume(void) {
	return bt.volume;
}

const char *bt_codec(void) {
	return bt.audio[0] ? bt.codec : "";
}

void bt_woke(void) {
	if (!(bt.on || bt.receiver) || !bt.up) return;
	bt.resuming = true;
	/* The link went with the chip's state: the output to the DAC now, not when the stack's teardown says so, so a Play
	 * meanwhile opens no PCM that is gone. No toast (bt.resuming); the wake's POWERED tries bt.last at once. */
	if (bt.audio[0] && !bt.receiver) feed(BTP_EV_STANDBY_DROP);
	btstack_resume();
	changed(); /* "Turning on…" until its POWERED */
}

bool bt_starting(void) {
	return bt.started && (bt.on || bt.receiver) && (!bt.up || bt.resuming);
}

/* Spec 7's metadata: a book sends the chapter as the title and the book as
 * the album. Sent when any of it changes. */
void bt_now_playing(const ui_np_t *np) {
	meta_t m;
	memset(&m, 0, sizeof m);
	library_t *lib = ui_library();
	if (np->path) {
		snprintf(m.path, sizeof m.path, "%s", np->path);
		m.playing = np->playing;
		m.len_ms = np->duration_ms;
		/* The same file: no lookup. A station's path stays as its songs change: looked up each time. */
		if (bt.sent_any && strcmp(bt.sent.path, m.path) == 0 && !radio_path(m.path)) {
			memcpy(m.title, bt.sent.title, sizeof m.title);
			memcpy(m.artist, bt.sent.artist, sizeof m.artist);
			memcpy(m.album, bt.sent.album, sizeof m.album);
		} else {
			lib_track_t t;
			if (ui_track_meta(np->path, &t)) { /* the library's, or Spotify's for a spotify:track: path */
				snprintf(m.title, sizeof m.title, "%s", t.title);
				snprintf(m.artist, sizeof m.artist, "%s", t.artist);
				snprintf(m.album, sizeof m.album, "%s", t.album);
			} else {
				const char *s = strrchr(np->path, '/');
				snprintf(m.title, sizeof m.title, "%s", s ? s + 1 : np->path);
			}
			lib_book_t b;
			if (np->book && np->book[0] && lib && library_book_by_key(lib, np->book, &b)) {
				snprintf(m.album, sizeof m.album, "%s", b.title);
				if (b.author[0]) snprintf(m.artist, sizeof m.artist, "%s", b.author);
			}
		}
		if (np->book && np->book[0] && np->chapter_title && np->chapter_title[0]) {
			snprintf(m.title, sizeof m.title, "%s", np->chapter_title);
			m.len_ms = np->chapter_dur_ms;
		}
	}
	if (bt.sent_any && memcmp(&m, &bt.sent, sizeof m) == 0) return;
	bt.sent = m;
	bt.sent_any = true;
	btstack_player_update(m.title, m.artist, m.album, m.len_ms, m.playing);
}

/* ---- the UI's actions ------------------------------------------------------------- */

void bt_set_on(bool on) {
	if (!bt.started || on == bt.on) return;
	if (bt.receiver) {
		/* The receiver holds the stack: the switch stays as it was (ui_bt_changed puts it back). */
		printf("bt: not turned %s: the Bluetooth DAC is on\n", on ? "on" : "off");
		ui_toast(tr("Bluetooth DAC is on"));
		changed();
		return;
	}
	printf("bt: turned %s\n", on ? "on" : "off");
	if (on) {
		bt.on = true;
		save_on();
		duties_set_bt(true);
		btstack_power(true);
	} else {
		feed(BTP_EV_OFF); /* off Bluetooth before the stack goes */
		bt.on = bt.up = bt.resuming = bt.have_early = false;
		bt.want[0] = bt.letgo[0] = '\0';
		save_on();
		btstack_power(false);
		duties_set_bt(false);
	}
	changed();
}

/* Discovery (and Discoverable) while the scan list asks, the stack is up
 * and the screen is on. */
static void scan_send(void) {
	bool on = bt.started && bt.scan_ui && bt.up && !bt.screen_off;
	if (on == bt.scanning) return;
	bt.scanning = on;
	printf("bt: scan %s\n", on ? "on" : "off");
	btstack_scan(on);
}

void bt_scan(bool on) {
	bt.scan_ui = on;
	scan_send();
}

void bt_screen(bool on) {
	bt.screen_off = !on;
	scan_send();
}

/* The person's connect (or pair) to addr: a try still in flight for another
 * device gives up first, and the policy hears of it. */
static bool user_connect(const char *addr) {
	if (!bt.up || bt.receiver || !addr || strlen(addr) != 17 || same(bt.audio, addr)) return false;
	if (bt.want[0] && !same(bt.want, addr)) btstack_disconnect(bt.want);
	bool in_flight = same(bt.want, addr);
	if (same(bt.letgo, addr)) bt.letgo[0] = '\0';
	snprintf(bt.want, sizeof bt.want, "%s", addr);
	bt.want_user = true;
	feed(BTP_EV_USER_CONNECT);
	changed(); /* the page shows the row in progress */
	return !in_flight; /* the one in flight answers for this one */
}

void bt_pair(const char *addr) {
	if (!bt.up || !addr) return;
	printf("bt: pair %s\n", addr);
	if (same(bt.forgot, addr)) bt.forgot[0] = '\0';
	if (same(bt.audio, addr)) return;
	if (user_connect(addr)) btstack_pair(addr);
}

void bt_connect(const char *addr) {
	if (!addr) return;
	printf("bt: connect %s\n", addr);
	if (same(bt.forgot, addr)) bt.forgot[0] = '\0';
	if (user_connect(addr)) btstack_connect(addr);
}

/* The person lets addr go: the output leaves it (paused if it played), and
 * nothing reconnects it; a connect to it in flight is over. bt.last let go is
 * held: Bluetooth on and a wake no longer try it (btpolicy). */
static void let_go(const char *addr) {
	if (same(bt.audio, addr)) {
		if (same(bt.want, addr)) bt.want[0] = '\0';
		feed(BTP_EV_USER_DISCONNECT);
	} else if (same(bt.want, addr)) {
		bt.want[0] = '\0';
		feed(BTP_EV_CONNECT_FAILED); /* the answer to it */
	}
	if (bt.have_early && same(bt.early.addr, addr)) bt.have_early = false;
	/* Whatever state it was in (the audio, a try, a link of its own without audio, the Bluetooth DAC's). */
	if (same(bt.last, addr)) feed(BTP_EV_HOLD);
}

void bt_disconnect(const char *addr) {
	if (!bt.started || !addr) return;
	printf("bt: disconnect %s\n", addr);
	let_go(addr);
	snprintf(bt.letgo, sizeof bt.letgo, "%.17s", addr);
	/* Its audio goes before its link: not a device that linked by itself (finish_self_links). */
	snprintf(bt.finished, sizeof bt.finished, "%.17s", addr);
	btstack_disconnect(addr);
	changed();
}

void bt_forget(const char *addr) {
	if (!bt.started || !addr) return;
	printf("bt: forget %s\n", addr);
	let_go(addr);
	btstack_forget(addr);
	snprintf(bt.forgot, sizeof bt.forgot, "%.17s", addr);
	if (bt.have_early && same(bt.early.addr, addr)) bt.have_early = false;
	if (same(bt.vol_addr, addr)) { /* bt.volume stays for the bar, the level of no device */
		if (bt.volume_timer) lv_timer_delete(bt.volume_timer);
		bt.volume_timer = NULL;
		own_volume("");
	}
	char key[40];
	volume_key(addr, key, sizeof key);
	prefs_set(key, ""); /* paired again, it starts at FIRST_VOLUME */
	if (same(bt.last, addr)) {
		bt.last[0] = '\0';
		prefs_set("bt.last", "");
		feed(BTP_EV_FORGET);
	}
	changed();
}

static bool codec_name_ok(const char *c) {
	size_t n = strlen(c);
	if (n >= 8) return false;
	for (size_t i = 0; i < n; i++)
		if (!isalnum((unsigned char)c[i]) && c[i] != '-') return false;
	return true;
}

void bt_set_codec(const char *addr, const char *codec) {
	if (!bt.started || !addr || strlen(addr) != 17 || !codec || !codec_name_ok(codec)) return;
	char key[40];
	snprintf(key, sizeof key, "bt.codec.%.17s", addr);
	prefs_set(key, codec);
	printf("bt: codec for %s: %s\n", addr, codec[0] ? codec : "automatic");
	if (codec[0] && same(bt.audio, addr) && strcmp(bt.codec, codec) != 0) {
		snprintf(bt.codec_tried, sizeof bt.codec_tried, "%s", addr); /* the PCM_UP it brings asks for nothing more */
		codec_switch_soon(addr, codec); /* at once on a settled link */
	} else if (same(bt.codec_addr, addr)) {
		codec_stop(); /* Automatic, or the codec it has: a waiting switch is not wanted now */
	}
	changed();
}

bool bt_rename(const char *addr, const char *name) {
	if (!bt.started || !bt.up || !addr || !name || !utf8_valid((const uint8_t *)name, strlen(name))) return false;
	printf("bt: rename %s to \"%s\"\n", addr, name);
	btstack_rename(addr, name);
	return true;
}

size_t bt_devices(ui_bt_device_t *out, size_t cap) {
	bt_device_t d[MAX_DEVICES];
	size_t n = btstack_devices(d, cap < MAX_DEVICES ? cap : MAX_DEVICES);
	for (size_t i = 0; i < n; i++) {
		ui_bt_device_t *o = &out[i];
		memset(o, 0, sizeof *o);
		memcpy(o->addr, d[i].addr, sizeof o->addr); /* the same sizes */
		memcpy(o->name, d[i].name, sizeof o->name);
		o->addr[sizeof o->addr - 1] = o->name[sizeof o->name - 1] = '\0';
		o->paired = d[i].paired;
		o->connected = d[i].connected;
		o->sender = d[i].sender;
		o->rssi = d[i].rssi;
		o->battery = d[i].battery;
		o->bat_left = d[i].bat_left;
		o->bat_right = d[i].bat_right;
		o->bat_case = d[i].bat_case;
		o->chg_left = d[i].chg_left;
		o->chg_right = d[i].chg_right;
		o->chg_case = d[i].chg_case;
		o->ncodecs = d[i].ncodecs < 6 ? d[i].ncodecs : 6;
		memcpy(o->codecs, d[i].codecs, sizeof o->codecs);
		snprintf(o->codec_pref, sizeof o->codec_pref, "%.7s", codec_pref(d[i].addr));
	}
	return n;
}

void bt_state(ui_bt_state_t *out) {
	memset(out, 0, sizeof *out);
	out->on = bt.on;
	out->starting = bt.on && (!bt.up || bt.resuming); /* after a wake too: the devices are gone until it is up */
	out->audio = bt.audio[0] != '\0';
	snprintf(out->pending, sizeof out->pending, "%s", bt.want);
	if (out->audio) {
		snprintf(out->addr, sizeof out->addr, "%s", bt.audio);
		name_of(bt.audio, out->name, sizeof out->name);
		snprintf(out->codec, sizeof out->codec, "%s", bt.codec);
	}
}

void bt_receiver(bool on) {
	if (on == bt.receiver) return;
	if (on && !bt.started) {
		bt_event_t ev = {.type = BT_EV_RECEIVER, .ok = false};
		snprintf(ev.error, sizeof ev.error, "the Bluetooth stack is not running");
		btdac_event(&ev);
		return;
	}
	bt.receiver = on;
	printf("bt: receiver %s\n", on ? "on" : "off");
	if (on) {
		feed(BTP_EV_OFF); /* off Bluetooth (paused if it played there), and nothing reconnects */
		bt.want[0] = bt.finishing[0] = '\0';
		if (bt.up) receiver_send(true);
		else if (!bt.on) btstack_power(true); /* its POWERED sends the receiver */
		/* else bt.on's bring-up is under way: its POWERED sends it */
	} else if (bt.up) {
		receiver_send(false); /* its answer: receiver_left */
	} else if (!bt.on) {
		btstack_power(false); /* coming up for the receiver: not any more */
	}
	changed();
}

void bt_receiver_restart(void) {
	if (!bt.receiver || !bt.up) return;
	printf("bt: receiver restarted for its codecs\n");
	receiver_send(false); /* the off's answer is not the last call's: skipped, the mode stays on */
	receiver_send(true);
}
