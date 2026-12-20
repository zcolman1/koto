#include "src/app/btpolicy.h"
#include "tests/unit/test.h"

/* A fake clock: every event carries its own time. */

static unsigned feed(btpolicy_t *p, btp_event_t ev, uint64_t now, bool playing) {
	return btp_feed(p, ev, now, playing);
}

/* On at 0 with a known device, connected for audio at 1000. */
static void connected(btpolicy_t *p) {
	btp_init(p, true, false);
	CHECK(feed(p, BTP_EV_ON, 0, false) == 0);
	CHECK(feed(p, BTP_EV_CONNECT_OK, 900, false) == 0);
	CHECK(feed(p, BTP_EV_PCM_UP, 1000, false) == BTP_ACT_SWITCH_TO_BT);
}

static void test_btp_reconnect_window(void) {
	btpolicy_t p;
	btp_init(&p, true, false);
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(feed(&p, BTP_EV_ON, 0, false) == 0);
	CHECK(btp_next_deadline(&p) == BTP_SELF_GRACE_MS);
	CHECK(feed(&p, BTP_EV_TICK, 7999, false) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 8000, false) == BTP_ACT_CONNECT_LAST);
	/* A try in flight is not repeated. */
	CHECK(feed(&p, BTP_EV_TICK, 8500, false) == 0);
	CHECK(feed(&p, BTP_EV_CONNECT_FAILED, 9000, false) == 0);
	CHECK(btp_next_deadline(&p) == 39000);
	CHECK(feed(&p, BTP_EV_TICK, 38999, false) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 39000, false) == BTP_ACT_CONNECT_LAST);
	/* Every 30 s from each failure until the window ends. */
	uint64_t t = 39000;
	int tries = 1;
	for (;;) {
		CHECK(feed(&p, BTP_EV_CONNECT_FAILED, t + 1000, false) == 0);
		uint64_t d = btp_next_deadline(&p);
		CHECK(d != 0);
		if (d >= BTP_WINDOW_MS) {
			CHECK(d == BTP_WINDOW_MS);
			break;
		}
		CHECK(d == t + 31000);
		CHECK(feed(&p, BTP_EV_TICK, d, false) == BTP_ACT_CONNECT_LAST);
		t = d;
		tries++;
	}
	CHECK(tries > 10);
	for (uint64_t n = BTP_WINDOW_MS - 500; n <= BTP_WINDOW_MS + 90000; n += 500)
		CHECK(feed(&p, BTP_EV_TICK, n, false) == 0);
	CHECK(btp_next_deadline(&p) == 0);
}

static void test_btp_no_last_device(void) {
	btpolicy_t p;
	btp_init(&p, false, false);
	CHECK(feed(&p, BTP_EV_ON, 0, false) == 0);
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 8000, false) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 40000, false) == 0);
}

static void test_btp_wake_opens_window(void) {
	btpolicy_t p;
	connected(&p);
	/* The R1 dropped the link itself: bt.last is tried at once, not after the self grace. */
	CHECK(feed(&p, BTP_EV_WAKE, 100000, false) == (BTP_ACT_SWITCH_TO_DAC | BTP_ACT_CONNECT_LAST));
	CHECK(p.link == BTP_CONNECTING);
	CHECK(btp_next_deadline(&p) == 100000 + BTP_WINDOW_MS); /* a try in flight: only the window's end */
	CHECK(feed(&p, BTP_EV_TICK, 108000, false) == 0);
	/* A failure: the next try after the retry time, within the window. */
	CHECK(feed(&p, BTP_EV_CONNECT_FAILED, 110000, false) == 0);
	CHECK(btp_next_deadline(&p) == 110000 + BTP_RETRY_MS);
	CHECK(feed(&p, BTP_EV_TICK, 110000 + BTP_RETRY_MS, false) == BTP_ACT_CONNECT_LAST);
	/* Asleep with nothing connected (headphones put away): the wake tries too. */
	btp_init(&p, true, false);
	CHECK(feed(&p, BTP_EV_ON, 0, false) == 0);
	CHECK(feed(&p, BTP_EV_WAKE, 900000, false) == BTP_ACT_CONNECT_LAST);
	/* A wake while off does nothing. */
	btp_init(&p, true, false);
	CHECK(feed(&p, BTP_EV_WAKE, 5000, false) == 0);
	CHECK(btp_next_deadline(&p) == 0);
}

static void test_btp_self_reconnect(void) {
	btpolicy_t p;
	btp_init(&p, true, false);
	CHECK(feed(&p, BTP_EV_ON, 0, false) == 0);
	CHECK(feed(&p, BTP_EV_PCM_UP, 3000, false) == BTP_ACT_SWITCH_TO_BT);
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 8000, false) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 39000, false) == 0);
	/* A second PCM_UP is not a second switch. */
	CHECK(feed(&p, BTP_EV_PCM_UP, 40000, false) == 0);
}

static void test_btp_blink(void) {
	btpolicy_t p;
	connected(&p);
	/* Gone for 800 ms: nothing happens. */
	CHECK(feed(&p, BTP_EV_PCM_DOWN, 10000, true) == 0);
	CHECK(btp_next_deadline(&p) == 13000);
	CHECK(feed(&p, BTP_EV_PCM_UP, 10800, true) == 0);
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 13000, true) == 0);
	/* Gone for good: after 3 s, pause and the DAC, and nothing reconnects it. */
	CHECK(feed(&p, BTP_EV_PCM_DOWN, 20000, true) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 22999, true) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 23000, true) == (BTP_ACT_PAUSE | BTP_ACT_SWITCH_TO_DAC));
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 31000, false) == 0);
	/* Paused already: only the switch. */
	connected(&p);
	CHECK(feed(&p, BTP_EV_PCM_DOWN, 20000, false) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 23000, false) == BTP_ACT_SWITCH_TO_DAC);
}

static void test_btp_disconnected_now(void) {
	btpolicy_t p;
	connected(&p);
	CHECK(feed(&p, BTP_EV_DISCONNECTED, 5000, true) == (BTP_ACT_PAUSE | BTP_ACT_SWITCH_TO_DAC));
	CHECK(btp_next_deadline(&p) == 0); /* no reconnect: a phone may have it now */
	CHECK(feed(&p, BTP_EV_TICK, 13000, false) == 0);
	/* The PCM's own blink after it changes nothing. */
	CHECK(feed(&p, BTP_EV_PCM_DOWN, 5100, true) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 8200, true) == 0);
	connected(&p);
	CHECK(feed(&p, BTP_EV_DISCONNECTED, 5000, false) == BTP_ACT_SWITCH_TO_DAC);
	/* Disconnected during a blink: at once, and the grace is dropped. */
	connected(&p);
	CHECK(feed(&p, BTP_EV_PCM_DOWN, 4000, true) == 0);
	CHECK(feed(&p, BTP_EV_DISCONNECTED, 4500, true) == (BTP_ACT_PAUSE | BTP_ACT_SWITCH_TO_DAC));
	CHECK(feed(&p, BTP_EV_TICK, 7000, true) == 0);
}

/* A device that leaves by itself (a phone took it) is held, as the person's disconnect is: the wake and Bluetooth on
 * don't take it back. The standby's own drop is not: the wake tries it. */
static void test_btp_left_is_held(void) {
	btpolicy_t p;
	connected(&p);
	CHECK(feed(&p, BTP_EV_DISCONNECTED, 5000, false) == BTP_ACT_SWITCH_TO_DAC);
	CHECK(p.held);
	CHECK(feed(&p, BTP_EV_WAKE, 900000, false) == 0);
	CHECK(feed(&p, BTP_EV_ON, 950000, false) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 960000, false) == 0);
	/* Its audio gone for good with the link still up: held too. */
	connected(&p);
	CHECK(feed(&p, BTP_EV_PCM_DOWN, 20000, false) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 23000, false) == BTP_ACT_SWITCH_TO_DAC);
	CHECK(p.held);
	/* The standby's drop, then the wake: tried at once. */
	connected(&p);
	CHECK(feed(&p, BTP_EV_STANDBY_DROP, 5000, false) == BTP_ACT_SWITCH_TO_DAC);
	CHECK(!p.held);
	CHECK(feed(&p, BTP_EV_WAKE, 5100, false) == BTP_ACT_CONNECT_LAST);
	/* The old device leaving for the person's connect is not held. */
	connected(&p);
	CHECK(feed(&p, BTP_EV_USER_CONNECT, 5000, true) == 0);
	CHECK(feed(&p, BTP_EV_DISCONNECTED, 5100, true) == (BTP_ACT_PAUSE | BTP_ACT_SWITCH_TO_DAC));
	CHECK(!p.held);
}

static void test_btp_user_connect(void) {
	btpolicy_t p;
	btp_init(&p, true, false);
	CHECK(feed(&p, BTP_EV_ON, 0, false) == 0);
	CHECK(feed(&p, BTP_EV_USER_CONNECT, 2000, false) == 0);
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 8000, false) == 0);
	/* Even when that connect fails, the window stays closed. */
	CHECK(feed(&p, BTP_EV_CONNECT_FAILED, 9000, false) == 0);
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 39000, false) == 0);
}

static void test_btp_user_connect_while_playing(void) {
	btpolicy_t p;
	connected(&p);
	CHECK(feed(&p, BTP_EV_USER_CONNECT, 5000, true) == 0);
	CHECK(feed(&p, BTP_EV_DISCONNECTED, 5100, true) == (BTP_ACT_PAUSE | BTP_ACT_SWITCH_TO_DAC));
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 13100, false) == 0);
	/* The new device arrives: the usual switch; a later drop is not reconnected. */
	CHECK(feed(&p, BTP_EV_CONNECT_OK, 7000, false) == 0);
	CHECK(feed(&p, BTP_EV_PCM_UP, 7100, false) == BTP_ACT_SWITCH_TO_BT);
	CHECK(feed(&p, BTP_EV_DISCONNECTED, 50000, false) == BTP_ACT_SWITCH_TO_DAC);
	CHECK(btp_next_deadline(&p) == 0);
	/* The old PCM's grace running out does not open a window either. */
	connected(&p);
	CHECK(feed(&p, BTP_EV_USER_CONNECT, 5000, true) == 0);
	CHECK(feed(&p, BTP_EV_PCM_DOWN, 5050, true) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 8050, true) == (BTP_ACT_PAUSE | BTP_ACT_SWITCH_TO_DAC));
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(feed(&p, BTP_EV_CONNECT_FAILED, 9000, false) == 0);
	CHECK(btp_next_deadline(&p) == 0);
}

static void test_btp_wake_and_on_drop_audio(void) {
	btpolicy_t p;
	connected(&p);
	CHECK(feed(&p, BTP_EV_WAKE, 5000, true) == (BTP_ACT_PAUSE | BTP_ACT_SWITCH_TO_DAC | BTP_ACT_CONNECT_LAST));
	CHECK(btp_next_deadline(&p) == 5000 + BTP_WINDOW_MS);
	connected(&p);
	CHECK(feed(&p, BTP_EV_WAKE, 5000, false) == (BTP_ACT_SWITCH_TO_DAC | BTP_ACT_CONNECT_LAST));
	connected(&p);
	CHECK(feed(&p, BTP_EV_ON, 5000, true) == (BTP_ACT_PAUSE | BTP_ACT_SWITCH_TO_DAC));
}

static void test_btp_user_disconnect(void) {
	btpolicy_t p;
	connected(&p);
	CHECK(feed(&p, BTP_EV_USER_DISCONNECT, 5000, true) == (BTP_ACT_PAUSE | BTP_ACT_SWITCH_TO_DAC));
	CHECK(btp_next_deadline(&p) == 0);
	/* The device's own disconnect signal after it changes nothing. */
	CHECK(feed(&p, BTP_EV_PCM_DOWN, 5050, true) == 0);
	CHECK(feed(&p, BTP_EV_DISCONNECTED, 5100, true) == 0);
	for (uint64_t n = 8000; n < 100000; n += 1000)
		CHECK(feed(&p, BTP_EV_TICK, n, false) == 0);
	connected(&p);
	CHECK(feed(&p, BTP_EV_USER_DISCONNECT, 5000, false) == BTP_ACT_SWITCH_TO_DAC);
	/* No audio: no actions, but the window is closed. */
	btp_init(&p, true, false);
	CHECK(feed(&p, BTP_EV_ON, 0, false) == 0);
	CHECK(feed(&p, BTP_EV_USER_DISCONNECT, 1000, false) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 8000, false) == 0);
}

/* The person's disconnect holds bt.last: Bluetooth on and a wake no longer try
 * it, a restart keeps that, and a device connecting again ends it. */
static void test_btp_held(void) {
	btpolicy_t p;
	connected(&p);
	CHECK(!p.held);
	CHECK(feed(&p, BTP_EV_USER_DISCONNECT, 5000, true) == (BTP_ACT_PAUSE | BTP_ACT_SWITCH_TO_DAC));
	CHECK(!p.held); /* the glue holds bt.last itself: the device that had the audio may not be it */
	CHECK(feed(&p, BTP_EV_HOLD, 5000, false) == 0);
	CHECK(p.held);
	CHECK(feed(&p, BTP_EV_DISCONNECTED, 5100, false) == 0);
	/* Bluetooth off and on: no window, no try. */
	CHECK(feed(&p, BTP_EV_OFF, 6000, false) == BTP_ACT_SWITCH_TO_DAC);
	CHECK(feed(&p, BTP_EV_ON, 7000, false) == 0);
	CHECK(btp_next_deadline(&p) == 0);
	for (uint64_t n = 7000; n < 7000 + BTP_WINDOW_MS; n += 5000)
		CHECK(feed(&p, BTP_EV_TICK, n, false) == 0);
	/* A wake: no try either. */
	CHECK(feed(&p, BTP_EV_WAKE, 700000, false) == 0);
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(p.held);
	/* The device comes by itself: taken, and no longer held. */
	CHECK(feed(&p, BTP_EV_PCM_UP, 710000, false) == BTP_ACT_SWITCH_TO_BT);
	CHECK(!p.held);
	CHECK(feed(&p, BTP_EV_OFF, 720000, false) == BTP_ACT_SWITCH_TO_DAC);
	CHECK(feed(&p, BTP_EV_ON, 730000, false) == 0);
	CHECK(btp_next_deadline(&p) == 730000 + BTP_SELF_GRACE_MS);

	/* Held at the start (bt.held): the person's connect ends it. */
	btp_init(&p, true, true);
	CHECK(p.held);
	CHECK(feed(&p, BTP_EV_ON, 0, false) == 0);
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(feed(&p, BTP_EV_USER_CONNECT, 1000, false) == 0);
	CHECK(p.held);
	CHECK(feed(&p, BTP_EV_CONNECT_OK, 2000, false) == 0);
	CHECK(!p.held);
	/* A failed connect of the person's leaves it held. */
	btp_init(&p, true, true);
	CHECK(feed(&p, BTP_EV_ON, 0, false) == 0);
	CHECK(feed(&p, BTP_EV_USER_CONNECT, 1000, false) == 0);
	CHECK(feed(&p, BTP_EV_CONNECT_FAILED, 2000, false) == 0);
	CHECK(p.held);
	CHECK(btp_next_deadline(&p) == 0);
	/* Forget ends it; with no bt.last nothing is held. */
	CHECK(feed(&p, BTP_EV_FORGET, 3000, false) == 0);
	CHECK(!p.held);
	btp_init(&p, false, true);
	CHECK(!p.held);
	CHECK(feed(&p, BTP_EV_HOLD, 0, false) == 0);
	CHECK(!p.held);
}

/* The hold alone: recorded while off (the Bluetooth DAC's time), and nothing else changes: the audio, the
 * person's connect in flight, the link. A window open is closed. */
static void test_btp_hold_alone(void) {
	btpolicy_t p;
	btp_init(&p, true, false);
	CHECK(feed(&p, BTP_EV_HOLD, 0, false) == 0);
	CHECK(p.held && p.link == BTP_OFF);
	CHECK(feed(&p, BTP_EV_ON, 1000, false) == 0);
	CHECK(btp_next_deadline(&p) == 0);
	/* Another device has the audio and the person connects a third: the hold touches neither. */
	connected(&p);
	CHECK(feed(&p, BTP_EV_USER_CONNECT, 2000, true) == 0);
	CHECK(feed(&p, BTP_EV_HOLD, 2100, true) == 0);
	CHECK(p.held && p.audio && p.user_pending && p.link == BTP_CONNECTED);
	/* A window open (Bluetooth on) is closed by it. */
	btp_init(&p, true, false);
	CHECK(feed(&p, BTP_EV_ON, 0, false) == 0);
	CHECK(btp_next_deadline(&p) == BTP_SELF_GRACE_MS);
	CHECK(feed(&p, BTP_EV_HOLD, 100, false) == 0);
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(feed(&p, BTP_EV_TICK, BTP_SELF_GRACE_MS, false) == 0);
}

static void test_btp_forget(void) {
	btpolicy_t p;
	btp_init(&p, true, false);
	CHECK(feed(&p, BTP_EV_ON, 0, false) == 0);
	CHECK(btp_next_deadline(&p) == 8000);
	CHECK(feed(&p, BTP_EV_FORGET, 3000, false) == 0);
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 8000, false) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 40000, false) == 0);
	/* Nothing is remembered, so a later drop opens no window. */
	CHECK(feed(&p, BTP_EV_WAKE, 50000, false) == 0);
	CHECK(btp_next_deadline(&p) == 0);
}

static void test_btp_connect_ok_closes_window(void) {
	btpolicy_t p;
	btp_init(&p, true, false);
	CHECK(feed(&p, BTP_EV_ON, 0, false) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 8000, false) == BTP_ACT_CONNECT_LAST);
	CHECK(feed(&p, BTP_EV_CONNECT_OK, 9000, false) == 0);
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 39000, false) == 0);
}

static void test_btp_off(void) {
	btpolicy_t p;
	connected(&p);
	CHECK(feed(&p, BTP_EV_OFF, 5000, true) == (BTP_ACT_PAUSE | BTP_ACT_SWITCH_TO_DAC));
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 40000, false) == 0);
	/* Not playing on Bluetooth: no pause. */
	connected(&p);
	CHECK(feed(&p, BTP_EV_OFF, 5000, false) == BTP_ACT_SWITCH_TO_DAC);
	/* Playing on the DAC while Bluetooth was on: no pause. */
	btp_init(&p, true, false);
	CHECK(feed(&p, BTP_EV_ON, 0, true) == 0);
	CHECK(feed(&p, BTP_EV_OFF, 5000, true) == BTP_ACT_SWITCH_TO_DAC);
	/* Off during a blink and a window: nothing stays armed. */
	connected(&p);
	CHECK(feed(&p, BTP_EV_PCM_DOWN, 4000, true) == 0);
	CHECK(feed(&p, BTP_EV_OFF, 4500, true) == (BTP_ACT_PAUSE | BTP_ACT_SWITCH_TO_DAC));
	CHECK(btp_next_deadline(&p) == 0);
	CHECK(feed(&p, BTP_EV_TICK, 7000, true) == 0);
	/* Events while off are ignored. */
	CHECK(feed(&p, BTP_EV_PCM_UP, 8000, false) == 0);
	CHECK(feed(&p, BTP_EV_DISCONNECTED, 8000, true) == 0);
}

void run_btpolicy_tests(void) {
	RUN(test_btp_reconnect_window);
	RUN(test_btp_no_last_device);
	RUN(test_btp_wake_opens_window);
	RUN(test_btp_self_reconnect);
	RUN(test_btp_blink);
	RUN(test_btp_disconnected_now);
	RUN(test_btp_user_connect);
	RUN(test_btp_user_connect_while_playing);
	RUN(test_btp_wake_and_on_drop_audio);
	RUN(test_btp_user_disconnect);
	RUN(test_btp_held);
	RUN(test_btp_left_is_held);
	RUN(test_btp_hold_alone);
	RUN(test_btp_forget);
	RUN(test_btp_connect_ok_closes_window);
	RUN(test_btp_off);
}
