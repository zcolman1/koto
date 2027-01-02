#ifndef R1_UI_SCR_CPTILES_H
#define R1_UI_SCR_CPTILES_H

/* Builds and registers the Control Panel's pages, opened from Settings > Controls. SCR_CPTILES: the ways to the two lists
 * and the look: Full screen (cpanel.full), in full screen Volume slider, Slider style (Line / Bar) and Background.
 * SCR_CP_TILES: Rows (1-3, a choice sheet), the Shown tiles in panel order, each with a minus and a drag handle, and the
 * More tiles with a plus. SCR_CP_WIDGETS: the widgets the same way (cpanel.widgets); one the layout has no room for says
 * so. A change saves the prefs on the next loop turn and rebuilds the panel (cpanel_tiles_changed). Past the rows' cap a
 * tile is refused with a toast; fewer rows keep the first tiles shown. */
void cptiles_page_create(void);

#endif
