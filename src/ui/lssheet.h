#ifndef R1_UI_LSSHEET_H
#define R1_UI_LSSHEET_H

#include "src/ui/ui.h"

/* The LocalSend accept sheet. lssheet_offer opens it for an offer (a second one replaces the first); lssheet_gone
 * closes it when the offer is gone: the sender gave it up (alias is who sent it, and a toast says so), or alias is
 * NULL when it went for another reason (the helper, the card or Wi-Fi lost) and it closes without a toast. */
void lssheet_offer(const ui_ls_offer_t *o);
void lssheet_gone(const char *alias);

#endif
