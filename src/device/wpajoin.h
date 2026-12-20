#ifndef R1_DEVICE_WPAJOIN_H
#define R1_DEVICE_WPAJOIN_H

#include <stdbool.h>
#include <stdint.h>

/* The join sequence of spec 4.5 as a state machine: waits for the network to
 * connect and be addressed, to be refused (wrong key), to time out or be
 * cancelled, and says what to do about each. Pure: no I/O and no clock of its
 * own; each event carries the time (CLOCK_MONOTONIC ms). The caller sends the
 * commands the WJ_ACT_* bits name and reports the WJ_DONE_* outcome. */

typedef enum { WJ_IDLE, WJ_WAITING } wj_phase_t;
typedef struct {
	wj_phase_t phase;
	int id;
	bool added;
	uint64_t deadline_ms;
} wpajoin_t;

typedef enum {
	WJ_EV_START,     /* the join began */
	WJ_EV_CONNECTED, /* CTRL-EVENT-CONNECTED for id */
	WJ_EV_ADDRESSED, /* the interface got its address */
	WJ_EV_WRONG_KEY, /* SSID-TEMP-DISABLED reason=WRONG_KEY for id */
	WJ_EV_TICK,      /* time passed: check the deadline */
	WJ_EV_CANCEL     /* the person backed out */
} wj_event_t;

enum {
	WJ_ACT_ENABLE_ALL = 1, /* ENABLE_NETWORK all */
	WJ_ACT_REMOVE = 2,     /* REMOVE_NETWORK the new network */
	WJ_ACT_SAVE = 4,       /* raise its priority above all, SAVE_CONFIG */
	WJ_DONE_OK = 8,
	WJ_DONE_WRONG_KEY = 16,
	WJ_DONE_TIMEOUT = 32,
	WJ_DONE_CANCELLED = 64
};

#define WJ_TIMEOUT_MS 20000

/* Resets to idle. */
void wj_init(wpajoin_t *j);
/* Feeds one event and returns the WJ_ACT_*|WJ_DONE_* bits to carry out (0 for none). START: id is the network joined, added is true when ADD_NETWORK made it (new, unsaved). Idle ignores everything but START. */
unsigned wj_feed(wpajoin_t *j, wj_event_t ev, int id, bool added, uint64_t now_ms);

#endif
