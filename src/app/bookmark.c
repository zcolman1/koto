#include "src/app/bookmark.h"

#include <string.h>

static const struct {
	const char *name;
	uint64_t minute_ms, hour_ms; /* after a pause of a minute or more, and of an hour or more */
} rewinds[BOOKMARK_REWIND_COUNT] = {
	[BOOKMARK_REWIND_OFF] = {"off", 0, 0},
	[BOOKMARK_REWIND_SHORT] = {"short", 2000, 10000},
	[BOOKMARK_REWIND_LONG] = {"long", 10000, 30000},
};

bookmark_rewind_t bookmark_rewind_parse(const char *pref) {
	for (int i = 0; pref && i < BOOKMARK_REWIND_COUNT; i++)
		if (strcmp(pref, rewinds[i].name) == 0) return (bookmark_rewind_t)i;
	return BOOKMARK_REWIND_SHORT;
}

const char *bookmark_rewind_name(bookmark_rewind_t r) {
	return rewinds[r].name;
}

uint64_t bookmark_resume_ms(uint64_t pos_ms, int64_t paused_at, int64_t now, bookmark_rewind_t rewind) {
	/* The R1's clock is wrong but advances: a pause of 0 or less is the
	 * clock going backwards, not a pause. */
	if (paused_at == 0 || now <= paused_at) return pos_ms;
	int64_t paused = now - paused_at;
	uint64_t back = paused >= 3600 ? rewinds[rewind].hour_ms : paused >= 60 ? rewinds[rewind].minute_ms : 0;
	return pos_ms > back ? pos_ms - back : 0;
}

bool bookmark_finished(size_t file_index, size_t files, uint64_t pos_ms, uint64_t file_ms) {
	if (files == 0 || file_index != files - 1 || file_ms == 0) return false;
	return pos_ms + BOOK_FINISH_MS >= file_ms;
}

bool bookmark_end_finishes(bool played_out, bool failed, long index, size_t files) {
	return played_out && !failed && files > 0 && index >= 0 && (size_t)index == files - 1;
}

void bookmark_start(const userdata_book_t *saved, bool have, char *const *rels, size_t n, int64_t now,
					bookmark_rewind_t rewind, size_t *index, uint64_t *pos_ms) {
	*index = 0;
	*pos_ms = 0;
	if (!have || !saved || saved->finished) return;
	for (size_t i = 0; i < n; i++) {
		if (rels[i] && strcmp(rels[i], saved->file) == 0) {
			*index = i;
			*pos_ms = bookmark_resume_ms(saved->pos_ms, saved->paused_at, now, rewind);
			return;
		}
	}
}

bool bookmark_near(size_t file_a, uint64_t ms_a, size_t file_b, uint64_t ms_b) {
	if (file_a != file_b) return false;
	return (ms_a > ms_b ? ms_a - ms_b : ms_b - ms_a) <= BOOKMARK_NEAR_MS;
}

int bookmark_place_cmp(size_t file_a, uint64_t ms_a, size_t file_b, uint64_t ms_b) {
	if (file_a != file_b) return file_a < file_b ? -1 : 1;
	return ms_a < ms_b ? -1 : ms_a > ms_b ? 1 : 0;
}

uint64_t bookmark_clamp_ms(uint64_t ms, uint64_t chapter_file_ms, uint64_t chapter_dur_ms) {
	if (chapter_dur_ms > 0 && ms >= chapter_file_ms + chapter_dur_ms) return chapter_file_ms;
	return ms;
}
