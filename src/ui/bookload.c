#include "src/ui/bookload.h"

#include <stdlib.h>

#include "src/ui/bookprog.h"
#include "src/ui/ui.h"

void bookload_progress(library_t *lib, const lib_book_t *book, const userdata_book_t *saved, uint64_t *done, uint64_t *total) {
	*done = 0;
	*total = book->duration_ms;
	if (!saved || !lib || book->files <= 0) return;
	if (saved->finished) {
		*done = *total;
		return;
	}
	size_t n = (size_t)book->files;
	lib_track_query_t q = {.scope = LIB_TRACKS_BOOK, .id = book->album_id};
	lib_track_t *t = malloc(n * sizeof *t);
	uint64_t *dur = malloc(n * sizeof *dur);
	char (*rel)[512] = malloc(n * sizeof *rel);
	const char **rp = malloc(n * sizeof *rp);
	if (t && dur && rel && rp) {
		n = library_tracks(lib, &q, 0, n, t);
		for (size_t i = 0; i < n; i++) {
			dur[i] = t[i].duration_ms;
			rp[i] = library_rel(lib, t[i].path, rel[i], sizeof rel[i]) ? rel[i] : NULL;
		}
		if (n) bookprog_compute(dur, rp, n, saved, done, total);
	}
	free(t);
	free(dur);
	free(rel);
	free(rp);
}

bool bookload_latest(library_t *lib, char *key, size_t cap, userdata_book_t *saved, lib_book_t *book) {
	userdata_t *ud = ui_userdata();
	if (!lib || !ud) return false;
	for (size_t skip = 0; userdata_book_latest(ud, skip, key, cap, saved); skip++)
		if (library_book_by_key(lib, key, book)) return true;
	return false;
}
