#ifndef R1_DEVICE_KEYS_H
#define R1_DEVICE_KEYS_H

#include <stdbool.h>
#include <stdint.h>

#include "src/core/loop.h"

typedef enum {
	KEY_ACT_NONE,
	KEY_ACT_VOL_UP,
	KEY_ACT_VOL_DOWN,
	KEY_ACT_PLAYPAUSE,
	KEY_ACT_NEXT,
	KEY_ACT_PREV,
	KEY_ACT_POWER,
	KEY_ACT_COUNT /* not an action: the number of them, after the last */
} key_action_t;

typedef enum { KEY_SRC_BUTTONS, KEY_SRC_REMOTE } key_src_t;
typedef struct {
	key_action_t action;
	bool pressed;
	key_src_t src;
	uint64_t ms; /* CLOCK_MONOTONIC, taken at the read */
	uint64_t at; /* CLOCK_MONOTONIC, when the key moved: earlier than ms when the UI thread was busy */
} key_event_t;

/* The in-line remote's node name contains "earpods" ("earpods_adc"); anything
 * else, including NULL and "", is the side buttons. */
key_src_t keys_source_for(const char *device_name);

/* Linux input key code to action; KEY_ACT_NONE for anything unmapped. */
key_action_t keys_map(uint16_t code);

/* Opens the input nodes (/dev/input/event0, event2 and event3, or the colon-separated
 * list in $R1_KEYS) read-only and non-blocking and registers them with l. When
 * a node is readable, every pending event is read and on_key is called for
 * each EV_KEY event that maps to an action: pressed is true on a press and
 * false on a release; src says whether the node is the remote (by its
 * EVIOCGNAME), ms is CLOCK_MONOTONIC at the read, and at is the kernel's time of the event (ms where it gives none). Autorepeat events (value 2) are ignored, so a held key
 * gives one press and one release. A node that cannot be opened is skipped
 * with a log line; returns true if at least one opened. A node that later
 * reports EOF or a read error (unplugged) is dropped from the loop, after a
 * release event for each of its keys still pressed, so a held key never stays held. The nodes
 * stay open until the process exits; call this once. */
bool keys_open(loop_t *l, void (*on_key)(const key_event_t *k, void *ud), void *ud);

/* Reads what the open nodes hold now, as when they are readable: before a timer decides what a key still down, or
 * let go, comes to. */
void keys_read_pending(void);

/* An event's time in ms (at above): its own, unless it has none or it is later than now. */
uint64_t keys_event_ms(int64_t sec, int64_t usec, uint64_t now);

#endif
