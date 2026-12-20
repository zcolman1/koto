#ifndef R1_UI_SCR_BLUETOOTH_H
#define R1_UI_SCR_BLUETOOTH_H

/* Builds and registers the Bluetooth page (SCR_BLUETOOTH, spec 5c 9), opened from Home's row and
 * the Control Panel's tile: the switch, the device connected for audio (a tap disconnects), MY
 * DEVICES (a tap connects or disconnects, a long press opens Connect, Disconnect and Forget) and
 * "Pair new device", which opens the scan list (SCR_BT_PAIR): discovery runs while it shows, and
 * a tap pairs. Both read bt_devices and bt_state at every show and bluetooth_changed. */
void bluetooth_create(void);
/* ui_bt_changed: the page showing reads the devices and the state again. */
void bluetooth_changed(void);

#endif
