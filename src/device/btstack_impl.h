#ifndef R1_DEVICE_BTSTACK_IMPL_H
#define R1_DEVICE_BTSTACK_IMPL_H

#include "src/device/btstack.h"
#include <dbus/dbus.h>

/* The sender's cached track fields. Track updates replace only fields present in the a{sv};
 * explicitly empty strings clear them. True when a displayed field changes. */
typedef struct {
	char title[128], artist[128];
} bts_track_t;
bool bts_track_update(bts_track_t *track, DBusMessageIter *props);

/* Appends our AVRCP player's properties (an a{sv}, as bts_real.player_update last left them). */
void bts_player_append(DBusMessageIter *it);

/* Inside btstack: the real stack and the fake behind btstack.h's calls. */
typedef struct {
	bool (*start)(loop_t *loop);
	void (*power)(bool on);
	void (*resume)(void);
	void (*scan)(bool on);
	void (*pair)(const char *addr);
	void (*connect)(const char *addr);
	void (*disconnect)(const char *addr);
	void (*forget)(const char *addr);
	void (*rename)(const char *addr, const char *name);
	void (*select_codec)(const char *addr, const char *codec);
	size_t (*devices)(bt_device_t *out, size_t cap);
	void (*set_volume)(int step);
	void (*player_update)(const char *title, const char *artist, const char *album, uint64_t len_ms, bool playing);
	void (*receiver)(bool on);
	void (*sink_volume)(int raw);
	void (*sink_control)(bt_player_cmd_t c);
	void (*stop)(void);
	bool (*script)(const char *line); /* NULL: not scriptable */
} bts_ops_t;

extern const bts_ops_t bts_real;
#ifndef R1_TARGET
extern const bts_ops_t bts_fake;
#endif

/* btstack_set_volume_for's answer for addr, -1 when none is given. */
int bts_volume_for(const char *addr, int reported);

/* Queues an event for btstack_poll_event, from any thread. BT_EV_DEVICES is
 * queued once until it is read. */
void bts_post(const bt_event_t *ev);
/* Shorthands: an event of type for addr (NULL: none), with ok and error. */
void bts_post_simple(bt_event_type_t type, const char *addr, bool ok, const char *error);

/* Spec 5: Pair waits for a device not seen in the last BTS_SEEN_MS. Seen:
 * bluez has it with an RSSI (it drops RSSI when discovery stops), or its
 * RSSI last changed within BTS_SEEN_MS of now (ms, CLOCK_MONOTONIC; seen_ms
 * 0: never). */
#define BTS_SEEN_MS 20000
bool bts_seen_recently(bool known, int rssi, int64_t seen_ms, int64_t now);

/* btstack_sink_volume's writes whose echo has not come back yet, oldest
 * first (both stacks keep them alike). */
#define BTS_ECHOES 8
typedef struct {
	int raw[BTS_ECHOES];
	int n;
} bts_echo_t;
/* A write of raw: its echo awaited (the oldest forgotten when full). */
void bts_echo_wrote(bts_echo_t *e, int raw);
/* A Volume came: true when it is the echo of one of our writes, which is
 * forgotten with the writes before it (their echoes were lost). */
bool bts_echo_take(bts_echo_t *e, int raw);

/* Tests: replaces the check for a crash's receiver bluealsa at start (NULL:
 * the real one, on the R1 only). */
extern bool (*bts_leftover_check)(void);

/* btstack_receiver_ldac's choice, for the receiver's command line. */
bool bts_receiver_ldac(void);

/* BlueZ 5.54's cached endpoints break connects: a newer BlueZ's form (left in
 * /usr/data by another player) is freed twice and aborts, and 5.54's own goes
 * stale when headphones change the codecs they offer (it asks for the cached
 * LastUsed SEP and never gets audio). Drops the [Endpoints] section from every
 * root/<adapter>/cache/<device> holding one (bluez asks the device again);
 * returns how many files changed. Called before bluetoothd starts. */
int bts_scrub_endpoints(const char *root);

/* A device's battery as bt_device_t.battery gives it (percent, -1 unknown):
 * Apple's protocol (aap.h) when it reports, else bluez's Battery1 (LE only),
 * else what the device sent over HFP. */
int bts_battery(int bluez, int hfp, int aap);
/* bluealsa's RFCOMM1.Battery (a byte, 255 until the device sends one) as a
 * percent, -1 unknown. */
int bts_hfp_level(unsigned v);
/* An AT command (no "\r") from headphones over HFP, as bluealsa hands it to
 * RFCOMM1.Open's fd: it hands on every command and answers only its own. The
 * answer koto owes ("\r\nOK\r\n", "\r\nERROR\r\n" as bluealsa gives
 * with no handler), or NULL when bluealsa answers. AT+BIEV=2,<n> (an HF
 * indicator: the battery, 0-100) sets *battery. */
const char *bts_at_answer(const char *cmd, int *battery);
/* 5c's bluealsa command line (NULL-ended). */
extern const char *const bts_source_argv[];

/* "AA:BB:CC:DD:EE:FF" (either case). */
bool bts_addr_valid(const char *addr);

#endif
