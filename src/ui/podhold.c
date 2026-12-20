#include "src/ui/podhold.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "src/app/podcasts.h"
#include "src/core/lang.h"
#include "src/library/library.h"
#include "src/library/userdata.h"
#include "src/ui/fmt.h"
#include "src/ui/sheet.h"
#include "src/ui/ui.h"

void podhold_date(char *out, size_t cap, int64_t at, int64_t now) {
	time_t a = (time_t)at, n = (time_t)now;
	struct tm ta, tn;
	if (!localtime_r(&a, &ta) || !localtime_r(&n, &tn)) {
		snprintf(out, cap, "%s", "");
		return;
	}
	/* TR: day, short month: "10 Nov". */
	if (ta.tm_year == tn.tm_year) snprintf(out, cap, tr("%1$d %2$s"), ta.tm_mday, lang_month_in_date(ta.tm_mon, true));
	/* TR: day, short month, year: "10 Nov 2025". */
	else snprintf(out, cap, tr("%1$d %2$s %3$d"), ta.tm_mday, lang_month_in_date(ta.tm_mon, true), ta.tm_year + 1900);
}

void podhold_minutes(char *out, size_t cap, uint64_t ms) {
	if (ms == 0) {
		snprintf(out, cap, "%s", "");
		return;
	}
	unsigned long long min = (ms + 30000) / 60000;
	if (min < 1) min = 1;
	/* TR: minutes only, "12 min". */
	if (min < 60) snprintf(out, cap, tr("%llu min"), min);
	/* TR: whole hours, "2 h". */
	else if (min % 60 == 0) snprintf(out, cap, tr("%llu h"), min / 60);
	/* TR: hours then minutes, "1 h 5 min". */
	else snprintf(out, cap, tr("%1$llu h %2$llu min"), min / 60, min % 60);
}

/* Whether e's file is the one loaded: the player's "pod:<id>" outlives its row, and the id may be another's now. */
static bool file_loaded(const ud_episode_t *e) {
	library_t *l = ui_library();
	const char *root = l ? library_root(l) : NULL, *path = ui_playing_path();
	size_t r = root ? strlen(root) : 0;
	return root && e->file[0] && strncmp(path, root, r) == 0 && path[r] == '/' && strcmp(path + r + 1, e->file) == 0;
}

bool podhold_loaded(int64_t id) {
	char key[32];
	ud_episode_t e;
	snprintf(key, sizeof key, "pod:%lld", (long long)id);
	return ui_playing_path()[0] && strcmp(ui_playing_book(), key) == 0 && ui_userdata() &&
		   userdata_episode_get(ui_userdata(), id, &e) && file_loaded(&e);
}

/* ---- an episode's hold ---------------------------------------------------------------------------------------- */

enum { EP_NONE, EP_NEXT, EP_ADD, EP_MARK, EP_DELETE };
#define EP_ROWS 5

/* The open sheet's episode, and what each of its rows does. */
static struct {
	int64_t id;
	bool played;
	int does[EP_ROWS];
	void (*changed)(int64_t id);
} ep;

static void on_episode(void *ud, int choice) {
	(void)ud;
	if (choice < 0 || choice >= EP_ROWS) return;
	const ui_actions_t *a = ui_actions();
	if (ep.does[choice] == EP_NEXT || ep.does[choice] == EP_ADD) {
		if (a && a->episode_queue) a->episode_queue(ep.id, ep.does[choice] == EP_NEXT);
		return; /* the queue changed, not the episode */
	}
	if (ep.does[choice] == EP_MARK && a && a->episode_mark) a->episode_mark(ep.id, !ep.played);
	else if (ep.does[choice] == EP_DELETE) {
		if (podhold_loaded(ep.id)) { /* the player has its file open */
			ui_toast(tr("Can't delete what's playing"));
			return;
		}
		if (!pod_delete_download(ep.id)) ui_toast(tr("Couldn't delete the download"));
	} else {
		return;
	}
	if (ep.changed) ep.changed(ep.id);
}

void podhold_episode(int64_t id, void (*changed)(int64_t id)) {
	userdata_t *ud = ui_userdata();
	ud_episode_t e;
	if (!ud || !userdata_episode_get(ud, id, &e)) return;
	char listened[64];
	snprintf(listened, sizeof listened, "%s", tr("None yet"));
	if (e.listened_ms) fmt_listen(listened, sizeof listened, e.listened_ms);
	ep.id = id;
	ep.played = e.played;
	ep.changed = changed;
	sheet_row_t rows[EP_ROWS];
	size_t n = 0;
	if (e.file[0]) { /* downloaded: into the show queue playing, which may be another show's (dim: none plays) */
		bool pod = ui_playing_path()[0] && strncmp(ui_playing_book(), "pod:", 4) == 0;
		ep.does[n] = EP_NEXT;
		rows[n++] = (sheet_row_t){.kind = SHEET_ROW_ACTION, .text = tr("Play next"), .dim = !pod};
		ep.does[n] = EP_ADD;
		rows[n++] = (sheet_row_t){.kind = SHEET_ROW_ACTION, .text = tr("Add to queue"), .dim = !pod};
	}
	ep.does[n] = EP_NONE;
	rows[n++] = (sheet_row_t){.kind = SHEET_ROW_VALUE, .text = tr("Listened"), .value = listened, .dim = true,
		.no_caret = true};
	ep.does[n] = EP_MARK;
	rows[n++] = (sheet_row_t){.kind = SHEET_ROW_ACTION, .text = e.played ? tr("Mark as unplayed") : tr("Mark as played")};
	if (e.file[0]) {
		ep.does[n] = EP_DELETE;
		rows[n++] = (sheet_row_t){.kind = SHEET_ROW_ACTION, .text = tr("Delete download"), .red = true};
	}
	sheet_open_rows(e.title, rows, n, on_episode, NULL);
}

/* ---- a show's hold -------------------------------------------------------------------------------------------- */

static struct {
	int64_t id;
	void (*gone)(void);
} sh;

/* Whether the episode loaded is one of the show's. */
static bool show_loaded(int64_t show) {
	long long id;
	char end;
	ud_episode_t e;
	if (!ui_playing_path()[0] || sscanf(ui_playing_book(), "pod:%lld%c", &id, &end) != 1) return false;
	return ui_userdata() && userdata_episode_get(ui_userdata(), (int64_t)id, &e) && e.show == show && file_loaded(&e);
}

/* Unsubscribe (0) keeps the show for its downloads; Unsubscribe and delete downloads (1) deletes them with it. */
static void on_confirm(void *ud, int choice) {
	(void)ud;
	if (choice != 0 && choice != 1) return; /* a tap outside */
	if (choice == 1 && show_loaded(sh.id)) { /* the player has one of its files open */
		ui_toast(tr("Can't delete what's playing"));
		return;
	}
	userdata_t *u = ui_userdata();
	if (!pod_unsubscribe(sh.id, choice == 1)) ui_toast(tr("Couldn't unsubscribe"));
	else if (sh.gone && !(u && userdata_show_get(u, sh.id, NULL))) sh.gone();
}

void podhold_show(int64_t id, void (*gone)(void), lv_obj_t *from) {
	userdata_t *ud = ui_userdata();
	ud_show_t s;
	if (!ud || !userdata_show_get(ud, id, &s)) return;
	sh.id = id;
	sh.gone = gone;
	const sheet_row_t rows[] = {{.kind = SHEET_ROW_ACTION, .text = tr("Unsubscribe")},
		{.kind = SHEET_ROW_ACTION, .text = tr("Unsubscribe and delete downloads"), .red = true}};
	sheet_pop_from(from);
	sheet_open_rows(s.title, rows, 2, on_confirm, NULL);
}
