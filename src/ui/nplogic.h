/* Pure Now Playing and Queue logic: colours, seek bar maths, labels, drag-reorder maths.
 * No LVGL. */
#ifndef R1_UI_NPLOGIC_H
#define R1_UI_NPLOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/decoders/tags.h"
#include "src/ui/ui.h"

int np_luma(uint32_t rgb); /* (30 R + 59 G + 11 B) / 100 */
/* The cover's dominant colour lightened 12% toward white per step until its luma reaches 150
 * (at most 20 steps). 0 (no cover) gives the dark palette's accent. */
uint32_t np_accent(uint32_t dominant);
/* The dominant colour mixed toward appearance a's bg, per channel, truncating: 55% in dark, 70% in
 * light. 0 gives that bg. */
uint32_t np_tint(uint32_t dominant, appearance_t a);
/* The mini player's flat cover colour: np_tint, moved toward black (dark) or white (light) only as far as its two
 * lines (text, mini_line) need for NP_READABLE_CONTRAST over it, dithered to RGB565 either way. */
#define NP_READABLE_CONTRAST 4.6
uint32_t np_mini_tint(uint32_t dominant, appearance_t a);
/* The same for Now Playing's page and its text (text, text_dim): the gradient's top and the flat cover colour. */
uint32_t np_page_tint(uint32_t dominant, appearance_t a);
/* The WCAG luminance a background behind Now Playing's text must stay within (backdrop_page's bounds): in dark, at most
 * what keeps text_dim at NP_BLUR_CONTRAST; in light, at least that (the other end 0 or 1). The margin over 4.5 is
 * for the blur's upscale, whose blends and dither can land a level past a bound (4.73 at worst, swept). */
#define NP_BLUR_CONTRAST 4.9
void np_page_lum(appearance_t a, double *min_lum, double *max_lum);
/* The percent of the blurred cover in Now Playing's background, the rest bg (then held within np_page_lum). */
#define NP_BLUR_KEEP_DARK 45
#define NP_BLUR_KEEP_LIGHT 50
/* The percent for a Strength (0..100, 50 the defaults above; np_sets): how much of the cover shows, so more is more of
 * its colour in either appearance (in dark the page goes brighter as it rises, in light deeper). */
int np_blur_keep(int strength, appearance_t a);
/* Now Playing's own, for its second lines in np_dim (album pages keep text_dim and the np_page_* above). In light,
 * np_dim is darker, so the page may go darker: np_player_lum's floor is for colours, while greys are lifted to
 * np_player_grey_lum (np_page_lum's floor, 0 in dark), so a grey cover's page stays light. np_player_keep: in light
 * more of the cover than np_blur_keep (40 .. 75 .. 95 for Strength 0 .. 50 .. 100), in dark the same. */
uint32_t np_player_tint(uint32_t dominant, appearance_t a);
void np_player_lum(appearance_t a, double *min_lum, double *max_lum);
double np_player_grey_lum(appearance_t a);
int np_player_keep(int strength, appearance_t a);
/* Per channel, pct percent of b, the rest a. */
uint32_t np_rgb_mix(uint32_t a, uint32_t b, int pct);
/* Now Playing's background (the pref ui.np): the cover's colour fading down the whole page (the default), the cover
 * blurred, its colour flat, plain bg, the blurred cover in two of its colours, or a mesh of its most vivid ones. */
typedef enum { NP_BG_GRADIENT, NP_BG_BLUR, NP_BG_COLOUR, NP_BG_PLAIN, NP_BG_DUOTONE, NP_BG_MESH, NP_BG_COUNT } np_bg_t;
np_bg_t np_bg_parse(const char *s);  /* "blur", "colour", "plain", "duotone", "mesh", else (unset too) the gradient */
const char *np_bg_name(np_bg_t t); /* what np_bg_parse reads back */
const char *np_bg_label(np_bg_t t); /* what Settings calls it: "Gradient", "Blurred cover", ...; English and marked for translation, the caller tr()s it */
/* RGB565 w x h: `top` above y0, `bottom` from y1, linear between, 4x4 Bayer dither. */
void np_gradient(uint16_t *px, int w, int h, uint32_t top, uint32_t bottom, int y0, int y1);
/* Rows row0 .. row0 + rows - 1 of np_gradient's w x h image (px points to row 0). */
void np_gradient_rows(uint16_t *px, int w, int h, int row0, int rows, uint32_t top, uint32_t bottom, int y0, int y1);
uint64_t np_seek_ms(int32_t x, int32_t bar_x, int32_t bar_w, uint64_t duration_ms); /* clamped; 0 when duration 0 */
int32_t np_seek_fill(uint64_t ms, uint64_t duration_ms, int32_t bar_w);              /* 0..bar_w */
/* lib_fmt when non-empty ("AAC 256k", "FLAC 16/44.1"); else for a DSD source "DSD64" or
 * "DSD128" from the DoP rate, "DSD" played as PCM; else "<bits>/<kHz>" from the output
 * format ("16/44.1", "24/96"), else "". */
void np_format_label(char *out, size_t cap, const char *lib_fmt, uint32_t rate, uint8_t bits, bool dsd, bool dop);
/* Now Playing's badge: `label` without its first word, the codec, which Info names ("FLAC 16/44.1" -> "16/44.1",
 * "MP3 128 kbps" -> "128 kbps"); one word ("DSD64", "LDAC") as it is. Short, so the source line keeps its room. */
void np_badge_text(char *out, size_t cap, const char *label);
/* Tracks after the playing row, or the whole queue when no row is playing. */
size_t np_queue_remaining(size_t current, size_t count);
/* "23 tracks · 1 h 42 min", "1 track · 4 min"; minutes rounded to nearest, at least 1 when
 * total_ms > 0; known false: count only. */
void np_queue_line(char *out, size_t cap, size_t tracks, uint64_t total_ms, bool known);
/* The line in its place while the queue's last track plays: what comes after it under `repeat` (a repeat_t).
 * A station never ends, so its line says only where it is. */
const char *np_queue_last_text(int repeat, bool station);
/* The Chapters sheet's line: "24 · 11 h 52 min", "3 · 38 min", "3 · 6 s" under a minute (as
 * np_queue_line rounds, seconds to the nearest and at least 1); the count alone for a total of 0. */
void np_chapters_line(char *out, size_t cap, size_t chapters, uint64_t total_ms);
/* While row `from` is lifted over drop slot `to`: the queue position row i shows. */
size_t np_drag_map(size_t i, size_t from, size_t to);
/* The Queue's rows are the queue without the playing track (cur, SIZE_MAX for none): row i's position, and where
 * CMD_MOVE puts row `from`'s track to have it at row `to`. Between the last played and the first to come it is one
 * to come. */
size_t np_queue_pos(size_t row, size_t cur);
size_t np_queue_drop(size_t from, size_t to, size_t cur);
size_t np_drop_slot(int32_t content_y, int32_t row_h, size_t n); /* clamped to n - 1 */
/* 0 outside the 80 px bands at each edge, growing linearly to +-24 px per 16 ms tick at the
 * very edge: negative at the top, positive at the bottom. */
int32_t np_autoscroll(int32_t y, int32_t top, int32_t bottom);
/* The Queue sheet's top while a finger moves it dy px along its swipe: opening (a swipe up),
 * h - dy; closing (a swipe down), dy. Clamped to [0, h]. */
int32_t np_sheet_y(bool opening, int32_t dy, int32_t h);

/* The queue position the engine plays after `current`: current + 1, or `current` under REPEAT_ONE;
 * at the end, 0 under REPEAT_ALL, `current` under REPEAT_ONE, SIZE_MAX (none) under REPEAT_OFF.
 * SIZE_MAX too for an empty queue or a `current` outside it. `repeat` is a repeat_t. */
size_t np_up_next(size_t current, size_t count, int repeat);
/* The queue position a swipe goes to from `current`, dir > 0 on and < 0 back, as the engine's Next and Previous do:
 * one over, past an end the other end under REPEAT_ALL (REPEAT_ONE does not hold a skip) or with wrap (a queue of
 * stations, which goes round, but never from a station alone to itself); SIZE_MAX when there is none. */
size_t np_skip_to(size_t current, size_t count, int repeat, int dir, bool wrap);
/* The Up next bar's line: "Title \xC2\xB7 Artist", the title alone when the artist is NULL or "",
 * "End of queue" when the title is NULL. */
void np_up_next_text(char *out, size_t cap, const char *title, const char *artist);

/* A Now Playing title dist px wider than its line, in one round of its scroll: still at its start for
 * NP_TITLE_WAIT_MS, scrolled left at NP_TITLE_SPEED px a second, still at its end for NP_TITLE_WAIT_MS; the next
 * round starts back at its start (a jump, not a scroll back). */
#define NP_TITLE_WAIT_MS 2000
#define NP_TITLE_SPEED 60 /* LVGL's own label scroll's 40 is slow on the R1 */
uint32_t np_title_round_ms(int32_t dist);
/* The title's x in its line at t ms into a round (0 at its start, -dist at its end). */
int32_t np_title_x(int32_t t, int32_t dist);

/* One line of the Info sheet: a label and its value; label "" makes value a section heading ("FILE"). */
typedef struct {
	char label[64];
	char value[256];
} np_info_row_t;
#define NP_INFO_ROWS 14 /* the most any of the three gives (a file's 13) */

/* The Info sheet for a file, at most cap rows; the count. FILE: Album (when tagged), Format
 * ("FLAC Â· 16 bit Â· 44.1 kHz"; lossy "AAC Â· 256 kbps Â· 44.1 kHz"), Channels ("Stereo",
 * "Mono", "6 channels"), Length ("4:56"), Size ("34.2 MB", MB = 1 000 000 bytes) and Folder: the file's folder
 * under root ("Music/Artist/Album"; "Card" for the root itself; the whole folder when outside root or root
 * NULL). tags NULL (unreadable): File (its name) and Folder only. Then PLAYBACK, as np_info_output, and
 * ReplayGain ("Track -7.3 dB", "Album -6.9 dB", a line each, each only when known) when np->replaygain is on and
 * the file has any. */
size_t np_info_file(np_info_row_t *rows, size_t cap, const char *path, const char *root, const media_tags_t *tags,
                    uint64_t file_bytes, const ui_np_t *np);
/* A streaming service's track: STREAM: Source (source, "Spotify" or "TIDAL"), Album, Artist, Format ("Spotify 320"), each left out when empty, and
 * Length; then PLAYBACK as np_info_output. */
size_t np_info_stream(np_info_row_t *rows, size_t cap, const char *source, const char *album, const char *artist, const char *format,
                      uint64_t duration_ms, const ui_np_t *np);
/* A radio station: STREAM: Source "Radio", Station (its name), Stream (its line: country and format), each left
 * out when empty or NULL, and Length "Live"; then PLAYBACK as np_info_output. */
size_t np_info_station(np_info_row_t *rows, size_t cap, const char *name, const char *line, const ui_np_t *np);
/* The PLAYBACK heading and its rows at rows[n]; the new count. Output "Bluetooth AAC" (np->codec set), else
 * "Headphones" with Signal "Bit-perfect", "DSP, gain -3.0 dB", "DoP", "DSD as PCM" or "DSD as PCM, DSP gain
 * -3.0 dB"; np->factor 0 (the output is not open yet, so none of that is known): Output "Not open yet" alone.
 * Upsampling "88.2 kHz" when np->factor > 1; Equalizer (the setting's name) when np->eq is set, open or not. */
size_t np_info_output(np_info_row_t *rows, size_t cap, size_t n, const ui_np_t *np);

#endif
