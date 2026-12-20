#include "src/app/btpolicy.h"

void btp_init(btpolicy_t *p, bool have_last, bool held) {
	*p = (btpolicy_t){.link = BTP_OFF, .have_last = have_last, .held = have_last && held};
}

/* A window opens when a remembered device may come back: it gets the self
 * reconnect grace first. One the person disconnected is not tried. */
static void open_window(btpolicy_t *p, uint64_t now) {
	p->window = p->have_last && !p->held;
	p->window_end_ms = now + BTP_WINDOW_MS;
	p->next_try_ms = now + BTP_SELF_GRACE_MS;
}

/* Output returns to the DAC, paused if it was playing on Bluetooth. */
static unsigned leave_audio(btpolicy_t *p, bool playing) {
	unsigned act = BTP_ACT_SWITCH_TO_DAC;
	if (playing && p->audio)
		act |= BTP_ACT_PAUSE;
	p->audio = false;
	p->pcm_down_at_ms = 0;
	return act;
}

/* The audio is gone for good, and nothing reconnects it. left: the device left (switched off, put away, taken by a
 * phone): trying it would take it back from the phone, so bt.last is held, as by the person's disconnect, and
 * neither Bluetooth on nor a wake tries it. Not when the person's connect to another device is what let it go, nor
 * for the standby's drop, after which the wake tries it. */
static unsigned audio_lost(btpolicy_t *p, bool playing, bool left) {
	unsigned act = leave_audio(p, playing);
	p->window = false;
	if (left && !p->user_pending)
		p->held = p->have_last;
	p->link = p->user_pending ? BTP_CONNECTING : BTP_ON;
	return act;
}

unsigned btp_feed(btpolicy_t *p, btp_event_t ev, uint64_t now, bool playing) {
	unsigned act = 0;
	if (ev == BTP_EV_ON || ev == BTP_EV_WAKE) {
		if (ev == BTP_EV_WAKE && p->link == BTP_OFF)
			return 0;
		/* A wake lost the chip's state: nothing is connected any more. */
		act = p->audio ? leave_audio(p, playing) : 0;
		p->user_pending = false;
		p->link = BTP_ON;
		open_window(p, now);
		/* After a wake the R1 dropped the link itself (standby took the radio down): the device has no reason
		 * to come back by itself, so the try is now, not after the grace. */
		if (ev == BTP_EV_WAKE && p->window) {
			p->link = BTP_CONNECTING;
			act |= BTP_ACT_CONNECT_LAST;
		}
		return act;
	}
	if (ev == BTP_EV_OFF) {
		act = leave_audio(p, playing) | BTP_ACT_SWITCH_TO_DAC;
		p->link = BTP_OFF;
		p->window = p->user_pending = false;
		return act;
	}
	if (ev == BTP_EV_HOLD) {
		/* Only the hold: the audio and a connect in flight are the USER_DISCONNECT's and CONNECT_FAILED's. */
		p->held = p->have_last;
		p->window = p->window && !p->held;
		return 0;
	}
	if (ev == BTP_EV_FORGET) {
		p->have_last = p->window = p->held = false;
		return 0;
	}
	if (p->link == BTP_OFF)
		return 0;

	switch (ev) {
	case BTP_EV_PCM_UP:
		/* The device came by itself, or a connect succeeded. */
		p->link = BTP_CONNECTED;
		p->window = false;
		p->have_last = true;
		p->held = false;
		p->user_pending = false;
		p->pcm_down_at_ms = 0;
		if (!p->audio) {
			p->audio = true;
			act = BTP_ACT_SWITCH_TO_BT;
		}
		break;
	case BTP_EV_PCM_DOWN:
		/* Held for the grace; a PCM_UP before it ends cancels. Never 0, which
		 * means "not blinking". */
		if (p->audio && !p->pcm_down_at_ms)
			p->pcm_down_at_ms = now ? now : 1;
		break;
	case BTP_EV_DISCONNECTED:
	case BTP_EV_STANDBY_DROP:
		if (p->audio || p->link == BTP_CONNECTED)
			act = audio_lost(p, playing, ev == BTP_EV_DISCONNECTED);
		break;
	case BTP_EV_CONNECT_OK:
		p->user_pending = false;
		p->link = BTP_CONNECTED;
		p->window = false;
		p->have_last = true;
		p->held = false;
		break;
	case BTP_EV_CONNECT_FAILED:
		p->user_pending = false;
		if (p->link == BTP_CONNECTING)
			p->link = BTP_ON;
		p->next_try_ms = now + BTP_RETRY_MS;
		break;
	case BTP_EV_USER_CONNECT:
		/* A device already up stays the link until it leaves. */
		p->window = false;
		p->user_pending = true;
		if (p->link != BTP_CONNECTED)
			p->link = BTP_CONNECTING;
		break;
	case BTP_EV_USER_DISCONNECT:
		act = p->audio ? leave_audio(p, playing) : 0;
		p->window = p->user_pending = false;
		p->link = BTP_ON;
		break;

	case BTP_EV_TICK:
		if (p->pcm_down_at_ms && now >= p->pcm_down_at_ms + BTP_PCM_GRACE_MS)
			act = audio_lost(p, playing, true);
		if (p->window && now >= p->window_end_ms)
			p->window = false;
		if (p->window && p->link == BTP_ON && now >= p->next_try_ms) {
			p->link = BTP_CONNECTING;
			act |= BTP_ACT_CONNECT_LAST;
		}
		break;
	default:
		break;
	}
	return act;
}

uint64_t btp_next_deadline(const btpolicy_t *p) {
	uint64_t at = 0;
	if (p->link == BTP_OFF)
		return 0;
	if (p->pcm_down_at_ms)
		at = p->pcm_down_at_ms + BTP_PCM_GRACE_MS;
	if (p->window) {
		uint64_t w = p->window_end_ms;
		if (p->link == BTP_ON && p->next_try_ms < w)
			w = p->next_try_ms;
		if (!at || w < at)
			at = w;
	}
	return at;
}
