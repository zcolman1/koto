#ifndef R1_UI_SCR_EQ_H
#define R1_UI_SCR_EQ_H

/* Builds and registers the Equalizer page (SCR_EQ), opened from the Sound page's Equalizer row and the
 * Control Panel's tile. The first card is the active setting: its name with the switch (dim and inert while no setting
 * exists), and its curve, which a tap opens in the editor. MY SETTINGS has each one's own small curve, name and kind
 * (newest first); a tap makes it active with the EQ on, its edit button only opens the editor. Then Auto preamp, with
 * the cut the active setting needs. The bar's plus adds one (New graphic, New parametric, Import from card...), or
 * toasts "Equalizer list full" at UI_EQ_MAX settings. The list is read again on each show. */
void eq_page_create(void);

#endif
