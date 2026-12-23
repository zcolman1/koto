/* An album page's header, in the four layouts of Settings > Display > Album pages: the library's album page and the
 * Spotify and TIDAL ones are made with it, so they look alike and follow one setting. In a list's header: the cover,
 * the title, the artist (a link), a line about the album, the buttons and a hairline at the header's foot; over the
 * page's backdrop (pagebg.h) the bar goes clear, or takes the ink that reads over a poster.
 *
 * Beside Play and Shuffle an album has one button of its page's own: the library's heart, a service's save. A page that
 * has none (no saving on TIDAL) shows the more button in its place, so every layout keeps its shape. */
#ifndef R1_UI_ALBUMHDR_H
#define R1_UI_ALBUMHDR_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/library/library.h"
#include "src/ui/heromorph.h"
#include "src/ui/pagebg.h"
#include "src/ui/playbtn.h"
#include "src/ui/style.h"
#include "src/ui/vlist.h"

/* The layouts (pref ui.album_layout, by name): the small cover with the text beside it; a large one with everything
 * centred under it; the cover filling the top of the screen; and a large one with the buttons beside it. */
typedef enum { ALBUM_COMPACT, ALBUM_CENTRED, ALBUM_POSTER, ALBUM_SIDE, ALBUM_LAYOUTS } album_layout_t;
album_layout_t album_page_layout(void);
const char *album_layout_name(album_layout_t l);
const char *album_layout_label(album_layout_t l); /* for tr() */
/* At LV_EVENT_PRESSED of what opens an album's page: its backdrop starts building (pagebg_prepare). Its title, cover and
 * colour are read. */
void album_prepare(const lib_album_t *a);

/* Where a layout puts an album's header, in the list header's rows (screen - PAGEBG_LIST_Y). */
typedef struct {
	int art_x, art_y, art; /* art 0: the poster's, in the backdrop */
	int title_y, title_h, artist_y, meta_y, buttons_y, line_y;
} albumhdr_place_t;

typedef struct {
	/* What the page gives before albumhdr_create. */
	lv_event_cb_t on_artist, on_artist_press, on_play, on_shuffle, on_own, on_more; /* with ud */
	void *ud;
	const char *own; /* its own button's icon, of icons_r32 */
	bool own_bare;   /* that button is its icon alone, as the bar's are: no filled circle under it in any layout */

	/* The rest is the header's. */
	lv_obj_t *bar;
	vlist_t *list;
	pagebg_view_t *bg;
	lv_obj_t *box; /* all but the bar's icons, in the list's header */
	lv_obj_t *art, *title, *artist, *meta, *tag, *play, *shuffle, *own_btn, *own_icon, *more, *line;
	album_layout_t lay; /* the layout built, */
	bool built, has_own;
	albumhdr_place_t at;
	style_ink_t ink, ink_right; /* the bar's: Back's, and its button's */
	uint32_t behind; /* the rows' backdrop colour (rows_set_over_backdrop): the whole page's average, else 0 */
	lib_album_t album; /* what it shows; its cover "" while there is none */
	bool known;        /* there is an album */
} albumhdr_t;

/* The header in list's (whose bar and backdrop these are); nothing in it until albumhdr_set. */
void albumhdr_create(albumhdr_t *h, lv_obj_t *bar, vlist_t *list, pagebg_view_t *bg);

typedef struct {
	const lib_album_t *album; /* title, format (a pill, "" none), cover, color; NULL: a page with no album */
	const char *artist;       /* "" none */
	const char *meta;         /* "2017 · 41 min" */
	const char *brief;        /* the poster's, after the artist on its line: "2017"; "" none */
	bool own;                 /* it has the button of its own */
	bool green;               /* Play is Spotify's green, not the accent */
} albumhdr_text_t;
/* Builds the layout chosen, if it is another than was, and puts the album in it. The page's own button is as it was
 * made: the page paints it after (own_icon). */
void albumhdr_set(albumhdr_t *h, const albumhdr_text_t *t);
/* Takes everything out again, the bar's icons too: another header is shown in the list's. */
void albumhdr_clear(albumhdr_t *h);
/* Play, as the page's queue has it (playbtn_state): after albumhdr_set, which may have made it anew, and as it changes. */
void albumhdr_set_play(albumhdr_t *h, playbtn_t st);
/* The buttons, shown or not (songs still on their way); more in the bar stays. */
void albumhdr_show_buttons(albumhdr_t *h, bool on);
/* The first row under what is known before the songs are: a ring or a line stands below it. */
int32_t albumhdr_wait_y(const albumhdr_t *h);
/* The backdrop for the cover of this key ("": a plain page) and dominant colour, and what changes over it; line: the
 * hairline at the foot. Cheap when nothing changed (a bind builds only for a cover no buffer holds). */
void albumhdr_bind_bg(albumhdr_t *h, const char *key, uint32_t color, bool line);
/* The list scrolled. */
void albumhdr_scrolled(albumhdr_t *h);
/* The page's hero_begin and hero_end (nav.h): the cover flies from where it was tapped. A poster's is the backdrop, with
 * none to fly: false, and the page slides. */
bool albumhdr_hero_begin(albumhdr_t *h, hero_target_t *out);
void albumhdr_hero_end(albumhdr_t *h);
/* The role of an icon in the page's own button at rest. */
role_t albumhdr_own_role(const albumhdr_t *h);

#endif
