#include "src/app/keyact.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/app/ambient.h"
#include "src/app/bookspeed.h"
#include "src/app/btdac.h"
#include "src/app/duties.h"
#include "src/app/player.h"
#include "src/app/recapsound.h"
#include "src/app/sleep.h"
#include "src/app/usbdac.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/engine/playqueue.h"
#include "src/ui/bookload.h"
#include "src/ui/scr_library.h"
#include "src/ui/sleepsheet.h"
#include "src/ui/style.h"
#include "src/ui/things.h"
#include "src/ui/ui.h"

#define FORWARD_MS 30000 /* a book's rings on Now Playing */
#define BACK_MS 15000

/* Something of the R1's own is there to act on: not another device's sound (a DAC mode), nor the recap's. */
static bool local(void) {
	if (usbdac_on() || btdac_on()) {
		ui_toast("%s", tr("Not in DAC mode"));
		return false;
	}
	return !recapsound_active();
}

/* A book or a show queue plays in its own order. */
static bool music_queue(void) {
	const char *key = player_book_key();
	if (!key[0]) return player_loaded_path() != NULL;
	ui_toast("%s", player_episode() ? tr("Not while a podcast plays") : tr("Not while a book plays"));
	return false;
}

static void shuffle(const ui_actions_t *u) {
	if (!music_queue()) return;
	bool was = player_shuffle();
	u->set_shuffle(!was);
	if (player_shuffle() == was) return; /* refused (and said), or stations */
	ui_toast("%s", was ? tr("Shuffle off") : tr("Shuffle on"));
}

static void repeat(const ui_actions_t *u) {
	if (!music_queue()) return;
	int was = player_repeat();
	u->cycle_repeat();
	int now = player_repeat();
	if (now == was) return;
	ui_toast("%s", now == REPEAT_ONE ? tr("Repeat one") : now == REPEAT_ALL ? tr("Repeat all") : tr("Repeat off"));
}

static void ambient(const ui_actions_t *u) {
	ui_amb_state_t was = {.current = -1}, now = {.current = -1};
	u->amb_state(&was);
	if (!was.available) {
		ui_toast("%s", tr("Not in DAC mode"));
		return;
	}
	u->amb_set_on(!was.on);
	u->amb_state(&now);
	if (now.on != was.on) ui_toast("%s", now.on ? tr("Ambient on") : tr("Ambient off"));
}

/* Starts one of the Library page's shuffles; what plays is said, as the screen may show anything. */
static void start_shuffle(library_shuffle_t kind) {
	if (library_page_shuffle(kind, false))
		ui_toast("%s", kind == LIBRARY_SHUFFLE_FAV_TRACKS ? tr("Shuffling favourites") :
			kind == LIBRARY_SHUFFLE_FAV_ALBUMS ? tr("Shuffling favourite albums") :
			kind == LIBRARY_SHUFFLE_ALBUMS ? tr("Shuffling albums") : tr("Shuffling all songs"));
	else ui_toast("%s", !ui_library() ? tr("No card") : 
		kind == LIBRARY_SHUFFLE_FAV_TRACKS || kind == LIBRARY_SHUFFLE_FAV_ALBUMS ? tr("No favourites yet") : tr("No music yet"));
}

/* The book of the Audiobooks page's card, from its place; loaded already, it only plays on. */
static void continue_book(const ui_actions_t *u) {
	char key[512];
	lib_book_t b;
	userdata_book_t saved;
	if (!bookload_latest(ui_library(), key, sizeof key, &saved, &b)) {
		ui_toast("%s", ui_library() ? tr("No book to continue") : tr("No card"));
		return;
	}
	if (strcmp(player_book_key(), key) == 0) {
		if (!player_playing_soon()) u->playpause();
		return;
	}
	u->play_book(key);
	ui_toast("%s", b.title);
}

/* The podcast episode begun last, or the newest downloaded; loaded already, it only plays on. */
static void podcast(const ui_actions_t *u, bool newest) {
	userdata_t *ud = ui_userdata();
	ud_episode_t *ep = malloc(sizeof *ep);
	bool found = ud && ep && (newest ? userdata_episode_newest(ud, ep, NULL) : userdata_episode_continue(ud, ep));
	if (!newest && player_episode()) {
		if (!player_playing_soon()) u->playpause();
	} else if (!found) {
		ui_toast("%s", newest ? tr("No new episodes downloaded") : tr("No podcast to continue"));
	} else if (player_episode() == ep->id) {
		if (!player_playing_soon()) u->playpause();
	} else {
		u->play_episode(ep->id);
		ui_toast("%s", ep->title);
	}
	free(ep);
}

/* A book's or an episode's speed: the next of these. */
static void speed(const ui_actions_t *u) {
	static const int steps[] = {100, 125, 150, 175, 200};
	if (!player_book_key()[0]) {
		ui_toast("%s", tr("Only for books and podcasts"));
		return;
	}
	int now = u->book_speed(), next = steps[0];
	for (size_t i = sizeof steps / sizeof steps[0]; i-- > 0;)
		if (steps[i] > now) next = steps[i];
	u->book_set_speed(next, true);
	char text[16];
	bookspeed_format(text, sizeof text, next);
	/* TR: a toast; %s is how fast a book now plays: "1.5x" */
	ui_toast(tr("Speed: %s"), text);
}

/* The next preset of the list, on; the equalizer off comes back with the one it had. */
static void equalizer_next(const ui_actions_t *u) {
	ui_eq_item_t items[UI_EQ_MAX];
	ui_eq_state_t st = {.active = -1};
	size_t n = u->eq_list(items, UI_EQ_MAX), at = n;
	if (!n) {
		ui_toast("%s", tr("Add an equalizer preset first"));
		return;
	}
	u->eq_state(&st);
	for (size_t i = 0; i < n; i++)
		if (items[i].id == st.active) at = i;
	if (at == n) at = 0;
	else if (st.on) at = (at + 1) % n;
	u->eq_set(true, items[at].id);
	ui_eq_changed();
	ui_toast(tr("Equalizer: %s"), items[at].name);
}

static void bluetooth(const ui_actions_t *u) {
	ui_bt_state_t st = {0};
	u->bt_state(&st);
	bool was = st.on;
	u->bt_set_on(!was);
	u->bt_state(&st);
	if (st.on != was) ui_toast("%s", st.on ? tr("Bluetooth on") : tr("Bluetooth off")); /* else it has said why */
}

static void wifi(const ui_actions_t *u) {
	ui_wifi_state_t st = {0};
	u->wifi_state(&st);
	bool was = st.on;
	u->wifi_set_on(!was);
	u->wifi_state(&st);
	if (st.on != was) ui_toast("%s", st.on ? tr("Wi-Fi on") : tr("Wi-Fi off"));
}

/* An action on one thing: the slot's playlist, album, artist, genre or station. */
static void thing(int slot, kb_kind_t kind, kb_do_t what) {
	char pref[KEYBIND_PREF_CAP], key[512] = "", name[160] = "";
	if (keybind_what_pref(slot, pref)) snprintf(key, sizeof key, "%s", prefs_get(pref, ""));
	if (keybind_name_pref(slot, pref)) snprintf(name, sizeof name, "%s", prefs_get(pref, ""));
	if (what == KB_DO_OPEN) {
		if (thing_open(kind, key, name)) duties_wake();
	} else if (local()) {
		if (what == KB_DO_ADD) thing_add_playing(key, name);
		else thing_play(kind, key, name, what == KB_DO_SHUFFLE);
	}
}

static void sleep_timer(void) {
	if (!player_playing_soon() && !ambient_playing()) {
		ui_toast("%s", tr("Not playing")); /* nothing to put to sleep */
		return;
	}
	int minutes = sleep_step();
	sleepsheet_chosen(minutes);
	/* TR: a toast: the minutes the sleep timer now has */
	if (minutes) ui_toast(trn("Sleep timer: %d minute", "Sleep timer: %d minutes", minutes), minutes);
	else ui_toast("%s", tr("Sleep timer off"));
}

static void equalizer(const ui_actions_t *u) {
	ui_eq_state_t st = {.active = -1};
	u->eq_state(&st);
	if (st.active < 0) {
		ui_toast("%s", tr("Add an equalizer preset first"));
		return;
	}
	u->eq_set(!st.on, -1);
	ui_eq_changed();
	/* TR: a toast; %s is the name of an equalizer preset, now on */
	if (!st.on) ui_toast(tr("Equalizer: %s"), st.name);
	else ui_toast("%s", tr("Equalizer off"));
}

_Static_assert(KB_ACTION_COUNT - KB_OPEN_FIRST == UI_PAGE_COUNT, "a page for each open action");

void keyact_run(kb_action_t a, int slot) {
	const ui_actions_t *u = player_ui_actions();
	if (a == KB_NOTHING) return;
	if (a != KB_SLEEP && a != KB_POWER_PAGE && !usbdac_on() && !btdac_on()) sleep_key(KEY_ACT_PLAYPAUSE); /* as any key: a timer's last minute is extended */
	kb_kind_t kind;
	kb_do_t what;
	if (keybind_thing(a, &kind, &what)) {
		thing(slot, kind, what);
		return;
	}
	switch (a) {
	case KB_SPEED:
		if (local()) speed(u);
		break;
	case KB_SHUFFLE_FAV_ALBUMS:
		if (local()) start_shuffle(LIBRARY_SHUFFLE_FAV_ALBUMS);
		break;
	case KB_SHUFFLE_MOST:
		if (local()) things_shuffle_most_played();
		break;
	case KB_ALBUM_RANDOM:
	case KB_ALBUM_NEWEST:
		if (local()) things_play_an_album(a == KB_ALBUM_NEWEST);
		break;
	case KB_CONTINUE_PODCAST:
	case KB_NEWEST_EPISODE:
		if (local()) podcast(u, a == KB_NEWEST_EPISODE);
		break;
	case KB_EQ_NEXT: equalizer_next(u); break;
	case KB_BLUETOOTH: bluetooth(u); break;
	case KB_WIFI: wifi(u); break;
	case KB_APPEARANCE:
		ui_set_appearance(style_appearance() == APPEARANCE_LIGHT ? APPEARANCE_DARK : APPEARANCE_LIGHT);
		break;
	case KB_POWER_PAGE:
		duties_wake();
		duties_power_sheet();
		break;
	case KB_FORWARD:
		if (local()) player_skip_by(FORWARD_MS);
		break;
	case KB_BACK:
		if (local()) player_skip_by(-BACK_MS);
		break;
	case KB_SHUFFLE:
		if (local()) shuffle(u);
		break;
	case KB_FAVOURITE:
		if (local()) ui_favourite_key();
		break;
	case KB_REPEAT:
		if (local()) repeat(u);
		break;
	case KB_SHUFFLE_FAVOURITES:
		if (local()) start_shuffle(LIBRARY_SHUFFLE_FAV_TRACKS);
		break;
	case KB_SHUFFLE_SONGS:
		if (local()) start_shuffle(LIBRARY_SHUFFLE_TRACKS);
		break;
	case KB_SHUFFLE_ALBUMS:
		if (local()) start_shuffle(LIBRARY_SHUFFLE_ALBUMS);
		break;
	case KB_CONTINUE_BOOK:
		if (local()) continue_book(u);
		break;
	case KB_SLEEP:
		if (local()) sleep_timer();
		break;
	case KB_AMBIENT: ambient(u); break;
	case KB_EQ: equalizer(u); break;
	case KB_NIGHT: {
		ui_night_t n = {0};
		u->night_get(&n);
		u->night_set_on(!n.on);
		break;
	}
	default:
		if (a >= KB_OPEN_FIRST && a < KB_ACTION_COUNT && ui_open_page((ui_page_t)(a - KB_OPEN_FIRST))) duties_wake();
		break; /* else player_key's */
	}
}
