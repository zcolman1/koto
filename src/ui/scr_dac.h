#ifndef R1_UI_SCR_DAC_H
#define R1_UI_SCR_DAC_H

/* Builds and registers the DAC mode list (SCR_DAC, steps 5d and 5e), opened from Home's DAC mode
 * row: a hub list like Home's. "USB DAC" (the line "Computer or phone, USB-C", or "On" while the
 * mode runs) opens the USB DAC page (scr_dac_usb.h); "Bluetooth DAC" (the first paired sender's
 * name, else "Phone or computer, wireless"; "On" while it runs) opens the Bluetooth DAC page
 * (scr_dac_bt.h). Only one runs at a time: while one does, the other's row reads "USB DAC is on" or
 * "Bluetooth DAC is on" and is off. Also builds both pages. */
void dac_create(void);
/* ui_dac_changed and ui_btdac_changed: the pages showing read the state again, and the bar is synced. */
void dac_changed(void);
/* The mini player is hidden and the pull-up into Now Playing blocked while a DAC mode runs, and from
 * the moment a DAC page is the page on top (also after a failed start). The list keeps the mini
 * player. The DAC pages call it as they are shown and hidden. */
void dac_bar_sync(void);

#endif
