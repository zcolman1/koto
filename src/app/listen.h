#ifndef R1_APP_LISTEN_H
#define R1_APP_LISTEN_H

#include "src/library/userdata.h"

#include <stdbool.h>
#include <stdint.h>

/* Real playing time, counted on the monotonic clock the caller supplies:
 * the stretches while playing, not the position moved. Pure; the caller
 * flushes pending_ms to user.db (userdata_listen_add) under its kind: take
 * before the kind changes, as pending holds one kind. */
typedef struct {
	bool playing;
	listen_kind_t kind;         /* of the running stretch */
	listen_kind_t pending_kind; /* of the pending time: the first stretch credited to it */
	uint64_t since_ms;  /* when the running stretch (or the last take) began */
	uint64_t pending_ms; /* counted, not yet taken */
} listen_t;

/* The state at mono_ms: the stretch so far is credited under the old kind
 * (0 if the clock went back) when it was playing, then the new state is taken. */
void listen_state(listen_t *l, bool playing, listen_kind_t kind, uint64_t mono_ms);

/* Pending plus the running stretch has reached a minute. */
bool listen_due(const listen_t *l, uint64_t mono_ms);

/* Credits the running stretch and returns all pending with its kind; pending
 * is 0 after. */
uint64_t listen_take(listen_t *l, uint64_t mono_ms, listen_kind_t *kind);

/* Local dates as YYYY-MM-DD: the day of t, and the Monday and the 1st that
 * start the week and the month of now. */
void listen_day(int64_t t, char out[11]);
void listen_tomorrow(int64_t t, char out[11]);
void listen_week_start(int64_t now, char out[11]);
void listen_month_start(int64_t now, char out[11]);

#endif
