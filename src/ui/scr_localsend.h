#ifndef R1_UI_SCR_LOCALSEND_H
#define R1_UI_SCR_LOCALSEND_H

/* Builds and registers the LocalSend page (SCR_LOCALSEND), a large-title page that shows what ls_state says.
 * It works without a card. */
void localsend_create(void);
/* ui_ls_changed: the page reads ls_state again while it shows. */
void localsend_changed(void);

#endif
