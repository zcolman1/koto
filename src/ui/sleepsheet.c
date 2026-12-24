#include "src/ui/sleepsheet.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/fmt.h"
#include "src/ui/sheet.h"
#include "src/ui/ui.h"

static const int sleeps[] = {0, 15, 30, 45, 60, -1}; /* the choices (sleep_choose) */
static const char *const sleep_names[] = {"Off" /* tr_item */, TR_MARK("15 min"), TR_MARK("30 min"), TR_MARK("45 min"), TR_MARK("60 min"), NULL /* the end's */};
#define N_SLEEPS (sizeof sleeps / sizeof sleeps[0])

static int last_choice = -2; /* the last choice made here, for the tick (-2: none yet) */

static void on_choice(void *ud, int choice) {
	(void)ud;
	if (choice < 0 || (size_t)choice >= N_SLEEPS) return; /* closed otherwise: as it was */
	last_choice = sleeps[choice];
	const ui_actions_t *a = ui_actions();
	if (a && a->sleep_choose) a->sleep_choose(sleeps[choice]);
}

/* The row to tick: Off, the end (when the timer is the end the last row names), or for minutes the
 * last choice made here, else the shortest that holds what is left; none for an end of the other
 * kind (an end of the queue carried into a book with chapters). */
static size_t ticked(const ui_sleep_t *s, int end_kind) {
	if (s->kind == 0) return 0;
	if (s->kind != 1) return s->kind == end_kind ? N_SLEEPS - 1 : N_SLEEPS;
	for (size_t i = 1; i + 1 < N_SLEEPS; i++)
		if (sleeps[i] == last_choice) return i;
	for (size_t i = 1; i + 1 < N_SLEEPS; i++)
		if (s->left_ms <= (uint64_t)sleeps[i] * 60000) return i;
	return N_SLEEPS - 2;
}

void sleepsheet_chosen(int minutes) {
	last_choice = minutes;
}

void sleepsheet_open(bool dark) {
	const ui_actions_t *a = ui_actions();
	ui_sleep_t s = {0};
	if (a && a->sleep_state) a->sleep_state(&s);
	bool chapter = s.end_kind == 2; /* what the last row sets (sleep_choose -1) */
	bool episode = strncmp(ui_playing_book(), "pod:", 4) == 0; /* a show queue: its chapters are its episodes */
	char body[128] = "";
	if (s.kind == 1) {
		uint64_t min = (s.left_ms + 59999) / 60000; /* "30 min left" until a minute has gone */
		fmt_left(body, sizeof body, (min ? min : 1) * 60000);
	} else if (s.kind == 2 && episode) {
		snprintf(body, sizeof body, "%s", tr("Ends with this episode"));
	} else if (s.kind == 2) {
		snprintf(body, sizeof body, tr("Ends with chapter %zu"), s.chapter + 1);
	} else if (s.kind == 3) {
		snprintf(body, sizeof body, "%s", tr("Ends after the last track"));
	}
	size_t tick = ticked(&s, chapter ? 2 : 3);
	sheet_row_t rows[N_SLEEPS];
	for (size_t i = 0; i < N_SLEEPS; i++) {
		const char *name = sleep_names[i] ? tr_item(sleep_names[i]) : !chapter ? tr("End of queue") : episode ? tr("End of episode") : tr("End of chapter");
		rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = name, .checked = i == tick};
	}
	if (dark) sheet_set_dark();
	if (body[0]) sheet_set_body(body);
	sheet_open_rows(tr("Sleep timer"), rows, N_SLEEPS, on_choice, NULL);
}
