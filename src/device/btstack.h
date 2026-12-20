#ifndef R1_DEVICE_BTSTACK_H
#define R1_DEVICE_BTSTACK_H

#include "src/core/loop.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The Bluetooth stack (spec 3-5, 7): bring-up and teardown, the pairing agent,
 * the devices (scan, pair, connect, forget), bluealsa's PCM and its volume,
 * and the AVRCP player registered with BlueZ. Blocking work runs on one worker
 * thread; signals, the agent and the player are served on the app's loop.
 * Results come back as events through btstack_event_fd. All calls are on the
 * app thread.
 *
 * R1_BT_FAKE=1 (host builds) selects a fake with the same calls, scripted by
 * btstack_fake_script. */

#define BT_CODECS_MAX 6 /* SBC, AAC, aptX, aptX HD, LDAC and one more */

typedef struct {
	char addr[18], name[64]; /* name "" when the device has none */
	bool paired, connected;
	bool audio; /* its bluealsa PCM exists: connected for audio */
	bool sender; /* a phone or computer: Class major 0x01 (Computer) or 0x02 (Phone), Audio Source offered without Audio
				  * Sink, or a sink PCM was seen from it */
	int rssi;	/* dBm; 0 when unknown (not seen by the scan) */
	int battery; /* percent; -1 when unknown. AirPods: the lower earbud; else what bluez or the device's HFP reports */
	/* AirPods and Beats (Apple's protocol, aap.h) only: each part in percent, -1 unknown (a bud in the
	 * shut case, or the case away), and whether it charges. */
	int bat_left, bat_right, bat_case;
	bool chg_left, chg_right, chg_case;
	/* While its PCM is up: the codecs both ends offer (bluealsa's GetCodecs), as bluealsa names them ("SBC", "AAC",
	 * "LDAC"); 0 before the answer comes. */
	char codecs[BT_CODECS_MAX][8];
	int ncodecs;
} bt_device_t;

typedef enum {
	BT_EV_POWERED,		/* ok: the stack is up; !ok: it is down after btstack_power(false) */
	BT_EV_POWER_FAILED, /* bring-up failed, error says where, and what came up was taken
						 * down; or, once, a daemon stopped while on ("bluetoothd stopped",
						 * "bluealsa stopped", "dbus-daemon stopped"): the stack is down */
	BT_EV_DEVICES,		/* the list changed: read btstack_devices */
	BT_EV_PCM_UP,		/* addr's PCM appeared: sink_rate, codec ("SBC", "AAC"), volume */
	BT_EV_PCM_DOWN,		/* it went (no grace: it blinks at track changes) */
	BT_EV_DISCONNECTED, /* bluez says addr disconnected */
	BT_EV_CONNECT_DONE, /* ok: connected for audio; else error */
	BT_EV_PAIR_DONE,	/* ok: paired and trusted, a CONNECT_DONE follows; !ok ends the pairing */
	BT_EV_VOLUME,		/* the device changed its volume: volume is the new step */
	BT_EV_PLAYER_CMD,	/* a button on the device: cmd */
	BT_EV_RECEIVER,		/* btstack_receiver's end: ok, or !ok with error ("bluealsa didn't start"...; everything put back) */
	BT_EV_SINK_UP,		/* a sender's sink PCM appeared: addr, sink_rate, codec ("SBC", "AAC", "LDAC"), raw (-1 unknown) */
	BT_EV_SINK_DOWN,	/* it went: addr */
	BT_EV_SINK_VOLUME,	/* the sender changed Volume: addr, raw 0-127 (never the echo of btstack_sink_volume) */
	BT_EV_SINK_PLAYER	/* the sender's player: addr, title, artist, playing, has_player */
} bt_event_type_t;

typedef enum { BT_CMD_PLAYPAUSE, BT_CMD_PLAY, BT_CMD_PAUSE, BT_CMD_STOP, BT_CMD_NEXT, BT_CMD_PREV } bt_player_cmd_t;

typedef struct {
	bt_event_type_t type;
	bool ok;
	char addr[18];
	uint32_t sink_rate;
	char codec[8];
	int volume; /* a step, 0-100 */
	bt_player_cmd_t cmd;
	char error[96];
	int raw; /* a sink PCM's Volume, 0-127 */
	char title[128], artist[128];
	bool playing, has_player;
	bool status_reported; /* SINK_PLAYER includes a fresh Status, not just cached metadata */
} bt_event_t;

/* Creates the worker; no radio yet. False when it cannot. */
bool btstack_start(loop_t *loop);
/* Async: BT_EV_POWERED or BT_EV_POWER_FAILED. On while on just reports
 * POWERED again. The caller moves output off Bluetooth before turning it off. */
void btstack_power(bool on);
/* After a suspend with Bluetooth on (the chip lost its state): down and up
 * again, then BT_EV_POWERED or BT_EV_POWER_FAILED. Nothing while off. */
void btstack_resume(void);
/* Discovery and Discoverable while "Pair new device" is open. Discovery stops
 * only once a pairing in progress is over. */
void btstack_scan(bool on);
/* Pair, trust, connect: BT_EV_PAIR_DONE, then (if ok) BT_EV_CONNECT_DONE. */
void btstack_pair(const char *addr);
/* Spec 5: one audio device at a time, never Connect on a link already up,
 * Connect (10 s) with one retry, then the PCM (6 s, else ConnectProfile and
 * 6 s more). Always ends in BT_EV_CONNECT_DONE. A Connect left unanswered
 * keeps the device busy (disconnects and forgets of it wait, and so does the
 * next job) for up to 15 s more, until bluez settles. */
void btstack_connect(const char *addr);
/* Also ends a pair or connect to addr in progress, and those still queued. */
void btstack_disconnect(const char *addr);
/* RemoveDevice: the pairing goes. Only while on. Ends addr's jobs as above;
 * while the worker's Pair or Connect holds addr it is sent after that. */
void btstack_forget(const char *addr);
/* bluealsa's SelectCodec on addr's PCM: the link goes down and comes up with the codec (BT_EV_PCM_DOWN, then
 * BT_EV_PCM_UP). Nothing when addr has no PCM or does not offer it (the real stack logs bluealsa's refusal). */
void btstack_select_codec(const char *addr, const char *codec);
/* Device1.Alias: the name the list shows from then on; "" gives the device's own name back. Only while on. */
void btstack_rename(const char *addr, const char *name);
/* The latest list: connected first, then paired, then the others (audio
 * devices first), each in the order they were found. Returns how many. */
size_t btstack_devices(bt_device_t *out, size_t cap);
/* PCM1.Volume (AVRCP absolute volume), step 0-100. Remembered: each PCM that
 * appears is set to the latest step (the device's own level is not adopted),
 * unless btstack_set_volume_for gives it one. */
void btstack_set_volume(int step);
/* Each device's own level: asked as a device's PCM appears, with the level the device reported (a step, -1 unknown).
 * fn gives the step that PCM is set to (it becomes the latest step), or -1 for the latest step. Called on the app
 * thread; NULL (the start's) asks nothing. */
void btstack_set_volume_for(int (*fn)(const char *addr, int reported));
/* The device whose PCM btstack_set_volume writes (each device keeps its own level); NULL or "": none (the latest
 * step is still kept). */
void btstack_set_volume_device(const char *addr);
/* The registered player's metadata and state; sent to the device when they
 * change. NULL strings count as "". */
void btstack_player_update(const char *title, const char *artist, const char *album, uint64_t len_ms, bool playing);
/* Step 5e. On (a worker job after the stack is up): the connected audio devices disconnected, bluealsa
 * restarted with the receiver's command line, the adapter as Global Constraints say; off: Discoverable false,
 * the sender disconnected, bluealsa back to 5c's command line. Both end in BT_EV_RECEIVER. While on, the
 * adapter is Discoverable while no sender is connected, one sender at a time is let in, and a device that
 * pairs is set Trusted. */
void btstack_receiver(bool on);
/* The codecs the next btstack_receiver(true) offers senders: SBC and AAC, and LDAC too when ldac
 * (the Bluetooth DAC page's LDAC switch, btdac.ldac; the user: AAC/SBC by default). */
void btstack_receiver_ldac(bool ldac);
void btstack_sink_volume(int raw);			  /* the connected sender's sink PCM Volume (0-127, both channels) */
void btstack_sink_control(bt_player_cmd_t c); /* playback commands to the sender's MediaPlayer1 */
/* Readable while events wait. */
int btstack_event_fd(void);
bool btstack_poll_event(bt_event_t *ev);
/* Powers off and joins the worker. */
void btstack_stop(void);

/* AVRCP absolute volume (0-127) for a step (0-100), and back. */
int btstack_volume_raw(int step);
int btstack_volume_step(int raw);
/* Pure, for the leftover check: cmdline as /proc/<pid>/cmdline (NUL-separated, len bytes) has "a2dp-sink". */
bool bts_cmdline_receiver(const char *cmdline, size_t len);
/* Pure: the receiver's bluealsa command line into out (NULL-terminated, at most BTS_RECEIVER_ARGV
 * entries): both profiles, and aptX, aptX-HD and UAT turned off, LDAC too unless ldac. */
#define BTS_RECEIVER_ARGV 13
void bts_receiver_argv(bool ldac, const char *out[BTS_RECEIVER_ARGV]);

/* The fake's script (R1_BT_FAKE=1), one command of the verify script's
 * "bt-fake ...": "device <addr> <name> [paired] [sender]" (sender: a phone or computer
 * by its class), "pcm <addr> up|down [rate codec]", "battery <addr> <percent>" (-1 unknown), "parts <addr>
 * <left> <right> <case> [charging parts, of l r c]" (AirPods' parts, -1 unknown), "codecs <addr> <codec>..." (what
 * the device offers once its PCM is up; SBC and AAC unless given), "disconnect <addr>", "volume <step> [addr]" (addr: that device's own report), "cmd <playpause|play|pause|
 * stop|next|prev>", "fail-power" (the next power-on fails), "slow-disconnect"
 * (the next btstack_disconnect takes only the audio; "disconnect <addr>" then
 * takes the link, the real stack's order), "slow-connect" (the next connect brings the PCM up but answers only at
 * "connect-done", as bluez still opening the stream), "daemon-lost
 * [bluealsa]" (bluetoothd, or bluealsa, stops while on). False when the line
 * is not understood or the fake is not running. The fake's devices start at
 * step 100 (the AirPods' 127 at connect) until btstack_set_volume or a
 * "volume" gives a step.
 *
 * The receiver (step 5e), each for a device given by "device" first and only
 * while the receiver is on: "sink <addr> up [rate codec]" (a sender connects
 * for audio; a second one while one is up is disconnected), "sink <addr>
 * down", "sink-volume <addr> <raw>" (0-127; the echo of btstack_sink_volume
 * gives no event), "sink-track <addr> <title>|<artist>", "sink-status <addr>
 * playing|paused", and "fail-receiver" (the next btstack_receiver(true)
 * fails). The fake prints what the mode sends: "btstack-fake: receiver
 * on|off", "btstack-fake: sink volume <raw>", "btstack-fake: sink control
 * playpause|next|prev", "btstack-fake: disconnect <addr>". */
bool btstack_fake_script(const char *line);

#endif
