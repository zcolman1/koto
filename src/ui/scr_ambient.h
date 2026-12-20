#ifndef R1_UI_SCR_AMBIENT_H
#define R1_UI_SCR_AMBIENT_H

/* Builds and registers the Ambient page (SCR_AMBIENT): the Ambient switch and the Level (a value sheet, -40 to 0 dB)
 * with a dim line under them, then the sounds, Built in (the three noises) and On the card (the card's Ambient folder,
 * or a dim line asking for sounds). A tap on a sound plays it (ambient on); the current one is in the accent. Each show
 * reads the folder again (amb_refresh) and builds On the card again when it changed. In a DAC mode the rows are
 * dimmed and their taps ignored, the switch row saying "Not in DAC mode". */
void ambient_page_create(void);
/* ui_ambient_changed: the page reads amb_state again, if it is the one showing. */
void ambient_page_changed(void);

#endif
