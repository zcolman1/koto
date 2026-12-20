/* A Bluetooth device's page (SCR_BT_DEVICE), opened by the ⓘ of its row on the Bluetooth page or by its row in the
 * Bluetooth DAC page's Paired devices: its battery (AirPods' and Beats' parts), whether it is connected (Connect or
 * Disconnect), its name (a tap renames it, SCR_BT_RENAME) and address, and Forget This Device. */
#ifndef R1_UI_SCR_BTDEVICE_H
#define R1_UI_SCR_BTDEVICE_H

/* Builds and registers the device page, Rename and Paired devices. */
void btdevice_create(void);
/* Opens the Bluetooth DAC page's Paired devices (SCR_BT_SENDERS): the paired phones and computers, each row
 * opening its page. */
void btdevice_open_senders(void);
/* How many paired phones and computers bt_devices lists now. */
int btdevice_senders(void);
/* Opens addr's page (the route keeps the address: Back and Forward come back to the same device). */
void btdevice_open(const char *addr);
/* ui_bt_changed: the page shows what bt_devices and bt_state say now. */
void btdevice_changed(void);

#endif
