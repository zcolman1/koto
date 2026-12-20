#include "src/app/sysrules.h"
#include "tests/unit/test.h"
#include <string.h>

static void test_sysrules_start(void) {
	card_facts_t f;
	memset(&f, 0, sizeof(f));
	CHECK(sysrules_start(&f) == CS_WAIT);
	f.waited = true;
	CHECK(sysrules_start(&f) == CS_ABSENT);
	f.present = true;
	CHECK(sysrules_start(&f) == CS_MOUNT);
	f.exported = true;
	CHECK(sysrules_start(&f) == CS_UNEXPORT_MOUNT);
	f.host = true;
	CHECK(sysrules_start(&f) == CS_EXPORTED);
	f.mounted = true;
	CHECK(sysrules_start(&f) == CS_USE);
}

/* I1: a mount whose node has gone (a removal no running socket saw) is lazily unmounted,
 * then the start carries on as unmounted; it is never used. */
static void test_sysrules_start_stale_mount(void) {
	card_facts_t f = {.mounted = true, .present = false};
	CHECK(sysrules_start(&f) == CS_LAZY_UMOUNT);
	f.waited = true;
	CHECK(sysrules_start(&f) == CS_LAZY_UMOUNT);
	f.mounted = false; /* after the unmount */
	CHECK(sysrules_start(&f) == CS_ABSENT);
	f.present = true;
	f.mounted = true;
	CHECK(sysrules_start(&f) == CS_USE);
}

static void test_sysrules_start_never_restarts(void) {
	for (int i = 0; i < 32; i++) {
		card_facts_t f = {(i & 1) != 0, (i & 2) != 0, (i & 4) != 0, (i & 8) != 0, (i & 16) != 0};
		card_start_t r = sysrules_start(&f);
		CHECK(r >= CS_USE && r <= CS_ABSENT);
		CHECK(!(r == CS_WAIT && f.waited));
		CHECK(r != CS_USE || f.present);
	}
}

static void test_sysrules_card(void) {
	CHECK(sysrules_card(CARD_ONLINE, CE_REMOVED) == CA_RESTART_LAZY_UMOUNT);
	CHECK(sysrules_card(CARD_ABSENT, CE_ADDED) == CA_RESTART);
	CHECK(sysrules_card(CARD_ERROR, CE_RETRY) == CA_RESTART_LAZY_UMOUNT); /* I1: if still mounted */
	CHECK(sysrules_card(CARD_ERROR, CE_ADDED) == CA_RESTART_LAZY_UMOUNT);
	CHECK(sysrules_card(CARD_EXPORTED, CE_STOP) == CA_RESTART_UNEXPORT);
	CHECK(sysrules_card(CARD_EXPORTED, CE_HOST_GONE) == CA_RESTART_UNEXPORT);
	CHECK(sysrules_card(CARD_EXPORTED, CE_EJECTED) == CA_RESTART_UNEXPORT);
	CHECK(sysrules_card(CARD_EXPORTED, CE_REMOVED) == CA_RESTART_UNEXPORT);
	CHECK(sysrules_card(CARD_ONLINE, CE_ADDED) == CA_RESTART_LAZY_UMOUNT); /* I1: a removal nobody saw */
	CHECK(sysrules_card(CARD_ABSENT, CE_REMOVED) == CA_NONE);
}

static void test_sysrules_error_waits(void) {
	for (int e = CE_ADDED; e <= CE_EJECTED; e++) {
		card_act_t a = sysrules_card(CARD_ERROR, (card_ev_t)e);
		if (e == CE_RETRY || e == CE_ADDED) CHECK(a == CA_RESTART_LAZY_UMOUNT);
		else if (e == CE_REMOVED) CHECK(a == CA_ABSENT); /* M1: No card, no restart */
		else CHECK(a == CA_NONE);
	}
}

static void test_usbrules(void) {
	usb_facts_t f = {UI_USB_ASK, true, true, true, false};
	CHECK(sysrules_usb(&f) == UA_SHEET);
	f.answered = true;
	CHECK(sysrules_usb(&f) == UA_NONE);
	f.answered = false;
	f.screen_on = false;
	CHECK(sysrules_usb(&f) == UA_NONE);
	f.pref = UI_USB_STORAGE;
	CHECK(sysrules_usb(&f) == UA_EXPORT);
	f.pref = UI_USB_CHARGE;
	f.screen_on = true;
	CHECK(sysrules_usb(&f) == UA_NONE);
	f.pref = UI_USB_STORAGE;
	f.host = false;
	CHECK(sysrules_usb(&f) == UA_NONE);
	f.host = true;
	f.card_online = false;
	CHECK(sysrules_usb(&f) == UA_NONE);
}

/* The connection's answer holds for every pref: after Stop or the computer's eject, with
 * the computer still there, the storage pref must not export again (a loop when the
 * unmount or the export fails). */
static void test_usbrules_answered_holds(void) {
	usb_facts_t f = {UI_USB_STORAGE, true, true, true, true};
	CHECK(sysrules_usb(&f) == UA_NONE);
	f.screen_on = false;
	CHECK(sysrules_usb(&f) == UA_NONE);
	f.answered = false;
	CHECK(sysrules_usb(&f) == UA_EXPORT);
}

/* Step 5d: a host with the DAC pref enters the mode, card or no card. */
static void test_usb_dac_pref(void) {
	usb_facts_t f = {.pref = UI_USB_DAC, .host = true, .card_online = false, .screen_on = true};
	CHECK(sysrules_usb(&f) == UA_DAC);
	f.screen_on = false; /* a phone attached with the screen off: no touch needed */
	CHECK(sysrules_usb(&f) == UA_DAC);
	f.card_online = true;
	CHECK(sysrules_usb(&f) == UA_DAC);
	f.host = false;
	CHECK(sysrules_usb(&f) == UA_NONE);
	f.host = true;
	f.answered = true; /* Stop, with the host still there: not again */
	CHECK(sysrules_usb(&f) == UA_NONE);
}

/* While the mode is on: no sheet, no export, whatever the pref. */
static void test_usb_dac_on(void) {
	for (int p = UI_USB_ASK; p <= UI_USB_DAC; p++) {
		usb_facts_t f = {.pref = (ui_usb_mode_t)p, .host = true, .card_online = true, .screen_on = true, .dac_on = true};
		CHECK(sysrules_usb(&f) == UA_NONE);
	}
}

/* Step 5e: while the Bluetooth DAC is on, the pref dac does not start the USB DAC (ruling R3:
 * nothing happens on the cable), and that is this connection's answer (I1: nothing starts when the
 * Bluetooth DAC ends); the other prefs are as without it. */
static void test_usb_btdac_on(void) {
	usb_facts_t f = {.pref = UI_USB_DAC, .host = true, .card_online = true, .screen_on = true, .btdac_on = true};
	CHECK(sysrules_usb(&f) == UA_HELD);
	f.card_online = false;
	CHECK(sysrules_usb(&f) == UA_HELD);
	f.answered = true; /* held once: after the Bluetooth DAC, nothing until the cable goes */
	f.btdac_on = false;
	CHECK(sysrules_usb(&f) == UA_NONE);
	f.answered = false;
	f.btdac_on = true;
	f.host = false;
	CHECK(sysrules_usb(&f) == UA_NONE);
	f.host = true;
	f.pref = UI_USB_ASK;
	f.card_online = true;
	CHECK(sysrules_usb(&f) == UA_SHEET);
	f.pref = UI_USB_STORAGE;
	CHECK(sysrules_usb(&f) == UA_EXPORT);
}

/* The step 5b cases with the mode off and the new fact false. */
static void test_usb_ask_unchanged(void) {
	usb_facts_t f = {.pref = UI_USB_ASK, .host = true, .card_online = true, .screen_on = true};
	CHECK(sysrules_usb(&f) == UA_SHEET);
	f.card_online = false; /* the sheet offers storage: no card, no sheet (as before) */
	CHECK(sysrules_usb(&f) == UA_NONE);
	f.card_online = true;
	f.pref = UI_USB_STORAGE;
	CHECK(sysrules_usb(&f) == UA_EXPORT);
	f.pref = UI_USB_CHARGE;
	CHECK(sysrules_usb(&f) == UA_NONE);
}

/* ---- the indicator lights ---- */

static led_facts_t lf(ui_lights_t pref, bool external, bool charging, int cap) {
	return (led_facts_t){.pref = pref, .external = external, .charging = charging, .capacity = cap};
}

static bool leds_are(led_facts_t f, int red, int blue, bool breathe) {
	leds_t l = sysrules_leds(&f);
	return l.red == red && l.blue == blue && l.breathe == breathe;
}

static void test_leds_off(void) {
	CHECK(leds_are(lf(UI_LIGHTS_OFF, true, true, 50), 0, 0, false));  /* charging */
	CHECK(leds_are(lf(UI_LIGHTS_OFF, true, false, 80), 0, 0, false)); /* charged */
	CHECK(leds_are(lf(UI_LIGHTS_OFF, false, false, 5), 0, 0, false)); /* low */
}

static void test_leds_charging(void) {
	CHECK(leds_are(lf(UI_LIGHTS_NORMAL, true, true, 50), 50, 0, true));
	CHECK(leds_are(lf(UI_LIGHTS_DIM, true, true, 50), 1, 0, false));
	led_facts_t f = lf(UI_LIGHTS_NORMAL, true, true, 50);
	f.night = true;
	CHECK(leds_are(f, 1, 0, false));
}

static void test_leds_charged(void) {
	CHECK(leds_are(lf(UI_LIGHTS_NORMAL, true, false, 80), 0, 50, false));
	CHECK(leds_are(lf(UI_LIGHTS_DIM, true, false, 80), 0, 1, false));
	CHECK(leds_are(lf(UI_LIGHTS_NORMAL, true, true, 100), 0, 50, false)); /* full but still says Charging */
}

static void test_leds_held(void) {
	led_facts_t f = lf(UI_LIGHTS_NORMAL, true, true, 80);
	f.limit_held = true; /* the charge limit: charged */
	CHECK(leds_are(f, 0, 50, false));
	f = lf(UI_LIGHTS_NORMAL, true, true, 50);
	f.dac_held = true; /* the USB DAC: on battery */
	CHECK(leds_are(f, 0, 0, false));
	f.capacity = 8;
	CHECK(leds_are(f, 90, 90, false));
}

static void test_leds_battery(void) {
	CHECK(leds_are(lf(UI_LIGHTS_NORMAL, false, false, 11), 0, 0, false));
	CHECK(leds_are(lf(UI_LIGHTS_NORMAL, false, false, 10), 90, 90, false));
	CHECK(leds_are(lf(UI_LIGHTS_NORMAL, false, false, 0), 90, 90, false));
	CHECK(leds_are(lf(UI_LIGHTS_DIM, false, false, 10), 1, 1, false));
	CHECK(leds_are(lf(UI_LIGHTS_NORMAL, false, false, -1), 0, 0, false)); /* unknown is never low */
}

static void test_leds_charging_beats_low(void) {
	CHECK(leds_are(lf(UI_LIGHTS_NORMAL, true, true, 5), 50, 0, true));
}

static void test_leds_never_full(void) {
	static const int caps[] = {-1, 0, 10, 11, 50, 100};
	for (int p = UI_LIGHTS_OFF; p <= UI_LIGHTS_NORMAL; p++)
		for (int bits = 0; bits < 32; bits++)
			for (size_t c = 0; c < sizeof caps / sizeof caps[0]; c++) {
				led_facts_t f = {.pref = (ui_lights_t)p, .night = bits & 1, .external = bits & 2, .charging = bits & 4,
					.dac_held = bits & 8, .limit_held = bits & 16, .capacity = caps[c]};
				leds_t l = sysrules_leds(&f);
				CHECK(l.red >= 0 && l.red <= 99 && l.blue >= 0 && l.blue <= 99); /* 100 is dark on leds_pwm2 */
				CHECK(!l.breathe || l.red == LED_NORMAL);
			}
}

void run_sysrules_tests(void) {
	RUN(test_sysrules_start);
	RUN(test_sysrules_start_never_restarts);
	RUN(test_sysrules_start_stale_mount);
	RUN(test_sysrules_card);
	RUN(test_sysrules_error_waits);
	RUN(test_usbrules);
	RUN(test_usbrules_answered_holds);
	RUN(test_usb_dac_pref);
	RUN(test_usb_dac_on);
	RUN(test_usb_btdac_on);
	RUN(test_usb_ask_unchanged);
	RUN(test_leds_off);
	RUN(test_leds_charging);
	RUN(test_leds_charged);
	RUN(test_leds_held);
	RUN(test_leds_battery);
	RUN(test_leds_charging_beats_low);
	RUN(test_leds_never_full);
}
