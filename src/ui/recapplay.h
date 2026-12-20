#ifndef R1_RECAPPLAY_H
#define R1_RECAPPLAY_H

#include <stdint.h>

#include "src/library/library.h"
#include "src/library/userdata.h"
#include "src/ui/recaplogic.h"

typedef enum { RECAP_PL_MADE, RECAP_PL_EXISTS, RECAP_PL_EMPTY, RECAP_PL_ERROR } recap_pl_t;
/* Makes "Top 100 · <period>" in the Playlists folder from the period's top songs whose files exist, in rank order.
 * *id: the playlist's id (0 when it is not in the library yet: pending). EXISTS: one of that name is there (made
 * before; nothing written). EMPTY: no song's file exists (nothing written). ERROR: nothing left behind. */
recap_pl_t recap_make_playlist(library_t *lib, userdata_t *ud, recap_period_t p, int64_t *id);

#endif
