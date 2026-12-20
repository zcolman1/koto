#include "src/ui/trackmeta.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/spproto.h"
#include "src/ui/thumbs.h"
#include "src/ui/ui.h"

bool ui_is_stream(const char *path) {
	return sp_service_of(path) < SVC_COUNT;
}

bool ui_track_meta_art(const char *path, lib_track_t *out) {
	if (!ui_track_meta(path, out)) return false;
	const ui_actions_t *a = ui_actions();
	if (out->cover[0] && ui_is_stream(path) && a && a->sp_cover) a->sp_cover(out->cover);
	if (!out->color) out->color = thumbs_color(out->cover); /* not the library's: the cover's own, once it was read */
	return true;
}

bool ui_track_meta(const char *path, lib_track_t *out) {
	if (!path) return false;
	const ui_actions_t *a = ui_actions();
	if (ui_is_stream(path)) return a && a->track_meta && a->track_meta(path, out);
	library_t *lib = ui_library();
	if (lib && library_track_by_path(lib, path, out)) return true;
	return a && a->track_meta && a->track_meta(path, out); /* the episode queued (its file is not the library's) */
}

bool ui_is_station(const char *path) {
	return path && strncmp(path, "radio:", 6) == 0;
}

const char *ui_station_line(const char *path, const char *name, bool *busy) {
	if (busy) *busy = false;
	const ui_actions_t *a = ui_actions();
	if (!ui_is_station(path) || !a || !a->radio_state) return name;
	ui_radio_t r;
	a->radio_state(&r);
	if (strcmp(r.uuid, path + 6) != 0) return name; /* not the station last started */
	if (busy) *busy = r.play == UI_RADIO_CONNECTING || r.play == UI_RADIO_RECONNECTING;
	if (r.play == UI_RADIO_CONNECTING) return tr("Connecting\xe2\x80\xa6");
	if (r.play == UI_RADIO_RECONNECTING) return tr("Reconnecting\xe2\x80\xa6");
	return name;
}

bool ui_cover_key(const char *path, const char *book, char *out, size_t n) {
	if (!n) return false;
	out[0] = '\0';
	library_t *lib = ui_library();
	lib_book_t bk;
	lib_track_t t;
	if (book && book[0] && lib && library_book_by_key(lib, book, &bk)) snprintf(out, n, "%s", bk.cover);
	else if (path && ui_track_meta_art(path, &t)) snprintf(out, n, "%s", t.cover);
	return out[0] != '\0';
}
