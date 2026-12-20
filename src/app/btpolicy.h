#ifndef R1_APP_BTPOLICY_H
#define R1_APP_BTPOLICY_H

#include <stdbool.h>
#include <stdint.h>

/* The Bluetooth reconnect and switching rules (spec 5 and 6): when to try the
 * remembered device (after Bluetooth on, once the self grace is over; after a wake, at once; only then: a device
 * that leaves by itself is held, as the person's disconnect is, so a phone can have it), how long the audio stream may blink before it counts as
 * gone, and when output moves between Bluetooth and the DAC or playback
 * pauses. Pure: no I/O and no clock of its own. Times are CLOCK_MONOTONIC ms,
 * carried by each event; events come in time order. The caller feeds events,
 * carries out the BTP_ACT_* bits returned, and sends BTP_EV_TICK at
 * btp_next_deadline(). */

typedef enum { BTP_OFF, BTP_ON, BTP_CONNECTING, BTP_CONNECTED } btp_link_t;

typedef enum {
	BTP_EV_ON,             /* Bluetooth came up */
	BTP_EV_OFF,            /* Bluetooth is going down */
	BTP_EV_WAKE,           /* woke from suspend: bring-up has run again */
	BTP_EV_PCM_UP,         /* the device's bluealsa PCM appeared */
	BTP_EV_PCM_DOWN,       /* it went (it blinks at track changes) */
	BTP_EV_DISCONNECTED,   /* bluez says the device disconnected: it left (a phone took it, put away): held */
	BTP_EV_STANDBY_DROP,   /* the R1's standby took the link down (a wake's teardown): not held */
	BTP_EV_CONNECT_OK,
	BTP_EV_CONNECT_FAILED,
	BTP_EV_USER_CONNECT,   /* the person chose a device to connect */
	BTP_EV_USER_DISCONNECT, /* the person disconnected the device that has the audio */
	BTP_EV_HOLD,           /* the person disconnected bt.last: held (below), also while off */
	BTP_EV_FORGET,         /* bt.last was cleared */
	BTP_EV_TICK            /* the deadline was reached */
} btp_event_t;

#define BTP_ACT_CONNECT_LAST  1u  /* try bt.last now */
#define BTP_ACT_SWITCH_TO_BT  2u
#define BTP_ACT_SWITCH_TO_DAC 4u
#define BTP_ACT_PAUSE         8u

#define BTP_SELF_GRACE_MS 8000     /* the device may come back by itself first */
#define BTP_RETRY_MS 30000         /* between tries (from the last failure) */
#define BTP_WINDOW_MS (10 * 60000) /* a reconnect window lasts this long */
#define BTP_PCM_GRACE_MS 3000      /* the PCM may be gone this long without counting */

typedef struct {
	btp_link_t link;
	uint64_t window_end_ms, next_try_ms;
	uint64_t pcm_down_at_ms;  /* nonzero while audio is up but the PCM blinks */
	bool have_last, audio, window;
	bool user_pending;        /* the person's connect is in flight: the old device leaving is no drop */
	/* bt.last is held: the person disconnected it, or it left by itself (not the standby's drop), so neither
	 * Bluetooth on nor a wake tries it, until a device connects again (the person's connect, or one that comes by
	 * itself). The glue saves it (bt.held). */
	bool held;
} btpolicy_t;

/* The glue's contract:
 * - BTP_ACT_SWITCH_TO_DAC is idempotent: it may come when output is on the DAC.
 * - The glue never Connects on top of a link bluez still shows Connected.
 * - Every BTP_ACT_CONNECT_LAST is answered by BTP_EV_CONNECT_OK or
 *   BTP_EV_CONNECT_FAILED; so is every BTP_EV_USER_CONNECT.
 * - A BTP_EV_USER_CONNECT while another device plays: the old device leaving
 *   then pauses and returns output to the DAC. */

/* Bluetooth off; have_last: bt.last holds a device; held: the person let it go (bt.held). */
void btp_init(btpolicy_t *p, bool have_last, bool held);
/* One event; returns the BTP_ACT_* bits to carry out. playing: the engine is
 * playing right now. */
unsigned btp_feed(btpolicy_t *p, btp_event_t ev, uint64_t now_ms, bool playing);
/* When to send BTP_EV_TICK: the soonest of the next try, the end of the window
 * and the end of the PCM's grace. 0 for never. */
uint64_t btp_next_deadline(const btpolicy_t *p);

#endif
