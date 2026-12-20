#include "src/ui/lssheet.h"

#include <stdio.h>
#include <string.h>

#include "src/app/lsrules.h"
#include "src/core/lang.h"
#include "src/ui/scr_filepick.h"
#include "src/ui/sheet.h"

/* The open offer, copied: the sheet outlives the call that opened it, and the picker or the "If a file exists" choice
 * comes and goes in between (offer.existing holds the choice). */
static struct {
	bool open; /* an offer is waiting for its answer */
	ui_ls_offer_t offer;
} s;

static void open_sheet(void);

/* The "If a file exists" choices, in ui_ls_existing_t's order. */
static const char *const EXISTING[] = {TR_MARK("Keep both"), TR_MARK("Replace"), TR_MARK("Skip")};

static void answer(bool accept) {
	if (!s.open) return;
	s.open = false;
	const ui_actions_t *a = ui_actions();
	if (a && a->ls_answer) a->ls_answer(accept, accept ? s.offer.folder_abs : NULL, s.offer.existing);
}

/* The folder relative to the card, as "LocalSend" or "Music › New". */
static void folder_label(char *out, size_t cap) {
	char rel[512] = "";
	library_t *lib = ui_library();
	if (!lib || !ls_folder_rel(library_root(lib), s.offer.folder_abs, rel, sizeof rel)) rel[0] = '\0';
	ls_folder_label(rel, out, cap);
}

static void picked(const char *abs_or_null) {
	if (!s.open) return;
	if (abs_or_null) snprintf(s.offer.folder_abs, sizeof s.offer.folder_abs, "%s", abs_or_null);
	open_sheet();
}

/* The choice sheet's answer: a row sets the choice, a tap outside keeps it; the accept sheet comes back either way. */
static void existing_chosen(void *ud, int choice) {
	(void)ud;
	if (!s.open) return;
	if (choice >= 0 && choice < (int)(sizeof EXISTING / sizeof *EXISTING)) s.offer.existing = (ui_ls_existing_t)choice;
	open_sheet();
}

static void open_existing(void) {
	sheet_row_t rows[sizeof EXISTING / sizeof *EXISTING];
	for (size_t i = 0; i < sizeof rows / sizeof *rows; i++)
		rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(EXISTING[i]), .checked = i == (size_t)s.offer.existing};
	sheet_open_rows(tr("If a file exists"), rows, sizeof rows / sizeof *rows, existing_chosen, NULL);
}

/* The sheet closes before fn runs, so fn may open the picker or a sheet again. The rows that fit: Save to, If a file
 * exists, Accept, Decline; else only OK. */
static void chosen(void *ud, int choice) {
	(void)ud;
	if (!s.open) return;
	if (s.offer.fits && choice == 0) {
		filepick_open_folder(s.offer.folder_abs, picked);
		return;
	}
	if (s.offer.fits && choice == 1) {
		open_existing();
		return;
	}
	answer(s.offer.fits && choice == 2);
}

static void open_sheet(void) {
	char label[256];
	sheet_row_t rows[4];
	size_t n = 0;
	if (s.offer.fits) {
		folder_label(label, sizeof label);
		if ((unsigned)s.offer.existing >= sizeof EXISTING / sizeof *EXISTING) s.offer.existing = UI_LS_KEEP;
		rows[n++] = (sheet_row_t){.kind = SHEET_ROW_VALUE, .text = tr("Save to"), .value = label};
		rows[n++] =
			(sheet_row_t){.kind = SHEET_ROW_VALUE, .text = tr("If a file exists"), .value = tr(EXISTING[s.offer.existing])};
		rows[n++] = (sheet_row_t){.kind = SHEET_ROW_ACTION, .text = tr("Accept")};
		rows[n++] = (sheet_row_t){.kind = SHEET_ROW_ACTION, .text = tr("Decline")};
	} else {
		rows[n++] = (sheet_row_t){.kind = SHEET_ROW_ACTION, .text = tr("OK")};
	}
	sheet_set_body(s.offer.body);
	sheet_open_rows(s.offer.title, rows, n, chosen, NULL);
}

void lssheet_offer(const ui_ls_offer_t *o) {
	if (s.open) { /* a second offer replaces the first: the first is gone, not declined to the new one */
		s.open = false;
		sheet_close();
	}
	s.offer = *o;
	s.open = true;
	open_sheet();
}

void lssheet_gone(const char *alias) {
	if (!s.open) return;
	s.open = false; /* before the close: its -1 callback then sends nothing */
	sheet_close();
	filepick_folder_abort();
	/* TR: %s is the sending device's name: "Pixel 8 cancelled". */
	if (alias) ui_toast(tr("%s cancelled"), alias);
}
