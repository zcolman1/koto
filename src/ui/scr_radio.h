#ifndef R1_UI_SCR_RADIO_H
#define R1_UI_SCR_RADIO_H

#include "lvgl.h"
#include "src/ui/style.h"
#include "src/ui/ui.h"

/* Builds and registers the Radio page (SCR_RADIO; spec Part 5b §4), opened from Online: the large title, Edit (with
 * stations saved) and the search button in the bar, then the saved stations in order, each with its logo (the radio
 * icon while it has none), its name and "Netherlands · MP3 128 kbps". A tap plays the station, every saved one
 * queued from it, and opens Now Playing; a hold offers "Remove from Radio". Edit shows drag handles: a drag moves a
 * station, Done (or leaving the page) saves the order. None saved: "No stations yet" and a Search row. */
void radio_page_create(void);
/* ui_radio_changed: the page reads the stations again (while shown, and not in Edit). */
void radio_page_changed(void);

/* A station's row, for the Radio and search pages (KIT_ROW_H tall): the 64 px logo at x KIT_MARGIN (the radio icon
 * while there is none), the name and the line, and a 64 px target at the right end (child RADIO_ROW_SIDE), hidden
 * at first, holding one glyph (radio_row_side). */
#define RADIO_ROW_SIDE 5
lv_obj_t *radio_row_make(lv_obj_t *parent);
/* st NULL empties the row. The name takes title_role (ROLE_ACCENT: the station playing). */
void radio_row_bind(lv_obj_t *row, const ui_station_t *st, role_t title_role);
/* The side target shows glyph (an icons_r28 or icons_r24 ICON_*, as font) in role; NULL hides it. */
void radio_row_side(lv_obj_t *row, const lv_font_t *font, const char *glyph, role_t role);
/* The station plays (ui_actions_t.radio_play) and Now Playing opens. */
void radio_row_play(const char *uuid);

#endif
