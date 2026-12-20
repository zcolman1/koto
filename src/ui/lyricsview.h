/* The lyrics of the playing track, in Now Playing's cover box: plain text that scrolls, or synced lines whose
 * current one is in the text colour and kept a third of the way down. One per Now Playing; LVGL's thread only. */
#ifndef R1_UI_LYRICSVIEW_H
#define R1_UI_LYRICSVIEW_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

typedef struct lyricsview lyricsview_t;

/* The view, hidden, in parent at x, y, w x h; seek(ms) is called for a tap level with a synced line, which goes no
 * further. A hold anywhere in the view, and a tap anywhere else, bubbles up to parent (Now Playing's turn the view
 * off). */
lyricsview_t *lyricsview_create(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, void (*seek)(uint64_t ms));
/* Takes text (malloc'd, owned from now; NULL: "No lyrics for this track") for a new track: parsed, scrolled to the top. */
void lyricsview_set(lyricsview_t *v, char *text);
/* Empty, between tracks or while off: no lines, no text (nothing to flash), the lyrics freed. */
void lyricsview_clear(lyricsview_t *v);
/* The position and play state: the current line follows (the 100 ms timer runs only while shown and playing). */
void lyricsview_position(lyricsview_t *v, uint64_t ms, bool playing);
void lyricsview_show(lyricsview_t *v, bool on);
/* The picture under the lines (RGB565, the view's size, kept by the caller; rewritten in place is fine), or NULL for
 * the flat dark grey. */
/* The view's own colours (the flat box, the white text) as night mode shows them now: at create, and again when the
 * night tint changes. */
void lyricsview_restyle(lyricsview_t *v);
void lyricsview_backdrop(lyricsview_t *v, const lv_image_dsc_t *dsc);
/* Whether a press at (x, y) belongs to the view (shown and inside it): Now Playing's close gesture leaves it alone. */
bool lyricsview_owns_touch(const lyricsview_t *v, int32_t x, int32_t y);

#endif
