#include "src/ui/scr_more.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/cplogic.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/scr_recap.h"
#include "src/ui/ui.h"

#define ROWS_TOP (KIT_TOPBAR_H + KIT_LARGE_TITLE_H) /* in the page root, under the large title */

static struct {
	nav_screen_t scr;
	lv_obj_t *localsend, *ambient, *recap, *files;
	/* What the rows show, so a refresh that changes nothing sets nothing. */
	char line[96];
	char amb_line[sizeof ((ui_amb_state_t *)0)->name];
	char files_line[64];
} s;

void more_ls_line(char *buf, size_t n) {
	const ui_actions_t *a = ui_actions();
	ui_ls_state_t st;
	memset(&st, 0, sizeof st);
	if (a && a->ls_state) a->ls_state(&st);
	if (st.session && st.phase == UI_LS_RECEIVING) /* the last file settled, DONE not yet in: still n of n */
		/* TR: files received so far of the offered total, in a row's value: "Receiving 2 of 5". */
		snprintf(buf, n, tr("Receiving %1$d of %2$d"), st.files_done < st.files_total ? st.files_done + 1 : st.files_total,
			st.files_total);
	else if (n)
		buf[0] = '\0';
}

void more_amb_line(char *buf, size_t n) {
	const ui_actions_t *a = ui_actions();
	ui_amb_state_t st;
	memset(&st, 0, sizeof st);
	if (a && a->amb_state) a->amb_state(&st);
	snprintf(buf, n, "%s", st.on ? st.name : "");
}

/* LocalSend's, Ambient's and Files' lines. */
static void refresh(void) {
	char line[sizeof s.line], amb[sizeof s.amb_line], files[sizeof s.files_line] = "";
	more_ls_line(line, sizeof line);
	if (strcmp(line, s.line) != 0) {
		snprintf(s.line, sizeof s.line, "%s", line);
		kit_hub_row_set(s.localsend, line, ROLE_TEXT_DIM, NULL);
	}
	more_amb_line(amb, sizeof amb);
	if (strcmp(amb, s.amb_line) != 0) {
		snprintf(s.amb_line, sizeof s.amb_line, "%s", amb);
		kit_hub_row_set(s.ambient, amb, ROLE_TEXT_DIM, NULL);
	}
	uint64_t avail = 0;
	if (ui_card_space(&avail, NULL)) {
		char sz[32];
		cp_size_text(avail, sz, sizeof sz);
		/* TR: storage free, %s is a size like "12.5 GB". */
		snprintf(files, sizeof files, tr("%s free"), sz);
	}
	if (strcmp(files, s.files_line) != 0) {
		snprintf(s.files_line, sizeof s.files_line, "%s", files);
		kit_hub_row_set(s.files, files, ROLE_TEXT_DIM, NULL);
	}
}

static void on_localsend(lv_event_t *e) {
	(void)e;
	nav_go(SCR_LOCALSEND, 0);
}

static void on_ambient(lv_event_t *e) {
	(void)e;
	nav_go(SCR_AMBIENT, 0);
}

static void on_recap(lv_event_t *e) {
	(void)e;
	nav_go(SCR_RECAP, 0);
}

static void on_files(lv_event_t *e) {
	(void)e;
	nav_go(SCR_FILES, 0);
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	kit_hub_rows_place((lv_obj_t *const[]){s.localsend, s.ambient, s.recap, s.files}, 4, ROWS_TOP);
	kit_hub_row_set_enabled(s.localsend, ui_library() != NULL); /* the files go to the card */
	kit_hub_row_set_enabled(s.files, ui_library() != NULL); /* the card is what it browses */
	kit_hub_row_set(s.recap, recap_has_new() ? tr("A new recap is ready") : "", ROLE_TEXT_DIM, NULL);
	refresh();
}

static int32_t scroll_y(void) {
	return 0;
}

void more_changed(void) {
	if (s.scr.root && !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) refresh();
}

void more_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y};
	lv_obj_t *header = nav_header(root, tr("More"), true);
	nav_header_set_large_title(header, true); /* no scroller is tracked: the large title is the title */
	kit_large_title(root, tr("More"), KIT_TOPBAR_H);
	s.localsend = kit_hub_row(root, ICON_DOWNLOAD_SIMPLE, "LocalSend", ROWS_TOP, false, on_localsend, NULL);
	s.ambient = kit_hub_row(root, ICON_CLOUD_RAIN, tr("Ambient"), ROWS_TOP + KIT_ROW_HUB_H, false, on_ambient, NULL);
	s.recap = kit_hub_row(root, ICON_CHART_BAR, tr("Recap"), ROWS_TOP + 2 * KIT_ROW_HUB_H, false, on_recap, NULL);
	s.files = kit_hub_row(root, ICON_FOLDER_SIMPLE, tr("Files"), ROWS_TOP + 3 * KIT_ROW_HUB_H, true, on_files, NULL);
	nav_register(SCR_MORE, &s.scr);
}
