/* The radio of the newer R1s (SoC X1600EN or X1600HN): an AIC8800D40, where the others have a
 * Broadcom. Firmware 2.0's start-up picks the drivers and says which it is; on the AIC it loads
 * neither radio, and HiBy's own scripts bring each up and down under a lock of their own. These
 * calls run those scripts. Nothing here is for a Broadcom R1: ask radio_aic first. */
#ifndef R1_RADIO_H
#define R1_RADIO_H
#include <stdbool.h>

typedef enum {
	RADIO_WIFI_LOAD, /* the driver loaded, its address set: wlan0 exists, down */
	RADIO_WIFI_OFF,	 /* wpa_supplicant and udhcpc stopped, the driver unloaded: no wlan0 */
	RADIO_BT_ON,	 /* hci0 up and powered, in bluez: bluetoothd must run already */
	RADIO_BT_OFF	 /* hci0 gone, its power off; bluetoothd may run or not */
} radio_act_t;

/* This R1 has the AIC8800D40, by the firmware's own choice at boot. */
bool radio_aic(void);
/* Blocks, 40 s at worst: it waits for another act to finish. What a failed one printed, and the
 * driver's kernel messages, go to the log. */
bool radio_run(radio_act_t act);
/* Before a suspend: both radios off, whatever state they were in. False when either is still there:
 * the R1 must not sleep then (stock's rule too). */
bool radio_sleep(void);

#endif
