#ifndef R1_UI_SCR_HOME_H
#define R1_UI_SCR_HOME_H

#include "src/ui/ui.h"

/* Builds and registers Home, the hub (spec 6.3): Library, Audiobooks, Online, More (LocalSend and Ambient), DAC mode
 * and Settings; Online opens its page, card or not; DAC mode opens its page, card or not,
 * and reads "USB" while the mode is on. With no library
 * (ui_library() NULL) the first two are dimmed and say why, and the card message (see ui_card)
 * shows under the rows. */
void home_create(void);
/* Places the page for the mini player's place under it, or none (nav_np_swipe). */
void home_place(void);
/* The card state (ui_card): the dimmed rows' lines and the message; ignored while a library is open. */
void home_card(ui_card_t page, const char *detail);
/* The card message's text as last set ("" when there is none): the LocalSend page's detail without a card. */
const char *home_card_text(void);
/* The mini player shown or hidden (minibar_set): without a library the card message under the rows is where the bar
 * goes, so it hides while the bar shows (the dimmed rows still say why). */
void home_mini_shown(bool shown);
/* ui_dac_changed and ui_btdac_changed: the DAC mode row's line. */
void home_dac_changed(void);
/* ui_ls_changed, ui_ambient_changed: the More row's line ("Receiving <i> of <n>" while LocalSend runs a session, else
 * the ambient sound playing). */
void home_more_changed(void);

#endif
