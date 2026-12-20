#include "src/app/sysrules.h"
#include "src/app/standby.h"

card_start_t sysrules_start(const card_facts_t *f) {
	/* A mount whose node has gone is the dead filesystem of a removal nobody saw. */
	if (f->mounted) return f->present ? CS_USE : CS_LAZY_UMOUNT;
	if (f->exported) return f->host ? CS_EXPORTED : CS_UNEXPORT_MOUNT;
	if (f->present) return CS_MOUNT;
	return f->waited ? CS_ABSENT : CS_WAIT;
}

card_act_t sysrules_card(card_mode_t mode, card_ev_t ev) {
	switch (mode) {
	case CARD_ONLINE:
		/* An add while online: the card went and came back without its remove being seen. */
		return (ev == CE_REMOVED || ev == CE_ADDED) ? CA_RESTART_LAZY_UMOUNT : CA_NONE;
	case CARD_ABSENT:
		return ev == CE_ADDED ? CA_RESTART : CA_NONE;
	case CARD_ERROR:
		/* The card may be mounted (the library would not open): unmounted first, if it is. */
		if (ev == CE_REMOVED) return CA_ABSENT;
		return (ev == CE_RETRY || ev == CE_ADDED) ? CA_RESTART_LAZY_UMOUNT : CA_NONE;
	case CARD_EXPORTED:
		switch (ev) {
		case CE_STOP: case CE_HOST_GONE: case CE_EJECTED: case CE_REMOVED:
			return CA_RESTART_UNEXPORT;
		default:
			return CA_NONE;
		}
	}
	return CA_NONE;
}

usb_act_t sysrules_usb(const usb_facts_t *f) {
	if (f->dac_on || !f->host) return UA_NONE;
	/* This connection has had its answer (a choice, a dismissal, Stop, an eject): nothing
	 * more until the cable goes, whatever the pref. */
	if (f->answered) return UA_NONE;
	if (f->pref == UI_USB_DAC) return f->btdac_on ? UA_HELD : UA_DAC; /* the card plays no part */
	if (!f->card_online) return UA_NONE;
	switch (f->pref) {
	case UI_USB_STORAGE: return UA_EXPORT;
	case UI_USB_ASK: return f->screen_on ? UA_SHEET : UA_NONE;
	default: return UA_NONE;
	}
}

leds_t sysrules_leds(const led_facts_t *f) {
	leds_t off = {0, 0, false};
	if (f->pref == UI_LIGHTS_OFF) return off;
	bool dim = f->pref == UI_LIGHTS_DIM || f->night;
	int level = dim ? LED_DIM : LED_NORMAL;
	if (f->external && !f->dac_held) {
		if (f->charging && !f->limit_held && f->capacity < 100) return (leds_t){level, 0, !dim};
		return (leds_t){0, level, false};
	}
	if (f->capacity >= 0 && f->capacity <= SB_BATTERY_LOW) {
		int low = dim ? LED_DIM : LED_LOW;
		return (leds_t){low, low, false};
	}
	return off;
}
