#include "src/ui/recapplay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "src/library/plfile.h"

#define TOP_N 100

recap_pl_t recap_make_playlist(library_t *lib, userdata_t *ud, recap_period_t p, int64_t *id) {
	*id = 0;
	if (!lib || !ud) return RECAP_PL_ERROR;
	char name[128];
	recap_playlist_name(p, name, sizeof name);
	int64_t have = library_playlist_find(lib, name);
	if (have) {
		*id = have;
		return RECAP_PL_EXISTS;
	}

	char from[11], to[11];
	recap_range(p, from, to);
	ud_top_row_t *rows = malloc(TOP_N * sizeof *rows);
	char (*abs)[1100] = malloc(TOP_N * sizeof *abs);
	const char *ptrs[TOP_N];
	if (!rows || !abs) {
		free(rows);
		free(abs);
		return RECAP_PL_ERROR;
	}
	size_t n = userdata_recap_top(ud, UD_TOP_SONGS, from, to, rows, TOP_N), k = 0;
	const char *root = library_root(lib);
	for (size_t i = 0; i < n; i++) {
		struct stat st;
		if (!rows[i].path[0]) continue; /* did not fit */
		snprintf(abs[k], sizeof abs[k], "%s/%s", root, rows[i].path);
		if (stat(abs[k], &st) != 0 || !S_ISREG(st.st_mode)) continue;
		ptrs[k] = abs[k];
		k++;
	}
	free(rows);

	recap_pl_t r = RECAP_PL_ERROR;
	char path[1200];
	if (k == 0) {
		r = RECAP_PL_EMPTY;
	} else {
		pl_err_t err = plfile_create(root, name, path, sizeof path);
		if (err == PL_EXISTS) {
			r = RECAP_PL_EXISTS;
			*id = library_playlist_find(lib, name);
		} else if (err == PL_OK) {
			plfile_t pf;
			size_t added = 0;
			err = plfile_load(path, root, &pf);
			if (err == PL_OK) added = plfile_add(&pf, ptrs, k, NULL, &err);
			if (err == PL_OK && added) err = plfile_save(&pf, root, library_extinf, lib);
			else if (err == PL_OK) err = PL_IO;
			plfile_free(&pf);
			if (err == PL_OK) {
				/* 0: the row could not be made; -1: pending, the next scan's end records it */
				int64_t sid = library_playlist_saved(lib, path);
				if (sid == 0) fprintf(stderr, "playlist row not saved: %s\n", path);
				*id = sid > 0 ? sid : 0;
				r = RECAP_PL_MADE;
			} else {
				plfile_delete(path);
			}
		}
	}
	free(abs);
	return r;
}
