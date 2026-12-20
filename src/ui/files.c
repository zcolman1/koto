#include "src/ui/files.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "src/app/lsrules.h"
#include "src/core/lang.h"
#include "src/library/fname.h"
#include "src/ui/folderpath.h"
#include "src/ui/rows.h"
#include "src/ui/scr_filename.h"
#include "src/ui/scr_filepick.h"
#include "src/ui/scr_folders.h"
#include "src/ui/sheet.h"
#include "src/ui/ui.h"

#define NAME_CAP 256

/* The hold sheet's subject, kept while Move to… and Copy to… go through the picker and the confirm. */
static struct {
	char abs[FOLDERPATH_MAX + 1];
	char name[NAME_CAP];
	bool copy; /* the picker was opened by Copy to…, else by Move to… */
} sub;

/* Copy's confirm: opened with "Counting…" while the worker counts, reopened with the figures. */
static struct {
	bool active, counted, reopening;
	char src[FOLDERPATH_MAX + 1], name[NAME_CAP], dest[FOLDERPATH_MAX + 1];
	size_t files;
	uint64_t bytes;
} cp;

/* The copy started last, from its start to its end (active), and its progress sheet while that shows (open); a
 * dismissed sheet leaves the copy's line on the Files page. started: a progress report for it has come (until then
 * it waits behind another job). */
static struct {
	bool active, open, reopening, started;
	char src[FOLDERPATH_MAX + 1], name[NAME_CAP];
	size_t done, total;
	int percent; /* of the bytes; -1 without a byte total */
} pr;

/* The copies the worker took and has not ended yet (each ends in files_copied). */
static size_t copies_pending;

static const char *root_of(void) {
	return ui_library() ? library_root(ui_library()) : NULL;
}

/* path is dir or lies under it, compared by path parts. */
static bool at_or_under(const char *path, const char *dir) {
	size_t n = strlen(dir);
	while (n > 1 && dir[n - 1] == '/')
		n--;
	return strncmp(path, dir, n) == 0 && (path[n] == '\0' || path[n] == '/' || (n == 1 && dir[0] == '/'));
}

static const char *base_of(const char *abs) {
	const char *slash = strrchr(abs, '/');
	return slash ? slash + 1 : abs;
}

/* The folder abs is in. */
static void parent_of(const char *abs, char *out, size_t cap) {
	const char *slash = strrchr(abs, '/');
	if (!slash) snprintf(out, cap, ".");
	else if (slash == abs) snprintf(out, cap, "/");
	else snprintf(out, cap, "%.*s", (int)(slash - abs), abs);
}

/* A folder as the path line shows it: "SD card" at the root, else its parts joined by " › ". */
static void folder_label(const char *abs, char *out, size_t cap) {
	char rel[FOLDERPATH_MAX + 1];
	const char *root = root_of();
	if (!root || !ls_folder_rel(root, abs, rel, sizeof rel)) snprintf(rel, sizeof rel, "%s", abs);
	ls_folder_label(rel, out, cap);
}

/* ---- Copy: the confirm, then the progress ---------------------------------- */

static void pr_status(void);
static void pr_open(void);

static void pr_chosen(void *ud, int choice) {
	(void)ud;
	if (pr.reopening) return;
	pr.open = false;
	const ui_actions_t *act = ui_actions();
	if (choice == 0 && act && act->file_copy_cancel) act->file_copy_cancel(pr.src);
	pr_status(); /* dismissed: the copy goes on, its line on the Files page; its end is toasted */
}

/* The progress line: "Waiting…" behind another job, then "Copying i of n · 42%" (the bytes' share: a lone big file
 * moves too). */
static void pr_body(char *out, size_t cap) {
	char pct[24] = "";
	if (pr.percent >= 0) snprintf(pct, sizeof pct, " \xc2\xb7 %d%%", pr.percent); /* the separator and the percent stay outside the translation */
	if (!pr.started) {
		snprintf(out, cap, "%s", tr("Waiting\xe2\x80\xa6"));
	} else if (pr.total == 0) {
		char head[96];
		snprintf(head, sizeof head, "%s", tr("Copying\xe2\x80\xa6"));
		snprintf(out, cap, "%s%s", head, pct);
	} else {
		size_t i = pr.done + 1 > pr.total ? pr.total : pr.done + 1; /* the total counts symlinks a copy skips */
		char head[96];
		/* TR: %1$zu is the file being copied, %2$zu how many there are. */
		snprintf(head, sizeof head, tr("Copying %1$zu of %2$zu"), i, pr.total);
		snprintf(out, cap, "%s%s", head, pct);
	}
}

/* The Files page's line for the copy: "Waiting…", "Copying 42%" (or "Copying…"); none while the sheet shows. */
static void pr_status(void) {
	char line[96];
	if (!pr.active || pr.open) line[0] = '\0';
	else if (!pr.started) snprintf(line, sizeof line, "%s", tr("Waiting\xe2\x80\xa6"));
	else if (pr.percent >= 0) snprintf(line, sizeof line, tr("Copying %d%%"), pr.percent);
	else snprintf(line, sizeof line, "%s", tr("Copying\xe2\x80\xa6"));
	files_set_status(line);
}

void files_status_tapped(void) {
	if (pr.active && !pr.open) pr_open();
}

static int percent_of(uint64_t done, uint64_t total) {
	if (total == 0) return -1;
	return done >= total ? 100 : (int)(done * 100 / total);
}

static void pr_open(void) {
	char title[NAME_CAP + 96], body[192];
	snprintf(title, sizeof title, tr("Copy '%s'"), pr.name);
	pr_body(body, sizeof body);
	sheet_row_t row = {.kind = SHEET_ROW_ACTION, .text = tr("Cancel")};
	sheet_set_body(body);
	sheet_set_in_place();
	pr.reopening = true; /* the sheet it replaces says -1 */
	sheet_open_rows(title, &row, 1, pr_chosen, NULL);
	pr.reopening = false;
	pr.open = true;
	pr_status();
}

static void cp_chosen(void *ud, int choice);

/* The copy fits the card's free space with its clusters' slack and a margin (fname_copy_fits). */
static bool cp_fits(void) {
	uint64_t free_bytes;
	const char *root = root_of();
	return !root || !fname_free_bytes(root, &free_bytes) || fname_copy_fits(cp.files, cp.bytes, free_bytes);
}

bool files_copy_pending(void) {
	return copies_pending > 0;
}

static void cp_open(void) {
	char title[NAME_CAP + 96], body[3 * FOLDERPATH_MAX + 192], size[24], where[3 * FOLDERPATH_MAX + 16];
	snprintf(title, sizeof title, tr("Copy '%s'?"), cp.name);
	bool fits = cp_fits();
	if (!cp.counted) {
		/* The count waits behind the copy running (or queued) ahead of it. */
		snprintf(body, sizeof body, "%s", copies_pending ? tr("Waiting for the copy\xe2\x80\xa6") : tr("Counting\xe2\x80\xa6"));
	} else if (!fits) {
		uint64_t free_bytes = 0;
		fname_free_bytes(root_of(), &free_bytes);
		ls_size_text(free_bytes, size, sizeof size);
		snprintf(body, sizeof body, tr("Not enough space (%s free)"), size);
	} else {
		ls_size_text(cp.bytes, size, sizeof size);
		folder_label(cp.dest, where, sizeof where);
		/* TR: %2$s is a size such as "12.3 MB", %3$s the destination folder. */
		snprintf(body, sizeof body, trn("%1$zu file, %2$s to %3$s", "%1$zu files, %2$s to %3$s", (long)cp.files), cp.files, size, where);
	}
	sheet_row_t rows[] = {{.kind = SHEET_ROW_ACTION, .text = tr("Copy"), .dim = !cp.counted || !fits},
		{.kind = SHEET_ROW_ACTION, .text = tr("Cancel")}};
	sheet_set_body(body);
	cp.reopening = true; /* the sheet it replaces says -1 */
	sheet_open_rows(title, rows, 2, cp_chosen, NULL);
	cp.reopening = false;
}

static void cp_chosen(void *ud, int choice) {
	(void)ud;
	if (cp.reopening) return;
	cp.active = false;
	const ui_actions_t *act = ui_actions();
	if (choice != 0 || !cp.counted || !cp_fits() || !act || !act->file_copy) return;
	if (!act->file_copy(cp.src, cp.dest)) return; /* refused: toasted */
	copies_pending++;
	snprintf(pr.src, sizeof pr.src, "%s", cp.src);
	snprintf(pr.name, sizeof pr.name, "%s", cp.name);
	pr.done = 0;
	pr.total = cp.files;
	pr.percent = -1;
	pr.started = false;
	pr.active = true;
	pr_open();
}

static void cp_start(const char *dest) {
	const ui_actions_t *act = ui_actions();
	if (!act || !act->fileop_count || !act->file_copy) return;
	snprintf(cp.src, sizeof cp.src, "%s", sub.abs);
	snprintf(cp.name, sizeof cp.name, "%s", sub.name);
	snprintf(cp.dest, sizeof cp.dest, "%s", dest);
	cp.active = true;
	cp.counted = false;
	act->fileop_count(cp.src); /* a refusal answers at once */
	cp_open();
}

void files_fileop_counted(const char *abs, size_t files, uint64_t bytes, bool ok) {
	(void)ok; /* what could be read is shown; a failure comes up when copying */
	if (!cp.active || !abs || strcmp(abs, cp.src) != 0) return;
	cp.counted = true;
	cp.files = files;
	cp.bytes = bytes;
	if (sheet_is_open()) cp_open();
}

void files_copy_progress(const char *src, size_t files_done, size_t files_total, uint64_t bytes_done,
						 uint64_t bytes_total) {
	if (!pr.active || !src || strcmp(src, pr.src) != 0) return; /* another copy's */
	int percent = percent_of(bytes_done, bytes_total);
	if (pr.started && pr.done == files_done && pr.total == files_total && pr.percent == percent) return;
	pr.started = true;
	pr.done = files_done;
	pr.total = files_total;
	pr.percent = percent;
	if (pr.open) {
		char body[64];
		pr_body(body, sizeof body);
		sheet_update_body(body); /* in place: a finger on Cancel keeps its press */
	}
	pr_status();
}

void files_copied(const char *src, const char *dest, bool ok, bool cancelled) {
	(void)dest;
	if (copies_pending) copies_pending--;
	if (pr.active && src && strcmp(src, pr.src) == 0) {
		pr.active = false; /* first: the sheet's close below is not a dismissal */
		if (pr.open) sheet_close(); /* its fn clears pr.open and the page's line */
		pr_status();
	}
	const char *name = src ? base_of(src) : "";
	if (ok) ui_toast(tr("Copied '%s'"), name);
	else if (cancelled) ui_toast(tr("Copy cancelled"));
	else ui_toast(tr("Couldn't copy '%s'"), name);
	files_reload();
	/* A confirm whose count waited behind this copy: its count runs now. */
	if (!copies_pending && cp.active && !cp.counted && sheet_is_open()) cp_open();
	if (!copies_pending) rows_delete_waiting_ended();
}

/* ---- Move to… and Copy to… ------------------------------------------------- */

static void on_dest(const char *dest_in) {
	if (!dest_in) return; /* back out of the picker: nothing */
	const char *root = root_of();
	const ui_actions_t *act = ui_actions();
	if (!root || !act) return;
	char dest[FOLDERPATH_MAX + 1], here[FOLDERPATH_MAX + 1], to[FOLDERPATH_MAX + 2];
	snprintf(dest, sizeof dest, "%s", dest_in);
	for (size_t n = strlen(dest); n > 1 && dest[n - 1] == '/'; n--)
		dest[n - 1] = '\0';
	parent_of(sub.abs, here, sizeof here);
	if (strcmp(dest, here) == 0) {
		if (sub.copy) ui_toast(tr("'%s' is already there"), sub.name);
		return; /* a move to where it is: nothing to do */
	}
	if (at_or_under(dest, sub.abs)) {
		ui_toast(sub.copy ? tr("Can't copy a folder into itself") : tr("Can't move a folder into itself"));
		return;
	}
	if (fname_protected(root, dest)) {
		ui_toast(sub.copy ? tr("Can't copy there") : tr("Can't move there"));
		return;
	}
	if (fname_taken(dest, sub.name, NULL)) {
		char where[NAME_CAP];
		if (strcmp(dest, root) == 0) snprintf(where, sizeof where, "%s", tr("SD card"));
		else snprintf(where, sizeof where, "%s", base_of(dest));
		ui_toast(tr("'%s' is already in %s"), sub.name, where);
		return;
	}
	int w = snprintf(to, sizeof to, "%s%s%s", dest, strcmp(dest, "/") == 0 ? "" : "/", sub.name);
	if (w < 0 || (size_t)w > FOLDERPATH_MAX) {
		ui_toast(tr("The path would be too long"));
		return;
	}
	if (sub.copy) {
		cp_start(dest);
		return;
	}
	if (!act->file_move) return;
	/* A big folder takes seconds (the library and playlists follow on this thread): the toast is drawn first. */
	ui_toast(tr("Moving '%s'\xe2\x80\xa6"), sub.name);
	lv_refr_now(NULL);
	if (!act->file_move(sub.abs, to)) return; /* a refusal is toasted */
	char where[3 * FOLDERPATH_MAX + 16];
	folder_label(dest, where, sizeof where);
	ui_toast(tr("Moved '%s' to %s"), sub.name, where);
	files_reload();
}

/* ---- the hold sheet -------------------------------------------------------- */

enum { ROW_RENAME, ROW_MOVE, ROW_COPY, ROW_DELETE, ROW_CANCEL };

static void sheet_chosen(void *ud, int choice) {
	(void)ud;
	char here[FOLDERPATH_MAX + 1];
	switch (choice) {
	case ROW_RENAME: filename_open(sub.abs); break;
	case ROW_MOVE:
	case ROW_COPY:
		sub.copy = choice == ROW_COPY;
		parent_of(sub.abs, here, sizeof here);
		filepick_open_folder(here, on_dest);
		break;
	case ROW_DELETE: rows_delete_confirm(sub.abs); break;
	default: break;
	}
}

void files_open_sheet(const char *abs, bool dir, int64_t size, int64_t mtime) {
	const char *root = root_of();
	if (!abs || !root) return;
	snprintf(sub.abs, sizeof sub.abs, "%s", abs);
	snprintf(sub.name, sizeof sub.name, "%s", base_of(abs));
	bool own = fname_protected(root, abs);
	const char *playing = ui_playing_path();
	bool plays = playing && playing[0] && at_or_under(playing, abs);
	bool scanning = ui_scanning();
	const char *why = own ? tr("koto's own data") : plays ? tr("Playing now") : scanning ? tr("Library scan running") : NULL;

	char info[96], body[256];
	if (dir) {
		snprintf(info, sizeof info, "%s", tr("Folder"));
	} else {
		char sz[24], date[64] = "";
		ls_size_text(size > 0 ? (uint64_t)size : 0, sz, sizeof sz);
		time_t t = (time_t)mtime;
		struct tm tm;
		/* TR: day, short month, year: "5 Nov 2026". */
		if (localtime_r(&t, &tm)) snprintf(date, sizeof date, tr("%1$d %2$s %3$d"), tm.tm_mday, lang_month_in_date(tm.tm_mon, true), tm.tm_year + 1900);
		snprintf(info, sizeof info, "%s%s%s", sz, date[0] ? " \xc2\xb7 " : "", date);
	}
	snprintf(body, sizeof body, "%s%s%s", info, why ? "\n" : "", why ? why : "");

	bool fixed = own || plays || scanning; /* Rename and Move */
	sheet_row_t rows[] = {
		[ROW_RENAME] = {.kind = SHEET_ROW_ACTION, .text = tr("Rename"), .dim = fixed},
		[ROW_MOVE] = {.kind = SHEET_ROW_ACTION, .text = tr("Move to\xe2\x80\xa6"), .dim = fixed},
		[ROW_COPY] = {.kind = SHEET_ROW_ACTION, .text = tr("Copy to\xe2\x80\xa6"), .dim = own},
		[ROW_DELETE] = {.kind = SHEET_ROW_ACTION, .text = tr("Delete"), .dim = own || plays, .red = true},
		[ROW_CANCEL] = {.kind = SHEET_ROW_ACTION, .text = tr("Cancel")},
	};
	sheet_set_body(body);
	sheet_open_rows(sub.name, rows, sizeof rows / sizeof *rows, sheet_chosen, NULL);
}

void files_hold(const char *abs, bool dir) {
	struct stat st;
	int64_t size = 0, mtime = 0;
	if (abs && lstat(abs, &st) == 0) {
		size = (int64_t)st.st_size;
		mtime = (int64_t)st.st_mtime;
	}
	files_open_sheet(abs, dir, size, mtime);
}
