/* The Bluetooth stack: btstack.h's calls, the event queue, and the real stack
 * on BlueZ and bluealsa. The fake is btstack_fake.c.
 *
 * Threads: the app thread owns the bus connection in the loop (btdbus), which
 * carries the signals, the agent, the player and the async calls; it keeps the
 * device table from the signals. One worker thread runs the jobs (bring-up,
 * teardown, Pair, Connect) with blocking calls on a connection of its own, and
 * waits on the table through a condition variable. What the worker needs done
 * on the app connection (open it, register the agent or the player, hold the
 * discovery) goes to the app thread as a request on a queue in the loop. */
#include "src/core/fsutil.h"
#include "src/core/msgq.h"
#include "src/core/utf8.h"
#include "src/device/aap.h"
#include "src/device/btdbus.h"
#include "src/device/btstack_impl.h"
#include "src/device/child.h"
#include "src/device/radio.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define EVENT_CAPACITY 64

/* --- btstack.h: the calls, the event queue ----------------------------------- */

static const bts_ops_t *ops;
static msgq_t *events;
static atomic_bool devices_queued;

bool btstack_start(loop_t *loop) {
	if (ops) return true;
	events = msgq_create(sizeof(bt_event_t), EVENT_CAPACITY);
	if (!events) return false;
	const bts_ops_t *o = &bts_real;
#ifndef R1_TARGET
	const char *fake = getenv("R1_BT_FAKE");
	if (fake && strcmp(fake, "1") == 0) o = &bts_fake;
#endif
	atomic_store(&devices_queued, false);
	if (!o->start(loop)) {
		msgq_destroy(events);
		events = NULL;
		return false;
	}
	ops = o;
	return true;
}

void btstack_power(bool on) {
	if (ops) ops->power(on);
}

void btstack_resume(void) {
	if (ops) ops->resume();
}

void btstack_scan(bool on) {
	if (ops) ops->scan(on);
}

void btstack_pair(const char *addr) {
	if (ops) ops->pair(addr);
}

void btstack_connect(const char *addr) {
	if (ops) ops->connect(addr);
}

void btstack_disconnect(const char *addr) {
	if (ops) ops->disconnect(addr);
}

void btstack_forget(const char *addr) {
	if (ops) ops->forget(addr);
}

void btstack_select_codec(const char *addr, const char *codec) {
	if (ops && addr && codec && codec[0]) ops->select_codec(addr, codec);
}

void btstack_rename(const char *addr, const char *name) {
	if (ops && addr && name) ops->rename(addr, name);
}

size_t btstack_devices(bt_device_t *out, size_t cap) {
	return ops ? ops->devices(out, cap) : 0;
}

void btstack_set_volume(int step) {
	if (ops) ops->set_volume(step);
}

static int (*volume_for)(const char *addr, int reported); /* the app thread's */
static char volume_device[18];						 /* btstack_set_volume_device's; the app thread's */

void btstack_set_volume_device(const char *addr) {
	snprintf(volume_device, sizeof volume_device, "%.17s", addr ? addr : "");
}

void btstack_set_volume_for(int (*fn)(const char *addr, int reported)) {
	volume_for = fn;
}

int bts_volume_for(const char *addr, int reported) {
	if (!volume_for || !addr) return -1;
	int step = volume_for(addr, reported);
	return step < 0 ? -1 : step > 100 ? 100 : step;
}

void btstack_player_update(const char *title, const char *artist, const char *album, uint64_t len_ms, bool playing) {
	if (ops) ops->player_update(title, artist, album, len_ms, playing);
}

void btstack_receiver(bool on) {
	if (ops) ops->receiver(on);
}

static atomic_bool receiver_ldac; /* set on the app thread, read by the worker's restart */

void btstack_receiver_ldac(bool ldac) {
	atomic_store(&receiver_ldac, ldac);
}

bool bts_receiver_ldac(void) {
	return atomic_load(&receiver_ldac);
}

void btstack_sink_volume(int raw) {
	if (ops) ops->sink_volume(raw);
}

void btstack_sink_control(bt_player_cmd_t c) {
	if (ops) ops->sink_control(c);
}

int btstack_event_fd(void) {
	return events ? msgq_fd(events) : -1;
}

bool btstack_poll_event(bt_event_t *ev) {
	if (!events || !msgq_pop(events, ev)) return false;
	if (ev->type == BT_EV_DEVICES) atomic_store(&devices_queued, false);
	return true;
}

void btstack_stop(void) {
	if (!ops) return;
	ops->stop();
	ops = NULL;
	msgq_destroy(events);
	events = NULL;
}

bool btstack_fake_script(const char *line) {
	return ops && ops->script && line ? ops->script(line) : false;
}

int btstack_volume_raw(int step) {
	step = step < 0 ? 0 : step > 100 ? 100 : step;
	return (step * 127 + 50) / 100;
}

int btstack_volume_step(int raw) {
	raw = raw < 0 ? 0 : raw > 127 ? 127 : raw;
	return (raw * 100 + 63) / 127;
}

void bts_post(const bt_event_t *ev) {
	if (!events) return;
	if (ev->type == BT_EV_DEVICES && atomic_exchange(&devices_queued, true)) return;
	if (!msgq_push(events, ev)) {
		fprintf(stderr, "btstack: event queue full, event %d dropped\n", (int)ev->type);
		if (ev->type == BT_EV_DEVICES) atomic_store(&devices_queued, false);
	}
}

void bts_post_simple(bt_event_type_t type, const char *addr, bool ok, const char *error) {
	bt_event_t ev = {.type = type, .ok = ok};
	if (addr) snprintf(ev.addr, sizeof ev.addr, "%s", addr);
	if (error) snprintf(ev.error, sizeof ev.error, "%s", error);
	bts_post(&ev);
}

/* bluez reports RSSI changes of 8 dBm or more only, and drops RSSI when
 * discovery stops: an RSSI means seen by this discovery. */
bool bts_seen_recently(bool known, int rssi, int64_t seen_ms, int64_t now) {
	return known && (rssi != 0 || (seen_ms && now - seen_ms < BTS_SEEN_MS));
}

bool bts_addr_valid(const char *a) {
	if (!a || strlen(a) != 17) return false;
	for (int i = 0; i < 17; i++) {
		if (i % 3 == 2 ? a[i] != ':' : !isxdigit((unsigned char)a[i])) return false;
	}
	return true;
}

void bts_echo_wrote(bts_echo_t *e, int raw) {
	if (e->n == BTS_ECHOES) {
		memmove(e->raw, e->raw + 1, (BTS_ECHOES - 1) * sizeof e->raw[0]);
		e->n--;
	}
	e->raw[e->n++] = raw;
}

bool bts_echo_take(bts_echo_t *e, int raw) {
	for (int i = 0; i < e->n; i++) {
		if (e->raw[i] != raw) continue;
		memmove(e->raw, e->raw + i + 1, (size_t)(e->n - i - 1) * sizeof e->raw[0]);
		e->n -= i + 1;
		return true;
	}
	return false;
}

bool (*bts_leftover_check)(void);

bool bts_cmdline_receiver(const char *cmdline, size_t len) {
	for (size_t i = 0; cmdline && i < len;) {
		size_t n = strnlen(cmdline + i, len - i);
		if (n == 9 && memcmp(cmdline + i, "a2dp-sink", 9) == 0) return true;
		i += n + 1;
	}
	return false;
}

int bts_battery(int bluez, int hfp, int aap) {
	return aap >= 0 ? aap : bluez >= 0 ? bluez : hfp;
}

int bts_hfp_level(unsigned v) {
	return v <= 100 ? (int)v : -1;
}

/* The commands the R1's bluealsa 4.1.1 answers as an audio gateway (its
 * rfcomm_handler_* table: strings of /usr/bin/bluealsa). */
static const char *const alsa_at[] = {"BRSF", "CIND", "CMER", "BIA", "BAC", "BCS", "BCC", "BTRH",
									  "NREC", "VGM", "VGS", "XAPL", "IPHONEACCEV", "ANDROID"};

const char *bts_at_answer(const char *cmd, int *battery) {
	static const char ok[] = "\r\nOK\r\n", error[] = "\r\nERROR\r\n";
	while (*cmd == '\r' || *cmd == '\n' || *cmd == ' ') cmd++;
	if (strncasecmp(cmd, "AT", 2) != 0) return NULL; /* not a command */
	if (cmd[2] != '+') return error;				  /* ATD, ATA...: no calls here */
	const char *name = cmd + 3;
	size_t n = 0;
	while (isalnum((unsigned char)name[n])) n++;
	for (size_t i = 0; i < sizeof alsa_at / sizeof alsa_at[0]; i++) {
		if (strlen(alsa_at[i]) == n && strncasecmp(name, alsa_at[i], n) == 0) return NULL;
	}
	if (n == 4 && strncasecmp(name, "BIND", 4) == 0) {
		/* HF indicators (bluealsa's BRSF offers them with the image's patch): the battery, number 2, only. */
		if (strcmp(name + 4, "=?") == 0) return "\r\n+BIND: (2)\r\n\r\nOK\r\n";
		if (strcmp(name + 4, "?") == 0) return "\r\n+BIND: 2,1\r\n\r\nOK\r\n";
		return name[4] == '=' ? ok : error;
	}
	if (n == 5 && strncasecmp(name, "CSRSF", 5) == 0 && name[5] == '=') {
		/* CSR's extension (Bose, many Qualcomm chips): of its features, only the battery level. */
		return "\r\n+CSRSF: 0,0,0,1,0,0,0\r\n\r\nOK\r\n";
	}
	if (n == 7 && strncasecmp(name, "CSRBATT", 7) == 0 && name[7] == '=') {
		unsigned v;
		char end;
		if (sscanf(name + 8, "%u%c", &v, &end) != 1 || v > 9) return error;
		*battery = (int)((v * 100 + 4) / 9); /* 0-9 */
		return ok;
	}
	if (n == 4 && strncasecmp(name, "BIEV", 4) == 0 && name[4] == '=') {
		unsigned id, v;
		char end;
		if (sscanf(name + 5, "%u,%u%c", &id, &v, &end) != 2) return error;
		if (id == 2 && v > 100) return error;
		if (id == 2) *battery = (int)v;
		return ok;
	}
	return error;
}

/* --- the real stack ------------------------------------------------------------ */

#define BLUEZ "org.bluez"
#define BLUEALSA "org.bluealsa"
#define ADAPTER_PATH "/org/bluez/hci0"
#define DEV_PREFIX ADAPTER_PATH "/dev_"
#define PCM_ROOT "/org/bluealsa"
#define PCM_PREFIX "/org/bluealsa/hci0/dev_"
#define PCM_SUFFIX "/a2dpsrc/sink"	 /* our audio device's PCM (5c) */
#define SINK_SUFFIX "/a2dpsnk/source" /* a sender's, while the receiver is on (5e) */
#define RFCOMM_SUFFIX "/rfcomm"		  /* HFP's control link: the battery the device sends */
#define MEDIA_PLAYER "org.bluez.MediaPlayer1"
#define AGENT_PATH "/org/r1player/agent"
#define PLAYER_PATH "/org/mpris/MediaPlayer2"
#define PLAYER_IFACE "org.mpris.MediaPlayer2.Player"
#define PROPS_IFACE "org.freedesktop.DBus.Properties"
#define A2DP_SINK_UUID "0000110b-0000-1000-8000-00805f9b34fb"
#define A2DP_SOURCE_UUID "0000110a-0000-1000-8000-00805f9b34fb"
#define A2DP_UUID "0000110d-0000-1000-8000-00805f9b34fb"
#define HFP_HF_UUID "0000111e-0000-1000-8000-00805f9b34fb" /* the headphones' end of HFP */
#define ALIAS "HiBy R1"

#define MAX_DEVICES 48
#define TEXT_MAX 128 /* the longest text kept: a name, a title */
#define JOB_CAPACITY 32
#define REQ_CAPACITY 8

/* How long each step may take (spec 3 and 5), in ms. */
#define DBUS_UP_MS 3000
#define HCI_UP_MS 12000
#define BLUEZ_UP_MS 8000
#define BLUEALSA_UP_MS 6000
#define REQ_MS 3000 /* a step on the app thread: the agent, the player */
#define CALL_MS 5000 /* a property, a Disconnect */
#define ASYNC_MS 5000
#define PAIR_MS 40000
#define CONNECT_MS 10000 /* a normal Connect takes 2-5 s, "Host is down" ~5 s; one unanswered holds up the next tap this long */
#define SETTLE_MS 15000 /* after an unanswered Connect: bluez may still be at it */
#define RETRY_PAUSE_MS 2000
#define PCM_WAIT_MS 6000
#define PAIRED_CHECK_MS 2000
#define PRE_PAIR_SCAN_MS 8000
#define PCM_GONE_MS 1500
#define VOLUME_HOLD_MS 2500 /* after the PCM appears the device's own level is overruled */
#define STOP_GRACE_MS 2000
#define STOP_LOST_MS 300 /* the wake's teardown: a daemon's own cleanup talks to a chip that lost its state */
#define POLL_STEP_MS 100 /* bring-up checks without a signal: hci0, the daemons' exits */
#define AAP_TRIES 3		  /* Apple's battery link: tries per connection, AAP_RETRY_MS apart */
#define AAP_RETRY_MS 3000
#define HFP_LINKS 4 /* RFCOMM1.Open handlers: headphones on HFP at once */
#define HFP_ASK_MS 3000 /* audio up this long without HFP: we open it (phones do; some headphones wait for it) */

/* The R1's files and programs (stock bt_init's). */
#define DBUS_DAEMON "/usr/bin/dbus-daemon"
#define DBUS_CONF "/usr/share/dbus-1/system.conf"
#define DBUS_PIDFILE "/var/run/messagebus.pid"
#define MACHINE_ID "/var/lib/dbus/machine-id"
#define RFKILL "/sys/class/rfkill/rfkill0/state"
#define CHIPVENDOR "/sys/devices/platform/md_ingenic,mmc.0/mmc_host/mmc0/mmc0:0001/mmc0:0001:2/chipvendor"
#define FIRMWARE_DIR "/lib/firmware/bt_bcm/"
#define FW_AW "BCM4343A1_001.002.009.0122.0538.hcd" /* chipvendor 0x81 (AW-NB372SM), or no chipvendor */
#define FW_AP "BCM4343A1_001.002.009.1010.1030.hcd" /* any other (AP6212) */
#define PATCHRAM "/usr/bin/brcm_patchram_plus"
#define PATCHRAM_COMM "brcm_patchram_p" /* comm keeps 15 characters */
#define BT_TTY "/dev/ttyS0"
#define MAC_FILE "/usr/data/bt_macaddr.txt"
#define WLAN_MAC "/sys/class/net/wlan0/address"
#define BLUETOOTHD "/usr/libexec/bluetooth/bluetoothd"
#define BT_STORAGE "/usr/data/bluetooth" /* HiBy's bluetoothd keeps pairings here */
#define BLUEALSA_BIN "/usr/bin/bluealsa"

/* Only the R1 has the radio and the daemons: elsewhere bring-up stops after
 * the bus, and nothing of the host's own Bluetooth is touched. */
#ifdef R1_TARGET
static const bool on_device = true;
#else
static const bool on_device = false;
#endif

typedef struct {
	char addr[18];
	char bname[64], alias[64]; /* Device1.Name and .Alias */
	bool known;				   /* bluez has it; else only its PCM is known */
	bool paired, trusted, connected, audio_dev;
	int rssi;
	int bat_bluez, bat_hfp; /* Battery1's and HFP's (bluealsa's RFCOMM1), -1 unknown */
	bool apple;				/* Modalias says Apple (AirPods, Beats): its battery over aap.h */
	aap_battery_t aap;		/* from Apple's link, while it is open */
	bool hfp_dev;			/* offers HFP (its UUIDs) */
	bool src_uuid, snk_uuid; /* offers A2DP Audio Source, Audio Sink (its UUIDs): a phone offers only the source */
	bool rfcomm;			/* bluealsa's RFCOMM1 of it exists: HFP is up */
	bool hfp_asked;			/* we asked for HFP in this connection */
	int64_t seen_ms; /* found by the scan: added, or its RSSI changed */
	bool pcm;		 /* its bluealsa A2DP PCM exists */
	uint32_t rate;
	char codec[8];
	char codecs[BT_CODECS_MAX][8]; /* GetCodecs' answer while the PCM is up */
	int ncodecs;
	int raw_volume; /* the PCM's left channel, 0-127; -1 unknown */
	int vol_step;	/* the PCM's step, as last set (ours) or reported (the device's); -1 none */
	bool soft_volume;
	int64_t pcm_at;
	/* As a sender (the receiver, 5e). */
	bool sender; /* a phone or computer by its class, or a sink PCM was seen from it */
	bool sink;	 /* its sink PCM exists: the sender connected for audio */
	bool sink_held; /* its sink PCM exists, held back by the one-sender rule (no events) */
	uint32_t sink_rate;
	char sink_codec[8];
	int sink_raw;		/* the sink PCM's left channel, 0-127, as last read or written; -1 unknown */
	bts_echo_t echoes; /* btstack_sink_volume's writes, until their echoes come back */
	char player_path[96]; /* its MediaPlayer1; "" none */
	bts_track_t track;
	bool pplaying;
} btdev_t;

typedef enum {
	JOB_POWER_ON,
	JOB_POWER_OFF,
	JOB_RESUME,
	JOB_PAIR,
	JOB_CONNECT,
	JOB_LOST,
	JOB_RECEIVER_ON,
	JOB_RECEIVER_OFF,
	JOB_LEFTOVER,
	JOB_QUIT
} job_type_t;

typedef struct {
	job_type_t type;
	unsigned gen;
	unsigned seq; /* 0: not the person's (teardown) */
	char addr[18];
} job_t;

#define CANCELS 16

typedef enum {
	REQ_OPEN,  /* the app connection, its filter and matches */
	REQ_AGENT, /* RegisterAgent, RequestDefaultAgent */
	REQ_PLAYER,
	REQ_HOLD,  /* on: discovery held for a pairing */
	REQ_QUIET, /* teardown begins: no discovery, not discoverable */
	REQ_RECEIVER, /* on: discoverable while no sender is connected, one sender, pairings trusted */
	REQ_CLOSE
} req_type_t;

typedef struct {
	req_type_t type;
	unsigned seq;
	bool on;
} req_t;

static struct {
	loop_t *loop;
	msgq_t *jobs, *reqs;
	pthread_t thread;
	bool running;
	atomic_uint gen; /* bumped by power-off and stop: older jobs give up */
	atomic_bool stopping;

	/* mu guards what follows, to the next comment; cv is broadcast on each change. */
	pthread_mutex_t mu;
	pthread_cond_t cv;
	btdev_t devs[MAX_DEVICES];
	size_t ndevs;
	bool bus, bluez, bluealsa, powered; /* app connection; hci0 in bluez; bluealsa; Adapter1.Powered */
	unsigned req_done;
	bool req_ok;
	char busy_addr[18]; /* the worker's connect or pair, until bluez has settled */
	bool busy_pairing;
	char forget_after[18]; /* a Forget of busy_addr: the worker's, once its job is over */
	/* Disconnect or forget of addr: its jobs up to seq give up, queued or running. */
	struct {
		char addr[18];
		unsigned seq;
	} cancels[CANCELS];
	unsigned ncancels;
	bool live; /* the stack is up and not going down: a daemon leaving is a failure */
	bool alsa_restart; /* the worker restarts bluealsa: its leaving is no failure */

	/* The app thread's. */
	btdbus_t *app;
	bool opening;	   /* app is open, its matches not yet answered (app_open) */
	unsigned open_seq; /* the REQ_OPEN to answer then */
	unsigned job_seq;
	bool scan_wanted, pair_hold, quiet;
	bool disc_on, discoverable;
	bool receiver; /* the receiver's rules apply (REQ_RECEIVER) */
	int vol_step; /* -1: none given yet */
	/* Apple's battery link (aap.h): one device at a time. */
	aap_link_t aap;
	char aap_addr[18]; /* the device it is (or was last) for; "" none */
	int aap_tries;	   /* connects tried for aap_addr's connection */
	int aap_timer;	   /* timerfd for the next try; -1 none */
	int hfp_timer;	   /* timerfd: HFP_ASK_MS after an audio PCM came up; -1 none */
	/* HFP's AT commands bluealsa leaves to us (RFCOMM1.Open), per device. */
	struct {
		char addr[18]; /* "" free */
		int fd;		   /* -1 while Open is on its way */
		unsigned seq;  /* this Open's: a reply for an earlier link is dropped */
		char line[256];
		size_t n;
	} hfp[HFP_LINKS];
	struct {
		char title[128], artist[128], album[128];
		uint64_t len_ms;
		bool playing;
		unsigned track;
		bool registered;
	} player;

	/* The worker's. */
	btdbus_t *w;
	unsigned req_seq;
	bool up;	/* the stack is up */
	bool radio; /* the radio step was reached: teardown takes the R1's parts down */
	bool chip_lost; /* the teardown after a suspend: the chip lost its state, so bluez's calls (each Disconnect, Powered
	                 * off) would only wait out their 5 s for a radio that cannot answer: the daemons just stop */
	bool sink_role; /* bluealsa runs with the receiver's command line */
} bs = {.mu = PTHREAD_MUTEX_INITIALIZER, .aap = {.fd = -1}, .aap_timer = -1, .hfp_timer = -1};

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void lock(void) {
	pthread_mutex_lock(&bs.mu);
}

static void unlock(void) {
	pthread_cond_broadcast(&bs.cv);
	pthread_mutex_unlock(&bs.mu);
}

/* --- paths and the device table (mu held) ---------------------------------------- */

static void path_for(const char *addr, char *out, size_t cap) {
	char a[18];
	for (int i = 0; i < 17; i++) a[i] = addr[i] == ':' ? '_' : (char)toupper((unsigned char)addr[i]);
	a[17] = '\0';
	snprintf(out, cap, DEV_PREFIX "%s", a);
}

static void pcm_path_for(const char *addr, char *out, size_t cap) {
	char dev[64];
	path_for(addr, dev, sizeof dev);
	snprintf(out, cap, PCM_PREFIX "%s" PCM_SUFFIX, dev + strlen(DEV_PREFIX));
}

static void sink_path_for(const char *addr, char *out, size_t cap) {
	char dev[64];
	path_for(addr, dev, sizeof dev);
	snprintf(out, cap, PCM_PREFIX "%s" SINK_SUFFIX, dev + strlen(DEV_PREFIX));
}

static bool addr_at(const char *p, char out[18]) {
	for (int i = 0; i < 17; i++) out[i] = p[i] == '_' ? ':' : p[i];
	out[17] = '\0';
	return bts_addr_valid(out);
}

/* The address in prefix + "AA_BB_CC_DD_EE_FF" + suffix, exactly. */
static bool addr_in_path(const char *path, const char *prefix, const char *suffix, char out[18]) {
	size_t n = strlen(prefix);
	if (strncmp(path, prefix, n) != 0 || strlen(path) != n + 17 + strlen(suffix) || strcmp(path + n + 17, suffix) != 0) {
		return false;
	}
	return addr_at(path + n, out);
}

/* A device's child object: DEV_PREFIX + "AA_BB_CC_DD_EE_FF/" + anything. */
static bool addr_above(const char *path, char out[18]) {
	size_t n = strlen(DEV_PREFIX);
	return strncmp(path, DEV_PREFIX, n) == 0 && strlen(path) > n + 18 && path[n + 17] == '/' && addr_at(path + n, out);
}

static btdev_t *find_dev(const char *addr) {
	for (size_t i = 0; i < bs.ndevs; i++) {
		if (strcasecmp(bs.devs[i].addr, addr) == 0) return &bs.devs[i];
	}
	return NULL;
}

static bool visible(const btdev_t *d);
static void remove_dev(btdev_t *d);

/* A bluealsa PCM of it exists: ours (5c) or a sender's (5e), held or not. */
static bool any_pcm(const btdev_t *d) {
	return d->pcm || d->sink || d->sink_held;
}

static btdev_t *add_dev(const char *addr) {
	btdev_t *d = find_dev(addr);
	if (d) return d;
	for (size_t i = 0; i < bs.ndevs && bs.ndevs == MAX_DEVICES; i++) {
		/* Full (a busy place): room is made from a device nobody sees or uses. */
		btdev_t *o = &bs.devs[i];
		if (!visible(o) && !o->paired && !o->connected && !any_pcm(o)) remove_dev(o);
	}
	if (bs.ndevs == MAX_DEVICES) return NULL;
	d = &bs.devs[bs.ndevs++];
	*d = (btdev_t){.rssi = 0, .bat_bluez = -1, .bat_hfp = -1, .raw_volume = -1, .vol_step = -1, .sink_raw = -1};
	aap_battery_clear(&d->aap);
	snprintf(d->addr, sizeof d->addr, "%s", addr);
	return d;
}

static void remove_dev(btdev_t *d) {
	size_t i = (size_t)(d - bs.devs);
	memmove(&bs.devs[i], &bs.devs[i + 1], (bs.ndevs - i - 1) * sizeof bs.devs[0]);
	bs.ndevs--;
}

/* bluez's Alias is the address with dashes when the device has no name. */
static const char *dev_name(const btdev_t *d) {
	bool alias_is_addr = strlen(d->alias) == 17;
	for (int i = 0; alias_is_addr && i < 17; i++) {
		char c = d->alias[i];
		alias_is_addr = i % 3 == 2 ? (c == '-' || c == ':') : toupper((unsigned char)c) == toupper((unsigned char)d->addr[i]);
	}
	return d->alias[0] && !alias_is_addr ? d->alias : d->bname;
}

/* Nameless devices are listed only when they are audio devices (spec 9). */
static bool visible(const btdev_t *d) {
	return d->known && (d->paired || d->connected || d->audio_dev || dev_name(d)[0]);
}

static int rank(const btdev_t *d) {
	return d->connected ? 0 : d->paired ? 1 : d->audio_dev ? 2 : 3;
}

static size_t real_devices(bt_device_t *out, size_t cap) {
	size_t k = 0;
	lock();
	for (int r = 0; r < 4; r++) {
		for (size_t i = 0; i < bs.ndevs && k < cap; i++) {
			const btdev_t *d = &bs.devs[i];
			if (!visible(d) || rank(d) != r) continue;
			bt_device_t *o = &out[k++];
			/* A sender for the pages: also a phone whose class says nothing (an LG V30's is Uncategorized) but which
			 * offers Audio Source and no Audio Sink; the receiver's own rules keep d->sender. */
			bool sender = d->sender || (d->src_uuid && !d->snk_uuid);
			*o = (bt_device_t){.paired = d->paired, .connected = d->connected, .audio = d->pcm, .sender = sender,
							   .rssi = d->rssi,
							   .battery = bts_battery(d->bat_bluez, d->bat_hfp, aap_battery_overall(&d->aap)),
							   .bat_left = d->aap.left.level, .bat_right = d->aap.right.level,
							   .bat_case = d->aap.kase.level, .chg_left = d->aap.left.charging,
							   .chg_right = d->aap.right.charging, .chg_case = d->aap.kase.charging};
			snprintf(o->addr, sizeof o->addr, "%s", d->addr);
			snprintf(o->name, sizeof o->name, "%s", dev_name(d));
			o->ncodecs = d->pcm ? d->ncodecs : 0;
			memcpy(o->codecs, d->codecs, sizeof o->codecs);
		}
	}
	unlock();
	return k;
}

static void post_devices(void) {
	bts_post_simple(BT_EV_DEVICES, NULL, true, NULL);
}

/* --- message helpers ------------------------------------------------------------- */

/* The value inside a variant (or v itself) when it has the type. */
static bool get(DBusMessageIter *v, int type, void *out) {
	DBusMessageIter in;
	if (dbus_message_iter_get_arg_type(v) == DBUS_TYPE_VARIANT) {
		dbus_message_iter_recurse(v, &in);
		v = &in;
	}
	if (dbus_message_iter_get_arg_type(v) != type) return false;
	dbus_message_iter_get_basic(v, out);
	return true;
}

typedef void (*prop_fn)(void *ud, const char *key, DBusMessageIter *value);

/* Each entry of an a{sv} at arr; value is inside the variant. */
static void each_prop(DBusMessageIter *arr, prop_fn fn, void *ud) {
	if (dbus_message_iter_get_arg_type(arr) != DBUS_TYPE_ARRAY) return;
	DBusMessageIter e;
	dbus_message_iter_recurse(arr, &e);
	for (; dbus_message_iter_get_arg_type(&e) == DBUS_TYPE_DICT_ENTRY; dbus_message_iter_next(&e)) {
		DBusMessageIter kv, var;
		const char *key;
		dbus_message_iter_recurse(&e, &kv);
		if (dbus_message_iter_get_arg_type(&kv) != DBUS_TYPE_STRING) continue;
		dbus_message_iter_get_basic(&kv, &key);
		if (!dbus_message_iter_next(&kv) || dbus_message_iter_get_arg_type(&kv) != DBUS_TYPE_VARIANT) continue;
		dbus_message_iter_recurse(&kv, &var);
		fn(ud, key, &var);
	}
}

static const char *sig_of(int type) {
	switch (type) {
	case DBUS_TYPE_BOOLEAN: return DBUS_TYPE_BOOLEAN_AS_STRING;
	case DBUS_TYPE_UINT16: return DBUS_TYPE_UINT16_AS_STRING;
	case DBUS_TYPE_UINT32: return DBUS_TYPE_UINT32_AS_STRING;
	case DBUS_TYPE_INT64: return DBUS_TYPE_INT64_AS_STRING;
	case DBUS_TYPE_OBJECT_PATH: return DBUS_TYPE_OBJECT_PATH_AS_STRING;
	default: return DBUS_TYPE_STRING_AS_STRING;
	}
}

static void append_variant(DBusMessageIter *it, int type, const void *val) {
	DBusMessageIter v;
	dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, sig_of(type), &v);
	dbus_message_iter_append_basic(&v, type, val);
	dbus_message_iter_close_container(it, &v);
}

static void dict_entry(DBusMessageIter *dict, const char *key, int type, const void *val) {
	DBusMessageIter e;
	dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &e);
	dbus_message_iter_append_basic(&e, DBUS_TYPE_STRING, &key);
	append_variant(&e, type, val);
	dbus_message_iter_close_container(dict, &e);
}

/* Properties.Set's message; NULL on allocation failure. */
static DBusMessage *set_message(const char *dest, const char *path, const char *iface, const char *prop, int type,
								const void *val) {
	DBusMessage *m = dbus_message_new_method_call(dest, path, PROPS_IFACE, "Set");
	if (!m) return NULL;
	dbus_message_set_auto_start(m, FALSE);
	DBusMessageIter it;
	dbus_message_iter_init_append(m, &it);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &prop);
	append_variant(&it, type, val);
	return m;
}

/* The worker's blocking call; err holds the error's name and text. */
static bool wsend(DBusMessage *m, int timeout_ms, char *err, size_t cap) {
	if (!m || !bs.w) {
		snprintf(err, cap, "no connection");
		if (m) dbus_message_unref(m);
		return false;
	}
	DBusMessage *r = btdbus_call_blocking(btdbus_conn(bs.w), m, timeout_ms, err, cap);
	dbus_message_unref(m);
	if (r) dbus_message_unref(r);
	return r != NULL;
}

static bool wcall(const char *dest, const char *path, const char *iface, const char *method, int timeout_ms, char *err,
				  size_t cap, int first_type, ...) {
	DBusMessage *m = dbus_message_new_method_call(dest, path, iface, method);
	if (m) {
		dbus_message_set_auto_start(m, FALSE);
		va_list ap;
		va_start(ap, first_type);
		bool ok = dbus_message_append_args_valist(m, first_type, ap);
		va_end(ap);
		if (!ok) {
			dbus_message_unref(m);
			m = NULL;
		}
	}
	return wsend(m, timeout_ms, err, cap);
}

static bool wset(const char *path, const char *prop, int type, const void *val, char *err, size_t cap) {
	return wsend(set_message(BLUEZ, path, "org.bluez.Adapter1", prop, type, val), CALL_MS, err, cap);
}

/* An async call on the app connection; errors are logged under what. */
static void on_async_reply(DBusPendingCall *p, void *ud) {
	DBusMessage *r = dbus_pending_call_steal_reply(p);
	if (r && dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_ERROR) {
		const char *text = "";
		dbus_message_get_args(r, NULL, DBUS_TYPE_STRING, &text, DBUS_TYPE_INVALID);
		printf("btstack: %s: %s %s\n", (const char *)ud, dbus_message_get_error_name(r), text);
	}
	if (r) dbus_message_unref(r);
}

static void send_async_cb(DBusMessage *m, DBusPendingCallNotifyFunction fn, void *ud) {
	if (!m) return;
	DBusPendingCall *p = NULL;
	if (bs.app && dbus_connection_send_with_reply(btdbus_conn(bs.app), m, &p, ASYNC_MS) && p) {
		dbus_pending_call_set_notify(p, fn, ud, NULL);
		dbus_pending_call_unref(p);
	} else if (fn != on_async_reply) {
		/* No connection: the callback still runs, with no reply. */
		fn(NULL, ud);
	}
	dbus_message_unref(m);
}

static void send_async(DBusMessage *m, const char *what) {
	send_async_cb(m, on_async_reply, (void *)what);
}

static DBusMessage *method(const char *dest, const char *path, const char *iface, const char *name) {
	DBusMessage *m = dbus_message_new_method_call(dest, path, iface, name);
	if (m) dbus_message_set_auto_start(m, FALSE);
	return m;
}

static void call_device_async(const char *addr, const char *name) {
	char path[64];
	path_for(addr, path, sizeof path);
	send_async(method(BLUEZ, path, "org.bluez.Device1", name), name);
}

/* --- volume (app thread) --------------------------------------------------------- */

static void send_volume(const char *addr, int step) {
	char path[96];
	pcm_path_for(addr, path, sizeof path);
	int raw = btstack_volume_raw(step);
	dbus_uint16_t v = (dbus_uint16_t)((raw << 8) | raw);
	send_async(set_message(BLUEALSA, path, "org.bluealsa.PCM1", "Volume", DBUS_TYPE_UINT16, &v), "PCM1.Volume");
}

static void send_soft_volume_off(const char *addr) {
	char path[96];
	pcm_path_for(addr, path, sizeof path);
	dbus_bool_t off = FALSE;
	send_async(set_message(BLUEALSA, path, "org.bluealsa.PCM1", "SoftVolume", DBUS_TYPE_BOOLEAN, &off),
			   "PCM1.SoftVolume");
}

static void real_set_volume(int step) {
	step = step < 0 ? 0 : step > 100 ? 100 : step;
	bs.vol_step = step;
	char addrs[4][18];
	int n = 0;
	lock();
	for (size_t i = 0; i < bs.ndevs && n < 4; i++) {
		btdev_t *d = &bs.devs[i];
		if (!d->pcm || strcasecmp(d->addr, volume_device) != 0) continue; /* another's level; "": nobody's */
		d->vol_step = step;
		if (d->raw_volume >= 0 && btstack_volume_step(d->raw_volume) == step) continue;
		d->raw_volume = btstack_volume_raw(step); /* its echo is not the device's doing */
		snprintf(addrs[n++], 18, "%s", d->addr);
	}
	unlock();
	for (int i = 0; i < n; i++) send_volume(addrs[i], step);
}

/* --- the table from bluez and bluealsa (app thread) ------------------------------ */

typedef struct {
	btdev_t *d;
	bool changed, dropped;
	bool player_status; /* this message supplied MediaPlayer1.Status */
	bool paired_now; /* Paired became true in this update */
	int vol_raw;	 /* a PCM1.Volume in this update; -1 none */
} upd_t;

/* src, cut to dst on a character's boundary, a cut one it came with dropped: libdbus aborts the process when a text
 * given to it is not valid UTF-8 (the player's Metadata). */
static void set_str(char *dst, size_t cap, const char *src, bool *changed) {
	char cut[TEXT_MAX], text[TEXT_MAX];
	if (cap > sizeof cut) cap = sizeof cut;
	snprintf(cut, cap, "%s", src);
	size_t n = utf8_cut_end(cut);
	utf8_sanitize(cut, n, text, cap);
	if (strcmp(dst, text) == 0) return;
	memcpy(dst, text, strlen(text) + 1);
	*changed = true;
}

static void set_bool(bool *dst, dbus_bool_t v, bool *changed) {
	if (*dst == (bool)v) return;
	*dst = v;
	*changed = true;
}

static bool audio_uuid(const char *u) {
	return strcasecmp(u, A2DP_SINK_UUID) == 0 || strcasecmp(u, A2DP_UUID) == 0;
}

static void device_prop(void *ud, const char *key, DBusMessageIter *v) {
	upd_t *u = ud;
	btdev_t *d = u->d;
	const char *str;
	dbus_bool_t b;
	dbus_int16_t n;
	dbus_uint32_t cls;
	if (strcmp(key, "Name") == 0 && get(v, DBUS_TYPE_STRING, &str)) set_str(d->bname, sizeof d->bname, str, &u->changed);
	else if (strcmp(key, "Alias") == 0 && get(v, DBUS_TYPE_STRING, &str)) set_str(d->alias, sizeof d->alias, str, &u->changed);
	else if (strcmp(key, "Paired") == 0 && get(v, DBUS_TYPE_BOOLEAN, &b)) {
		if (b && !d->paired) u->paired_now = true;
		set_bool(&d->paired, b, &u->changed);
	}
	else if (strcmp(key, "Trusted") == 0 && get(v, DBUS_TYPE_BOOLEAN, &b)) d->trusted = b;
	else if (strcmp(key, "Connected") == 0 && get(v, DBUS_TYPE_BOOLEAN, &b)) {
		if (d->connected && !b) u->dropped = true;
		if (!b) d->hfp_asked = false;
		set_bool(&d->connected, b, &u->changed);
	} else if (strcmp(key, "RSSI") == 0 && get(v, DBUS_TYPE_INT16, &n)) {
		d->seen_ms = now_ms();
		if (d->rssi != n) {
			d->rssi = n;
			u->changed = true;
		}
	} else if (strcmp(key, "UUIDs") == 0 && dbus_message_iter_get_arg_type(v) == DBUS_TYPE_ARRAY) {
		DBusMessageIter a;
		dbus_message_iter_recurse(v, &a);
		for (; dbus_message_iter_get_arg_type(&a) == DBUS_TYPE_STRING; dbus_message_iter_next(&a)) {
			dbus_message_iter_get_basic(&a, &str);
			if (audio_uuid(str)) set_bool(&d->audio_dev, TRUE, &u->changed);
			if (strcasecmp(str, HFP_HF_UUID) == 0) d->hfp_dev = true;
			if (strcasecmp(str, A2DP_SOURCE_UUID) == 0) set_bool(&d->src_uuid, TRUE, &u->changed);
			if (strcasecmp(str, A2DP_SINK_UUID) == 0) set_bool(&d->snk_uuid, TRUE, &u->changed);
		}
	} else if (strcmp(key, "Class") == 0 && get(v, DBUS_TYPE_UINT32, &cls)) {
		unsigned major = (cls >> 8) & 0x1f;
		if (major == 0x04) set_bool(&d->audio_dev, TRUE, &u->changed); /* Audio/Video */
		if (major == 0x01 || major == 0x02) set_bool(&d->sender, TRUE, &u->changed); /* Computer, Phone */
	} else if (strcmp(key, "Icon") == 0 && get(v, DBUS_TYPE_STRING, &str)) {
		if (strncmp(str, "audio-", 6) == 0) set_bool(&d->audio_dev, TRUE, &u->changed);
	} else if (strcmp(key, "Modalias") == 0 && get(v, DBUS_TYPE_STRING, &str)) {
		d->apple = strncasecmp(str, "bluetooth:v004C", 15) == 0; /* Apple's company id */
	}
}

static void battery_prop(void *ud, const char *key, DBusMessageIter *v) {
	upd_t *u = ud;
	unsigned char pct;
	if (strcmp(key, "Percentage") == 0 && get(v, DBUS_TYPE_BYTE, &pct) && u->d->bat_bluez != pct) {
		u->d->bat_bluez = pct;
		u->changed = true;
	}
}

static void rfcomm_prop(void *ud, const char *key, DBusMessageIter *v) {
	upd_t *u = ud;
	unsigned char b;
	if (strcmp(key, "Battery") == 0 && get(v, DBUS_TYPE_BYTE, &b) && u->d->bat_hfp != bts_hfp_level(b)) {
		u->d->bat_hfp = bts_hfp_level(b);
		u->changed = true;
		printf("btstack: %s battery %d%% (HFP)\n", u->d->addr, u->d->bat_hfp);
	}
}

static void pcm_prop(void *ud, const char *key, DBusMessageIter *v) {
	upd_t *u = ud;
	btdev_t *d = u->d;
	const char *str;
	dbus_uint32_t rate;
	dbus_uint16_t vol;
	dbus_bool_t b;
	if (strcmp(key, "Sampling") == 0 && get(v, DBUS_TYPE_UINT32, &rate)) d->rate = rate;
	else if (strcmp(key, "Codec") == 0 && get(v, DBUS_TYPE_STRING, &str)) snprintf(d->codec, sizeof d->codec, "%s", str);
	else if (strcmp(key, "Volume") == 0 && get(v, DBUS_TYPE_UINT16, &vol)) u->vol_raw = (vol >> 8) & 0x7f;
	else if (strcmp(key, "SoftVolume") == 0 && get(v, DBUS_TYPE_BOOLEAN, &b)) d->soft_volume = b;
}

static void sink_prop(void *ud, const char *key, DBusMessageIter *v) {
	upd_t *u = ud;
	btdev_t *d = u->d;
	const char *str;
	dbus_uint32_t rate;
	dbus_uint16_t vol;
	if (strcmp(key, "Sampling") == 0 && get(v, DBUS_TYPE_UINT32, &rate)) d->sink_rate = rate;
	else if (strcmp(key, "Codec") == 0 && get(v, DBUS_TYPE_STRING, &str)) {
		snprintf(d->sink_codec, sizeof d->sink_codec, "%s", str);
	} else if (strcmp(key, "Volume") == 0 && get(v, DBUS_TYPE_UINT16, &vol)) u->vol_raw = (vol >> 8) & 0x7f;
}

static void track_prop(void *ud, const char *key, DBusMessageIter *v) {
	bts_track_t *t = ud;
	const char *str;
	if (strcmp(key, "Title") == 0 && get(v, DBUS_TYPE_STRING, &str)) snprintf(t->title, sizeof t->title, "%s", str);
	else if (strcmp(key, "Artist") == 0 && get(v, DBUS_TYPE_STRING, &str)) snprintf(t->artist, sizeof t->artist, "%s", str);
}

bool bts_track_update(bts_track_t *track, DBusMessageIter *props) {
	/* The vivo/Spotify can send the title and artist, then a Track containing only Duration.
	 * Omitted fields are unchanged; an explicitly empty string still clears the field. */
	bts_track_t next = *track;
	each_prop(props, track_prop, &next);
	bool changed = false;
	set_str(track->title, sizeof track->title, next.title, &changed);
	set_str(track->artist, sizeof track->artist, next.artist, &changed);
	return changed;
}

/* MediaPlayer1's Track (possibly partial a{sv}) and Status. */
static void player_prop(void *ud, const char *key, DBusMessageIter *v) {
	upd_t *u = ud;
	btdev_t *d = u->d;
	const char *str;
	if (strcmp(key, "Track") == 0) {
		u->changed |= bts_track_update(&d->track, v);
	} else if (strcmp(key, "Status") == 0 && get(v, DBUS_TYPE_STRING, &str)) {
		u->player_status = true;
		set_bool(&d->pplaying, strcmp(str, "playing") == 0, &u->changed);
	}
}

static void adapter_prop(void *ud, const char *key, DBusMessageIter *v) {
	(void)ud;
	dbus_bool_t b;
	if (strcmp(key, "Powered") == 0 && get(v, DBUS_TYPE_BOOLEAN, &b)) bs.powered = b;
	else if (strcmp(key, "Discovering") == 0 && get(v, DBUS_TYPE_BOOLEAN, &b)) printf("btstack: discovering %d\n", (int)b);
}

static void disc_sync(void);
static void aap_sync(void);
static void hfp_ask_arm(void);

/* The device's update is over: its events. mu held. */
static void device_done(const upd_t *u) {
	if (u->dropped) bts_post_simple(BT_EV_DISCONNECTED, u->d->addr, true, NULL);
	if (u->changed && (visible(u->d) || u->dropped)) post_devices();
}

/* A PCM's Volume changed. Returns the step to send back (the connect-time
 * level is overruled), or -1. mu held. */
static int pcm_volume(btdev_t *d, int raw) {
	if (raw < 0 || raw == d->raw_volume) return -1;
	d->raw_volume = raw;
	int step = btstack_volume_step(raw);
	/* Each PCM against its own step: the level it was set to, or last reported. */
	if (d->vol_step >= 0 && step != d->vol_step && now_ms() - d->pcm_at < VOLUME_HOLD_MS) return d->vol_step;
	if (step != d->vol_step) {
		d->vol_step = step;
		if (strcasecmp(d->addr, volume_device) == 0) bs.vol_step = step;
		bt_event_t ev = {.type = BT_EV_VOLUME, .ok = true, .volume = step};
		snprintf(ev.addr, sizeof ev.addr, "%s", d->addr);
		bts_post(&ev);
	}
	return -1;
}

/* GetCodecs' answer (a{sa{sv}}: the codecs, each with its capabilities): the names, for the device page. */
static void on_codecs(DBusPendingCall *p, void *ud) {
	char *addr = ud;
	DBusMessage *r = p ? dbus_pending_call_steal_reply(p) : NULL;
	DBusMessageIter it, a;
	if (r && dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_METHOD_RETURN && dbus_message_iter_init(r, &it) &&
		dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
		char names[BT_CODECS_MAX][8];
		int n = 0;
		dbus_message_iter_recurse(&it, &a);
		for (; dbus_message_iter_get_arg_type(&a) == DBUS_TYPE_DICT_ENTRY && n < BT_CODECS_MAX; dbus_message_iter_next(&a)) {
			DBusMessageIter e;
			const char *name;
			dbus_message_iter_recurse(&a, &e);
			if (dbus_message_iter_get_arg_type(&e) != DBUS_TYPE_STRING) continue;
			dbus_message_iter_get_basic(&e, &name);
			snprintf(names[n++], sizeof names[0], "%.7s", name);
		}
		lock();
		btdev_t *d = find_dev(addr);
		if (d && d->pcm) {
			memcpy(d->codecs, names, sizeof names);
			d->ncodecs = n;
			printf("btstack: %s offers %d codecs\n", addr, n);
			if (d->known) post_devices();
		}
		unlock();
	} else if (r) {
		printf("btstack: %s: GetCodecs: %s\n", addr, dbus_message_get_error_name(r));
	}
	if (r) dbus_message_unref(r);
	free(addr);
}

static void ask_codecs(const char *addr) {
	char path[96];
	pcm_path_for(addr, path, sizeof path);
	char *a = strdup(addr);
	if (a) send_async_cb(method(BLUEALSA, path, "org.bluealsa.PCM1", "GetCodecs"), on_codecs, a);
}

static void pcm_added(const char *addr, DBusMessageIter *props) {
	lock();
	btdev_t *d = add_dev(addr);
	if (!d) {
		unlock();
		return;
	}
	upd_t u = {.d = d, .vol_raw = -1};
	each_prop(props, pcm_prop, &u);
	if (d->pcm) {
		unlock();
		return;
	}
	d->pcm = true;
	d->pcm_at = now_ms();
	d->raw_volume = u.vol_raw;
	bool soft = d->soft_volume;
	int own = bts_volume_for(addr, u.vol_raw < 0 ? -1 : btstack_volume_step(u.vol_raw));
	int step = own >= 0 ? own : bs.vol_step; /* the device's own level, else the latest step */
	d->vol_step = step;
	if (step >= 0) d->raw_volume = btstack_volume_raw(step); /* the ruling: ours, not the device's */
	bt_event_t ev = {.type = BT_EV_PCM_UP, .ok = true, .sink_rate = d->rate,
					 .volume = step >= 0 ? step : btstack_volume_step(u.vol_raw < 0 ? 64 : u.vol_raw)};
	snprintf(ev.addr, sizeof ev.addr, "%s", d->addr);
	snprintf(ev.codec, sizeof ev.codec, "%s", d->codec);
	printf("btstack: %s audio up, %s %u Hz, volume %d\n", d->addr, d->codec, (unsigned)d->rate, u.vol_raw);
	bts_post(&ev);
	if (d->known) post_devices();
	unlock();
	if (soft) send_soft_volume_off(addr);
	if (step >= 0) send_volume(addr, step);
	ask_codecs(addr);
	hfp_ask_arm();
}

static void pcm_removed(const char *addr) {
	lock();
	btdev_t *d = find_dev(addr);
	if (d && d->pcm) {
		d->pcm = false;
		d->ncodecs = 0;
		printf("btstack: %s audio down\n", addr);
		bts_post_simple(BT_EV_PCM_DOWN, d->addr, true, NULL);
		if (d->known) post_devices();
		else if (!any_pcm(d)) remove_dev(d);
	}
	unlock();
}

/* --- the receiver's sender (app thread) ------------------------------------------- */

/* A sender is connected: its sink PCM is up, or it is linked; one held back
 * (being let go) does not count. Not except. The one-sender rule's test. mu held. */
static bool sender_connected(const char *except) {
	for (size_t i = 0; i < bs.ndevs; i++) {
		const btdev_t *d = &bs.devs[i];
		if (d->sink_held || (except && strcasecmp(d->addr, except) == 0)) continue;
		if (d->sink || (d->connected && d->sender)) return true;
	}
	return false;
}

/* The connected sender: the one with the sink PCM, else a linked one. mu held. */
static btdev_t *the_sender(void) {
	btdev_t *linked = NULL;
	for (size_t i = 0; i < bs.ndevs; i++) {
		btdev_t *d = &bs.devs[i];
		if (d->sink) return d;
		if (!linked && d->connected && d->sender) linked = d;
	}
	return linked;
}

/* The player's state, for a sender only (a car or headphones may have one
 * too), and not one held back by the one-sender rule. mu held. */
static void post_player(const btdev_t *d, bool status_reported) {
	if (!d->sender || d->sink_held) return;
	bt_event_t ev = {.type = BT_EV_SINK_PLAYER, .ok = true, .playing = d->pplaying, .has_player = d->player_path[0] != 0};
	ev.status_reported = status_reported;
	snprintf(ev.addr, sizeof ev.addr, "%s", d->addr);
	snprintf(ev.title, sizeof ev.title, "%s", d->track.title);
	snprintf(ev.artist, sizeof ev.artist, "%s", d->track.artist);
	bts_post(&ev);
}

/* mu held. */
static void player_gone(btdev_t *d) {
	d->player_path[0] = d->track.title[0] = d->track.artist[0] = '\0';
	d->pplaying = false;
}

/* d's sink PCM is the sender's: SINK_UP (sink_raw is its Volume). mu held. */
static void sink_up(btdev_t *d) {
	d->sink = true;
	d->sink_held = false;
	d->echoes.n = 0;
	bt_event_t ev = {.type = BT_EV_SINK_UP, .ok = true, .sink_rate = d->sink_rate, .raw = d->sink_raw};
	snprintf(ev.addr, sizeof ev.addr, "%s", d->addr);
	snprintf(ev.codec, sizeof ev.codec, "%s", d->sink_codec);
	printf("btstack: %s sender up, %s %u Hz, volume %d\n", d->addr, d->sink_codec, (unsigned)d->sink_rate, d->sink_raw);
	bts_post(&ev);
	if (d->player_path[0]) post_player(d, false); /* cached state: the player may have come first */
}

/* A sender connected or gone: a sink PCM held back (its Disconnect failed) is
 * the sender's once no other is connected; then Discoverable. */
static void senders_sync(void) {
	lock();
	for (size_t i = 0; i < bs.ndevs; i++) {
		btdev_t *d = &bs.devs[i];
		if (d->sink_held && !sender_connected(d->addr)) {
			printf("btstack: %s: held sender let in\n", d->addr);
			sink_up(d);
			break;
		}
	}
	unlock();
	disc_sync();
}

/* The one-sender rule: a second sender's sink PCM (a trusted device is not
 * asked) gets no event, and it is let go; it stays held until then. */
static void sink_added(const char *addr, DBusMessageIter *props) {
	lock();
	btdev_t *d = add_dev(addr);
	if (!d) {
		unlock();
		return;
	}
	upd_t u = {.d = d, .vol_raw = -1};
	each_prop(props, sink_prop, &u);
	if (d->sink || d->sink_held) {
		unlock();
		return;
	}
	bool was = d->sender;
	d->sender = true;
	d->sink_raw = u.vol_raw;
	if (!was && d->known) post_devices();
	if (sender_connected(addr)) {
		printf("btstack: %s: a second sender, let go\n", addr);
		d->sink_held = true;
		unlock();
		call_device_async(addr, "Disconnect");
		return;
	}
	sink_up(d);
	unlock();
	senders_sync();
}

static void sink_removed(const char *addr) {
	lock();
	btdev_t *d = find_dev(addr);
	if (d && (d->sink || d->sink_held)) {
		if (d->sink) {
			printf("btstack: %s sender down\n", addr);
			bts_post_simple(BT_EV_SINK_DOWN, d->addr, true, NULL);
		}
		d->sink = d->sink_held = false;
		d->echoes.n = 0;
		if (!d->known && !any_pcm(d)) remove_dev(d);
	}
	unlock();
	senders_sync();
}

/* The sender's Volume: an event unless it is the echo of one of our writes
 * (sink_raw already holds the latest of those). mu held. */
static void sink_volume_in(btdev_t *d, int raw) {
	if (raw < 0 || bts_echo_take(&d->echoes, raw) || raw == d->sink_raw) return;
	d->sink_raw = raw;
	bt_event_t ev = {.type = BT_EV_SINK_VOLUME, .ok = true, .raw = raw};
	snprintf(ev.addr, sizeof ev.addr, "%s", d->addr);
	bts_post(&ev);
}

static void player_added(const char *path, DBusMessageIter *props) {
	char addr[18];
	if (!addr_above(path, addr)) return;
	lock();
	btdev_t *d = add_dev(addr);
	if (d) {
		upd_t u = {.d = d, .vol_raw = -1};
		snprintf(d->player_path, sizeof d->player_path, "%s", path);
		each_prop(props, player_prop, &u);
		post_player(d, u.player_status);
	}
	unlock();
}

static void player_removed(const char *path) {
	char addr[18];
	if (!addr_above(path, addr)) return;
	lock();
	btdev_t *d = find_dev(addr);
	if (d && strcmp(d->player_path, path) == 0) {
		player_gone(d);
		post_player(d, false);
	}
	unlock();
}

static void device_removed(const char *addr) {
	lock();
	btdev_t *d = find_dev(addr);
	if (d) {
		if (d->connected) bts_post_simple(BT_EV_DISCONNECTED, d->addr, true, NULL);
		bool was = visible(d);
		if (any_pcm(d)) {
			d->known = d->connected = d->paired = false;
		} else {
			remove_dev(d);
		}
		if (was) post_devices();
	}
	unlock();
	senders_sync();
	aap_sync();
}

/* --- HFP's AT commands (app thread) ------------------------------------------------ */

static int hfp_slot(const char *addr) {
	for (int i = 0; i < HFP_LINKS; i++) {
		if (bs.hfp[i].addr[0] && strcasecmp(bs.hfp[i].addr, addr) == 0) return i;
	}
	return -1;
}

static void hfp_close(int i) {
	if (bs.hfp[i].fd >= 0) {
		loop_remove(bs.loop, bs.hfp[i].fd);
		close(bs.hfp[i].fd);
	}
	bs.hfp[i].addr[0] = '\0';
	bs.hfp[i].fd = -1;
	bs.hfp[i].n = 0;
}

static void hfp_battery(const char *addr, int pct) {
	lock();
	btdev_t *d = find_dev(addr);
	if (d && d->bat_hfp != pct) {
		d->bat_hfp = pct;
		printf("btstack: %s battery %d%% (HFP, ours)\n", addr, pct);
		if (visible(d)) post_devices();
	}
	unlock();
}

static void on_hfp(int fd, short revents, void *ud) {
	int i = (int)(intptr_t)ud;
	char buf[256];
	ssize_t n;
	while ((n = read(fd, buf, sizeof buf)) < 0 && errno == EINTR) {}
	if (n <= 0 && !(n < 0 && errno == EAGAIN)) {
		hfp_close(i); /* HFP went, or bluealsa let go */
		return;
	}
	(void)revents;
	for (ssize_t k = 0; k < n; k++) {
		char c = buf[k];
		if (c != '\r' && c != '\n') {
			if (bs.hfp[i].n < sizeof bs.hfp[i].line - 1) bs.hfp[i].line[bs.hfp[i].n++] = c;
			continue;
		}
		if (!bs.hfp[i].n) continue;
		bs.hfp[i].line[bs.hfp[i].n] = '\0';
		bs.hfp[i].n = 0;
		int pct = -1;
		const char *answer = bts_at_answer(bs.hfp[i].line, &pct);
		if (answer && write(fd, answer, strlen(answer)) < 0) printf("btstack: %s: AT answer: %s\n", bs.hfp[i].addr, strerror(errno));
		if (pct >= 0) hfp_battery(bs.hfp[i].addr, pct);
	}
}

static void on_hfp_open(DBusPendingCall *p, void *ud) {
	int i = (int)((uintptr_t)ud & 0xff);
	unsigned seq = (unsigned)((uintptr_t)ud >> 8);
	DBusMessage *r = p ? dbus_pending_call_steal_reply(p) : NULL;
	int fd = -1;
	if (r && dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_METHOD_RETURN) {
		dbus_message_get_args(r, NULL, DBUS_TYPE_UNIX_FD, &fd, DBUS_TYPE_INVALID); /* ours to close */
	} else if (r) {
		const char *text = "";
		dbus_message_get_args(r, NULL, DBUS_TYPE_STRING, &text, DBUS_TYPE_INVALID);
		printf("btstack: RFCOMM1.Open: %s %s\n", dbus_message_get_error_name(r), text);
	}
	if (r) dbus_message_unref(r);
	if (!bs.hfp[i].addr[0] || bs.hfp[i].fd >= 0 || bs.hfp[i].seq != seq) { /* the link went meanwhile */
		if (fd >= 0) close(fd);
		return;
	}
	if (fd < 0) {
		bs.hfp[i].addr[0] = '\0';
		return;
	}
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	bs.hfp[i].fd = fd;
	if (!loop_add(bs.loop, fd, POLLIN, on_hfp, (void *)(intptr_t)i)) {
		close(fd);
		bs.hfp[i].fd = -1;
		bs.hfp[i].addr[0] = '\0';
		return;
	}
	printf("btstack: %s HFP commands open\n", bs.hfp[i].addr);
}

/* bluealsa has addr's RFCOMM1 (HFP is up): the commands it does not answer
 * come to us, AT+BIEV's battery among them. Once per link. */
static void hfp_open(const char *addr, const char *path) {
	if (hfp_slot(addr) >= 0 || !bs.app) return;
	if (!dbus_connection_can_send_type(btdbus_conn(bs.app), DBUS_TYPE_UNIX_FD)) {
		printf("btstack: no fd passing on the bus: HFP battery from IPHONEACCEV only\n");
		return;
	}
	int i = 0;
	while (i < HFP_LINKS && bs.hfp[i].addr[0]) i++;
	if (i == HFP_LINKS) return;
	snprintf(bs.hfp[i].addr, sizeof bs.hfp[i].addr, "%s", addr);
	bs.hfp[i].fd = -1;
	bs.hfp[i].n = 0;
	bs.hfp[i].seq = (bs.hfp[i].seq + 1) & 0xffffff;
	send_async_cb(method(BLUEALSA, path, "org.bluealsa.RFCOMM1", "Open"), on_hfp_open,
				  (void *)(((uintptr_t)bs.hfp[i].seq << 8) | (uintptr_t)i));
}

static void hfp_gone(const char *addr) {
	int i = addr ? hfp_slot(addr) : -1;
	if (addr && i >= 0) hfp_close(i);
	for (int k = 0; !addr && k < HFP_LINKS; k++) {
		if (bs.hfp[k].addr[0]) hfp_close(k);
	}
}

/* --- HFP opened by us (app thread) ------------------------------------------------- */

/* Audio devices up for HFP_ASK_MS that offer HFP and have not opened it: we
 * ask bluez, once a connection (the EarFun and, just after pairing, the Bose
 * wait for the phone's end to open it). */
static void on_hfp_ask(int fd, short revents, void *ud) {
	(void)revents;
	(void)ud;
	uint64_t n;
	while (read(fd, &n, sizeof n) < 0 && errno == EINTR) {}
	char addrs[4][18];
	int k = 0;
	lock();
	for (size_t i = 0; i < bs.ndevs && k < 4; i++) {
		btdev_t *d = &bs.devs[i];
		if (!d->pcm || !d->connected || !d->hfp_dev || d->rfcomm || d->hfp_asked || d->sender) continue;
		d->hfp_asked = true;
		snprintf(addrs[k++], 18, "%s", d->addr);
	}
	unlock();
	for (int i = 0; i < k; i++) {
		char path[64];
		const char *uuid = HFP_HF_UUID;
		path_for(addrs[i], path, sizeof path);
		printf("btstack: %s: no HFP yet, ConnectProfile\n", addrs[i]);
		DBusMessage *m = method(BLUEZ, path, "org.bluez.Device1", "ConnectProfile");
		if (m) dbus_message_append_args(m, DBUS_TYPE_STRING, &uuid, DBUS_TYPE_INVALID);
		send_async(m, "ConnectProfile HFP");
	}
}

static void hfp_ask_arm(void) {
	if (bs.hfp_timer < 0) {
		bs.hfp_timer = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
		if (bs.hfp_timer < 0) return;
		if (!loop_add(bs.loop, bs.hfp_timer, POLLIN, on_hfp_ask, NULL)) {
			close(bs.hfp_timer);
			bs.hfp_timer = -1;
			return;
		}
	}
	struct itimerspec t = {.it_value = {.tv_sec = HFP_ASK_MS / 1000, .tv_nsec = (long)(HFP_ASK_MS % 1000) * 1000000}};
	timerfd_settime(bs.hfp_timer, 0, &t, NULL);
}

/* HFP's battery from bluealsa's RFCOMM1 (InterfacesAdded or PropertiesChanged). */
static void rfcomm_update(const char *addr, DBusMessageIter *props) {
	lock();
	btdev_t *d = add_dev(addr); /* bluealsa's objects may come before bluez's */
	if (d) {
		upd_t u = {.d = d, .vol_raw = -1};
		d->rfcomm = true;
		each_prop(props, rfcomm_prop, &u);
		if (u.changed && visible(d)) post_devices();
	}
	unlock();
}

/* --- Apple's battery link (app thread) -------------------------------------------- */

/* The device it is for: connected, Apple's, and not a sender (an iPhone in
 * the receiver). "" none. */
static void aap_target(char *out) {
	out[0] = '\0';
	lock();
	for (size_t i = 0; i < bs.ndevs; i++) {
		const btdev_t *d = &bs.devs[i];
		if (d->known && d->connected && d->apple && !d->sender) {
			snprintf(out, 18, "%s", d->addr);
			break;
		}
	}
	unlock();
}

static bool same_cell(const aap_cell_t *a, const aap_cell_t *b) {
	return a->level == b->level && a->charging == b->charging;
}

static void aap_set(const char *addr, const aap_battery_t *b) {
	lock();
	btdev_t *d = addr[0] ? find_dev(addr) : NULL;
	if (d && !(same_cell(&d->aap.left, &b->left) && same_cell(&d->aap.right, &b->right) &&
			   same_cell(&d->aap.kase, &b->kase) && same_cell(&d->aap.single, &b->single))) {
		d->aap = *b;
		if (visible(d)) post_devices();
	}
	unlock();
}

static void aap_drop_link(void) {
	if (bs.aap.fd >= 0) {
		loop_remove(bs.loop, bs.aap.fd);
		aap_link_close(&bs.aap);
	}
	aap_battery_t none;
	aap_battery_clear(&none);
	aap_set(bs.aap_addr, &none);
}

static void on_aap_timer(int fd, short revents, void *ud);

static void aap_arm(int ms) {
	if (bs.aap_timer < 0) {
		bs.aap_timer = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
		if (bs.aap_timer < 0) return;
		if (!loop_add(bs.loop, bs.aap_timer, POLLIN, on_aap_timer, NULL)) {
			close(bs.aap_timer);
			bs.aap_timer = -1;
			return;
		}
	}
	struct itimerspec t = {.it_value = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000}};
	timerfd_settime(bs.aap_timer, 0, &t, NULL);
}

static void aap_disarm(void) {
	struct itimerspec off = {0};
	if (bs.aap_timer >= 0) timerfd_settime(bs.aap_timer, 0, &off, NULL);
}

static void on_aap(int fd, short revents, void *ud) {
	(void)ud;
	short before = aap_link_events(&bs.aap);
	aap_result_t r = aap_link_ready(&bs.aap, revents);
	if (r == AAP_GONE) {
		printf("btstack: %s Apple battery link closed (try %d of %d)\n", bs.aap_addr, bs.aap_tries, AAP_TRIES);
		aap_drop_link();
		if (bs.aap_tries < AAP_TRIES) aap_arm(AAP_RETRY_MS);
		return;
	}
	if (r == AAP_BATTERY) {
		const aap_battery_t *b = &bs.aap.bat;
		printf("btstack: %s battery left %d%s right %d%s case %d%s single %d\n", bs.aap_addr, b->left.level,
			   b->left.charging ? "+" : "", b->right.level, b->right.charging ? "+" : "", b->kase.level,
			   b->kase.charging ? "+" : "", b->single.level);
		aap_set(bs.aap_addr, b);
	}
	short after = aap_link_events(&bs.aap);
	if (after != before) {
		loop_remove(bs.loop, fd);
		if (!loop_add(bs.loop, fd, after, on_aap, NULL)) aap_drop_link();
	}
}

static void aap_begin(void) {
	if (!on_device) return; /* the host has no radio of ours */
	bs.aap_tries++;
	if (!aap_link_open(&bs.aap, bs.aap_addr)) {
		printf("btstack: %s Apple battery link: %s\n", bs.aap_addr, strerror(errno));
		if (bs.aap_tries < AAP_TRIES) aap_arm(AAP_RETRY_MS);
		return;
	}
	if (!loop_add(bs.loop, bs.aap.fd, aap_link_events(&bs.aap), on_aap, NULL)) {
		aap_link_close(&bs.aap);
		return;
	}
	printf("btstack: %s Apple battery link, try %d\n", bs.aap_addr, bs.aap_tries);
}

static void on_aap_timer(int fd, short revents, void *ud) {
	(void)revents;
	(void)ud;
	uint64_t n;
	while (read(fd, &n, sizeof n) < 0 && errno == EINTR) {}
	char want[18];
	aap_target(want);
	if (want[0] && strcasecmp(want, bs.aap_addr) == 0 && bs.aap.fd < 0 && bs.aap_tries < AAP_TRIES) aap_begin();
}

/* After the table changed: a link for the Apple device connected now, none
 * otherwise; a new connection gets AAP_TRIES tries again. */
static void aap_sync(void) {
	char want[18];
	aap_target(want);
	if (strcasecmp(want, bs.aap_addr) != 0) {
		aap_drop_link();
		aap_disarm();
		snprintf(bs.aap_addr, sizeof bs.aap_addr, "%s", want);
		bs.aap_tries = 0;
	}
	if (want[0] && bs.aap.fd < 0 && bs.aap_tries == 0) aap_begin();
}

/* The stack stops: no link, no timer. */
static void aap_end(void) {
	aap_drop_link();
	if (bs.aap_timer >= 0) {
		loop_remove(bs.loop, bs.aap_timer);
		close(bs.aap_timer);
		bs.aap_timer = -1;
	}
	bs.aap_addr[0] = '\0';
	bs.aap_tries = 0;
}

/* One interface of an object, from InterfacesAdded or GetManagedObjects. */
static void iface_added(const char *path, const char *iface, DBusMessageIter *props) {
	char addr[18];
	if (strcmp(iface, "org.bluealsa.PCM1") == 0) {
		if (addr_in_path(path, PCM_PREFIX, PCM_SUFFIX, addr)) pcm_added(addr, props);
		else if (addr_in_path(path, PCM_PREFIX, SINK_SUFFIX, addr)) sink_added(addr, props);
		return;
	}
	if (strcmp(iface, "org.bluealsa.RFCOMM1") == 0) {
		if (addr_in_path(path, PCM_PREFIX, RFCOMM_SUFFIX, addr)) {
			hfp_open(addr, path);
			rfcomm_update(addr, props);
		}
		return;
	}
	if (strcmp(iface, MEDIA_PLAYER) == 0) {
		player_added(path, props);
		return;
	}
	if (strcmp(iface, "org.bluez.Adapter1") == 0 && strcmp(path, ADAPTER_PATH) == 0) {
		lock();
		bs.bluez = true;
		each_prop(props, adapter_prop, NULL);
		unlock();
		disc_sync();
		return;
	}
	bool device = strcmp(iface, "org.bluez.Device1") == 0;
	if ((!device && strcmp(iface, "org.bluez.Battery1") != 0) || !addr_in_path(path, DEV_PREFIX, "", addr)) return;
	lock();
	btdev_t *d = device ? add_dev(addr) : find_dev(addr);
	if (d) {
		upd_t u = {.d = d, .vol_raw = -1};
		if (device) {
			u.changed = !d->known;
			d->known = true; /* seen only with an RSSI: bluez's cache has none */
		}
		each_prop(props, device ? device_prop : battery_prop, &u);
		device_done(&u);
	} else if (device) {
		fprintf(stderr, "btstack: more than %d devices, %s left out\n", MAX_DEVICES, addr);
	}
	unlock();
	if (device) {
		senders_sync();
		aap_sync();
	}
}

static void iface_removed(const char *path, const char *iface) {
	char addr[18];
	if (strcmp(iface, "org.bluealsa.PCM1") == 0) {
		if (addr_in_path(path, PCM_PREFIX, PCM_SUFFIX, addr)) pcm_removed(addr);
		else if (addr_in_path(path, PCM_PREFIX, SINK_SUFFIX, addr)) sink_removed(addr);
	} else if (strcmp(iface, "org.bluealsa.RFCOMM1") == 0) {
		if (addr_in_path(path, PCM_PREFIX, RFCOMM_SUFFIX, addr)) {
			hfp_gone(addr);
			lock();
			btdev_t *d = find_dev(addr);
			if (d) d->rfcomm = false;
			if (d && d->bat_hfp != -1) {
				d->bat_hfp = -1;
				if (visible(d)) post_devices();
			}
			if (d && !d->known && !any_pcm(d)) remove_dev(d);
			unlock();
		}
	} else if (strcmp(iface, MEDIA_PLAYER) == 0) {
		player_removed(path);
	} else if (strcmp(iface, "org.bluez.Adapter1") == 0 && strcmp(path, ADAPTER_PATH) == 0) {
		lock();
		bs.bluez = bs.powered = false;
		unlock();
		disc_sync();
	} else if (strcmp(iface, "org.bluez.Device1") == 0 && addr_in_path(path, DEV_PREFIX, "", addr)) {
		device_removed(addr);
	} else if (strcmp(iface, "org.bluez.Battery1") == 0 && addr_in_path(path, DEV_PREFIX, "", addr)) {
		lock();
		btdev_t *d = find_dev(addr);
		if (d && d->bat_bluez != -1) {
			d->bat_bluez = -1;
			if (visible(d)) post_devices();
		}
		unlock();
	}
}

/* An object's a{sa{sv}}, at it. */
static void object_added(const char *path, DBusMessageIter *it) {
	if (dbus_message_iter_get_arg_type(it) != DBUS_TYPE_ARRAY) return;
	DBusMessageIter e;
	dbus_message_iter_recurse(it, &e);
	for (; dbus_message_iter_get_arg_type(&e) == DBUS_TYPE_DICT_ENTRY; dbus_message_iter_next(&e)) {
		DBusMessageIter kv;
		const char *iface;
		dbus_message_iter_recurse(&e, &kv);
		if (dbus_message_iter_get_arg_type(&kv) != DBUS_TYPE_STRING) continue;
		dbus_message_iter_get_basic(&kv, &iface);
		if (dbus_message_iter_next(&kv)) iface_added(path, iface, &kv);
	}
}

static void on_objects(DBusPendingCall *p, void *ud) {
	bool alsa = ud != NULL;
	DBusMessage *r = p ? dbus_pending_call_steal_reply(p) : NULL;
	if (!r) return;
	DBusMessageIter it, e;
	if (dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_METHOD_RETURN && dbus_message_iter_init(r, &it) &&
		dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
		if (alsa) {
			lock();
			bs.bluealsa = true;
			unlock();
		}
		dbus_message_iter_recurse(&it, &e);
		for (; dbus_message_iter_get_arg_type(&e) == DBUS_TYPE_DICT_ENTRY; dbus_message_iter_next(&e)) {
			DBusMessageIter kv;
			const char *path;
			dbus_message_iter_recurse(&e, &kv);
			if (dbus_message_iter_get_arg_type(&kv) != DBUS_TYPE_OBJECT_PATH) continue;
			dbus_message_iter_get_basic(&kv, &path);
			if (dbus_message_iter_next(&kv)) object_added(path, &kv);
		}
	}
	dbus_message_unref(r);
}

/* GetManagedObjects, answered on the loop; an absent service answers an error. */
static void query(bool alsa) {
	DBusMessage *m = method(alsa ? BLUEALSA : BLUEZ, alsa ? PCM_ROOT : "/", "org.freedesktop.DBus.ObjectManager",
							"GetManagedObjects");
	send_async_cb(m, on_objects, alsa ? (void *)1 : NULL);
}

static void bluez_gone(void) {
	lock();
	for (size_t i = bs.ndevs; i-- > 0;) {
		btdev_t *d = &bs.devs[i];
		if (d->connected) bts_post_simple(BT_EV_DISCONNECTED, d->addr, true, NULL);
		player_gone(d); /* bluez's objects, all gone */
		if (any_pcm(d)) d->known = d->connected = d->paired = false;
		else remove_dev(d);
	}
	bs.bluez = bs.powered = false;
	unlock();
	bs.disc_on = bs.discoverable = false;
	bs.player.registered = false;
	post_devices();
	aap_sync();
}

static void bluealsa_gone(void) {
	lock();
	for (size_t i = bs.ndevs; i-- > 0;) {
		btdev_t *d = &bs.devs[i];
		d->bat_hfp = -1; /* its RFCOMM objects went too (hfp_gone below) */
		d->rfcomm = false;
		if (!any_pcm(d)) continue;
		if (d->pcm) bts_post_simple(BT_EV_PCM_DOWN, d->addr, true, NULL);
		if (d->sink) bts_post_simple(BT_EV_SINK_DOWN, d->addr, true, NULL);
		d->pcm = d->sink = d->sink_held = false;
		d->echoes.n = 0;
		if (!d->known) remove_dev(d);
	}
	bs.bluealsa = false;
	unlock();
	hfp_gone(NULL);
	post_devices();
}

static void on_properties_changed(DBusMessage *m) {
	const char *path = dbus_message_get_path(m);
	DBusMessageIter it;
	const char *iface;
	char addr[18];
	if (!path || !dbus_message_iter_init(m, &it) || !get(&it, DBUS_TYPE_STRING, &iface) || !dbus_message_iter_next(&it)) {
		return;
	}
	DBusMessageIter changed = it, inval;
	bool has_inval = dbus_message_iter_next(&it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY;
	if (has_inval) dbus_message_iter_recurse(&it, &inval);

	if (strcmp(iface, "org.bluez.Adapter1") == 0 && strcmp(path, ADAPTER_PATH) == 0) {
		lock();
		each_prop(&changed, adapter_prop, NULL);
		unlock();
		disc_sync();
		return;
	}
	if (strcmp(iface, "org.bluealsa.PCM1") == 0 && addr_in_path(path, PCM_PREFIX, PCM_SUFFIX, addr)) {
		lock();
		btdev_t *d = find_dev(addr);
		int back = -1;
		if (d && d->pcm) {
			upd_t u = {.d = d, .vol_raw = -1};
			each_prop(&changed, pcm_prop, &u);
			back = pcm_volume(d, u.vol_raw);
			if (back >= 0) d->raw_volume = btstack_volume_raw(back);
		}
		unlock();
		if (back >= 0) send_volume(addr, back);
		return;
	}
	if (strcmp(iface, "org.bluealsa.RFCOMM1") == 0) {
		if (addr_in_path(path, PCM_PREFIX, RFCOMM_SUFFIX, addr)) rfcomm_update(addr, &changed);
		return;
	}
	if (strcmp(iface, "org.bluealsa.PCM1") == 0 && addr_in_path(path, PCM_PREFIX, SINK_SUFFIX, addr)) {
		lock();
		btdev_t *d = find_dev(addr);
		if (d && d->sink) {
			upd_t u = {.d = d, .vol_raw = -1};
			each_prop(&changed, sink_prop, &u);
			sink_volume_in(d, u.vol_raw);
		}
		unlock();
		return;
	}
	if (strcmp(iface, MEDIA_PLAYER) == 0 && addr_above(path, addr)) {
		lock();
		btdev_t *d = find_dev(addr);
		if (d && strcmp(d->player_path, path) == 0) {
			upd_t u = {.d = d, .vol_raw = -1};
			each_prop(&changed, player_prop, &u);
			if (u.changed || u.player_status) post_player(d, u.player_status);
		}
		unlock();
		return;
	}
	bool device = strcmp(iface, "org.bluez.Device1") == 0;
	if ((!device && strcmp(iface, "org.bluez.Battery1") != 0) || !addr_in_path(path, DEV_PREFIX, "", addr)) return;
	lock();
	btdev_t *d = find_dev(addr);
	upd_t u = {.d = d, .vol_raw = -1};
	if (d && d->known) {
		each_prop(&changed, device ? device_prop : battery_prop, &u);
		for (; has_inval && dbus_message_iter_get_arg_type(&inval) == DBUS_TYPE_STRING; dbus_message_iter_next(&inval)) {
			const char *key;
			dbus_message_iter_get_basic(&inval, &key);
			if (strcmp(key, "RSSI") == 0 && d->rssi) {
				d->rssi = 0;
				u.changed = true;
			}
		}
		device_done(&u);
	}
	unlock();
	if (!device) return;
	if (u.paired_now && bs.receiver) {
		/* Paired while the receiver is on: trusted, so its A2DP is let in unasked. */
		char dpath[64];
		dbus_bool_t yes = TRUE;
		path_for(addr, dpath, sizeof dpath);
		printf("btstack: %s paired, trusted\n", addr);
		send_async(set_message(BLUEZ, dpath, "org.bluez.Device1", "Trusted", DBUS_TYPE_BOOLEAN, &yes), "Trusted");
	}
	senders_sync(); /* a sender connected or gone */
	aap_sync();
}

static void on_interfaces(DBusMessage *m, bool added) {
	DBusMessageIter it;
	const char *path;
	if (!dbus_message_iter_init(m, &it) || !get(&it, DBUS_TYPE_OBJECT_PATH, &path) || !dbus_message_iter_next(&it)) return;
	if (added) {
		object_added(path, &it);
		return;
	}
	if (dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_ARRAY) return;
	DBusMessageIter a;
	dbus_message_iter_recurse(&it, &a);
	for (; dbus_message_iter_get_arg_type(&a) == DBUS_TYPE_STRING; dbus_message_iter_next(&a)) {
		const char *iface;
		dbus_message_iter_get_basic(&a, &iface);
		iface_removed(path, iface);
	}
}

static bool push_job(job_type_t type, const char *addr);

/* A daemon (or the bus) went while the stack was up and not going down: one
 * BT_EV_POWER_FAILED, and the worker takes the rest down, so the next
 * btstack_power(true) brings all of it up again. */
static void stack_lost(const char *why) {
	lock();
	bool was = bs.live && !bs.quiet && !atomic_load(&bs.stopping);
	if (was) bs.live = false;
	unlock();
	if (!was) return;
	printf("btstack: %s\n", why);
	bts_post_simple(BT_EV_POWER_FAILED, NULL, false, why);
	push_job(JOB_LOST, NULL);
}

static void on_name_owner(DBusMessage *m) {
	const char *name, *old, *new_owner;
	if (!dbus_message_get_args(m, NULL, DBUS_TYPE_STRING, &name, DBUS_TYPE_STRING, &old, DBUS_TYPE_STRING, &new_owner,
							   DBUS_TYPE_INVALID)) {
		return;
	}
	bool alsa = strcmp(name, BLUEALSA) == 0;
	if (!alsa && strcmp(name, BLUEZ) != 0) return;
	printf("btstack: %s %s\n", name, new_owner[0] ? "on the bus" : "left the bus");
	if (new_owner[0]) {
		if (alsa) {
			lock();
			bs.bluealsa = true;
			unlock();
		}
		query(alsa);
	} else if (alsa) {
		bluealsa_gone();
		lock();
		bool restart = bs.alsa_restart;
		unlock();
		if (!restart) stack_lost("bluealsa stopped");
	} else {
		bluez_gone();
		stack_lost("bluetoothd stopped");
	}
}

/* --- the agent and the player (app thread, replies at once) ----------------------- */

static DBusHandlerResult agent_call(DBusConnection *c, DBusMessage *m) {
	static const char *const plain[] = {"Release", "DisplayPinCode", "DisplayPasskey", "RequestConfirmation",
										"RequestAuthorization", "AuthorizeService", "Cancel"};
	if (!dbus_message_has_interface(m, "org.bluez.Agent1")) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	const char *name = dbus_message_get_member(m);
	if (!name) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	DBusMessage *r;
	const char *dev, *uuid;
	char addr[18];
	if (bs.receiver && strcmp(name, "AuthorizeService") == 0 &&
		dbus_message_get_args(m, NULL, DBUS_TYPE_OBJECT_PATH, &dev, DBUS_TYPE_STRING, &uuid, DBUS_TYPE_INVALID) &&
		addr_in_path(dev, DEV_PREFIX, "", addr)) {
		/* The receiver's one sender: another device is not let in while one is connected. */
		lock();
		bool other = sender_connected(addr);
		unlock();
		if (other) {
			printf("btstack: agent AuthorizeService %s %s: a sender is connected, rejected\n", addr, uuid);
			r = dbus_message_new_error(m, "org.bluez.Error.Rejected", "one sender at a time");
			if (!r) return DBUS_HANDLER_RESULT_NEED_MEMORY;
			dbus_connection_send(c, r, NULL);
			dbus_message_unref(r);
			return DBUS_HANDLER_RESULT_HANDLED;
		}
	}
	r = dbus_message_new_method_return(m);
	if (!r) return DBUS_HANDLER_RESULT_NEED_MEMORY;
	bool known = false;
	if (strcmp(name, "RequestPinCode") == 0) {
		const char *pin = "0000"; /* older cars ask */
		known = dbus_message_append_args(r, DBUS_TYPE_STRING, &pin, DBUS_TYPE_INVALID);
	} else if (strcmp(name, "RequestPasskey") == 0) {
		dbus_uint32_t key = 0;
		known = dbus_message_append_args(r, DBUS_TYPE_UINT32, &key, DBUS_TYPE_INVALID);
	}
	for (size_t i = 0; !known && i < sizeof plain / sizeof plain[0]; i++) known = strcmp(name, plain[i]) == 0;
	if (!known) {
		dbus_message_unref(r);
		return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	}
	printf("btstack: agent %s\n", name);
	dbus_connection_send(c, r, NULL);
	dbus_message_unref(r);
	return DBUS_HANDLER_RESULT_HANDLED;
}

static const char *const player_props[] = {"PlaybackStatus", "LoopStatus", "Shuffle", "CanGoNext", "CanGoPrevious",
										   "CanPlay", "CanPause", "CanSeek", "CanControl", "Metadata"};

static void append_metadata(DBusMessageIter *it) {
	DBusMessageIter v, dict, e, av, arr;
	char track[48];
	snprintf(track, sizeof track, "/org/r1player/track/%u", bs.player.track);
	const char *trackp = track, *title = bs.player.title, *artist = bs.player.artist, *album = bs.player.album;
	const char *key = "xesam:artist";
	dbus_int64_t len_us = (dbus_int64_t)bs.player.len_ms * 1000;
	dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "a{sv}", &v);
	dbus_message_iter_open_container(&v, DBUS_TYPE_ARRAY, "{sv}", &dict);
	dict_entry(&dict, "mpris:trackid", DBUS_TYPE_OBJECT_PATH, &trackp);
	dict_entry(&dict, "mpris:length", DBUS_TYPE_INT64, &len_us);
	dict_entry(&dict, "xesam:title", DBUS_TYPE_STRING, &title);
	dict_entry(&dict, "xesam:album", DBUS_TYPE_STRING, &album);
	dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &e);
	dbus_message_iter_append_basic(&e, DBUS_TYPE_STRING, &key);
	dbus_message_iter_open_container(&e, DBUS_TYPE_VARIANT, "as", &av);
	dbus_message_iter_open_container(&av, DBUS_TYPE_ARRAY, "s", &arr);
	dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &artist);
	dbus_message_iter_close_container(&av, &arr);
	dbus_message_iter_close_container(&e, &av);
	dbus_message_iter_close_container(&dict, &e);
	dbus_message_iter_close_container(&v, &dict);
	dbus_message_iter_close_container(it, &v);
}

/* One property's variant at it; false for an unknown name. */
static bool append_player_prop(DBusMessageIter *it, const char *name) {
	dbus_bool_t yes = TRUE, no = FALSE;
	const char *status = bs.player.playing ? "Playing" : bs.player.title[0] ? "Paused" : "Stopped";
	const char *loop = "None";
	if (strcmp(name, "PlaybackStatus") == 0) append_variant(it, DBUS_TYPE_STRING, &status);
	else if (strcmp(name, "LoopStatus") == 0) append_variant(it, DBUS_TYPE_STRING, &loop);
	else if (strcmp(name, "Shuffle") == 0 || strcmp(name, "CanSeek") == 0) append_variant(it, DBUS_TYPE_BOOLEAN, &no);
	else if (strncmp(name, "Can", 3) == 0) {
		bool found = false;
		for (size_t i = 0; i < sizeof player_props / sizeof player_props[0]; i++) found |= strcmp(name, player_props[i]) == 0;
		if (!found) return false;
		append_variant(it, DBUS_TYPE_BOOLEAN, &yes);
	} else if (strcmp(name, "Metadata") == 0) append_metadata(it);
	else return false;
	return true;
}

/* An a{sv} of the named properties at it. */
static void append_player_dict(DBusMessageIter *it, const char *const *names, size_t n) {
	DBusMessageIter dict, e;
	dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "{sv}", &dict);
	for (size_t i = 0; i < n; i++) {
		dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &e);
		dbus_message_iter_append_basic(&e, DBUS_TYPE_STRING, &names[i]);
		append_player_prop(&e, names[i]);
		dbus_message_iter_close_container(&dict, &e);
	}
	dbus_message_iter_close_container(it, &dict);
}

void bts_player_append(DBusMessageIter *it) {
	append_player_dict(it, player_props, sizeof player_props / sizeof player_props[0]);
}

static DBusHandlerResult player_call(DBusConnection *c, DBusMessage *m) {
	static const char *const cmds[] = {"PlayPause", "Play", "Pause", "Stop", "Next", "Previous"};
	static const char *const ignored[] = {"Seek", "SetPosition", "OpenUri"};
	const char *name = dbus_message_get_member(m);
	if (!name) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	DBusMessage *r = NULL;
	if (dbus_message_has_interface(m, PLAYER_IFACE)) {
		for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++) {
			if (strcmp(name, cmds[i]) != 0) continue;
			printf("btstack: player %s\n", name);
			bt_event_t ev = {.type = BT_EV_PLAYER_CMD, .ok = true, .cmd = (bt_player_cmd_t)i};
			bts_post(&ev);
			r = dbus_message_new_method_return(m);
		}
		for (size_t i = 0; !r && i < sizeof ignored / sizeof ignored[0]; i++) {
			if (strcmp(name, ignored[i]) == 0) r = dbus_message_new_method_return(m);
		}
	} else if (dbus_message_has_interface(m, PROPS_IFACE)) {
		const char *iface = "", *prop = "";
		DBusMessageIter it;
		if (strcmp(name, "GetAll") == 0) {
			r = dbus_message_new_method_return(m);
			if (r) {
				dbus_message_iter_init_append(r, &it);
				bts_player_append(&it);
			}
		} else if (strcmp(name, "Get") == 0 && dbus_message_get_args(m, NULL, DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING,
																	   &prop, DBUS_TYPE_INVALID)) {
			r = dbus_message_new_method_return(m);
			if (r) {
				dbus_message_iter_init_append(r, &it);
				if (!append_player_prop(&it, prop)) {
					dbus_message_unref(r);
					r = dbus_message_new_error(m, DBUS_ERROR_UNKNOWN_PROPERTY, prop);
				}
			}
		} else if (strcmp(name, "Set") == 0) {
			r = dbus_message_new_method_return(m); /* LoopStatus, Shuffle: kept as they are */
		}
	}
	if (!r) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	dbus_connection_send(c, r, NULL);
	dbus_message_unref(r);
	return DBUS_HANDLER_RESULT_HANDLED;
}

static void player_changed(const char *const *names, size_t n) {
	if (!bs.app || !bs.player.registered) return;
	DBusMessage *s = dbus_message_new_signal(PLAYER_PATH, PROPS_IFACE, "PropertiesChanged");
	if (!s) return;
	const char *iface = PLAYER_IFACE;
	DBusMessageIter it, none;
	dbus_message_iter_init_append(s, &it);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface);
	append_player_dict(&it, names, n);
	dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &none);
	dbus_message_iter_close_container(&it, &none);
	dbus_connection_send(btdbus_conn(bs.app), s, NULL);
	dbus_message_unref(s);
}

static void real_player_update(const char *title, const char *artist, const char *album, uint64_t len_ms, bool playing) {
	bool meta = false, state = false;
	set_str(bs.player.title, sizeof bs.player.title, title ? title : "", &meta);
	set_str(bs.player.artist, sizeof bs.player.artist, artist ? artist : "", &meta);
	set_str(bs.player.album, sizeof bs.player.album, album ? album : "", &meta);
	if (bs.player.len_ms != len_ms) {
		bs.player.len_ms = len_ms;
		meta = true;
	}
	if (meta) bs.player.track++;
	if (bs.player.playing != playing || meta) state = true; /* Stopped becomes Paused with a title */
	bs.player.playing = playing;
	const char *names[2];
	size_t n = 0;
	if (state) names[n++] = "PlaybackStatus";
	if (meta) names[n++] = "Metadata";
	if (n) player_changed(names, n);
}

static void req_complete(unsigned seq, bool ok);

static DBusHandlerResult on_message(DBusConnection *c, DBusMessage *m, void *ud) {
	(void)ud;
	int type = dbus_message_get_type(m);
	if (type == DBUS_MESSAGE_TYPE_METHOD_CALL) {
		const char *path = dbus_message_get_path(m);
		if (path && strcmp(path, AGENT_PATH) == 0) return agent_call(c, m);
		if (path && strcmp(path, PLAYER_PATH) == 0) return player_call(c, m);
		return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	}
	if (type != DBUS_MESSAGE_TYPE_SIGNAL) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	if (dbus_message_is_signal(m, DBUS_INTERFACE_LOCAL, "Disconnected")) {
		printf("btstack: the bus went away\n");
		bluez_gone();
		bluealsa_gone();
		lock();
		bs.bus = false;
		unlock();
		btdbus_close(bs.app); /* finished once this dispatch is over */
		bs.app = NULL;
		if (bs.opening) { /* its answer will not come now */
			bs.opening = false;
			req_complete(bs.open_seq, false);
		}
		stack_lost("dbus-daemon stopped");
		return DBUS_HANDLER_RESULT_HANDLED;
	}
	if (dbus_message_is_signal(m, DBUS_INTERFACE_DBUS, "NameOwnerChanged")) on_name_owner(m);
	else if (dbus_message_is_signal(m, PROPS_IFACE, "PropertiesChanged")) on_properties_changed(m);
	else if (dbus_message_is_signal(m, "org.freedesktop.DBus.ObjectManager", "InterfacesAdded")) on_interfaces(m, true);
	else if (dbus_message_is_signal(m, "org.freedesktop.DBus.ObjectManager", "InterfacesRemoved")) on_interfaces(m, false);
	else return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	return DBUS_HANDLER_RESULT_HANDLED;
}

/* --- discovery (app thread) ------------------------------------------------------ */

/* Discovery belongs to the connection that started it, and bluez drops LE
 * devices it found once it stops: so it runs on the app connection, and a
 * pairing holds it until Pair is over. */
static void disc_sync(void) {
	lock();
	bool ready = bs.bus && bs.bluez && bs.powered;
	bool waiting = bs.receiver && !sender_connected(NULL); /* the receiver, visible until a sender connects */
	unlock();
	if (!ready) {
		bs.disc_on = bs.discoverable = false; /* bluez stops both with the adapter */
		return;
	}
	bool want = !bs.quiet && (bs.scan_wanted || bs.pair_hold);
	bool show = !bs.quiet && (bs.scan_wanted || waiting);
	if (want != bs.disc_on) {
		bs.disc_on = want;
		const char *name = want ? "StartDiscovery" : "StopDiscovery";
		send_async(method(BLUEZ, ADAPTER_PATH, "org.bluez.Adapter1", name), name);
	}
	if (show != bs.discoverable) {
		bs.discoverable = show;
		dbus_bool_t v = show;
		send_async(set_message(BLUEZ, ADAPTER_PATH, "org.bluez.Adapter1", "Discoverable", DBUS_TYPE_BOOLEAN, &v),
				   "Discoverable");
	}
}

static void real_scan(bool on) {
	bs.scan_wanted = on;
	disc_sync();
}

/* --- requests from the worker (app thread) ---------------------------------------- */

/* A late answer to a request the worker gave up on never overwrites a newer one. */
static void req_complete(unsigned seq, bool ok) {
	lock();
	if ((int)(seq - bs.req_done) > 0) {
		bs.req_done = seq;
		bs.req_ok = ok;
	}
	unlock();
}

static const char *const match_rules[] = {
	"type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='" BLUEZ "'",
	"type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='" BLUEALSA "'",
	"type='signal',sender='" BLUEZ "',interface='org.freedesktop.DBus.ObjectManager'",
	"type='signal',sender='" BLUEZ "',interface='" PROPS_IFACE "',member='PropertiesChanged'",
	"type='signal',sender='" BLUEALSA "',interface='org.freedesktop.DBus.ObjectManager'",
	"type='signal',sender='" BLUEALSA "',interface='" PROPS_IFACE "',member='PropertiesChanged'",
};

static void app_close(void);

/* The matches are in, or one was refused: then the connection goes, as an open that failed. */
static void on_matched(bool ok, void *ud) {
	(void)ud;
	unsigned seq = bs.open_seq;
	bs.opening = false;
	if (!ok) app_close();
	req_complete(seq, ok);
}

/* REQ_OPEN, answered once the bus has taken the matches: each is a round trip to a dbus-daemon
 * that may have only just started, and this is the UI's thread. They are sent before the
 * queries, and the bus takes a connection's messages in order, so nothing slips between them. */
static void app_open(unsigned seq) {
	if (bs.app && !bs.opening) {
		req_complete(seq, true);
		return;
	}
	bs.open_seq = seq;
	if (bs.app) return; /* on its way: on_matched answers */
	bs.app = btdbus_open_system(bs.loop);
	if (!bs.app) {
		req_complete(seq, false);
		return;
	}
	btdbus_set_filter(bs.app, on_message, NULL);
	if (!btdbus_match_async(bs.app, match_rules, (int)(sizeof match_rules / sizeof match_rules[0]), on_matched, NULL)) {
		btdbus_close(bs.app);
		bs.app = NULL;
		req_complete(seq, false);
		return;
	}
	bs.opening = true;
	lock();
	bs.bus = true;
	unlock();
	bs.quiet = false;
	query(false);
	query(true);
}

/* Links still up are reported gone: no signal will say so now. */
static void app_close(void) {
	if (!bs.app) return;
	btdbus_close(bs.app); /* from on_matched: finished once the dispatch is over */
	bs.app = NULL;
	if (bs.opening) { /* its answer will not come now */
		bs.opening = false;
		req_complete(bs.open_seq, false);
	}
	bluealsa_gone();
	bluez_gone();
	bs.pair_hold = bs.receiver = false;
	lock();
	bs.bus = false;
	bs.ndevs = 0;
	unlock();
	aap_sync();
}

static void on_default_agent(DBusPendingCall *p, void *ud) {
	DBusMessage *r = p ? dbus_pending_call_steal_reply(p) : NULL;
	bool ok = r && dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_METHOD_RETURN;
	if (r && !ok) printf("btstack: RequestDefaultAgent: %s\n", dbus_message_get_error_name(r));
	if (r) dbus_message_unref(r);
	req_complete((unsigned)(uintptr_t)ud, ok);
}

static bool reply_ok(DBusMessage *r, const char *what) {
	if (!r) return false;
	if (dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_METHOD_RETURN) return true;
	const char *err = dbus_message_get_error_name(r);
	if (err && strcmp(err, "org.bluez.Error.AlreadyExists") == 0) return true;
	printf("btstack: %s: %s\n", what, err ? err : "failed");
	return false;
}

static void on_agent(DBusPendingCall *p, void *ud) {
	DBusMessage *r = p ? dbus_pending_call_steal_reply(p) : NULL;
	bool ok = reply_ok(r, "RegisterAgent");
	if (r) dbus_message_unref(r);
	if (!ok) {
		req_complete((unsigned)(uintptr_t)ud, false);
		return;
	}
	DBusMessage *m = method(BLUEZ, "/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent");
	const char *path = AGENT_PATH;
	if (m) dbus_message_append_args(m, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_INVALID);
	if (m) send_async_cb(m, on_default_agent, ud);
	else req_complete((unsigned)(uintptr_t)ud, false);
}

static void register_agent(unsigned seq) {
	DBusMessage *m = method(BLUEZ, "/org/bluez", "org.bluez.AgentManager1", "RegisterAgent");
	const char *path = AGENT_PATH, *cap = "NoInputNoOutput";
	if (!m || !dbus_message_append_args(m, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_STRING, &cap, DBUS_TYPE_INVALID)) {
		if (m) dbus_message_unref(m);
		req_complete(seq, false);
		return;
	}
	send_async_cb(m, on_agent, (void *)(uintptr_t)seq);
}

static void on_player(DBusPendingCall *p, void *ud) {
	DBusMessage *r = p ? dbus_pending_call_steal_reply(p) : NULL;
	bool ok = reply_ok(r, "RegisterPlayer");
	if (r) dbus_message_unref(r);
	bs.player.registered = ok;
	req_complete((unsigned)(uintptr_t)ud, ok);
}

static void register_player(unsigned seq) {
	DBusMessage *m = method(BLUEZ, ADAPTER_PATH, "org.bluez.Media1", "RegisterPlayer");
	if (!m) {
		req_complete(seq, false);
		return;
	}
	const char *path = PLAYER_PATH;
	DBusMessageIter it;
	dbus_message_iter_init_append(m, &it);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &path);
	bts_player_append(&it);
	send_async_cb(m, on_player, (void *)(uintptr_t)seq);
}

static void on_reqs(int fd, short revents, void *ud) {
	(void)fd;
	(void)revents;
	(void)ud;
	req_t r;
	while (msgq_pop(bs.reqs, &r)) {
		switch (r.type) {
		case REQ_OPEN: app_open(r.seq); break;
		case REQ_AGENT:
			if (bs.app) register_agent(r.seq);
			else req_complete(r.seq, false);
			break;
		case REQ_PLAYER:
			if (bs.app) register_player(r.seq);
			else req_complete(r.seq, false);
			break;
		case REQ_HOLD:
			bs.pair_hold = r.on;
			disc_sync();
			req_complete(r.seq, true);
			break;
		case REQ_QUIET:
			bs.quiet = true;
			disc_sync();
			req_complete(r.seq, true);
			break;
		case REQ_RECEIVER:
			bs.receiver = r.on;
			disc_sync();
			req_complete(r.seq, !r.on || bs.app);
			break;
		case REQ_CLOSE:
			app_close();
			req_complete(r.seq, true);
			break;
		}
	}
}

/* --- the worker's waits ---------------------------------------------------------- */

/* mu held. */
static bool cancelled_locked(const job_t *j) {
	if (j->gen != atomic_load(&bs.gen) || atomic_load(&bs.stopping)) return true;
	for (unsigned i = 0; j->seq && j->addr[0] && i < CANCELS && i < bs.ncancels; i++) {
		if (strcasecmp(bs.cancels[i].addr, j->addr) == 0 && (int)(bs.cancels[i].seq - j->seq) >= 0) return true;
	}
	return false;
}

static bool cancelled(const job_t *j) {
	pthread_mutex_lock(&bs.mu);
	bool c = cancelled_locked(j);
	pthread_mutex_unlock(&bs.mu);
	return c;
}

/* mu held; false once end has passed. */
static bool wait_cv(int64_t end) {
	if (now_ms() >= end) return false;
	struct timespec ts = {.tv_sec = end / 1000, .tv_nsec = (long)(end % 1000) * 1000000};
	return pthread_cond_timedwait(&bs.cv, &bs.mu, &ts) != ETIMEDOUT;
}

typedef bool (*pred_fn)(const char *addr); /* mu held */

/* Until pred holds, ms pass or the job is cancelled. pred NULL: a pause. */
static bool wait_for(pred_fn pred, const char *addr, int ms, const job_t *j) {
	int64_t end = now_ms() + ms;
	pthread_mutex_lock(&bs.mu);
	bool ok = pred && pred(addr);
	while (!ok && !cancelled_locked(j) && wait_cv(end)) ok = pred && pred(addr);
	if (!ok && pred) ok = pred(addr);
	pthread_mutex_unlock(&bs.mu);
	return ok;
}

/* For what no signal tells (hci0 up): checked every POLL_STEP_MS, during
 * bring-up only. */
static bool poll_until(bool (*check)(void), int ms, const job_t *j) {
	int64_t end = now_ms() + ms;
	for (;;) {
		if (check()) return true;
		int64_t left = end - now_ms();
		if (left <= 0 || cancelled(j)) return false;
		wait_for(NULL, NULL, left < POLL_STEP_MS ? (int)left : POLL_STEP_MS, j);
	}
}

static bool p_bluez(const char *a) {
	(void)a;
	return bs.bluez;
}

static bool p_bluealsa(const char *a) {
	(void)a;
	return bs.bluealsa;
}

static bool p_bluealsa_gone(const char *a) {
	return !p_bluealsa(a);
}

static bool p_pcm(const char *a) {
	btdev_t *d = find_dev(a);
	return d && d->pcm;
}

/* Neither PCM: ours (5c) nor a sender's (5e). */
static bool p_pcm_gone(const char *a) {
	btdev_t *d = find_dev(a);
	return !d || !any_pcm(d);
}

static bool p_paired(const char *a) {
	btdev_t *d = find_dev(a);
	return d && d->paired;
}

static bool p_seen(const char *a) {
	btdev_t *d = find_dev(a);
	return d && bts_seen_recently(d->known, d->rssi, d->seen_ms, now_ms());
}

static bool is(pred_fn pred, const char *addr) {
	pthread_mutex_lock(&bs.mu);
	bool ok = pred(addr);
	pthread_mutex_unlock(&bs.mu);
	return ok;
}

static bool p_connected(const char *a) {
	btdev_t *d = find_dev(a);
	return d && d->connected;
}

/* A step on the app thread; waits for its answer. Never while stopping: the
 * app thread is joining. */
static bool app_request(req_type_t type, bool on, int ms) {
	if (atomic_load(&bs.stopping)) return false;
	req_t r = {.type = type, .seq = ++bs.req_seq, .on = on};
	if (!msgq_push(bs.reqs, &r)) return false;
	int64_t end = now_ms() + ms;
	pthread_mutex_lock(&bs.mu);
	while (bs.req_done != r.seq && !atomic_load(&bs.stopping) && wait_cv(end)) {}
	bool ok = bs.req_done == r.seq && bs.req_ok;
	pthread_mutex_unlock(&bs.mu);
	return ok;
}

/* --- processes, files, the radio (the worker, on the R1) -------------------------- */

static bool read_line(const char *path, char *buf, size_t cap) {
	FILE *f = fopen(path, "r");
	if (!f) return false;
	bool ok = fgets(buf, (int)cap, f) != NULL;
	fclose(f);
	if (ok) buf[strcspn(buf, "\r\n")] = '\0';
	return ok;
}

static bool write_text(const char *path, const char *text) {
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) return false;
	size_t n = strlen(text);
	bool ok = write(fd, text, n) == (ssize_t)n;
	return close(fd) == 0 && ok;
}

/* --- cached endpoints, dropped before bluetoothd starts ------------------------ */

#define CACHE_MAX 65536 /* a cache file is a few KiB */

/* 5.54 trusts its cached SEPs: with a LastUsed it asks for that SEP again even
 * when the device's Discover no longer lists it (an EarFun after its app's LDAC
 * switch hid aptX), the device refuses, and audio never comes. A newer BlueZ's
 * form (another player's, on the same /usr/data) is worse: freed twice, abort.
 * Without the section 5.54 asks the device for its capabilities (a round trip
 * per connect) and writes the section again. */

/* path without its [Endpoints] section, when it has one. */
static bool scrub_file(const char *path) {
	FILE *f = fopen(path, "r");
	if (!f) return false;
	char *text = malloc(CACHE_MAX + 1);
	size_t n = text ? fread(text, 1, CACHE_MAX + 1, f) : 0;
	bool unread = ferror(f) || n > CACHE_MAX;
	fclose(f);
	if (!text || unread) {
		free(text);
		return false;
	}
	text[n] = '\0';
	char *start = NULL, *end = NULL;
	for (char *line = text; *line && !end;) {
		char *next = strchr(line, '\n');
		next = next ? next + 1 : line + strlen(line);
		const char *s = line;
		while (*s == ' ' || *s == '\t') s++;
		if (*s == '[') {
			if (start) end = line;
			else if (strncmp(s, "[Endpoints]", 11) == 0) start = line;
		}
		line = next;
	}
	bool ok = false;
	if (start) {
		if (!end) end = text + n;
		char tmp[PATH_MAX + 64];
		snprintf(tmp, sizeof tmp, "%s.r1tmp", path);
		int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
		if (fd >= 0) {
			size_t a = (size_t)(start - text), b = (size_t)(text + n - end);
			ok = write(fd, text, a) == (ssize_t)a && write(fd, end, b) == (ssize_t)b && fsync(fd) == 0;
			ok = close(fd) == 0 && ok && rename(tmp, path) == 0;
			if (!ok) unlink(tmp);
		}
	}
	free(text);
	return ok;
}

int bts_scrub_endpoints(const char *root) {
	DIR *r = opendir(root);
	if (!r) return 0;
	int changed = 0;
	struct dirent *a;
	while ((a = readdir(r))) {
		if (!bts_addr_valid(a->d_name)) continue;
		char dir[PATH_MAX];
		if (snprintf(dir, sizeof dir, "%s/%.17s/cache", root, a->d_name) >= (int)sizeof dir) continue;
		DIR *c = opendir(dir);
		if (!c) continue;
		int before = changed;
		struct dirent *d;
		while ((d = readdir(c))) {
			if (!bts_addr_valid(d->d_name)) continue;
			char path[PATH_MAX + 32];
			snprintf(path, sizeof path, "%s/%.17s", dir, d->d_name);
			if (!scrub_file(path)) continue;
			changed++;
			printf("btstack: %s: cached endpoints dropped\n", d->d_name);
		}
		closedir(c);
		if (changed > before) fs_sync_dir(dir);
	}
	closedir(r);
	return changed;
}

/* /proc/<pid>/comm is name (cut to 15 characters), and it is not a zombie. */
static bool proc_is(const char *pid, const char *name) {
	char path[64], comm[32], stat[256];
	snprintf(path, sizeof path, "/proc/%s/comm", pid);
	if (!read_line(path, comm, sizeof comm) || strncmp(comm, name, 15) != 0) return false;
	snprintf(path, sizeof path, "/proc/%s/stat", pid);
	if (!read_line(path, stat, sizeof stat)) return false;
	const char *close = strrchr(stat, ')');
	return close && close[1] == ' ' && close[2] != 'Z';
}

/* Each live process called name gets sig (0: just counted). */
static int each_process(const char *name, int sig) {
	DIR *dir = opendir("/proc");
	if (!dir) return 0;
	int n = 0;
	struct dirent *de;
	while ((de = readdir(dir))) {
		if (!isdigit((unsigned char)de->d_name[0]) || !proc_is(de->d_name, name)) continue;
		n++;
		pid_t pid = (pid_t)atoi(de->d_name);
		if (sig && pid > 1) kill(pid, sig);
	}
	closedir(dir);
	return n;
}

static bool running(const char *name) {
	return each_process(name, 0) > 0;
}

/* bluealsa's command lines: 5c's, and the receiver's (spec 5e 3). */
/* hfp-ag: headphones send their battery over HFP (bluealsa's RFCOMM1.Battery); no call audio is ever opened. */
const char *const bts_source_argv[] = {BLUEALSA_BIN, "-p", "a2dp-source", "-p", "hfp-ag", "--xapl-resp-name=iPhone",
									   "--a2dp-volume", "--keep-alive=0", NULL};
#define alsa_source_argv bts_source_argv

void bts_receiver_argv(bool ldac, const char *out[BTS_RECEIVER_ARGV]) {
	static const char *const head[] = {BLUEALSA_BIN, "-p", "a2dp-source", "-p", "a2dp-sink", "--a2dp-volume",
									   "--keep-alive=0", "--codec=-aptX", "--codec=-aptX-HD", "--codec=-UAT"};
	size_t n = 0;
	for (; n < sizeof head / sizeof head[0]; n++) out[n] = head[n];
	if (!ldac) out[n++] = "--codec=-LDAC";
	out[n] = NULL;
}

/* A bluealsa runs with the receiver's command line: outside the mode, a
 * crash's leftover. */
static bool receiver_leftover(void) {
	DIR *dir = opendir("/proc");
	if (!dir) return false;
	bool found = false;
	struct dirent *de;
	while (!found && (de = readdir(dir))) {
		if (!isdigit((unsigned char)de->d_name[0]) || !proc_is(de->d_name, "bluealsa")) continue;
		char path[64], buf[512];
		snprintf(path, sizeof path, "/proc/%.20s/cmdline", de->d_name); /* a pid */
		int fd = open(path, O_RDONLY | O_CLOEXEC);
		if (fd < 0) continue;
		ssize_t n = read(fd, buf, sizeof buf);
		close(fd);
		found = n > 0 && bts_cmdline_receiver(buf, (size_t)n);
	}
	closedir(dir);
	return found;
}

/* SIGTERM, then SIGKILL after STOP_GRACE_MS; true once none is left. */
static bool stop_process_within(const char *name, int grace_ms) {
	for (int sig = SIGTERM; running(name); sig = SIGKILL) {
		each_process(name, sig);
		int64_t end = now_ms() + grace_ms;
		while (running(name) && now_ms() < end) {
			struct timespec ts = {0, 50 * 1000000};
			nanosleep(&ts, NULL);
		}
		if (sig == SIGKILL) break;
	}
	bool gone = !running(name);
	if (!gone) printf("btstack: %s will not stop\n", name);
	return gone;
}

static bool stop_process(const char *name) {
	return stop_process_within(name, STOP_GRACE_MS);
}

/* A daemon (child_detach): a koto re-exec leaves it running, to be reused. */
static bool spawn_detached(const char *const argv[]) {
	if (!child_detach(argv)) {
		fprintf(stderr, "btstack: cannot start %s: %s\n", argv[0], strerror(errno));
		return false;
	}
	printf("btstack: started %s\n", argv[0]);
	return true;
}

#define BT_AF_BLUETOOTH 31
#define BT_PROTO_HCI 1
#define BT_HCIDEVUP _IOW('H', 201, int)
#define BT_HCIDEVDOWN _IOW('H', 202, int)

static int hci_ioctl(unsigned long req) {
	int fd = socket(BT_AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BT_PROTO_HCI);
	if (fd < 0) return -1;
	int rc = ioctl(fd, req, 0);
	int e = errno;
	close(fd);
	errno = e;
	return rc;
}

/* What `hciconfig hci0 up` does: it succeeds once the firmware is loaded. */
static bool hci_up(void) {
	return hci_ioctl(BT_HCIDEVUP) == 0 || errno == EALREADY;
}

static bool mac_valid_text(const char *s) {
	return bts_addr_valid(s);
}

/* /usr/data/bt_macaddr.txt; made from wlan0's address (locally administered,
 * the last byte one on) and written back when missing, so link keys stay
 * valid. Without wlan0, stock bt_init's random 4C:BC:98:B0:xx:xx. */
static bool bt_address(char out[18]) {
	char line[64];
	if (read_line(MAC_FILE, line, sizeof line) && mac_valid_text(line)) {
		memcpy(out, line, 18); /* valid: 17 characters and the NUL */
		return true;
	}
	unsigned b[6];
	if (read_line(WLAN_MAC, line, sizeof line) &&
		sscanf(line, "%2x:%2x:%2x:%2x:%2x:%2x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) == 6) {
		b[0] = (b[0] | 0x02) & 0xfe;
		b[5] = (b[5] + 1) & 0xff;
	} else {
		unsigned r = 0;
		int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
		if (fd < 0 || read(fd, &r, sizeof r) != (ssize_t)sizeof r) r = (unsigned)now_ms();
		if (fd >= 0) close(fd);
		unsigned suffix = 0x2800 + r % (0x3800 - 0x2800 + 1);
		unsigned stock[6] = {0x4c, 0xbc, 0x98, 0xb0, suffix >> 8, suffix & 0xff};
		memcpy(b, stock, sizeof b);
	}
	snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]);
	snprintf(line, sizeof line, "%s\n", out);
	if (!write_text(MAC_FILE, line)) printf("btstack: %s not written\n", MAC_FILE);
	printf("btstack: Bluetooth address %s made\n", out);
	return true;
}

static const char *firmware(void) {
	char v[32];
	if (!read_line(CHIPVENDOR, v, sizeof v)) return FW_AW;
	return strcmp(v, "0x81") == 0 ? FW_AW : FW_AP;
}

/* dbus-daemon, when none runs (S30dbus starts one at boot; stock bt_suspend kills it). True if started. */
static bool start_dbus(void) {
	unlink(DBUS_PIDFILE);
	dev_mkdir_p("/tmp/dbus");
	dev_mkdir_p("/var/lib/dbus");
	char id[64] = "";
	if (!read_line(MACHINE_ID, id, sizeof id) || !id[0]) {
		unsigned char r[16];
		int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
		bool got = fd >= 0 && read(fd, r, sizeof r) == (ssize_t)sizeof r;
		if (fd >= 0) close(fd);
		if (got) {
			for (int i = 0; i < 16; i++) snprintf(id + 2 * i, 3, "%02x", r[i]);
			id[32] = '\n';
			id[33] = '\0';
			write_text(MACHINE_ID, id);
		}
	}
	const char *argv[] = {DBUS_DAEMON, "--config-file=" DBUS_CONF, NULL};
	int rc = child_run_quiet(argv, 5000); /* it forks itself (system.conf's <fork/>) */
	if (rc < 0) fprintf(stderr, "btstack: cannot start %s: %s\n", DBUS_DAEMON, strerror(errno));
	else printf("btstack: dbus-daemon %s (%d)\n", rc == 0 ? "started" : "failed", rc);
	return rc == 0;
}

/* --- bring-up and teardown (the worker) ------------------------------------------- */

static void step_done(const char *what, int64_t t0) {
	printf("btstack: %s after %lld ms\n", what, (long long)(now_ms() - t0));
}

/* err gets what, cut to cap. */
static bool fail(char *err, size_t cap, const char *what) {
	size_t n = strlen(what);
	if (n >= cap) n = cap - 1;
	memcpy(err, what, n);
	err[n] = '\0';
	return false;
}

static bool start_bluetoothd(void) {
	if (running("bluetoothd")) return true;
	bts_scrub_endpoints(BT_STORAGE);
	const char *argv[] = {BLUETOOTHD, "-E", "-C", NULL};
	return spawn_detached(argv);
}

/* The Broadcom: its power, then its firmware over the UART. */
static bool patchram_up(const job_t *j) {
	if (!write_text(RFKILL, "1")) printf("btstack: rfkill not set\n");
	if (hci_up()) return true;
	char mac[18], fw[128];
	bt_address(mac);
	snprintf(fw, sizeof fw, FIRMWARE_DIR "%s", firmware());
	if (!running(PATCHRAM_COMM)) {
		const char *argv[] = {PATCHRAM, "--enable_hci", "--baudrate", "3000000", "--no2bytes", "--patchram", fw,
							  BT_TTY, "--tosleep=50000", "--use_baudrate_for_download", "--enable_lpm", "--bd_addr",
							  mac, NULL};
		printf("btstack: firmware %s, address %s\n", fw, mac);
		if (!spawn_detached(argv)) return false;
	}
	return poll_until(hci_up, HCI_UP_MS, j);
}

/* The AIC: HiBy's script, which wants bluetoothd there first and ends with the adapter powered. */
static bool aic_up(void) {
	return start_bluetoothd() && radio_run(RADIO_BT_ON);
}

/* Spec 3's steps, each waiting on its condition. */
static bool bring_up(const job_t *j, char *err, size_t cap) {
	int64_t t0 = now_ms();
	/* 1. D-Bus */
	bool started = on_device && !running("dbus-daemon");
	/* One may run all the same: it came up late, or something else started it. */
	if (started && !start_dbus() && !running("dbus-daemon")) return fail(err, cap, "D-Bus didn't start");
	int64_t end = now_ms() + DBUS_UP_MS;
	while (!app_request(REQ_OPEN, true, REQ_MS)) {
		if (!started || now_ms() >= end || cancelled(j)) return fail(err, cap, "D-Bus didn't start");
		wait_for(NULL, NULL, POLL_STEP_MS, j);
	}
	bs.w = btdbus_open_system(NULL);
	if (!bs.w) return fail(err, cap, "D-Bus didn't start");
	step_done("D-Bus", t0);
	/* 2. The radio */
	if (!on_device) return fail(err, cap, "no Bluetooth radio in this build");
	bs.radio = true;
	if (!(radio_aic() ? aic_up() : patchram_up(j))) return fail(err, cap, "the radio didn't start");
	step_done("hci0", t0);
	/* 3. BlueZ */
	if (!start_bluetoothd()) return fail(err, cap, "bluetoothd didn't start");
	if (!wait_for(p_bluez, NULL, BLUEZ_UP_MS, j)) return fail(err, cap, "bluetoothd didn't start");
	step_done("bluez", t0);
	/* 4. Our agent */
	if (!app_request(REQ_AGENT, true, REQ_MS)) return fail(err, cap, "the agent wasn't accepted");
	/* 5. bluealsa, never a crash's receiver */
	if (receiver_leftover()) {
		printf("btstack: bluealsa left in the receiver's role, restarted\n");
		stop_process("bluealsa");
		wait_for(p_bluealsa_gone, NULL, BLUEALSA_UP_MS, j);
	}
	if (!running("bluealsa") && !spawn_detached(alsa_source_argv)) return fail(err, cap, "bluealsa didn't start");
	if (!wait_for(p_bluealsa, NULL, BLUEALSA_UP_MS, j)) return fail(err, cap, "bluealsa didn't start");
	step_done("bluealsa", t0);
	/* 6. The adapter */
	char e[160];
	dbus_bool_t yes = TRUE, no = FALSE;
	dbus_uint32_t zero = 0;
	const char *alias = ALIAS;
	if (!wset(ADAPTER_PATH, "Powered", DBUS_TYPE_BOOLEAN, &yes, e, sizeof e)) {
		printf("btstack: Powered: %s\n", e);
		return fail(err, cap, "the adapter didn't power on");
	}
	if (!wset(ADAPTER_PATH, "Pairable", DBUS_TYPE_BOOLEAN, &yes, e, sizeof e)) printf("btstack: Pairable: %s\n", e);
	if (!wset(ADAPTER_PATH, "DiscoverableTimeout", DBUS_TYPE_UINT32, &zero, e, sizeof e)) {
		printf("btstack: DiscoverableTimeout: %s\n", e);
	}
	if (!wset(ADAPTER_PATH, "Discoverable", DBUS_TYPE_BOOLEAN, &no, e, sizeof e)) printf("btstack: Discoverable: %s\n", e);
	if (!wset(ADAPTER_PATH, "Alias", DBUS_TYPE_STRING, &alias, e, sizeof e)) printf("btstack: Alias: %s\n", e);
	step_done("powered", t0);
	/* The player: the buttons and the car's screen; Bluetooth works without. */
	if (!app_request(REQ_PLAYER, true, REQ_MS)) printf("btstack: no AVRCP player\n");
	return !cancelled(j) || fail(err, cap, "cancelled");
}

/* Device1.Disconnect to each connected device (senders: only the receiver's
 * senders), and until its PCM has gone. */
static void disconnect_each(bool senders, const job_t *j) {
	char addrs[MAX_DEVICES][18], e[160];
	size_t n = 0;
	pthread_mutex_lock(&bs.mu);
	for (size_t i = 0; i < bs.ndevs; i++) {
		const btdev_t *d = &bs.devs[i];
		if (d->connected && (!senders || d->sender || d->sink)) snprintf(addrs[n++], 18, "%s", d->addr);
	}
	pthread_mutex_unlock(&bs.mu);
	for (size_t i = 0; i < n; i++) {
		char path[64];
		path_for(addrs[i], path, sizeof path);
		if (!wcall(BLUEZ, path, "org.bluez.Device1", "Disconnect", CALL_MS, e, sizeof e, DBUS_TYPE_INVALID)) {
			printf("btstack: Disconnect %s: %s\n", addrs[i], e);
		}
		wait_for(p_pcm_gone, addrs[i], PCM_GONE_MS, j);
	}
}

/* Spec 3's Off, from whatever came up. The caller has moved output off
 * Bluetooth. */
static void teardown(void) {
	pthread_mutex_lock(&bs.mu);
	bs.live = false;
	pthread_mutex_unlock(&bs.mu);
	job_t tj = {.type = JOB_POWER_OFF};
	tj.gen = atomic_load(&bs.gen);
	int64_t t0 = now_ms();
	int64_t at[6] = {0}; /* the wake's steps, logged: quiet, bluealsa, close, bluetoothd, hci down, patchram */
	int grace = bs.chip_lost ? STOP_LOST_MS : STOP_GRACE_MS;
	char e[160];
	app_request(REQ_QUIET, true, REQ_MS);
	at[0] = now_ms();
	if (bs.radio && bs.w && !bs.chip_lost) disconnect_each(false, &tj);
	if (bs.radio) stop_process_within("bluealsa", grace);
	at[1] = now_ms();
	if (bs.radio && bs.w && !bs.chip_lost && is(p_bluez, NULL)) {
		dbus_bool_t no = FALSE;
		if (!wset(ADAPTER_PATH, "Powered", DBUS_TYPE_BOOLEAN, &no, e, sizeof e)) printf("btstack: Powered off: %s\n", e);
	}
	app_request(REQ_CLOSE, true, REQ_MS);
	btdbus_close(bs.w);
	bs.w = NULL;
	at[2] = at[3] = at[4] = at[5] = now_ms();
	if (bs.radio) {
		stop_process_within("bluetoothd", grace);
		at[3] = now_ms();
		hci_ioctl(BT_HCIDEVDOWN);
		at[4] = now_ms();
		if (radio_aic()) radio_run(RADIO_BT_OFF);
		else stop_process_within(PATCHRAM_COMM, grace);
		at[5] = now_ms();
		if (!radio_aic()) write_text(RFKILL, "0");
	}
	if (bs.chip_lost)
		printf("btstack: the wake's teardown: quiet %d, bluealsa %d, close %d, bluetoothd %d, hci down %d, patchram %d ms\n",
			   (int)(at[0] - t0), (int)(at[1] - at[0]), (int)(at[2] - at[1]), (int)(at[3] - at[2]), (int)(at[4] - at[3]),
			   (int)(at[5] - at[4]));
	bs.radio = false;
	bs.up = bs.sink_role = false;
	pthread_mutex_lock(&bs.mu);
	bs.alsa_restart = false;
	pthread_mutex_unlock(&bs.mu);
	step_done("down", t0);
}

static void job_on(const job_t *j) {
	if (cancelled(j)) return; /* an off came after it */
	if (bs.up) {
		bts_post_simple(BT_EV_POWERED, NULL, true, NULL);
		return;
	}
	char err[96] = "";
	if (bring_up(j, err, sizeof err)) {
		bs.up = true;
		pthread_mutex_lock(&bs.mu);
		bs.live = true;
		pthread_mutex_unlock(&bs.mu);
		printf("btstack: on\n");
		bts_post_simple(BT_EV_POWERED, NULL, true, NULL);
		return;
	}
	printf("btstack: bring-up failed: %s\n", err);
	teardown();
	if (!cancelled(j)) bts_post_simple(BT_EV_POWER_FAILED, NULL, false, err);
}

static void set_busy(const char *addr, bool pairing) {
	pthread_mutex_lock(&bs.mu);
	snprintf(bs.busy_addr, sizeof bs.busy_addr, "%s", addr ? addr : "");
	bs.busy_pairing = pairing;
	pthread_mutex_unlock(&bs.mu);
}

/* Spec 5's connect; the reason in err when it fails. *unanswered: a Connect
 * or ConnectProfile got no reply in time (bluez may still be at it). */
static bool connect_device(const job_t *j, char *err, size_t cap, bool *unanswered) {
	const char *addr = j->addr;
	char path[64], e[160];
	path_for(addr, path, sizeof path);
	if (cancelled(j)) return fail(err, cap, "cancelled");
	/* One audio device at a time. */
	char others[MAX_DEVICES][18];
	size_t n = 0;
	pthread_mutex_lock(&bs.mu);
	for (size_t i = 0; i < bs.ndevs; i++) {
		btdev_t *d = &bs.devs[i];
		if (d->connected && (d->pcm || d->audio_dev) && strcasecmp(d->addr, addr) != 0) snprintf(others[n++], 18, "%s", d->addr);
	}
	pthread_mutex_unlock(&bs.mu);
	for (size_t i = 0; i < n; i++) {
		char op[64];
		path_for(others[i], op, sizeof op);
		printf("btstack: %s lets go for %s\n", others[i], addr);
		if (!wcall(BLUEZ, op, "org.bluez.Device1", "Disconnect", CALL_MS, e, sizeof e, DBUS_TYPE_INVALID)) {
			printf("btstack: Disconnect %s: %s\n", others[i], e);
		}
		wait_for(p_pcm_gone, others[i], PCM_GONE_MS, j);
	}
	if (cancelled(j)) return fail(err, cap, "cancelled");
	/* Never Connect on top of a link that is up: bluez pulls the profile down. */
	if (!is(p_connected, addr)) {
		for (int attempt = 0;; attempt++) {
			if (wcall(BLUEZ, path, "org.bluez.Device1", "Connect", CONNECT_MS, e, sizeof e, DBUS_TYPE_INVALID)) break;
			printf("btstack: Connect %s: %s\n", addr, e);
			if (strstr(e, "NoReply")) *unanswered = true;
			if (strstr(e, "AlreadyConnected") || strstr(e, "InProgress")) break;
			bool retry = attempt == 0 && strncmp(e, "org.bluez.Error.Failed", 22) == 0 && !strstr(e, "Host is down");
			if (!retry || cancelled(j)) return fail(err, cap, e);
			wait_for(NULL, addr, RETRY_PAUSE_MS, j);
			if (cancelled(j)) return fail(err, cap, "cancelled");
		}
	}
	if (wait_for(p_pcm, addr, PCM_WAIT_MS, j)) return true;
	if (cancelled(j)) return fail(err, cap, "cancelled");
	const char *uuid = A2DP_SINK_UUID;
	printf("btstack: %s: no audio yet, ConnectProfile\n", addr);
	if (!wcall(BLUEZ, path, "org.bluez.Device1", "ConnectProfile", CONNECT_MS, e, sizeof e, DBUS_TYPE_STRING, &uuid,
			   DBUS_TYPE_INVALID)) {
		printf("btstack: ConnectProfile %s: %s\n", addr, e);
		if (strstr(e, "NoReply")) *unanswered = true;
	}
	if (wait_for(p_pcm, addr, PCM_WAIT_MS, j)) return true;
	return fail(err, cap, cancelled(j) ? "cancelled" : "the device gave no audio");
}

/* A Pair or Connect the person cancelled (cancel_busy) ran on: the device it
 * left connected is let go, here on the worker, after bluez has answered. */
static void let_go_cancelled(const job_t *j) {
	if (!is(p_connected, j->addr)) return;
	char path[64], e[160];
	path_for(j->addr, path, sizeof path);
	printf("btstack: %s: cancelled, letting it go\n", j->addr);
	if (!wcall(BLUEZ, path, "org.bluez.Device1", "Disconnect", CALL_MS, e, sizeof e, DBUS_TYPE_INVALID))
		printf("btstack: Disconnect %s: %s\n", j->addr, e);
}

/* After a Connect bluez left unanswered: until its PCM appears, or Connected
 * goes back down, or SETTLE_MS pass. Only a power-off ends it early; the
 * person's cancels wait for it (bluez 5.54 can die on a Disconnect or a
 * RemoveDevice while its Connect is in progress). */
static void settle(const job_t *j) {
	job_t g = *j;
	g.seq = 0; /* gen and stopping only */
	int64_t end = now_ms() + SETTLE_MS;
	printf("btstack: %s: no answer, waiting for bluez to settle\n", j->addr);
	pthread_mutex_lock(&bs.mu);
	bool up = p_connected(j->addr), done;
	while (!(done = p_pcm(j->addr) || (up && !p_connected(j->addr))) && !cancelled_locked(&g) && wait_cv(end))
		up |= p_connected(j->addr);
	pthread_mutex_unlock(&bs.mu);
	printf("btstack: %s: %s\n", j->addr, done ? "settled" : "not settled");
}

/* A Forget the person gave while the worker's job held addr: RemoveDevice
 * now, after bluez has answered (real_forget). */
static void forget_deferred(const char *addr) {
	lock();
	bool due = strcasecmp(bs.forget_after, addr) == 0;
	if (due) bs.forget_after[0] = '\0';
	unlock();
	if (!due || !bs.up) return;
	char path[64], e[160];
	path_for(addr, path, sizeof path);
	const char *p = path;
	printf("btstack: %s: forgotten after its job\n", addr);
	if (!wcall(BLUEZ, ADAPTER_PATH, "org.bluez.Adapter1", "RemoveDevice", CALL_MS, e, sizeof e, DBUS_TYPE_OBJECT_PATH, &p,
			   DBUS_TYPE_INVALID))
		printf("btstack: RemoveDevice %s: %s\n", addr, e);
}

static void connect_done(const job_t *j, bool ok, const char *err) {
	printf("btstack: connect %s: %s\n", j->addr, ok ? "ok" : err);
	bts_post_simple(BT_EV_CONNECT_DONE, j->addr, ok, ok ? NULL : err);
}

static void job_connect(const job_t *j) {
	char err[96] = "";
	bool ok = false, unanswered = false;
	if (!bs.up || cancelled(j)) {
		snprintf(err, sizeof err, "%s", bs.up ? "cancelled" : "Bluetooth is off");
		if (bs.up) let_go_cancelled(j); /* a Pair that ran on may have left it connected */
	} else {
		set_busy(j->addr, false);
		ok = connect_device(j, err, sizeof err, &unanswered);
		unanswered = unanswered && !ok;
		if (unanswered) {
			/* The person has the answer at CONNECT_MS; the device stays busy
			 * (disconnects and forgets wait) until bluez settles. */
			connect_done(j, false, cancelled(j) ? "cancelled" : err);
			settle(j);
		}
		set_busy(NULL, false);
		if (cancelled(j)) {
			let_go_cancelled(j);
			ok = false;
			snprintf(err, sizeof err, "cancelled");
		}
	}
	if (!unanswered) connect_done(j, ok, err);
	forget_deferred(j->addr);
}

/* Spec 5's pairing: discovery held from before Pair until it is over. */
static void job_pair(const job_t *j) {
	char err[96] = "", e[160], path[64];
	if (!bs.up || cancelled(j)) {
		bts_post_simple(BT_EV_PAIR_DONE, j->addr, false, bs.up ? "cancelled" : "Bluetooth is off");
		return;
	}
	set_busy(j->addr, true);
	path_for(j->addr, path, sizeof path);
	app_request(REQ_HOLD, true, REQ_MS);
	if (!is(p_seen, j->addr)) wait_for(p_seen, j->addr, PRE_PAIR_SCAN_MS, j);
	bool ok = false;
	if (cancelled(j)) {
		snprintf(err, sizeof err, "cancelled");
	} else if (!wcall(BLUEZ, path, "org.bluez.Device1", "Pair", PAIR_MS, e, sizeof e, DBUS_TYPE_INVALID)) {
		printf("btstack: Pair %s: %s\n", j->addr, e);
		/* Some earbuds bond and then drop the link. */
		ok = strstr(e, "AlreadyExists") || wait_for(p_paired, j->addr, PAIRED_CHECK_MS, j);
		if (!ok) snprintf(err, sizeof err, "%.90s", e);
	} else {
		ok = true;
	}
	app_request(REQ_HOLD, false, REQ_MS);
	if (ok) {
		dbus_bool_t yes = TRUE;
		if (!wsend(set_message(BLUEZ, path, "org.bluez.Device1", "Trusted", DBUS_TYPE_BOOLEAN, &yes), CALL_MS, e, sizeof e)) {
			printf("btstack: Trusted %s: %s\n", j->addr, e);
		}
	}
	set_busy(NULL, false);
	if (!ok && cancelled(j)) let_go_cancelled(j);
	printf("btstack: pair %s: %s\n", j->addr, ok ? "ok" : err);
	bts_post_simple(BT_EV_PAIR_DONE, j->addr, ok, ok ? NULL : err);
	if (ok) job_connect(j);
	else forget_deferred(j->addr);
}

/* --- the receiver (the worker, step 5e) ------------------------------------------- */

static void set_alsa_restart(bool on) {
	pthread_mutex_lock(&bs.mu);
	bs.alsa_restart = on;
	pthread_mutex_unlock(&bs.mu);
}

/* bluealsa again with the receiver's command line or 5c's; its leaving the
 * bus meanwhile is no failure. */
static bool restart_bluealsa(bool receiver, const job_t *j) {
	int64_t t0 = now_ms();
	set_alsa_restart(true);
	/* Gone from the bus too (the app thread has been told), so the wait after
	 * the spawn is for the new one. */
	bool ok = stop_process("bluealsa") && wait_for(p_bluealsa_gone, NULL, BLUEALSA_UP_MS, j);
	if (ok) {
		const char *rx[BTS_RECEIVER_ARGV];
		bts_receiver_argv(bts_receiver_ldac(), rx);
		ok = spawn_detached(receiver ? rx : alsa_source_argv) &&
			 wait_for(p_bluealsa, NULL, BLUEALSA_UP_MS, j);
	}
	set_alsa_restart(false);
	bs.sink_role = receiver && ok;
	step_done(ok ? "bluealsa restarted" : "bluealsa not restarted", t0);
	return ok;
}

/* bluealsa did not come back as 5c's: the stack is down, as when it stops. */
static void alsa_lost(void) {
	pthread_mutex_lock(&bs.mu);
	bool was = bs.live;
	bs.live = false;
	pthread_mutex_unlock(&bs.mu);
	if (was) bts_post_simple(BT_EV_POWER_FAILED, NULL, false, "bluealsa stopped");
	if (on_device) bs.radio = true;
	teardown();
}

/* The receiver's bring-up; a failure puts 5c's bluealsa back. */
static bool receiver_on(const job_t *j, char *err, size_t cap) {
	if (!bs.up || cancelled(j)) return fail(err, cap, bs.up ? "cancelled" : "Bluetooth is off");
	bool restarted = false; /* bluealsa touched: 5c's is put back on a failure */
	if (!bs.sink_role) {
		disconnect_each(false, j); /* the R1's own audio device */
		if (cancelled(j)) return fail(err, cap, "cancelled");
		restarted = true;
		if (!restart_bluealsa(true, j)) {
			fail(err, cap, cancelled(j) ? "cancelled" : "bluealsa didn't start");
			goto back;
		}
	}
	char e[160];
	dbus_bool_t yes = TRUE;
	dbus_uint32_t zero = 0;
	const char *alias = ALIAS;
	if (!wset(ADAPTER_PATH, "Alias", DBUS_TYPE_STRING, &alias, e, sizeof e) ||
		!wset(ADAPTER_PATH, "Pairable", DBUS_TYPE_BOOLEAN, &yes, e, sizeof e) ||
		!wset(ADAPTER_PATH, "DiscoverableTimeout", DBUS_TYPE_UINT32, &zero, e, sizeof e)) {
		printf("btstack: receiver: %s\n", e);
		fail(err, cap, "the adapter didn't take the settings");
		goto back;
	}
	if (app_request(REQ_RECEIVER, true, REQ_MS)) return true;
	fail(err, cap, cancelled(j) ? "cancelled" : "the receiver didn't start");
back:
	app_request(REQ_RECEIVER, false, REQ_MS);
	if (cancelled(j)) return false; /* the power-off after it takes all of it down */
	if ((restarted || bs.sink_role) && !restart_bluealsa(false, j)) alsa_lost();
	return false;
}

/* Not discoverable, the sender let go, bluealsa back to 5c's. */
static void receiver_off(const job_t *j) {
	app_request(REQ_RECEIVER, false, REQ_MS);
	if (!bs.up || !bs.sink_role || cancelled(j)) return;
	disconnect_each(true, j);
	if (!restart_bluealsa(false, j) && !cancelled(j)) alsa_lost();
}

static void job_receiver(const job_t *j, bool on) {
	char err[96] = "";
	bool ok = true;
	if (on) ok = receiver_on(j, err, sizeof err);
	else receiver_off(j);
	printf("btstack: receiver %s: %s\n", on ? "on" : "off", ok ? "ok" : err);
	bts_post_simple(BT_EV_RECEIVER, NULL, ok, ok ? NULL : err);
}

static void *worker(void *ud) {
	(void)ud;
	job_t j;
	for (;;) {
		if (!msgq_pop_wait(bs.jobs, &j, -1)) continue;
		switch (j.type) {
		case JOB_QUIT: return NULL;
		case JOB_POWER_ON: job_on(&j); break;
		case JOB_POWER_OFF:
			if (on_device) bs.radio = true; /* whoever brought them up: all of it goes */
			teardown();
			printf("btstack: off\n");
			bts_post_simple(BT_EV_POWERED, NULL, false, NULL);
			break;
		case JOB_LOST: /* the event was posted when it went */
			if (!bs.up) break;
			if (on_device) bs.radio = true;
			teardown();
			break;
		case JOB_RESUME:
			if (!bs.up) break;
			if (on_device) bs.radio = true;
			bs.chip_lost = true;
			teardown();
			bs.chip_lost = false;
			job_on(&j);
			break;
		case JOB_PAIR: job_pair(&j); break;
		case JOB_CONNECT: job_connect(&j); break;
		case JOB_RECEIVER_ON: job_receiver(&j, true); break;
		case JOB_RECEIVER_OFF: job_receiver(&j, false); break;
		case JOB_LEFTOVER: /* a crash's receiver: all of it down, no event; a power-on after it brings 5c's up */
			if (on_device) bs.radio = true;
			teardown();
			break;
		}
	}
}

/* --- the real stack's calls (app thread) ------------------------------------------- */

static bool push_job(job_type_t type, const char *addr) {
	job_t j = {.type = type};
	j.gen = atomic_load(&bs.gen);
	if (++bs.job_seq == 0) bs.job_seq = 1; /* 0 is teardown's */
	j.seq = bs.job_seq;
	if (addr) snprintf(j.addr, sizeof j.addr, "%s", addr);
	if (msgq_push(bs.jobs, &j)) return true;
	fprintf(stderr, "btstack: job queue full\n");
	return false;
}

/* The jobs for addr given so far give up, queued or running (addr NULL:
 * power-off, whose generation does that), and bluez is told to end the
 * worker's Pair or Connect to it. */
static void cancel_busy(const char *addr) {
	char busy[18];
	bool pairing;
	pthread_mutex_lock(&bs.mu);
	if (addr) {
		unsigned i = bs.ncancels++ % CANCELS;
		snprintf(bs.cancels[i].addr, sizeof bs.cancels[i].addr, "%s", addr);
		bs.cancels[i].seq = bs.job_seq;
	}
	snprintf(busy, sizeof busy, "%s", bs.busy_addr);
	pairing = bs.busy_pairing;
	if (!busy[0] || (addr && strcasecmp(busy, addr) != 0)) busy[0] = '\0';
	unlock();
	if (!busy[0]) return;
	if (pairing) call_device_async(busy, "CancelPairing");
	/* bluez 5.54 can die on a Disconnect while its Connect is in progress (two
	 * taps on two devices did it): the person's cancel lets the Connect end
	 * and the worker lets the device go after it (let_go_cancelled). A
	 * power-off still cuts it short. */
	if (!addr) call_device_async(busy, "Disconnect");
}

static bool real_start(loop_t *loop) {
	if (bs.running) return true;
	bs.loop = loop;
	bs.vol_step = -1;
	atomic_store(&bs.stopping, false);
	pthread_condattr_t ca;
	pthread_condattr_init(&ca);
	pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
	pthread_cond_init(&bs.cv, &ca);
	pthread_condattr_destroy(&ca);
	bs.jobs = msgq_create(sizeof(job_t), JOB_CAPACITY);
	bs.reqs = msgq_create(sizeof(req_t), REQ_CAPACITY);
	if (!bs.jobs || !bs.reqs || !loop_add(loop, msgq_fd(bs.reqs), POLLIN, on_reqs, NULL)) goto fail;
	if (pthread_create(&bs.thread, NULL, worker, NULL) != 0) {
		loop_remove(loop, msgq_fd(bs.reqs));
		goto fail;
	}
	bs.running = true;
	/* A crash in the receiver left its bluealsa: the stack goes down before
	 * anything else, whether or not Bluetooth is on (bt.on 1 powers on after). */
	if (bts_leftover_check ? bts_leftover_check() : on_device && receiver_leftover()) {
		printf("btstack: bluealsa left in the receiver's role, taken down\n");
		push_job(JOB_LEFTOVER, NULL);
	}
	return true;
fail:
	if (bs.jobs) msgq_destroy(bs.jobs);
	if (bs.reqs) msgq_destroy(bs.reqs);
	bs.jobs = bs.reqs = NULL;
	pthread_cond_destroy(&bs.cv);
	return false;
}

static void real_power(bool on) {
	if (on) {
		if (!push_job(JOB_POWER_ON, NULL)) bts_post_simple(BT_EV_POWER_FAILED, NULL, false, "busy");
		return;
	}
	atomic_fetch_add(&bs.gen, 1); /* what is in flight or queued gives up */
	lock();
	bs.live = false; /* going down: a daemon leaving now is no failure */
	unlock();
	cancel_busy(NULL);
	if (!push_job(JOB_POWER_OFF, NULL)) fprintf(stderr, "btstack: cannot turn off\n");
}

static void real_resume(void) {
	lock();
	bs.live = false; /* the teardown before the bring-up again: as for an off */
	unlock();
	push_job(JOB_RESUME, NULL);
}

static void real_pair(const char *addr) {
	if (!bts_addr_valid(addr) || !push_job(JOB_PAIR, addr)) bts_post_simple(BT_EV_PAIR_DONE, addr, false, "busy");
}

static void real_connect(const char *addr) {
	if (!bts_addr_valid(addr) || !push_job(JOB_CONNECT, addr)) bts_post_simple(BT_EV_CONNECT_DONE, addr, false, "busy");
}

static void real_disconnect(const char *addr) {
	if (!bts_addr_valid(addr)) return;
	cancel_busy(addr);
	pthread_mutex_lock(&bs.mu);
	bool busy = strcasecmp(bs.busy_addr, addr) == 0;
	pthread_mutex_unlock(&bs.mu);
	if (bs.app && !busy) call_device_async(addr, "Disconnect"); /* else the worker's, after its Connect */
}

static void real_forget(const char *addr) {
	if (!bts_addr_valid(addr)) return;
	cancel_busy(addr);
	pthread_mutex_lock(&bs.mu);
	bool busy = strcasecmp(bs.busy_addr, addr) == 0;
	if (busy) snprintf(bs.forget_after, sizeof bs.forget_after, "%s", addr);
	pthread_mutex_unlock(&bs.mu);
	if (busy || !bs.app) return; /* busy: the worker's, after its job (forget_deferred) */
	char path[64];
	path_for(addr, path, sizeof path);
	const char *p = path;
	DBusMessage *m = method(BLUEZ, ADAPTER_PATH, "org.bluez.Adapter1", "RemoveDevice");
	if (m && dbus_message_append_args(m, DBUS_TYPE_OBJECT_PATH, &p, DBUS_TYPE_INVALID)) send_async(m, "RemoveDevice");
	else if (m) dbus_message_unref(m);
}

static void real_select_codec(const char *addr, const char *codec) {
	if (!bts_addr_valid(addr) || !bs.app) return;
	char path[96];
	pcm_path_for(addr, path, sizeof path);
	DBusMessage *m = method(BLUEALSA, path, "org.bluealsa.PCM1", "SelectCodec");
	if (!m) return;
	DBusMessageIter it, props;
	dbus_message_iter_init_append(m, &it);
	bool ok = dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &codec) &&
			  dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &props) &&
			  dbus_message_iter_close_container(&it, &props); /* no properties: bluealsa picks the configuration */
	printf("btstack: %s: codec %s asked\n", addr, codec);
	if (ok) send_async(m, "SelectCodec");
	else dbus_message_unref(m);
}

static void real_rename(const char *addr, const char *name) {
	if (!bts_addr_valid(addr) || !bs.app) return;
	char path[64];
	path_for(addr, path, sizeof path);
	send_async(set_message(BLUEZ, path, "org.bluez.Device1", "Alias", DBUS_TYPE_STRING, &name), "Alias");
}

static void real_receiver(bool on) {
	if (!push_job(on ? JOB_RECEIVER_ON : JOB_RECEIVER_OFF, NULL)) {
		bts_post_simple(BT_EV_RECEIVER, NULL, !on, on ? "busy" : NULL);
	}
}

static void real_sink_volume(int raw) {
	raw = raw < 0 ? 0 : raw > 127 ? 127 : raw;
	char addr[18] = "";
	lock();
	btdev_t *d = the_sender();
	if (d && d->sink && d->sink_raw != raw) {
		bts_echo_wrote(&d->echoes, raw); /* its echo is not the sender's doing */
		d->sink_raw = raw;
		snprintf(addr, sizeof addr, "%s", d->addr);
	}
	unlock();
	if (!addr[0]) return;
	char path[96];
	sink_path_for(addr, path, sizeof path);
	dbus_uint16_t v = (dbus_uint16_t)((raw << 8) | raw);
	send_async(set_message(BLUEALSA, path, "org.bluealsa.PCM1", "Volume", DBUS_TYPE_UINT16, &v), "sink Volume");
}

/* A sender without a player: nothing. */
static void real_sink_control(bt_player_cmd_t c) {
	static const char *const names[] = {"PlayPause", "Play", "Pause", "Stop", "Next", "Previous"};
	char path[96] = "";
	bool playing = false;
	lock();
	btdev_t *d = the_sender();
	if (d) {
		snprintf(path, sizeof path, "%s", d->player_path);
		playing = d->pplaying;
	}
	unlock();
	if (!path[0] || (unsigned)c >= sizeof names / sizeof names[0]) return;
	const char *name = c == BT_CMD_PLAYPAUSE ? (playing ? "Pause" : "Play") : names[c];
	send_async(method(BLUEZ, path, MEDIA_PLAYER, name), name);
}

static void real_stop(void) {
	if (!bs.running) return;
	atomic_store(&bs.stopping, true);
	atomic_fetch_add(&bs.gen, 1);
	cancel_busy(NULL);
	if (bs.app) dbus_connection_flush(btdbus_conn(bs.app));
	job_t j;
	while (msgq_pop(bs.jobs, &j)) {}
	push_job(JOB_POWER_OFF, NULL);
	push_job(JOB_QUIT, NULL);
	pthread_join(bs.thread, NULL);
	app_close();
	aap_end(); /* app_close let the link go */
	if (bs.hfp_timer >= 0) {
		loop_remove(bs.loop, bs.hfp_timer);
		close(bs.hfp_timer);
		bs.hfp_timer = -1;
	}
	loop_remove(bs.loop, msgq_fd(bs.reqs));
	msgq_destroy(bs.jobs);
	msgq_destroy(bs.reqs);
	pthread_cond_destroy(&bs.cv);
	bs.jobs = bs.reqs = NULL;
	bs.running = false;
	bs.scan_wanted = bs.quiet = bs.receiver = false;
	bs.player.registered = false;
	bs.req_seq = bs.req_done = 0;
	bs.ncancels = 0;
	bs.forget_after[0] = '\0';
}

const bts_ops_t bts_real = {
	.start = real_start,
	.power = real_power,
	.resume = real_resume,
	.scan = real_scan,
	.pair = real_pair,
	.connect = real_connect,
	.disconnect = real_disconnect,
	.forget = real_forget,
	.rename = real_rename,
	.select_codec = real_select_codec,
	.devices = real_devices,
	.set_volume = real_set_volume,
	.player_update = real_player_update,
	.receiver = real_receiver,
	.sink_volume = real_sink_volume,
	.sink_control = real_sink_control,
	.stop = real_stop,
	.script = NULL,
};
