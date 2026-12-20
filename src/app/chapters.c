#include "src/app/chapters.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PREV_RESTART_MS 3000 /* within this much of a chapter's start, previous goes back a chapter */

static void set_title(chapter_t *ch, const char *title, size_t number) {
	if (title && title[0]) {
		/* Too long: cut before the character that would not fit whole. */
		size_t n = strlen(title);
		if (n >= CHAPTER_TITLE) {
			n = CHAPTER_TITLE - 1;
			while (n > 0 && ((unsigned char)title[n] & 0xC0) == 0x80) n--;
		}
		memcpy(ch->title, title, n);
		ch->title[n] = '\0';
	} else {
		snprintf(ch->title, CHAPTER_TITLE, "Chapter %zu", number);
	}
}

/* Whether mark k of f is a chapter start: after the one kept before it (prev;
 * !have: none yet), and inside the file when its length is known. */
static bool mark_usable(const chapter_file_t *f, size_t k, bool have, uint64_t prev) {
	uint64_t m = f->mark_ms[k];
	if (have && m <= prev) return false;
	return f->dur_ms == 0 || m < f->dur_ms;
}

/* Walks the files. With ch NULL it only counts; otherwise it fills ch, which
 * holds the count. Returns the number of chapters. */
static size_t walk(chapter_t *ch, const chapter_file_t *files, size_t n_files, uint64_t *total) {
	size_t n = 0;
	uint64_t book = 0;
	for (size_t i = 0; i < n_files; i++) {
		const chapter_file_t *f = &files[i];
		size_t first = n; /* this file's first chapter */
		bool have = false;
		uint64_t prev = 0;
		for (size_t k = 0; f->mark_ms && f->mark_title && k < f->n_marks; k++) {
			if (!mark_usable(f, k, have, prev)) continue;
			if (!have && f->mark_ms[k] > 0) {
				if (ch) { /* the lead-in before the first mark */
					ch[n] = (chapter_t){.file = i, .file_ms = 0};
					set_title(&ch[n], NULL, n + 1);
				}
				n++;
			}
			if (ch) {
				ch[n] = (chapter_t){.file = i, .file_ms = f->mark_ms[k]};
				set_title(&ch[n], f->mark_title[k], n + 1);
			}
			n++;
			have = true;
			prev = f->mark_ms[k];
		}
		if (!have) { /* no marks: the file is one chapter */
			if (ch) {
				ch[n] = (chapter_t){.file = i, .file_ms = 0};
				set_title(&ch[n], f->fallback, n + 1);
			}
			n++;
		}
		if (ch) {
			for (size_t j = first; j < n; j++) {
				uint64_t end = j + 1 < n ? ch[j + 1].file_ms : f->dur_ms;
				ch[j].book_ms = book + ch[j].file_ms;
				ch[j].dur_ms = end > ch[j].file_ms ? end - ch[j].file_ms : 0;
			}
		}
		book += f->dur_ms;
	}
	*total = book;
	return n;
}

bool chapters_build(chapters_t *out, const chapter_file_t *files, size_t n_files) {
	*out = (chapters_t){0};
	uint64_t total;
	size_t n = walk(NULL, files, n_files, &total);
	if (n == 0) return true;
	chapter_t *ch = malloc(n * sizeof *ch);
	if (!ch) return false;
	walk(ch, files, n_files, &total);
	out->ch = ch;
	out->n = n;
	out->total_ms = total;
	return true;
}

void chapters_free(chapters_t *c) {
	free(c->ch);
	*c = (chapters_t){0};
}

size_t chapters_at(const chapters_t *c, size_t file, uint64_t ms) {
	/* The last chapter starting at or before (file, ms). */
	size_t lo = 0, hi = c->n;
	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		const chapter_t *ch = &c->ch[mid];
		if (ch->file < file || (ch->file == file && ch->file_ms <= ms)) lo = mid + 1;
		else hi = mid;
	}
	return lo ? lo - 1 : 0;
}

uint64_t chapters_book_ms(const chapters_t *c, size_t file, uint64_t ms) {
	if (c->n == 0) return 0;
	const chapter_t *ch = &c->ch[chapters_at(c, file, ms)];
	uint64_t off = ms > ch->file_ms ? ms - ch->file_ms : 0;
	if (ch->dur_ms && off > ch->dur_ms) off = ch->dur_ms;
	uint64_t b = ch->book_ms + off;
	return b > c->total_ms ? c->total_ms : b;
}

book_place_t chapters_place(const chapters_t *c, uint64_t book_ms) {
	if (c->n == 0) return (book_place_t){0, 0};
	if (book_ms > c->total_ms) book_ms = c->total_ms;
	/* The last chapter starting at or before book_ms. */
	size_t lo = 0, hi = c->n;
	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		if (c->ch[mid].book_ms <= book_ms) lo = mid + 1;
		else hi = mid;
	}
	const chapter_t *ch = &c->ch[lo ? lo - 1 : 0];
	return (book_place_t){ch->file, ch->file_ms + (book_ms - ch->book_ms)};
}

static book_place_t start_of(const chapter_t *ch) {
	return (book_place_t){ch->file, ch->file_ms};
}

book_place_t chapters_prev(const chapters_t *c, size_t file, uint64_t ms) {
	if (c->n == 0) return (book_place_t){0, 0};
	size_t i = chapters_at(c, file, ms);
	uint64_t b = chapters_book_ms(c, file, ms); /* clamped to the total: a file of unknown length can end before ch */
	uint64_t heard = b > c->ch[i].book_ms ? b - c->ch[i].book_ms : 0;
	if (heard <= PREV_RESTART_MS && i > 0) i--;
	return start_of(&c->ch[i]);
}

bool chapters_next(const chapters_t *c, size_t file, uint64_t ms, book_place_t *out) {
	if (c->n == 0) return false;
	size_t i = chapters_at(c, file, ms);
	if (i + 1 >= c->n) return false;
	*out = start_of(&c->ch[i + 1]);
	return true;
}

book_place_t chapters_skip(const chapters_t *c, size_t file, uint64_t ms, int64_t delta_ms) {
	uint64_t b = chapters_book_ms(c, file, ms);
	if (delta_ms < 0) {
		uint64_t d = (uint64_t)(-(delta_ms + 1)) + 1; /* safe for INT64_MIN */
		b = d > b ? 0 : b - d;
	} else {
		uint64_t d = (uint64_t)delta_ms;
		b = d > c->total_ms - b ? c->total_ms : b + d;
	}
	return chapters_place(c, b);
}

uint64_t chapters_left_ms(const chapters_t *c, size_t file, uint64_t ms, int speed_x100) {
	uint64_t left = c->total_ms - chapters_book_ms(c, file, ms);
	if (speed_x100 <= 0) speed_x100 = 100;
	return left * 100 / (uint64_t)speed_x100;
}
