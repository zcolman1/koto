/* Row construction shared by the list screens. Rows are made once (by the
 * vlist) and only re-bound on scroll: binding sets text, roles and cover
 * pixels, and allocates nothing. Every row is opaque, on ROLE_BG (pressed:
 * ROLE_SURFACE), its colours shared styles that follow an appearance switch.
 * Child order is fixed: lead (cover art or number), title, sub line,
 * right-aligned text, then the hairline (1 px ROLE_SEP along the row's bottom,
 * from where its text starts, spec 4.4). */
#ifndef R1_UI_ROWS_H
#define R1_UI_ROWS_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/library/library.h"
#include "src/ui/style.h"

/* An art row's text starts here, after the 64 px cover at x KIT_MARGIN (spec 6.4). */
#define ROWS_TEXT_X 106
/* A right-hand duration's label ("10:00:00" in type_secondary is the widest); it ends at the margin. */
#define ROWS_RIGHT_W 80
/* What a title beside that label leaves free at the row's end: the text as set (at most ROWS_RIGHT_W) and the gap; 0
 * with none. Every digit counts the same, so most tracks' titles end at one place and a bind while scrolling seldom
 * changes a width. */
int32_t rows_right_room(const char *right);

/* The 480 x (800 - status bar - header) area under the header, down to the screen bottom, for a
 * vlist (its bottom pad clears the mini player). */
lv_obj_t *rows_body(lv_obj_t *root);
/* Sets the text of the title label of a nav_header. */
void rows_header_title(lv_obj_t *header, const char *text);

/* Once, at start-up after style_init: on every appearance switch each live list binds its rows
 * again (vlist_rebind_all), so the covers' corners are blended into the new background. */
void rows_init(void);

/* make_row callbacks for vlist_create. Album/text/grid/grouped rows follow the
 * row width, set by vlist_set_right_inset; their ud is unused. Track/track_art rows
 * follow it too. Numbered rows ignore ud. All are
 * KIT_ROW_H tall but the book row (KIT_ROW_BOOK_H). */
lv_obj_t *rows_make_album(void *ud, lv_obj_t *parent); /* 64 px art, title, line, format badge */
lv_obj_t *rows_make_text(void *ud, lv_obj_t *parent); /* title, line, from x KIT_MARGIN */
lv_obj_t *rows_make_track(void *ud, lv_obj_t *parent); /* title, line, duration */
lv_obj_t *rows_make_track_art(void *ud, lv_obj_t *parent); /* 64 px art, title, line, duration */
/* Number (a 44 px column at x KIT_MARGIN), title from x 68, duration. A row bound with
 * ROLE_ACCENT (the playing track) shows the level icon in place of its number. */
lv_obj_t *rows_make_numbered(void *ud, lv_obj_t *parent);
/* A grid row of ROWS_GRID_H: two clickable cells (children 0 and 1), each a
 * 220 px cover (scaled to fit the available width), title and artist. */
#define ROWS_GRID_H 300
#define ROWS_GRID_GAP 8 /* between its two covers */
lv_obj_t *rows_make_album_pair(void *ud, lv_obj_t *parent);
/* The right cell's title and artist end clear px short of the cell (0: at its edge), so text stays out from under
 * what lies over the grid's right edge (Albums' A-Z pill); the cover keeps its width. Call it as the row binds. */
void rows_album_pair_text_clear(lv_obj_t *row, int32_t clear);
/* Moves a text row's title, line and hairline to start at x, for a lead slot before them. */
void rows_text_inset(lv_obj_t *row, int32_t x);
/* A row's hairline from x to its right edge, at its bottom; for rows a screen makes itself. */
lv_obj_t *rows_line(lv_obj_t *row, int32_t x);

/* A row over a backdrop (the album and artist pages' whole-page reach), behind_rgb its average colour (0xRRGGBB, as
 * shown): the hairline ROLE_TEXT at about 13 % and a press a translucent ROLE_TEXT fill (no opaque press), so the
 * backdrop shows between and under the rows; the art's corners rounded against behind_rgb (from its next bind). A grid
 * row's cells each. behind_rgb 0 restores the normal look. Cheap to repeat at every bind. */
void rows_set_over_backdrop(lv_obj_t *row, uint32_t behind_rgb);
/* A hairline (rows_line's, or a header's kit_hairline) as over a backdrop, or (false) back on ROLE_SEP. */
void rows_line_over(lv_obj_t *line, bool over);

/* One row type for an artist's tracks, which beside the A-Z strip show as an album header
 * (64 px cover, title, line), a two-line track (title, album, duration) or a numbered track
 * (number, title, duration). A bind picks the form and moves the labels into it; the header
 * is on ROLE_SURFACE (pressed: ROLE_PRESSED) without a hairline, the tracks as other rows. */
lv_obj_t *rows_make_grouped(void *ud, lv_obj_t *parent);
void rows_bind_group_header(lv_obj_t *row, const lib_album_t *a, const char *line);
/* sub NULL or "": the title alone, as the numbered form is without a number. */
void rows_bind_group_track(lv_obj_t *row, const char *title, role_t title_role, const char *sub, const char *right);
void rows_bind_group_numbered(lv_obj_t *row, const char *number, const char *title, role_t title_role, const char *right);
/* A heading without art (an album page's "Disc 2", its line under it): a band on ROLE_SURFACE, or over a backdrop
 * (behind_rgb not 0) ROLE_TEXT faint, with no hairline and no pressed look. The caller ignores taps on it, and does
 * not call rows_set_over_backdrop on it afterwards (that gives it a press); a track bound into the row again takes
 * rows_set_over_backdrop after its bind, as group_bg resets the press. */
/* A grouped track row's hairline on or off (off above a heading, whose band divides them); a bind turns it on. */
void rows_group_line(lv_obj_t *row, bool on);
void rows_bind_group_heading(lv_obj_t *row, const char *title, const char *line, uint32_t behind_rgb);

/* An album's art: a size x size lv_image that owns its pixels (freed with
 * it), at first a flat ROLE_PRESSED. Its corners are rounded into the pixels
 * (8 at 64 px, 10 up to 220) against the colour of what it sits on, ROLE_BG
 * unless set. */
lv_obj_t *rows_art_create(lv_obj_t *parent, int size);
/* The same from the size thumbnail, its pixels cap x cap (cap <= size): it is never shown larger than cap, and every
 * size under the thumbnail's is scaled from it once at bind. */
lv_obj_t *rows_art_create_capped(lv_obj_t *parent, int size, int cap);
/* Circular artist portrait or ordinary cover, before binding. */
void rows_art_circle(lv_obj_t *art, bool circle);
/* Shows a's cover from the thumbnail loader (thumbs_copy). Until it is
 * loaded (or when it cannot be), a fill of a's colour, else ROLE_PRESSED;
 * an album without a cover, or a NULL, is a flat ROLE_PRESSED. A bind after
 * an appearance switch copies and rounds again. True when what it shows changed. */
bool rows_art_bind(lv_obj_t *art, const lib_album_t *a);
/* The role of what the art sits on, for its corners (from the next bind). */
void rows_art_set_bg(lv_obj_t *art, role_t bg);
/* Or the colour (0xRRGGBB, night-tinted as shown) of what it sits on, a backdrop's average; 0 the role again. */
void rows_art_set_bg_rgb(lv_obj_t *art, uint32_t rgb);
/* Rounds a bound cover's corners again, now, against the pixels behind it: the art's top-left at (x, y) of a stride x h
 * RGB565 frame (a page's backdrop, which scrolls with it). Nothing is kept of the frame. Bind first: a bind that
 * rounds again rounds against the flat colour. */
void rows_art_round_over(lv_obj_t *art, const uint16_t *frame, int stride, int h, int x, int y);
/* Draws the art shown x shown px, at most its cap (the size it was made at, unless capped; 1 up): the next bind scales
 * the thumbnail to that once and rounds its corners for it (8 up to 64 px, else 10), so a cover
 * smaller than its thumbnail is never scaled while it draws. */
void rows_art_set_shown(lv_obj_t *art, int shown);
/* Releases the pixel buffers of every rows_art widget under root (a hidden screen), and restores any visible ones
 * under root whose show() did not rebind them. */
void rows_art_release_under(lv_obj_t *root);
void rows_art_restore_under(lv_obj_t *root);
/* For a page gone back to: its covers on the screen that left the cache meanwhile (an album page's large one takes the
 * place of several) are read now, so that they are in its first frame, for a bounded time. */
void rows_art_load_under(lv_obj_t *root);

/* A 5 px progress bar (ROLE_ACCENT on ROLE_PRESSED); rows_bar_set fills done of total. */
lv_obj_t *rows_bar_create(lv_obj_t *parent, int x, int y, int w);
void rows_bar_set(lv_obj_t *bar, uint64_t done, uint64_t total);

/* An audiobook row: 64 px art, title, "author · time left" (or "Finished", or the total
 * when not started) and, under them, a progress bar (child 5). */
lv_obj_t *rows_make_book(void *ud, lv_obj_t *parent);
/* saved NULL: not started. The progress is read from the book's files (bookload_progress). */
void rows_bind_book(lv_obj_t *row, const lib_book_t *b, const userdata_book_t *saved);
/* rows_bind_book with lead in place of the author ("Book 2"); "" leaves the state alone ("3 h 10 min left"). */
void rows_bind_book_lead(lv_obj_t *row, const lib_book_t *b, const userdata_book_t *saved, const char *lead);
/* The art of a book's cover (a NULL book is flat). */
void rows_art_bind_book(lv_obj_t *art, const lib_book_t *b);

/* NULL leaves a label as it is. The title takes title_role (ROLE_TEXT, or ROLE_ACCENT for the
 * playing track or the chosen item). An album row's badge shows only when right is not "". */
void rows_bind(lv_obj_t *row, const char *lead, const char *title, role_t title_role, const char *sub, const char *right);
/* Empties every label (and flattens the art), for a row whose data could not be fetched. */
void rows_clear(lv_obj_t *row);
/* With the art. */
void rows_bind_album(lv_obj_t *row, const lib_album_t *a);
/* Art, title and artist only, for the all-albums list (the album page has the rest). */
void rows_bind_album_brief(lv_obj_t *row, const lib_album_t *a);

/* Fills cell 0 or 1 of a grid row; a NULL album hides the cell (the odd one
 * out, or a failed fetch). The second line is line, or the album's artist when
 * line is NULL. Allocates nothing. */
void rows_bind_album_cell(lv_obj_t *row, int cell, const lib_album_t *a, const char *line);

/* A long press on a row (or an album cell) calls fn with it; a short click is
 * the screen's own SHORT_CLICKED handler, so a long press never plays. */
void rows_on_long_press(lv_obj_t *row, void (*fn)(lv_obj_t *row));

/* Makes a track (key: its path relative to the root) or an album (its identity) a favourite, or no more one, and
 * toasts it, or why it could not. True when it was saved. */
bool rows_set_favourite(const char *key, bool album, bool on);

/* The long-press sheet of a track or an album: its title, "Play next", "Add to queue" (the track, or the album's
 * tracks in album order: ui_actions_t.queue_add), "Add to Favourites" or "Remove from Favourites", and Cancel. The
 * favourite choice is saved in user.db and toasted; changed (may be NULL) is called after a saved change, with the
 * sheet closed. */
void rows_track_sheet(const lib_track_t *t, void (*changed)(void));
void rows_album_sheet(const lib_album_t *a, void (*changed)(void));
/* A file playlist's track omits the Go to rows and Cancel. The last row, "Remove from playlist",
 * calls remove() with the sheet closed. */
void rows_playlist_track_sheet(const lib_track_t *t, void (*changed)(void), void (*remove)(void));
/* A track in Folders: rows_track_sheet's rows and a red "Delete" (under them) for the file at abs_path. */
void rows_file_sheet(const lib_track_t *t, const char *abs_path);
/* The queue sheet (Play next, Add to queue, Add to playlist...) for every track the query lists. */
void rows_tracks_sheet(const char *title, const lib_track_query_t *q);
/* A sheet of paths with no favourite (a playlist, an artist, a folder, a file not scanned yet): "Play next",
 * "Add to queue" for the n paths (absolute; copied), and, when deletable, "Delete" for abs_path (Folders only; the
 * confirm sheet follows). n 0 without Delete: no sheet; with it, the queue rows are dim. */
void rows_paths_sheet(const char *title, char *const *paths, size_t n, bool deletable, const char *abs_path);
/* A folder's sheet in Folders: rows_paths_sheet's, but the paths are not known yet. The queue rows are dim unless
 * any; choosing one calls gather(abs_path, &paths) for the paths (n of them, malloc'd, freed with
 * library_free_paths) and queues them. Delete is for abs_path. */
void rows_folder_sheet(const char *title, bool any, size_t (*gather)(const char *abs_path, char ***paths), const char *abs_path);
/* Delete's confirm for abs_path (a file or a folder): "Delete 'x'?" with "Counting…" while the worker counts ("Waiting
 * for the copy…" while a Files copy runs ahead of the count), then the files and size; Delete there deletes it (fileop_delete). Folders' and Files' hold sheets open it. */
void rows_delete_confirm(const char *abs_path);
/* ui_fileop_counted for the open Delete confirm: fills in its count (ignored when it is not for this path). */
void rows_fileop_counted(const char *abs_path, size_t files, uint64_t bytes, bool ok);
/* The copies a Delete's count waited behind have ended: its open confirm says "Counting…" again. */
void rows_delete_waiting_ended(void);

/* Plays the whole query from `start` (shuffle -1 keep, 0 off, 1 on); n paths are built with
 * library_track_paths and freed after the call. */
void rows_play(const lib_track_query_t *q, size_t start, int shuffle, const char *label);

/* An audiobook grid row of ROWS_GRID_H: two clickable cells (children 0 and 1), laid out as an
 * album pair's (a 220 px cover, the title, the author) with a 5 px progress bar under the cover. */
lv_obj_t *rows_make_book_pair(void *ud, lv_obj_t *parent);
/* Fills cell 0 or 1; a NULL book hides the cell. saved NULL: not started. Allocates nothing. */
void rows_bind_book_cell(lv_obj_t *row, int cell, const lib_book_t *b, const userdata_book_t *saved);

/* Which corners of the art are rounded, from the next bind: bit 0 top-left, 1 top-right, 2 bottom-left,
 * 3 bottom-right (0xF, all, at first). An unmasked corner keeps the cover's square corner, so tiles
 * of a mosaic meet without gaps. */
void rows_art_set_corners(lv_obj_t *art, uint8_t mask);
/* An album row (rows_make_album) with a ROLE_TEXT_FAINT chevron at the right margin, which its title,
 * line and badge end before. Off at first. */
void rows_album_set_chevron(lv_obj_t *row, bool on);

/* A full-width row that leads somewhere (the artist page's All tracks), on an album row's grid: a ROLE_TEXT_DIM glyph
 * centred where an album row's 64 px cover is, from ROWS_TEXT_X a title and, after it on the same line, a dim part (a
 * count), then a ROLE_TEXT_FAINT chevron. Its hairline starts at KIT_MARGIN, as a page header's (a section's end).
 * Over a backdrop as the other rows (rows_set_over_backdrop). */
lv_obj_t *rows_make_link(lv_obj_t *parent, const char *glyph);
void rows_bind_link(lv_obj_t *row, const char *title, const char *after);

#endif
