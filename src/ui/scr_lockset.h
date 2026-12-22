#ifndef R1_UI_SCR_LOCKSET_H
#define R1_UI_SCR_LOCKSET_H

/* Builds and registers the Lock screen page (SCR_LOCKSET), opened from Settings › Controls: the Lock screen switch, then
 * Customise (lockcustom.h) and Preview, dim and their taps ignored while it is off; Customise too with nothing loaded,
 * as there is nothing to show it on. */
void lockset_page_create(void);
/* What the page shows may have changed (something was loaded): drawn again if it is on the screen. */
void lockset_page_changed(void);

#endif
