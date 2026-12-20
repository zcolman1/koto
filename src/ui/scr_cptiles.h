#ifndef R1_UI_SCR_CPTILES_H
#define R1_UI_SCR_CPTILES_H

/* Builds and registers the Control Panel page (SCR_CPTILES), opened from Settings > Controls: Full screen
 * (cpanel.full), Rows (1-3, a choice sheet), Slider style (Line / Bar) and, in full screen, Volume slider; the Shown
 * tiles in panel order, each with a switch and a drag handle, and the More tiles with a switch; in full screen the
 * Widgets the same way (cpanel.widgets). A change saves the prefs on the next loop turn and rebuilds the panel
 * (cpanel_tiles_changed). Past the rows' cap a tile is refused with a toast; fewer rows keep the first tiles shown. */
void cptiles_page_create(void);

#endif
