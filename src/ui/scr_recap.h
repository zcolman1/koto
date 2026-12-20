#ifndef R1_UI_SCR_RECAP_H
#define R1_UI_SCR_RECAP_H

#include "src/ui/recaplogic.h"

/* Builds and registers More > Recap (SCR_RECAP): the newest finished period as a hero card, the earlier months and
 * years under it, and a faint line with the next recap's date. A tap opens that period's stories (recapview_open). */
void recap_page_create(void);
/* Whether the newest finished recap would show the New label. */
bool recap_has_new(void);
/* The stories of p were opened and recap.seen set: the hero drops its "New" if that made it seen. No queries. */
void recap_page_seen(recap_period_t p);

#endif
