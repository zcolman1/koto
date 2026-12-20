#include "src/ui/bookhold.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/library/userdata.h"
#include "src/ui/fmt.h"
#include "src/ui/sheet.h"
#include "src/ui/ui.h"

/* The open sheet's book and what each of its rows does (-1: nothing, 1 Mark as finished, 0 Start
 * again). */
static struct {
	char key[512]; /* lib_book_t.key */
	int mark[3];
} h;

static void mark(bool finished) {
	const ui_actions_t *a = ui_actions();
	if (a && a->book_mark) a->book_mark(h.key, finished);
}

static void on_start_again(void *ud, int choice) {
	(void)ud;
	if (choice == 0) mark(false);
}

/* Start again asks first: the place goes for good (Mark as finished keeps it). */
static void on_choice(void *ud, int choice) {
	(void)ud;
	if (choice < 0 || choice >= 3 || h.mark[choice] < 0) return;
	if (h.mark[choice] == 1) {
		mark(true);
		return;
	}
	const sheet_row_t rows[] = {
		{.kind = SHEET_ROW_ACTION, .text = tr("Start again"), .red = true},
		{.kind = SHEET_ROW_ACTION, .text = tr("Cancel")},
	};
	sheet_set_body(tr("Your place in this book will be lost."));
	sheet_open_rows(tr("Start again?"), rows, 2, on_start_again, NULL);
}

void bookhold_open(const lib_book_t *b) {
	if (!b) return;
	userdata_t *ud = ui_userdata();
	userdata_book_t saved;
	bool have = ud && userdata_book_get(ud, b->key, &saved);
	uint64_t ms = ud ? userdata_book_listened(ud, b->key) : 0;
	char listened[96];
	snprintf(listened, sizeof listened, "%s", tr("None yet"));
	if (ms) fmt_listen(listened, sizeof listened, ms);

	snprintf(h.key, sizeof h.key, "%s", b->key);
	sheet_row_t rows[3];
	size_t n = 0;
	h.mark[n] = -1;
	rows[n++] = (sheet_row_t){.kind = SHEET_ROW_VALUE, .text = tr("Listened"), .value = listened, .dim = true,
		.no_caret = true};
	if (ud && !(have && saved.finished)) {
		h.mark[n] = 1;
		rows[n++] = (sheet_row_t){.kind = SHEET_ROW_ACTION, .text = tr("Mark as finished")};
	}
	if (have && (saved.finished || saved.pos_ms > 0 || strcmp(saved.file, b->key) != 0)) {
		h.mark[n] = 0;
		rows[n++] = (sheet_row_t){.kind = SHEET_ROW_ACTION, .text = tr("Start again")};
	}
	sheet_open_rows(b->title, rows, n, on_choice, NULL);
}
