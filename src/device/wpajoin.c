#include "src/device/wpajoin.h"

void wj_init(wpajoin_t *j) {
	j->phase = WJ_IDLE;
	j->id = -1;
	j->added = false;
	j->deadline_ms = 0;
}

/* Ends the wait: a network we added is removed, the others re-enabled. */
static unsigned finish(wpajoin_t *j, unsigned done) {
	unsigned acts = WJ_ACT_ENABLE_ALL | done;
	if (j->added && done != WJ_DONE_OK)
		acts |= WJ_ACT_REMOVE;
	if (j->added && done == WJ_DONE_OK)
		acts |= WJ_ACT_SAVE; /* kept only once it connected */
	j->phase = WJ_IDLE;
	return acts;
}

unsigned wj_feed(wpajoin_t *j, wj_event_t ev, int id, bool added, uint64_t now_ms) {
	if (ev == WJ_EV_START) {
		j->phase = WJ_WAITING;
		j->id = id;
		j->added = added;
		j->deadline_ms = now_ms + WJ_TIMEOUT_MS;
		return 0;
	}
	if (j->phase != WJ_WAITING)
		return 0;
	switch (ev) {
	case WJ_EV_ADDRESSED:
		return finish(j, WJ_DONE_OK);
	case WJ_EV_WRONG_KEY:
		return id == j->id ? finish(j, WJ_DONE_WRONG_KEY) : 0;
	case WJ_EV_TICK:
		return now_ms >= j->deadline_ms ? finish(j, WJ_DONE_TIMEOUT) : 0;
	case WJ_EV_CANCEL:
		return finish(j, WJ_DONE_CANCELLED);
	default: /* CONNECTED: the address is what completes it */
		return 0;
	}
}
