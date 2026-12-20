#ifndef R1_SYSRULES_H
#define R1_SYSRULES_H
#include "src/ui/ui.h"
#include <stdbool.h>

/* Pure rules for the card and the USB cable (step 5b). */

/* At start-up. waited: the 2 s wait for the node's add uevent is over. CS_LAZY_UMOUNT: listed
 * as mounted with no node (a removal nobody saw): unmount lazily, then decide again unmounted. */
typedef struct { bool mounted, present, exported, host, waited; } card_facts_t;
typedef enum { CS_USE, CS_LAZY_UMOUNT, CS_MOUNT, CS_WAIT, CS_UNEXPORT_MOUNT, CS_EXPORTED, CS_ABSENT } card_start_t;
card_start_t sysrules_start(const card_facts_t *f);

/* After start-up: what a card event does in each mode. CA_RESTART_LAZY_UMOUNT unmounts lazily
 * first when the card is listed as mounted. CA_ABSENT: no restart; the mode becomes
 * CARD_ABSENT and the No card page shows (a listed mount is unmounted lazily). */
typedef enum { CARD_ONLINE, CARD_ABSENT, CARD_ERROR, CARD_EXPORTED } card_mode_t;
typedef enum { CE_ADDED, CE_REMOVED, CE_RETRY, CE_STOP, CE_HOST_GONE, CE_EJECTED } card_ev_t;
typedef enum { CA_NONE, CA_RESTART, CA_RESTART_LAZY_UMOUNT, CA_RESTART_UNEXPORT, CA_ABSENT } card_act_t;
card_act_t sysrules_card(card_mode_t mode, card_ev_t ev);

/* A computer on the cable. dac_on: the USB DAC mode is on (step 5d): no sheet and no export.
 * UA_DAC: the mode starts (pref dac; no card needed). btdac_on: the Bluetooth DAC is on (step 5e):
 * the pref dac starts nothing (one DAC mode at a time), and UA_HELD makes that this connection's
 * answer, so the Bluetooth DAC's end starts nothing later; the other prefs as without it. */
typedef struct { ui_usb_mode_t pref; bool host, card_online, screen_on, answered, dac_on, btdac_on; } usb_facts_t;
typedef enum { UA_NONE, UA_SHEET, UA_EXPORT, UA_DAC, UA_HELD } usb_act_t;
usb_act_t sysrules_usb(const usb_facts_t *f);

/* The indicator lights (spec 2026-11-09). The first that matches: Off is dark; on the cable (external and no
 * USB DAC hold) and charging below 100 % red breathes (steady when dim); on the cable otherwise (full, or the
 * charge limit holds) blue; on battery at SB_BATTERY_LOW or less both (purple); otherwise dark. Dim, or Normal
 * at night, is level 1. Never 100: full duty is dark on the R1's leds_pwm2. */
#define LED_NORMAL 50
#define LED_DIM 1
#define LED_LOW 90
typedef struct {
	ui_lights_t pref;
	bool night, external, charging, dac_held, limit_held;
	int capacity; /* -1 unknown */
} led_facts_t;
typedef struct {
	int red, blue; /* brightness; red is the breathing peak when breathe */
	bool breathe;  /* red's kernel "breathing" trigger */
} leds_t;
leds_t sysrules_leds(const led_facts_t *f);

#endif
