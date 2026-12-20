/* btstack's fake (R1_BT_FAKE=1, host builds): no bus, no radio. A scripted
 * world of devices; power-on succeeds after 100 ms unless told to fail, and
 * the rest answers at once, in the order the real stack's events come. */
#include "src/device/btstack_impl.h"

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/timerfd.h>
#include <unistd.h>

#define FAKE_DEVICES 16
#define POWER_MS 100
#define FAKE_RATE 44100
#define FAKE_CODEC "SBC"
#define FAKE_DEVICE_STEP 100 /* a device's own level before any step is given: the AirPods' 127 */

/* A sender's side of a device (the receiver, step 5e). */
typedef struct {
	bool sink;	  /* its sink PCM is up */
	int raw;		   /* the sink PCM's Volume, as last read or written; -1 unknown */
	bts_echo_t echoes; /* btstack_sink_volume's writes, until their echoes */
	bool has_player, playing;
	char title[128], artist[128];
} fake_sender_t;

typedef struct {
	loop_t *loop;
	int timer; /* the power-on delay */
	bool powering, powered, fail_next, slow_disconnect, slow_connect;
	char held[18]; /* a slow connect's device: its PCM is up, its CONNECT_DONE waits for "connect-done" */
	bool scanning;
	bool receiver, fail_receiver;
	int volume; /* the latest step, from btstack_set_volume or the device; -1 for none */
	bt_device_t world[FAKE_DEVICES];
	size_t n;
	uint32_t rate[FAKE_DEVICES];
	char codec[FAKE_DEVICES][8];
	char own[FAKE_DEVICES][64]; /* the device's own name, for a rename to "" */
	char offers[FAKE_DEVICES][BT_CODECS_MAX][8]; /* "codecs": what the device offers ([0] "" for SBC and AAC) */
	int noffers[FAKE_DEVICES];
	fake_sender_t snd[FAKE_DEVICES];
} fake_t;

static fake_t f = {.timer = -1};

static bt_device_t *find(const char *addr) {
	for (size_t i = 0; i < f.n; i++) {
		if (strcasecmp(f.world[i].addr, addr) == 0) return &f.world[i];
	}
	return NULL;
}

static void post_devices(void) {
	if (f.powered) bts_post_simple(BT_EV_DEVICES, NULL, true, NULL);
}

static fake_sender_t *snd_of(const bt_device_t *d) {
	return &f.snd[d - f.world];
}

/* The sender whose sink PCM is up, or NULL. */
static bt_device_t *the_sender(void) {
	for (size_t i = 0; i < f.n; i++) {
		if (f.snd[i].sink) return &f.world[i];
	}
	return NULL;
}

/* As the real stack's one-sender test: a sender other than d has its sink PCM up, or is linked. */
static bool sender_connected(const bt_device_t *d) {
	for (size_t i = 0; i < f.n; i++) {
		if (&f.world[i] != d && (f.snd[i].sink || (f.world[i].connected && f.world[i].sender))) return true;
	}
	return false;
}

static void post_player(const bt_device_t *d, bool status_reported) {
	const fake_sender_t *s = snd_of(d);
	bt_event_t ev = {.type = BT_EV_SINK_PLAYER, .ok = true, .playing = s->playing, .has_player = s->has_player};
	ev.status_reported = status_reported;
	snprintf(ev.addr, sizeof ev.addr, "%s", d->addr);
	snprintf(ev.title, sizeof ev.title, "%s", s->title);
	snprintf(ev.artist, sizeof ev.artist, "%s", s->artist);
	bts_post(&ev);
}

static void sink_down(bt_device_t *d) {
	fake_sender_t *s = snd_of(d);
	if (!s->sink) return;
	s->sink = false;
	s->echoes.n = 0;
	bts_post_simple(BT_EV_SINK_DOWN, d->addr, true, NULL);
}

static void pcm_up(bt_device_t *d, uint32_t rate, const char *codec) {
	size_t i = (size_t)(d - f.world);
	d->connected = true;
	d->audio = true;
	f.rate[i] = rate;
	snprintf(f.codec[i], sizeof f.codec[i], "%s", codec);
	int own = bts_volume_for(d->addr, FAKE_DEVICE_STEP); /* as the real stack: the device's own level, if given */
	if (own >= 0) f.volume = own;
	bt_event_t ev = {.type = BT_EV_PCM_UP, .ok = true, .sink_rate = rate, .volume = f.volume >= 0 ? f.volume : FAKE_DEVICE_STEP};
	snprintf(ev.addr, sizeof ev.addr, "%s", d->addr);
	snprintf(ev.codec, sizeof ev.codec, "%s", codec);
	bts_post(&ev);
}

/* The link goes: the PCM first, then the player, then bluez's word. */
static void drop(bt_device_t *d) {
	if (d->audio) {
		d->audio = false;
		bts_post_simple(BT_EV_PCM_DOWN, d->addr, true, NULL);
	}
	sink_down(d);
	fake_sender_t *s = snd_of(d);
	if (s->has_player) {
		*s = (fake_sender_t){.raw = s->raw};
		if (d->sender) post_player(d, false);
	}
	if (d->connected) {
		d->connected = false;
		bts_post_simple(BT_EV_DISCONNECTED, d->addr, true, NULL);
	}
}

static void drop_all(void) {
	for (size_t i = 0; i < f.n; i++) drop(&f.world[i]);
}

static void arm(int ms) {
	struct itimerspec its = {.it_value = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000}};
	timerfd_settime(f.timer, 0, &its, NULL);
}

static void on_timer(int fd, short revents, void *ud) {
	(void)revents;
	(void)ud;
	uint64_t n;
	if (read(fd, &n, sizeof n) != (ssize_t)sizeof n || !f.powering) return;
	f.powering = false;
	if (f.fail_next) {
		f.fail_next = false;
		printf("btstack(fake): power-on fails\n");
		bts_post_simple(BT_EV_POWER_FAILED, NULL, false, "the radio didn't start (fake)");
		return;
	}
	f.powered = true;
	printf("btstack(fake): on\n");
	bts_post_simple(BT_EV_POWERED, NULL, true, NULL);
	if (f.n) post_devices();
}

static bool fake_start(loop_t *loop) {
	f.loop = loop;
	f.volume = -1;
	f.timer = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
	if (f.timer < 0) return false;
	if (!loop_add(loop, f.timer, POLLIN, on_timer, NULL)) {
		close(f.timer);
		f.timer = -1;
		return false;
	}
	printf("btstack(fake): started\n");
	return true;
}

static void fake_power(bool on) {
	if (on) {
		if (f.powered) bts_post_simple(BT_EV_POWERED, NULL, true, NULL);
		else if (!f.powering) {
			f.powering = true;
			arm(POWER_MS);
		}
		return;
	}
	bool was_powering = f.powering;
	f.powering = false;
	arm(0);
	if (f.powered || was_powering) {
		drop_all();
		post_devices();
		f.powered = f.receiver = false;
		f.scanning = false;
	}
	printf("btstack(fake): off\n");
	bts_post_simple(BT_EV_POWERED, NULL, false, NULL);
}

static void fake_resume(void) {
	if (!f.powered) return;
	drop_all();
	f.powered = f.receiver = false;
	f.powering = true;
	arm(POWER_MS);
}

static void fake_scan(bool on) {
	f.scanning = on && f.powered;
	printf("btstack(fake): scan %s\n", f.scanning ? "on" : "off");
}

/* Connected for audio, the old device first let go. */
static void connect_to(const char *addr) {
	bt_device_t *d = f.powered ? find(addr) : NULL;
	const char *why = !f.powered ? "Bluetooth is off" : !d ? "no such device" : !d->paired ? "not paired" : NULL;
	if (why) {
		bts_post_simple(BT_EV_CONNECT_DONE, addr, false, why);
		return;
	}
	for (size_t i = 0; i < f.n; i++) {
		if (&f.world[i] != d && f.world[i].audio) drop(&f.world[i]); /* one audio device at a time */
	}
	if (!d->audio) {
		pcm_up(d, FAKE_RATE, FAKE_CODEC);
		post_devices();
	}
	if (f.slow_connect) { /* as bluealsa: the PCM shows while bluez still opens the stream */
		f.slow_connect = false;
		snprintf(f.held, sizeof f.held, "%s", d->addr);
		return;
	}
	bts_post_simple(BT_EV_CONNECT_DONE, addr, true, NULL);
}

static void fake_pair(const char *addr) {
	bt_device_t *d = f.powered ? find(addr) : NULL;
	if (!d) {
		bts_post_simple(BT_EV_PAIR_DONE, addr, false, f.powered ? "no such device" : "Bluetooth is off");
		return;
	}
	d->paired = true;
	post_devices();
	bts_post_simple(BT_EV_PAIR_DONE, addr, true, NULL);
	connect_to(addr);
}

static void fake_disconnect(const char *addr) {
	bt_device_t *d = f.powered ? find(addr) : NULL;
	if (!d || !d->connected) return;
	if (f.slow_disconnect && d->audio) { /* as bluez: the audio goes, the link after it (bt-fake disconnect) */
		f.slow_disconnect = false;
		d->audio = false;
		bts_post_simple(BT_EV_PCM_DOWN, d->addr, true, NULL);
	} else {
		drop(d);
	}
	post_devices();
}

static void fake_forget(const char *addr) {
	bt_device_t *d = f.powered ? find(addr) : NULL;
	if (!d) return;
	drop(d);
	size_t i = (size_t)(d - f.world);
	memmove(&f.world[i], &f.world[i + 1], (f.n - i - 1) * sizeof f.world[0]);
	memmove(&f.rate[i], &f.rate[i + 1], (f.n - i - 1) * sizeof f.rate[0]);
	memmove(&f.codec[i], &f.codec[i + 1], (f.n - i - 1) * sizeof f.codec[0]);
	memmove(&f.snd[i], &f.snd[i + 1], (f.n - i - 1) * sizeof f.snd[0]);
	memmove(&f.own[i], &f.own[i + 1], (f.n - i - 1) * sizeof f.own[0]);
	memmove(&f.offers[i], &f.offers[i + 1], (f.n - i - 1) * sizeof f.offers[0]);
	memmove(&f.noffers[i], &f.noffers[i + 1], (f.n - i - 1) * sizeof f.noffers[0]);
	f.n--;
	post_devices();
}

/* d's codecs: the scripted ones, else SBC and AAC. */
static int offers(const bt_device_t *d, char out[BT_CODECS_MAX][8]) {
	size_t i = (size_t)(d - f.world);
	if (!f.noffers[i]) {
		snprintf(out[0], 8, "SBC");
		snprintf(out[1], 8, "AAC");
		return 2;
	}
	memcpy(out, f.offers[i], sizeof f.offers[i]);
	return f.noffers[i];
}

static void fake_select_codec(const char *addr, const char *codec) {
	bt_device_t *d = f.powered ? find(addr) : NULL;
	if (!d || !d->audio) return;
	char o[BT_CODECS_MAX][8];
	int n = offers(d, o);
	for (int i = 0; i < n; i++) {
		if (strcmp(o[i], codec) != 0) continue;
		size_t k = (size_t)(d - f.world);
		printf("btstack-fake: codec %s\n", codec);
		d->audio = false; /* as bluealsa: the PCM goes, and comes back with the codec */
		bts_post_simple(BT_EV_PCM_DOWN, d->addr, true, NULL);
		pcm_up(d, f.rate[k], codec);
		post_devices();
		return;
	}
}

static void fake_rename(const char *addr, const char *name) {
	bt_device_t *d = f.powered ? find(addr) : NULL;
	if (!d) return;
	snprintf(d->name, sizeof d->name, "%.63s", name[0] ? name : f.own[d - f.world]);
	post_devices();
}

/* Connected first, then paired, then the rest, each in the order added. */
static size_t fake_devices(bt_device_t *out, size_t cap) {
	if (!f.powered) return 0;
	size_t k = 0;
	for (int rank = 0; rank < 3; rank++) {
		for (size_t i = 0; i < f.n && k < cap; i++) {
			const bt_device_t *d = &f.world[i];
			int r = d->connected ? 0 : d->paired ? 1 : 2;
			if (r != rank) continue;
			out[k] = *d;
			out[k].ncodecs = d->audio ? offers(d, out[k].codecs) : 0;
			k++;
		}
	}
	return k;
}

static void fake_set_volume(int step) {
	f.volume = step < 0 ? 0 : step > 100 ? 100 : step;
}

static void fake_player_update(const char *title, const char *artist, const char *album, uint64_t len_ms, bool playing) {
	printf("btstack(fake): player \"%s\" by \"%s\" on \"%s\", %llu ms, %s\n", title ? title : "", artist ? artist : "",
		   album ? album : "", (unsigned long long)len_ms, playing ? "playing" : "paused");
}

/* As the real stack's job: on lets go of what is connected; off of the sender. */
static void fake_receiver(bool on) {
	if (on && (!f.powered || f.fail_receiver)) {
		const char *why = !f.powered ? "Bluetooth is off" : "bluealsa didn't start (fake)";
		if (f.powered) f.fail_receiver = false;
		printf("btstack-fake: receiver fails: %s\n", why);
		bts_post_simple(BT_EV_RECEIVER, NULL, false, why);
		return;
	}
	if (f.powered && on != f.receiver) {
		bool any = false;
		for (size_t i = 0; i < f.n; i++) {
			bt_device_t *d = &f.world[i];
			if (!d->connected || (!on && !d->sender && !f.snd[i].sink)) continue;
			printf("btstack-fake: receiver lets go of %s\n", d->addr);
			drop(d);
			any = true;
		}
		if (any) post_devices();
	}
	f.receiver = on && f.powered;
	printf("btstack-fake: receiver %s%s\n", on ? "on" : "off", on && bts_receiver_ldac() ? " with LDAC" : "");
	bts_post_simple(BT_EV_RECEIVER, NULL, true, NULL);
}

static void fake_sink_volume(int raw) {
	raw = raw < 0 ? 0 : raw > 127 ? 127 : raw;
	bt_device_t *d = the_sender();
	fake_sender_t *s = d ? snd_of(d) : NULL;
	if (!s || s->raw == raw) return;
	bts_echo_wrote(&s->echoes, raw);
	s->raw = raw;
	printf("btstack-fake: sink volume %d\n", raw);
}

static const char *const cmd_names[] = {"playpause", "play", "pause", "stop", "next", "prev"};

/* A sender without a player: nothing. */
static void fake_sink_control(bt_player_cmd_t c) {
	bt_device_t *d = the_sender();
	if (!d || !snd_of(d)->has_player || (unsigned)c >= sizeof cmd_names / sizeof cmd_names[0]) return;
	printf("btstack-fake: sink control %s\n", cmd_names[c]);
}

static void fake_stop(void) {
	if (f.timer >= 0) {
		loop_remove(f.loop, f.timer);
		close(f.timer);
	}
	f = (fake_t){.timer = -1};
}

/* --- the script ---------------------------------------------------------------- */

/* rest ends in the word w (after a space, or all of it): cut off, true. */
static bool last_word(char *rest, const char *w) {
	size_t len = strlen(rest), n = strlen(w);
	if (len < n || strcmp(rest + len - n, w) != 0 || (len > n && rest[len - n - 1] != ' ')) return false;
	rest[len > n ? len - n - 1 : 0] = '\0';
	return true;
}

/* "device <addr> <name...> [paired] [sender]" */
static bool script_device(char *rest) {
	char *addr = strtok_r(rest, " ", &rest);
	if (!addr || !bts_addr_valid(addr)) return false;
	while (*rest == ' ') rest++;
	bool sender = false, paired = false;
	for (bool more = true; more;) { /* either order */
		more = false;
		if (last_word(rest, "sender")) more = sender = true;
		if (last_word(rest, "paired")) more = paired = true;
	}
	if (!*rest) return false;
	bt_device_t *d = find(addr);
	if (!d) {
		if (f.n == FAKE_DEVICES) return false;
		d = &f.world[f.n++];
		*d = (bt_device_t){.rssi = -60, .battery = -1, .bat_left = -1, .bat_right = -1, .bat_case = -1};
		f.snd[f.n - 1] = (fake_sender_t){.raw = -1};
		f.noffers[f.n - 1] = 0;
		snprintf(d->addr, sizeof d->addr, "%s", addr);
	}
	snprintf(d->name, sizeof d->name, "%s", rest);
	snprintf(f.own[d - f.world], sizeof f.own[0], "%s", rest);
	d->paired = d->paired || paired;
	d->sender = d->sender || sender;
	post_devices();
	return true;
}

/* "codecs <addr> <codec>...": what the device offers. */
static bool script_codecs(char *rest) {
	char *addr = strtok_r(rest, " ", &rest);
	bt_device_t *d = addr ? find(addr) : NULL;
	if (!d) return false;
	size_t i = (size_t)(d - f.world);
	int n = 0;
	for (char *c; n < BT_CODECS_MAX && (c = strtok_r(NULL, " ", &rest));) snprintf(f.offers[i][n++], 8, "%.7s", c);
	if (!n) return false;
	f.noffers[i] = n;
	post_devices();
	return true;
}

/* "parts <addr> <left> <right> <case> [charging parts, of l r c]": AirPods' own report (-1 unknown). */
static bool script_parts(char *rest) {
	char *addr = strtok_r(rest, " ", &rest);
	char *l = strtok_r(NULL, " ", &rest), *r = strtok_r(NULL, " ", &rest), *c = strtok_r(NULL, " ", &rest);
	char *chg = strtok_r(NULL, " ", &rest);
	bt_device_t *d = addr ? find(addr) : NULL;
	if (!d || !l || !r || !c) return false;
	d->bat_left = atoi(l);
	d->bat_right = atoi(r);
	d->bat_case = atoi(c);
	d->chg_left = chg && strchr(chg, 'l');
	d->chg_right = chg && strchr(chg, 'r');
	d->chg_case = chg && strchr(chg, 'c');
	post_devices();
	return true;
}

/* "link <addr> up": the device links by itself and opens no audio (AirPods out of their case);
 * a connect then brings its PCM up as usual. */
static bool script_link(char *rest) {
	char *addr = strtok_r(rest, " ", &rest);
	char *dir = strtok_r(NULL, " ", &rest);
	bt_device_t *d = addr ? find(addr) : NULL;
	if (!d || !dir || strcmp(dir, "up") != 0) return false;
	if (!f.powered) return true;
	d->connected = true;
	post_devices();
	return true;
}

/* "battery <addr> <percent>": the device reports its battery (-1 unknown), as AAP or HFP would. */
static bool script_battery(char *rest) {
	char *addr = strtok_r(rest, " ", &rest);
	char *pct = strtok_r(NULL, " ", &rest);
	bt_device_t *d = addr ? find(addr) : NULL;
	if (!d || !pct) return false;
	d->battery = atoi(pct);
	post_devices();
	return true;
}

/* "pcm <addr> up|down [rate codec]": the device's own doing. Also while powering on: the real adapter is
 * connectable before the stack posts POWERED. */
static bool script_pcm(char *rest) {
	char *addr = strtok_r(rest, " ", &rest);
	char *dir = strtok_r(NULL, " ", &rest);
	char *rate = strtok_r(NULL, " ", &rest);
	char *codec = strtok_r(NULL, " ", &rest);
	bt_device_t *d = addr ? find(addr) : NULL;
	if (!d || !dir || (strcmp(dir, "up") != 0 && strcmp(dir, "down") != 0)) return false;
	if (!f.powered && !f.powering) return true;
	if (strcmp(dir, "up") == 0) {
		if (d->audio) return true;
		pcm_up(d, rate ? (uint32_t)strtoul(rate, NULL, 10) : FAKE_RATE, codec ? codec : FAKE_CODEC);
	} else {
		if (!d->audio) return true;
		d->audio = false;
		bts_post_simple(BT_EV_PCM_DOWN, d->addr, true, NULL);
	}
	post_devices();
	return true;
}

/* "sink <addr> up|down [rate codec]": a sender's sink PCM, while the receiver
 * is on. A second sender's is let go at once (the one-sender rule). */
static bool script_sink(char *rest) {
	char *addr = strtok_r(rest, " ", &rest);
	char *dir = strtok_r(NULL, " ", &rest);
	char *rate = strtok_r(NULL, " ", &rest);
	char *codec = strtok_r(NULL, " ", &rest);
	bt_device_t *d = addr ? find(addr) : NULL;
	if (!d || !dir || (strcmp(dir, "up") != 0 && strcmp(dir, "down") != 0)) return false;
	if (!f.powered || !f.receiver) return true;
	fake_sender_t *s = snd_of(d);
	if (strcmp(dir, "down") == 0) {
		sink_down(d);
		return true;
	}
	if (s->sink) return true;
	bool was = d->sender;
	d->sender = true;
	if (sender_connected(d)) {
		printf("btstack-fake: disconnect %s\n", d->addr);
		if (!was) post_devices();
		return true;
	}
	s->sink = true;
	s->echoes.n = 0;
	bool link = !d->connected;
	d->connected = true;
	bt_event_t ev = {.type = BT_EV_SINK_UP, .ok = true, .sink_rate = rate ? (uint32_t)strtoul(rate, NULL, 10) : FAKE_RATE,
					 .raw = s->raw};
	snprintf(ev.addr, sizeof ev.addr, "%s", d->addr);
	snprintf(ev.codec, sizeof ev.codec, "%s", codec ? codec : FAKE_CODEC);
	bts_post(&ev);
	if (s->has_player) post_player(d, false);
	if (link || !was) post_devices();
	return true;
}

/* "sink-volume <addr> <raw>": the sender's slider; our write's echo is no event. */
static bool script_sink_volume(char *rest) {
	char *addr = strtok_r(rest, " ", &rest);
	char *num = strtok_r(NULL, " ", &rest);
	bt_device_t *d = addr ? find(addr) : NULL;
	char *end;
	long v = num ? strtol(num, &end, 10) : -1;
	if (!d || !num || *end || v < 0 || v > 127) return false;
	fake_sender_t *s = snd_of(d);
	if (!f.powered || !s->sink) return true;
	if (bts_echo_take(&s->echoes, (int)v) || v == s->raw) return true; /* ours, or no change */
	s->raw = (int)v;
	bt_event_t ev = {.type = BT_EV_SINK_VOLUME, .ok = true, .raw = (int)v};
	snprintf(ev.addr, sizeof ev.addr, "%s", d->addr);
	bts_post(&ev);
	return true;
}

/* "sink-track <addr> <title>|<artist>", "sink-status <addr> playing|paused":
 * the sender's player (it appears with the first). */
static bool script_sink_player(bool track, char *rest) {
	char *addr = strtok_r(rest, " ", &rest);
	bt_device_t *d = addr ? find(addr) : NULL;
	if (!d) return false;
	while (*rest == ' ') rest++;
	fake_sender_t *s = snd_of(d);
	if (track) {
		char *bar = strchr(rest, '|');
		if (bar) *bar = '\0';
		snprintf(s->title, sizeof s->title, "%s", rest);
		snprintf(s->artist, sizeof s->artist, "%s", bar ? bar + 1 : "");
	} else if (strcmp(rest, "playing") == 0 || strcmp(rest, "paused") == 0) {
		s->playing = strcmp(rest, "playing") == 0;
	} else {
		return false;
	}
	if (!f.powered) return true;
	s->has_player = true;
	if (d->sender) post_player(d, !track);
	return true;
}

static bool fake_script(const char *line) {
	char buf[192];
	snprintf(buf, sizeof buf, "%s", line);
	char *rest = buf;
	while (*rest == ' ') rest++;
	char *word = strtok_r(rest, " ", &rest);
	if (!word) return false;
	while (*rest == ' ') rest++;
	if (strcmp(word, "device") == 0) return script_device(rest);
	if (strcmp(word, "pcm") == 0) return script_pcm(rest);
	if (strcmp(word, "link") == 0) return script_link(rest);
	if (strcmp(word, "battery") == 0) return script_battery(rest);
	if (strcmp(word, "parts") == 0) return script_parts(rest);
	if (strcmp(word, "codecs") == 0) return script_codecs(rest);
	if (strcmp(word, "sink") == 0) return script_sink(rest);
	if (strcmp(word, "sink-volume") == 0) return script_sink_volume(rest);
	if (strcmp(word, "sink-track") == 0) return script_sink_player(true, rest);
	if (strcmp(word, "sink-status") == 0) return script_sink_player(false, rest);
	if (strcmp(word, "fail-power") == 0) {
		f.fail_next = true;
		return true;
	}
	if (strcmp(word, "slow-disconnect") == 0) {
		f.slow_disconnect = true;
		return true;
	}
	if (strcmp(word, "slow-connect") == 0) {
		f.slow_connect = true;
		return true;
	}
	if (strcmp(word, "connect-done") == 0) {
		if (!f.held[0]) return false;
		bts_post_simple(BT_EV_CONNECT_DONE, f.held, true, NULL);
		f.held[0] = '\0';
		return true;
	}
	if (strcmp(word, "fail-receiver") == 0) {
		f.fail_receiver = true;
		return true;
	}
	if (strcmp(word, "daemon-lost") == 0) {
		bool alsa = strcmp(rest, "bluealsa") == 0;
		if (!alsa && rest[0] && strcmp(rest, "bluetoothd") != 0) return false;
		if (!f.powered) return true;
		/* As the real stack (stack_lost, alsa_lost): one POWER_FAILED first, then the links go as it is taken down.
		 * A daemon that died cannot say its links went first. */
		printf("btstack(fake): %s stopped\n", alsa ? "bluealsa" : "bluetoothd");
		bts_post_simple(BT_EV_POWER_FAILED, NULL, false, alsa ? "bluealsa stopped" : "bluetoothd stopped");
		drop_all();
		post_devices();
		f.powered = f.receiver = false;
		f.scanning = false;
		return true;
	}
	if (strcmp(word, "disconnect") == 0) {
		bt_device_t *d = find(rest);
		if (!d) return false;
		if (f.powered && d->connected) {
			drop(d);
			post_devices();
		}
		return true;
	}
	if (strcmp(word, "volume") == 0) {
		char *end;
		long v = strtol(rest, &end, 10);
		if (end == rest || v < 0 || v > 100) return false;
		while (*end == ' ') end++;
		if (*end) { /* "volume <step> <addr>": that device's own report (its PCM up or not), the fake's level kept */
			if (f.powered) {
				bt_event_t ev = {.type = BT_EV_VOLUME, .ok = true, .volume = (int)v};
				snprintf(ev.addr, sizeof ev.addr, "%.17s", end);
				bts_post(&ev);
			}
			return true;
		}
		if (f.powered && v != f.volume) { /* as the real stack: it becomes the remembered step */
			f.volume = (int)v;
			bt_event_t ev = {.type = BT_EV_VOLUME, .ok = true, .volume = (int)v};
			for (size_t i = 0; i < f.n; i++) /* the device with the audio's */
				if (f.world[i].audio) snprintf(ev.addr, sizeof ev.addr, "%s", f.world[i].addr);
			bts_post(&ev);
		}
		return true;
	}
	if (strcmp(word, "cmd") == 0) {
		for (size_t i = 0; i < sizeof cmd_names / sizeof cmd_names[0]; i++) {
			if (strcmp(rest, cmd_names[i]) != 0) continue;
			if (f.powered) {
				bt_event_t ev = {.type = BT_EV_PLAYER_CMD, .ok = true, .cmd = (bt_player_cmd_t)i};
				bts_post(&ev);
			}
			return true;
		}
		return false;
	}
	return false;
}

const bts_ops_t bts_fake = {
	.start = fake_start,
	.power = fake_power,
	.resume = fake_resume,
	.scan = fake_scan,
	.pair = fake_pair,
	.connect = connect_to,
	.disconnect = fake_disconnect,
	.forget = fake_forget,
	.rename = fake_rename,
	.select_codec = fake_select_codec,
	.devices = fake_devices,
	.set_volume = fake_set_volume,
	.player_update = fake_player_update,
	.receiver = fake_receiver,
	.sink_volume = fake_sink_volume,
	.sink_control = fake_sink_control,
	.stop = fake_stop,
	.script = fake_script,
};
