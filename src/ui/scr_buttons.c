#include "src/ui/scr_buttons.h"

#include <stdio.h>
#include <string.h>

#include "src/app/bookspeed.h"
#include "src/app/keybind.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rowcache.h"
#include "src/ui/rows.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/things.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

/* Where the R1's buttons are beside its screen, in screen pixels: from HiBy's drawing of the right side (power 13.0 to
 * 22.2 % of the way down the body, volume 28.2 to 46.2 %, play and next 52.1 to 70.1 %) and its front picture (the screen
 * starts 72 px down a body 1012 px tall). Power is where every page has its top bar, so the pages that draw them (this one
 * and the picker) have that at the bottom, and no mini player. */
#define POWER_Y 60
#define VOLUME_Y 211
#define TRACK_Y 454
#define HALF_H 92 /* the power button, or half a rocker */
#define ROCKER_W 44
#define ROCKER_X (480 - ROCKER_W)
#define ROCKER_R 22

#define CARD_X 16
#define CARD_W (ROCKER_X - 8 - CARD_X)
#define SEG_Y 654
#define BAR_Y 722 /* the top bar, at the bottom */
#define SEG_W 448
#define SEG_H 64
#define SEG_PAD 4

static const char *const action_names[KB_ACTION_COUNT] = { /* KB_FORWARD and KB_BACK: action_name's */
	/* TR: what a button does: no action */
	[KB_NOTHING] = TR_MARK("Nothing"),
	[KB_PLAYPAUSE] = TR_MARK("Play or pause"),
	[KB_NEXT] = TR_MARK("Next track"),
	[KB_PREV] = TR_MARK("Previous track"),
	[KB_VOL_UP] = TR_MARK("Volume up"),
	[KB_VOL_DOWN] = TR_MARK("Volume down"),
	/* TR: what a button does: the queue shuffled, or back in order */
	[KB_SHUFFLE] = TR_MARK("Shuffle on or off"),
	/* TR: what a button does: the song in or out of Favourites, or a bookmark in an audiobook */
	[KB_FAVOURITE] = TR_MARK("Favourite or bookmark"),
	[KB_EQ] = TR_MARK("Equalizer"),
	[KB_NIGHT] = TR_MARK("Night mode"),
	/* TR: what a button does: steps repeat through off, all and one */
	[KB_REPEAT] = TR_MARK("Repeat"),
	[KB_AMBIENT] = TR_MARK("Ambient"),
	[KB_SHUFFLE_FAVOURITES] = TR_MARK("Shuffle favourites"),
	[KB_SHUFFLE_SONGS] = TR_MARK("Shuffle all songs"),
	/* TR: what a button does: plays whole albums, in a random order */
	[KB_SHUFFLE_ALBUMS] = TR_MARK("Shuffle albums"),
	/* TR: what a button does: the audiobook heard last plays on */
	[KB_CONTINUE_BOOK] = TR_MARK("Continue my book"),
	[KB_SLEEP] = TR_MARK("Sleep timer"),
	/* TR: what a button does: a book or a podcast plays faster, through a few speeds and back to normal */
	[KB_SPEED] = TR_MARK("Playback speed"),
	[KB_SHUFFLE_FAV_ALBUMS] = TR_MARK("Shuffle favourite albums"),
	[KB_SHUFFLE_MOST] = TR_MARK("Shuffle most played"),
	/* TR: what a button does: plays one album, picked at random */
	[KB_ALBUM_RANDOM] = TR_MARK("Surprise me"),
	[KB_ALBUM_NEWEST] = TR_MARK("Newest album"),
	[KB_CONTINUE_PODCAST] = TR_MARK("Continue my podcast"),
	[KB_NEWEST_EPISODE] = TR_MARK("Newest episode"),
	[KB_EQ_NEXT] = TR_MARK("Next equalizer preset"),
	[KB_BLUETOOTH] = TR_MARK("Bluetooth"),
	[KB_WIFI] = TR_MARK("Wi-Fi"),
	[KB_APPEARANCE] = TR_MARK("Light or dark"),
	/* TR: what a button does: opens the page that turns the R1 off or restarts it */
	[KB_POWER_PAGE] = TR_MARK("Power off or restart"),
	/* The pages by their own names: open_text puts "Open" to them. */
	[KB_OPEN_NOW_PLAYING] = TR_MARK("Now Playing"),
	[KB_OPEN_QUEUE] = TR_MARK("Queue"),
	[KB_OPEN_FAVOURITES] = TR_MARK("Favourites"),
	[KB_OPEN_PLAYLISTS] = TR_MARK("Playlists"),
	[KB_OPEN_BOOKS] = TR_MARK("Audiobooks"),
	[KB_OPEN_PODCASTS] = TR_MARK("Podcasts"),
	[KB_OPEN_RADIO] = TR_MARK("Radio"),
	[KB_OPEN_SPOTIFY] = "Spotify",
	[KB_OPEN_TIDAL] = "TIDAL",
	[KB_OPEN_SEARCH] = TR_MARK("Search"),
	[KB_OPEN_HOME] = TR_MARK("Home"),
	[KB_OPEN_LYRICS] = TR_MARK("Lyrics"),
	/* TR: what a button does: opens the album (the artist) of the song playing */
	[KB_OPEN_SONG_ALBUM] = TR_MARK("This song's album"),
	[KB_OPEN_SONG_ARTIST] = TR_MARK("This song's artist"),
	[KB_OPEN_ALBUMS] = TR_MARK("Albums"),
	[KB_OPEN_ARTISTS] = TR_MARK("Artists"),
	[KB_OPEN_TRACKS] = TR_MARK("Tracks"),
	[KB_OPEN_FOLDERS] = TR_MARK("Folders"),
	[KB_OPEN_EQ] = TR_MARK("Equalizer"),
	[KB_OPEN_BLUETOOTH] = TR_MARK("Bluetooth"),
	[KB_OPEN_SETTINGS] = TR_MARK("Settings"),
};

/* One thing of the person's: a group's row that opens a list to pick it from, and that list's title. */
static const struct {
	const char *row, *title, *none;
} kinds[KB_KINDS] = {
	/* TR: "A playlist" to "A radio station": rows that open a list to pick one from, for a button to play or open */
	[KB_KIND_PLAYLIST] = {TR_MARK("A playlist"), TR_MARK("Playlists"), TR_MARK("No playlists yet")},
	[KB_KIND_ALBUM] = {TR_MARK("An album"), TR_MARK("Albums"), TR_MARK("No music yet")},
	[KB_KIND_ARTIST] = {TR_MARK("An artist"), TR_MARK("Artists"), TR_MARK("No music yet")},
	[KB_KIND_GENRE] = {TR_MARK("A genre"), TR_MARK("Genres"), TR_MARK("No genre tags in your library")},
	[KB_KIND_STATION] = {TR_MARK("A radio station"), TR_MARK("Radio"), TR_MARK("No stations yet")},
};
/* The picker's groups, each a page of plain rows. Nothing is on the picker itself. */
#define GROUPS 4
#define GROUP_ROWS 24
static const char *const group_names[GROUPS] = {
	TR_MARK("Playback"),
	/* TR: the actions a button can have that start something playing: a book, a shuffle */
	TR_MARK("Start listening"),
	/* TR: the actions a button can have that open a page: Spotify, the queue */
	TR_MARK("Open a page"),
	/* TR: the actions a button can have that turn something on or off: night mode, repeat */
	TR_MARK("Switches")};
#define THING(kind) (KB_ACTION_COUNT + (kind)) /* a row that opens the kind's list */
static const struct {
	kb_do_t what; /* done to a thing picked from here (KB_DO_PLAY: or shuffled, asked then) */
	int act[GROUP_ROWS], n;
} groups[GROUPS] = {
	/* Each with what is most likely wanted first. */
	{KB_DO_ADD, {KB_PLAYPAUSE, KB_NEXT, KB_PREV, KB_FAVOURITE, KB_VOL_UP, KB_VOL_DOWN, THING(KB_KIND_PLAYLIST), KB_FORWARD,
		KB_BACK, KB_SPEED}, 10},
	{KB_DO_PLAY, {THING(KB_KIND_PLAYLIST), KB_SHUFFLE_FAVOURITES, KB_SHUFFLE_FAV_ALBUMS, KB_SHUFFLE_SONGS, THING(KB_KIND_ALBUM),
		THING(KB_KIND_ARTIST), KB_CONTINUE_BOOK, KB_CONTINUE_PODCAST, THING(KB_KIND_STATION), KB_SHUFFLE_ALBUMS, KB_SHUFFLE_MOST,
		KB_ALBUM_RANDOM, KB_ALBUM_NEWEST, KB_NEWEST_EPISODE, THING(KB_KIND_GENRE)}, 15},
	{KB_DO_OPEN, {KB_OPEN_NOW_PLAYING, KB_OPEN_QUEUE, KB_OPEN_FAVOURITES, THING(KB_KIND_PLAYLIST), KB_OPEN_PLAYLISTS,
		KB_OPEN_SPOTIFY, KB_OPEN_SEARCH, KB_OPEN_LYRICS, KB_OPEN_SONG_ALBUM, KB_OPEN_SONG_ARTIST, KB_OPEN_ALBUMS, KB_OPEN_ARTISTS,
		THING(KB_KIND_ALBUM), THING(KB_KIND_ARTIST), KB_OPEN_PODCASTS, KB_OPEN_BOOKS, KB_OPEN_TIDAL, KB_OPEN_RADIO, KB_OPEN_TRACKS,
		KB_OPEN_FOLDERS, KB_OPEN_HOME, KB_OPEN_EQ, KB_OPEN_BLUETOOTH, KB_OPEN_SETTINGS}, 24},
	{KB_DO_PLAY, {KB_SHUFFLE, KB_REPEAT, KB_SLEEP, KB_EQ, KB_EQ_NEXT, KB_BLUETOOTH, KB_NIGHT, KB_APPEARANCE, KB_AMBIENT, KB_WIFI,
		KB_POWER_PAGE}, 11},
};
#define ACTION_CAP 224 /* an action's text */
#define PICK_Y POWER_Y /* the first row's top, level with the first button's */
#define PICK_H 80
#define PICK_GAP 32
#define ACTION_H 72 /* a group of eight is in view whole */
#define CHECK_W 40 /* the tick's or the caret's room at a row's end */
#define DEFAULT_W 120 /* the room of "Default" there */
#define LIT_MS 200 /* a key let go stays lit this long: a short press is seen */

/* The R1's buttons down its right side: their tops on the screen. They have no names of their own: what each does is the
 * person's to set, so the pages show which one it is by where it is. */
static const int key_y[KB_BTN_COUNT] = {[KB_BTN_PLAY] = TRACK_Y, [KB_BTN_NEXT] = TRACK_Y + HALF_H, [KB_BTN_VOL_UP] = VOLUME_Y,
	[KB_BTN_VOL_DOWN] = VOLUME_Y + HALF_H, [KB_BTN_POWER] = POWER_Y};

/* The small R1 at the top bar's right end, seen from the front, for the pages whose rows need the whole width. */
#define MINI_X 14 /* in the bar's KIT_BAR_TARGET */
#define MINI_W 36
#define MINI_H 64
#define MINI_KEY_H 7
#define MINI_KEY_W 4
#define MINI_LIT_W 14 /* the one being set sticks out, and goes in as it is pressed */
#define MINI_FIRST_MS 700 /* from the page's coming to the first press shown */
#define MINI_WAIT_MS 200  /* a page sliding: looked at again after this */
static const int mini_y[KB_BTN_COUNT] = {[KB_BTN_PLAY] = 36, [KB_BTN_NEXT] = 44, [KB_BTN_VOL_UP] = 17, [KB_BTN_VOL_DOWN] = 25,
	[KB_BTN_POWER] = 5};

typedef struct {
	lv_obj_t *key[KB_BTN_COUNT], *fill[KB_BTN_COUNT];
	lv_obj_t *power; /* the one icon: a press of it is always the screen */
} rail_t;

typedef struct {
	lv_obj_t *box, *key[KB_BTN_COUNT];
} mini_t;

static const char *const gesture_names[KB_GESTURES] = {TR_MARK("Press"), TR_MARK("Double press"), TR_MARK("Hold")};
static const char *const click_names[3] = {TR_MARK("One click"), TR_MARK("Two clicks"), TR_MARK("Three clicks")};

static struct {
	nav_screen_t scr;
	lv_obj_t *seg[KB_GESTURES];
	bool restored; /* the gesture came back with the page: kept */
	lv_obj_t *row[KB_BTN_COUNT]; /* a button's action */
	rail_t rail;
	lv_timer_t *unlight; /* once: puts out the keys let go */
	bool down[KB_BTN_COUNT];
	lv_obj_t *text[KB_BTN_COUNT], *caret[KB_BTN_COUNT];
	lv_obj_t *reset;
	int gesture; /* the kb_gesture_t shown */
	keybind_map_t map;
} s;

/* A slot's action: what it is now, what it is at first, Nothing, and the groups. */
enum { PICK_NOW, PICK_DEFAULT, PICK_NOTHING, PICK_GROUP, PICK_ROWS = PICK_GROUP + GROUPS };
static struct {
	nav_screen_t scr;
	lv_obj_t *header, *row[PICK_ROWS], *text[PICK_ROWS], *line[PICK_ROWS];
	lv_obj_t *none_default; /* Nothing is what it is at first */
	rail_t rail;
	int slot;
} pick;

static struct {
	nav_screen_t scr;
	lv_obj_t *header, *col, *row[GROUP_ROWS], *text[GROUP_ROWS], *tick[GROUP_ROWS], *caret[GROUP_ROWS];
	mini_t mini;
	int group;
} grp;

/* A kind's things, to pick one of. */
static struct {
	nav_screen_t scr;
	lv_obj_t *header, *none;
	vlist_t *list;
	rowcache_t *cache;
	mini_t mini;
	int group;
	kb_kind_t kind;
	thing_row_t held; /* the one tapped, while the sheet asks how it is to play */
} thg;

/* ---- the actions ----------------------------------------------------------- */

/* A hold set to nothing on a button whose press changes the volume: the volume goes on changing. */
static bool hold_repeats(int slot) {
	if (slot >= KB_SLOT_REMOTE(1) || slot % KB_GESTURES != KB_HOLD) return false;
	kb_action_t press = s.map.act[slot - KB_HOLD + KB_PRESS];
	return press == KB_VOL_UP || press == KB_VOL_DOWN;
}

/* The name of the thing the slot's action is on. */
static const char *slot_name(int slot) {
	char pref[KEYBIND_PREF_CAP];
	return keybind_name_pref(slot, pref) ? prefs_get(pref, "") : "";
}

/* An action's own name; buf holds a skip's, with its length. */
static const char *action_name(kb_action_t a, char buf[ACTION_CAP]) {
	if (a != KB_FORWARD && a != KB_BACK) return tr_item(action_names[a]);
	bool on = a == KB_FORWARD;
	int secs = bookspeed_skip_s(prefs_get(on ? "book.forward_s" : "book.back_s", NULL), on);
	/* TR: what a button does: skips this far on, or back, in what plays: 15, 30, 45 or 60 seconds */
	const char *fmt = on ? trn("Forward %d second", "Forward %d seconds", secs) : trn("Back %d second", "Back %d seconds", secs);
	snprintf(buf, ACTION_CAP, fmt, secs);
	return buf;
}

/* An action as the page says it; buf holds a page's or a thing's. */
static const char *action_text(int slot, kb_action_t a, char buf[ACTION_CAP]) {
	kb_do_t what;
	/* TR: what holding a volume button does: as long as it is held, the volume goes on changing */
	if (a == KB_NOTHING && hold_repeats(slot)) return tr("Keep changing volume");
	if (keybind_thing(a, NULL, &what)) {
		/* TR: what a button does to a playlist, an album, an artist, a genre or a station; %s is its name */
		const char *fmt = what == KB_DO_PLAY ? tr("Play %s") : what == KB_DO_SHUFFLE ? tr("Shuffle %s") :
			what == KB_DO_ADD ? tr("Add to %s") : tr("Open %s");
		snprintf(buf, ACTION_CAP, fmt, slot_name(slot));
		return buf;
	}
	if (a < KB_OPEN_FIRST || a == KB_OPEN_SONG_ALBUM || a == KB_OPEN_SONG_ARTIST) return action_name(a, buf);
	/* TR: what a button does: opens a page; %s is its name, "Spotify", "Favourites" */
	snprintf(buf, ACTION_CAP, tr("Open %s"), tr_item(action_names[a]));
	return buf;
}

/* A row of n names to pick one of (make_segments), `on` picked. */
static void show_segment(lv_obj_t *const *seg, int n, int on) {
	for (int i = 0; i < n; i++) {
		if (i == on) style_bg(seg[i], ROLE_KEY_DOWN);
		else style_press_only(seg[i], ROLE_PRESSED);
		style_text(lv_obj_get_child(seg[i], 0), i == on ? &inter_semibold_26 : &inter_regular_24, i == on ? ROLE_TEXT : ROLE_TEXT_DIM);
	}
}

static lv_obj_t *box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, int32_t radius) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_set_style_radius(o, radius, 0);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return o;
}

/* ---- the drawn buttons ----------------------------------------------------- */

/* The buttons, blank, running off the screen's edge towards the real ones. */
static void make_rail(rail_t *r, lv_obj_t *root) {
	for (int b = 0; b < KB_BTN_COUNT; b++) {
		/* A rocker's half shows its half of the whole rocker, a line's width short of the other's. */
		bool lower = b == KB_BTN_NEXT || b == KB_BTN_VOL_DOWN, upper = b == KB_BTN_PLAY || b == KB_BTN_VOL_UP;
		int32_t h = HALF_H - (lower || upper ? 1 : 0), whole = lower || upper ? 2 * HALF_H : HALF_H;
		lv_obj_t *k = r->key[b] = box(root, ROCKER_X, key_y[b] - KIT_STATUS_H + (lower ? 1 : 0), ROCKER_W, h, 0);
		r->fill[b] = box(k, 0, lower ? h - whole : 0, ROCKER_W + ROCKER_R, whole, ROCKER_R);
	}
	r->power = kit_icon(r->key[KB_BTN_POWER], &icons_r32, ICON_POWER, ROLE_TEXT);
	lv_obj_center(r->power);
}

static void light_key(rail_t *r, int b, bool lit) {
	style_bg(r->fill[b], lit ? ROLE_ACCENT_FILL : ROLE_KEY_DOWN);
	if (b == KB_BTN_POWER) style_text(r->power, NULL, lit ? ROLE_ON_ACCENT : ROLE_TEXT);
}

/* The slot's button lit; none and no buttons at all for the remote's. */
static void show_rail(rail_t *r, int slot) {
	for (int b = 0; b < KB_BTN_COUNT; b++) {
		lv_obj_set_flag(r->key[b], LV_OBJ_FLAG_HIDDEN, slot >= KB_SLOT_REMOTE(1));
		light_key(r, b, b == slot / KB_GESTURES);
	}
}

static void mini_play(void);

static void make_mini(mini_t *m, lv_obj_t *header) {
	m->box = box(header, 480 - KIT_BAR_TARGET, 0, KIT_BAR_TARGET, KIT_TOPBAR_H, 0);
	int32_t top = (KIT_TOPBAR_H - MINI_H) / 2;
	lv_obj_t *body = box(m->box, MINI_X, top, MINI_W, MINI_H, 7);
	lv_obj_set_style_border_width(body, 2, 0);
	style_apply(body, PROP_BORDER, ROLE_TEXT_FAINT, 0);
	for (int b = 0; b < KB_BTN_COUNT; b++) m->key[b] = box(m->box, MINI_X + MINI_W + 1, top + mini_y[b], MINI_KEY_W, MINI_KEY_H, 1);
	nav_header_set_right(header, KIT_BAR_TARGET);
}

static void show_mini(mini_t *m, int slot) {
	lv_obj_set_flag(m->box, LV_OBJ_FLAG_HIDDEN, slot >= KB_SLOT_REMOTE(1));
	for (int b = 0; b < KB_BTN_COUNT; b++) {
		bool lit = b == slot / KB_GESTURES;
		lv_obj_set_width(m->key[b], lit ? MINI_LIT_W : MINI_KEY_W);
		style_bg(m->key[b], lit ? ROLE_ACCENT_FILL : ROLE_TEXT_FAINT);
	}
	mini_play();
}

/* The small R1's button pressed as the gesture is, over and over: how far it sticks out, and for how long. A timer and not
 * an animation, which would keep all that waits for a still UI (uiidle.h) from its turn. */
typedef struct {
	uint8_t w;
	uint16_t ms;
} mini_step_t;
#define MINI_MID_W ((MINI_LIT_W + MINI_KEY_W) / 2)
#define MINI_OUT(t) {MINI_LIT_W, t}
#define MINI_IN(t) {MINI_MID_W, 30}, {MINI_KEY_W, t}, {MINI_MID_W, 30}
static const mini_step_t mini_press[] = {MINI_OUT(1400), MINI_IN(150)};
static const mini_step_t mini_double[] = {MINI_OUT(1400), MINI_IN(110), MINI_OUT(120), MINI_IN(110)};
static const mini_step_t mini_hold[] = {MINI_OUT(1400), MINI_IN(1000)};
static const struct {
	const mini_step_t *step;
	int n;
} mini_steps[KB_GESTURES] = {[KB_PRESS] = {mini_press, sizeof mini_press / sizeof *mini_press},
	[KB_DOUBLE] = {mini_double, sizeof mini_double / sizeof *mini_double},
	[KB_HOLD] = {mini_hold, sizeof mini_hold / sizeof *mini_hold}};

static struct {
	lv_timer_t *timer; /* while a small R1 is in sight and the screen is lit */
	int step;
	bool dark;
} play;

static bool mini_width(int32_t w) {
	mini_t *const minis[] = {&grp.mini, &thg.mini};
	bool seen = false;
	for (int i = 0; i < 2; i++) {
		if (!lv_obj_is_visible(minis[i]->box)) continue;
		lv_obj_set_width(minis[i]->key[pick.slot / KB_GESTURES], w);
		seen = true;
	}
	return seen;
}

static void on_mini(lv_timer_t *t) {
	int g = pick.slot % KB_GESTURES;
	/* Out and still while the page itself slides; a list that scrolls does not stop it. */
	bool busy = pick.slot >= KB_SLOT_REMOTE(1) || nav_is_moving();
	play.step = busy ? 0 : (play.step + 1) % mini_steps[g].n;
	const mini_step_t *s1 = &mini_steps[g].step[play.step];
	if (!mini_width(s1->w)) { /* the page was left: its next show starts it again */
		lv_timer_delete(t);
		play.timer = NULL;
		return;
	}
	lv_timer_set_period(t, busy ? MINI_WAIT_MS : s1->ms);
}

static void mini_play(void) {
	play.step = 0;
	if (play.dark || pick.slot >= KB_SLOT_REMOTE(1)) return;
	if (!play.timer) play.timer = lv_timer_create(on_mini, MINI_FIRST_MS, NULL);
	if (!play.timer) return;
	lv_timer_set_period(play.timer, MINI_FIRST_MS);
	lv_timer_reset(play.timer);
}

void buttons_screen(bool on) {
	play.dark = !on;
	if (on) {
		screen_id_t now = nav_current_id();
		if (now == SCR_BUTTON_GROUP || now == SCR_BUTTON_THING) mini_play();
		return;
	}
	if (!play.timer) return;
	lv_timer_delete(play.timer);
	play.timer = NULL;
	mini_width(MINI_LIT_W);
}

static void on_unlight(lv_timer_t *t) {
	(void)t;
	s.unlight = NULL; /* (once: LVGL deletes it) */
	for (int b = 0; b < KB_BTN_COUNT; b++)
		if (!s.down[b]) light_key(&s.rail, b, false);
}

void buttons_key(key_action_t key, bool down) {
	int b = key == KEY_ACT_POWER ? KB_BTN_POWER : keybind_button(key);
	if (b < 0 || !s.rail.key[b]) return;
	if (down && nav_current_id() != SCR_BUTTONS) return;
	if (down == s.down[b]) return;
	s.down[b] = down;
	if (down) {
		light_key(&s.rail, b, true);
		return;
	}
	if (s.unlight) lv_timer_delete(s.unlight);
	s.unlight = lv_timer_create(on_unlight, LIT_MS, NULL);
	if (s.unlight) lv_timer_set_repeat_count(s.unlight, 1);
	else light_key(&s.rail, b, false);
}

/* ---- the page's rows ------------------------------------------------------- */

static void refresh(void) {
	keybind_load(&s.map, prefs_get);
	show_segment(s.seg, KB_GESTURES, s.gesture);
	for (int b = 0; b < KB_BTN_COUNT; b++) {
		int slot = KB_SLOT(b, s.gesture);
		bool offered = keybind_pref(slot) != NULL;
		char buf[ACTION_CAP];
		/* TR: "Screen on or off": beside the power button, what its press does (it cannot be changed) */
		kit_label_set(s.text[b], offered ? action_text(slot, s.map.act[slot], buf) : tr("Screen on or off"));
		style_text(s.text[b], NULL, !offered ? ROLE_TEXT_FAINT : s.map.act[slot] == KB_NOTHING ? ROLE_TEXT_DIM : ROLE_TEXT);
		lv_obj_set_flag(s.caret[b], LV_OBJ_FLAG_HIDDEN, !offered);
		lv_obj_set_flag(s.row[b], LV_OBJ_FLAG_CLICKABLE, offered);
		lv_obj_set_flag(s.rail.key[b], LV_OBJ_FLAG_CLICKABLE, offered);
	}
	lv_obj_set_flag(s.reset, LV_OBJ_FLAG_HIDDEN, keybind_sides_default(&s.map));
}

/* ---- the picker ------------------------------------------------------------ */

/* The picker's rows down from the top: what the slot does now, what it does at first and Nothing, each once, then the
 * groups. Beside the drawn buttons, or as wide as the page for the remote, which has none here. */
static void pick_show(intptr_t arg, int32_t scroll_y) {
	(void)scroll_y;
	pick.slot = arg >= 0 && arg < KB_SLOTS && keybind_pref((int)arg) ? (int)arg : 0;
	keybind_load(&s.map, prefs_get);
	bool remote = pick.slot >= KB_SLOT_REMOTE(1);
	kb_action_t now = s.map.act[pick.slot], first = keybind_default(pick.slot);
	char text[ACTION_CAP];
	nav_header_set_title(pick.header, remote ? tr(click_names[pick.slot - KB_SLOT_REMOTE(1)]) : tr(gesture_names[pick.slot % KB_GESTURES]));
	kit_label_set(pick.text[PICK_NOW], action_text(pick.slot, now, text));
	kit_label_set(pick.text[PICK_DEFAULT], action_text(pick.slot, first, text));
	kit_label_set(pick.text[PICK_NOTHING], action_text(pick.slot, KB_NOTHING, text));
	lv_obj_set_flag(pick.none_default, LV_OBJ_FLAG_HIDDEN, first != KB_NOTHING);
	int32_t w = remote ? 480 : ROCKER_X, y = PICK_Y - KIT_STATUS_H;
	for (int i = 0; i < PICK_ROWS; i++) {
		bool shown = i == PICK_DEFAULT ? first != now && first != KB_NOTHING : i != PICK_NOTHING || now != KB_NOTHING;
		lv_obj_set_flag(pick.row[i], LV_OBJ_FLAG_HIDDEN, !shown);
		if (!shown) continue;
		if (i == PICK_GROUP) y += PICK_GAP;
		lv_obj_set_y(pick.row[i], y);
		lv_obj_set_width(pick.row[i], w);
		lv_obj_set_width(pick.text[i], w - 2 * KIT_MARGIN - (i == PICK_DEFAULT || (i == PICK_NOTHING && first == KB_NOTHING) ? DEFAULT_W : CHECK_W));
		if (pick.line[i]) lv_obj_set_width(pick.line[i], w - 2 * KIT_MARGIN);
		y += PICK_H;
	}
	show_rail(&pick.rail, pick.slot);
}

/* The slot's new action, on a thing or NULL, and back to the page the picker was opened from. */
static void choose_thing(kb_action_t act, const thing_row_t *thing) {
	screen_id_t now = nav_current_id();
	if (now != SCR_BUTTON_PICK && now != SCR_BUTTON_GROUP && now != SCR_BUTTON_THING) return; /* (a second tap as it slides away) */
	const ui_actions_t *a = ui_actions();
	if (a && a->set_button && (thing || act != s.map.act[pick.slot]))
		a->set_button(pick.slot, (int)act, thing ? thing->key : NULL, thing ? thing->name : NULL);
	nav_back_past3(SCR_BUTTON_PICK, SCR_BUTTON_GROUP, SCR_BUTTON_THING);
	nav_drop_forward();
	if (pick.slot >= KB_SLOT_REMOTE(1)) buttons_remote_open(); /* its three clicks again, for the next */
}

static void choose(kb_action_t act) {
	choose_thing(act, NULL);
}

static void on_now(lv_event_t *e) {
	(void)e;
	choose(s.map.act[pick.slot]);
}

static void on_default(lv_event_t *e) {
	(void)e;
	choose(keybind_default(pick.slot));
}

static void on_nothing(lv_event_t *e) {
	(void)e;
	choose(KB_NOTHING);
}

static void on_group(lv_event_t *e) {
	if (nav_current_id() == SCR_BUTTON_PICK)
		nav_go(SCR_BUTTON_GROUP, pick.slot + KB_SLOTS * (intptr_t)lv_event_get_user_data(e));
}

/* The slot is set to one of this kind, for what a group does (played: or shuffled). */
static bool thing_now(kb_kind_t kind, kb_do_t what) {
	kb_kind_t k;
	kb_do_t w;
	if (!keybind_thing(s.map.act[pick.slot], &k, &w)) return false;
	return k == kind && (w == KB_DO_SHUFFLE ? KB_DO_PLAY : w) == what;
}

/* arg: the slot, and KB_SLOTS times the group. */
static void grp_show(intptr_t arg, int32_t scroll_y) {
	if (arg < 0 || arg >= KB_SLOTS * GROUPS) arg = 0;
	pick.slot = (int)(arg % KB_SLOTS);
	grp.group = (int)(arg / KB_SLOTS);
	keybind_load(&s.map, prefs_get);
	nav_header_set_title(grp.header, tr(group_names[grp.group]));
	show_mini(&grp.mini, pick.slot);
	for (int i = 0; i < GROUP_ROWS; i++) {
		bool shown = i < groups[grp.group].n;
		lv_obj_set_flag(grp.row[i], LV_OBJ_FLAG_HIDDEN, !shown);
		if (!shown) continue;
		int a = groups[grp.group].act[i];
		char buf[ACTION_CAP];
		bool list = a >= KB_ACTION_COUNT, now = a == (int)s.map.act[pick.slot];
		if (list) now = thing_now((kb_kind_t)(a - KB_ACTION_COUNT), groups[grp.group].what);
		/* TR: a row that opens the playlists, for a button that puts the song playing into one of them */
		kit_label_set(grp.text[i], !list ? action_name((kb_action_t)a, buf) : groups[grp.group].what == KB_DO_ADD ? tr("Add to a playlist") :
			tr(kinds[a - KB_ACTION_COUNT].row));
		lv_obj_set_flag(grp.tick[i], LV_OBJ_FLAG_HIDDEN, !now);
		lv_obj_set_flag(grp.caret[i], LV_OBJ_FLAG_HIDDEN, now || !list);
	}
	lv_obj_update_layout(grp.col);
	lv_obj_scroll_to_y(grp.col, scroll_y, LV_ANIM_OFF);
}

static int32_t grp_scroll_y(void) {
	return lv_obj_get_scroll_y(grp.col);
}

static void on_action(lv_event_t *e) {
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	int a = i < groups[grp.group].n ? groups[grp.group].act[i] : KB_ACTION_COUNT + KB_KINDS;
	if (a < KB_ACTION_COUNT) choose((kb_action_t)a);
	else if (a < KB_ACTION_COUNT + KB_KINDS && nav_current_id() == SCR_BUTTON_GROUP)
		nav_go(SCR_BUTTON_THING, pick.slot + KB_SLOTS * (grp.group + GROUPS * (a - KB_ACTION_COUNT)));
}

static lv_obj_t *make_page(nav_screen_t *scr, lv_obj_t **header, const char *title, void (*show_fn)(intptr_t, int32_t));

/* ---- one thing of the person's --------------------------------------------- */

static size_t thg_fetch(void *ud, size_t offset, size_t limit, void *out) {
	(void)ud;
	return things_fetch(thg.kind, offset, limit, out);
}

static void thg_refresh(void) {
	rowcache_clear(thg.cache);
	size_t n = things_count(thg.kind);
	lv_label_set_text(thg.none, tr(kinds[thg.kind].none));
	lv_obj_set_flag(thg.none, LV_OBJ_FLAG_HIDDEN, n > 0);
	vlist_set_count(thg.list, n);
	vlist_rebind(thg.list); /* another kind of the same count */
}

/* arg: the slot, KB_SLOTS times the group, and KB_SLOTS * GROUPS times the kind. */
static void thg_show(intptr_t arg, int32_t scroll_y) {
	if (arg < 0 || arg >= KB_SLOTS * GROUPS * KB_KINDS) arg = 0;
	pick.slot = (int)(arg % KB_SLOTS);
	thg.group = (int)(arg / KB_SLOTS % GROUPS);
	thg.kind = (kb_kind_t)(arg / (KB_SLOTS * GROUPS));
	keybind_load(&s.map, prefs_get);
	nav_header_set_title(thg.header, tr(kinds[thg.kind].title));
	show_mini(&thg.mini, pick.slot);
	thg_refresh();
	vlist_scroll_to(thg.list, scroll_y);
}

static int32_t thg_scroll_y(void) {
	return vlist_scroll_y(thg.list);
}

static void thg_library_changed(void) {
	if (nav_current_id() == SCR_BUTTON_THING) thg_refresh();
}

static void on_how(void *ud, int choice) {
	(void)ud;
	if (choice == 0 || choice == 1)
		choose_thing(keybind_thing_action(thg.kind, choice == 1 ? KB_DO_SHUFFLE : KB_DO_PLAY), &thg.held);
}

static void on_thing(lv_event_t *e) {
	const thing_row_t *r = rowcache_get(thg.cache, vlist_index_of(lv_event_get_current_target(e)));
	if (!r || !r->key[0] || nav_current_id() != SCR_BUTTON_THING) return;
	thg.held = *r;
	kb_do_t what = groups[thg.group].what;
	if (what == KB_DO_PLAY && keybind_thing_action(thg.kind, KB_DO_SHUFFLE) != KB_NOTHING) {
		const char *const options[] = {tr("Play"), tr("Shuffle")};
		sheet_open(thg.held.name, options, 2, on_how, NULL);
		return;
	}
	choose_thing(keybind_thing_action(thg.kind, what), &thg.held);
}

static lv_obj_t *thg_make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_text(ud, parent);
	lv_obj_add_event_cb(r, on_thing, LV_EVENT_SHORT_CLICKED, NULL);
	return r;
}

static void thg_bind_row(void *ud, lv_obj_t *row, size_t i) {
	(void)ud;
	const thing_row_t *r = rowcache_get(thg.cache, i);
	if (!r) {
		rows_clear(row);
		return;
	}
	char pref[KEYBIND_PREF_CAP];
	bool now = thing_now(thg.kind, groups[thg.group].what) && keybind_what_pref(pick.slot, pref) &&
		strcmp(prefs_get(pref, ""), r->key) == 0;
	rows_bind(row, NULL, r->name, now ? ROLE_ACCENT : ROLE_TEXT, r->line, NULL);
}

static void make_things(void) {
	lv_obj_t *root = make_page(&thg.scr, &thg.header, "", thg_show);
	make_mini(&thg.mini, thg.header);
	thg.scr.scroll_y = thg_scroll_y;
	thg.scr.library_changed = thg_library_changed;
	thg.cache = rowcache_create(sizeof(thing_row_t), 16, 4, thg_fetch, NULL);
	lv_obj_t *body = rows_body(root);
	thg.list = vlist_create(body, KIT_ROW_H, 0, thg_make_row, thg_bind_row, NULL);
	vlist_set_fastscroll(thg.list, NULL, NULL);
	nav_header_track(thg.header, vlist_scroller(thg.list));
	thg.none = kit_label(body, type_body, ROLE_TEXT_DIM, 480 - 2 * KIT_MARGIN);
	lv_obj_set_pos(thg.none, KIT_MARGIN, 24);
	nav_register(SCR_BUTTON_THING, &thg.scr);
}

static void on_button(lv_event_t *e) {
	nav_go(SCR_BUTTON_PICK, KB_SLOT((intptr_t)lv_event_get_user_data(e), s.gesture));
}

static void on_gesture(lv_event_t *e) {
	s.gesture = (int)(intptr_t)lv_event_get_user_data(e);
	refresh();
}

static void on_reset_choice(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice != 0 || !a || !a->set_button) return;
	for (int i = 0; i < KB_SLOT_REMOTE(1); i++)
		if (keybind_pref(i) && s.map.act[i] != keybind_default(i)) a->set_button(i, keybind_default(i), NULL, NULL);
	refresh();
}

static void on_reset(lv_event_t *e) {
	(void)e;
	const char *const options[] = {tr("Restore"), tr("Cancel")};
	/* TR: asks before every side button does again what it did at first */
	sheet_open(tr("Restore koto's defaults?"), options, 2, on_reset_choice, NULL);
}

/* ---- the headphone remote -------------------------------------------------- */

static void on_clicks(void *ud, int choice) {
	(void)ud;
	if (choice >= 0 && choice < 3) nav_go(SCR_BUTTON_PICK, KB_SLOT_REMOTE(choice + 1));
}

void buttons_remote_open(void) {
	keybind_load(&s.map, prefs_get);
	sheet_row_t rows[3];
	char buf[3][ACTION_CAP];
	for (int i = 0; i < 3; i++) {
		int slot = KB_SLOT_REMOTE(i + 1);
		rows[i] = (sheet_row_t){.kind = SHEET_ROW_VALUE, .text = tr(click_names[i]), .value = action_text(slot, s.map.act[slot], buf[i]),
			.stack = true};
	}
	sheet_open_rows(tr("Headphone remote"), rows, 3, on_clicks, NULL);
}

/* ---- the page -------------------------------------------------------------- */

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	if (!s.restored) s.gesture = KB_PRESS;
	s.restored = false;
	for (int b = 0; b < KB_BTN_COUNT; b++) {
		s.down[b] = false; /* (let go while the R1 slept) */
		light_key(&s.rail, b, false);
	}
	refresh();
}

/* Back from the picker, the gesture is the one it was opened from. */
static void save_state(char *out, size_t cap) {
	snprintf(out, cap, "%d", s.gesture);
}

static void restore_state(const char *state) {
	if (state[0] < '0' || state[0] >= '0' + KB_GESTURES) return;
	s.gesture = state[0] - '0';
	s.restored = true;
}

/* The card beside n buttons, from b down: what they do. */
static void make_buttons(lv_obj_t *root, kb_button_t b, int n) {
	lv_obj_t *card = box(root, CARD_X, key_y[b] - KIT_STATUS_H, CARD_W, n * HALF_H, KIT_R_CARD);
	style_bg(card, ROLE_CARD);
	for (int i = 0; i < n; i++, b++) {
		lv_obj_t *r = s.row[b] = box(card, 0, i * HALF_H, CARD_W, HALF_H, KIT_R_CARD);
		style_press_only(r, ROLE_PRESSED);
		s.caret[b] = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
		lv_obj_align(s.caret[b], LV_ALIGN_RIGHT_MID, -KIT_MARGIN + 4, 0);
		s.text[b] = kit_label(r, type_body, ROLE_TEXT, CARD_W - 2 * KIT_MARGIN - 24);
		lv_obj_align(s.text[b], LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
		lv_obj_add_event_cb(r, on_button, LV_EVENT_CLICKED, (void *)(intptr_t)b);
		lv_obj_add_event_cb(s.rail.key[b], on_button, LV_EVENT_CLICKED, (void *)(intptr_t)b);
		if (i) kit_hairline(card, KIT_MARGIN, i * HALF_H, CARD_W - KIT_MARGIN, ROLE_SEP_CARD);
	}
}

/* A row of n names over the bar, one of them picked: each as wide as its name needs. */
static void make_segments(lv_obj_t *root, lv_obj_t **seg, const char *const *names, int n, lv_event_cb_t cb) {
	lv_obj_t *c = box(root, CARD_X, SEG_Y - KIT_STATUS_H, SEG_W, SEG_H, KIT_R_BUTTON);
	style_bg(c, ROLE_CARD); /* (surface is the page's own colour in light) */
	int32_t spare = SEG_W - 2 * SEG_PAD, x = SEG_PAD;
	for (int i = 0; i < n; i++) spare -= lv_text_get_width(tr(names[i]), (uint32_t)strlen(tr(names[i])), &inter_semibold_26, 0);
	for (int i = 0; i < n; i++) {
		int32_t w = lv_text_get_width(tr(names[i]), (uint32_t)strlen(tr(names[i])), &inter_semibold_26, 0) + spare / n;
		lv_obj_t *b = seg[i] = box(c, x, SEG_PAD, w, SEG_H - 2 * SEG_PAD, KIT_R_BUTTON - SEG_PAD);
		x += w;
		lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
		lv_obj_set_ext_click_area(b, SEG_PAD);
		lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		lv_obj_t *l = lv_label_create(b);
		lv_label_set_text(l, tr(names[i]));
		lv_obj_center(l);
	}
}

/* A plain row, full width, h tall at y, with a line under it unless it is its run's last. */
static lv_obj_t *make_row(lv_obj_t *parent, int32_t y, int32_t h, bool last, lv_event_cb_t cb, intptr_t ud) {
	lv_obj_t *r = box(parent, 0, y, 480, h, 0);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	style_press_only(r, ROLE_SURFACE);
	lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, (void *)ud);
	if (!last) kit_hairline(r, KIT_MARGIN, h - 1, 480 - KIT_MARGIN, ROLE_SEP);
	return r;
}

static lv_obj_t *row_text(lv_obj_t *row) {
	lv_obj_t *l = kit_label(row, type_body, ROLE_TEXT, 480 - 2 * KIT_MARGIN - CHECK_W);
	lv_obj_align(l, LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	return l;
}

static lv_obj_t *row_mark(lv_obj_t *row, const char *glyph, role_t role) {
	lv_obj_t *i = kit_icon(row, &icons_r24, glyph, role);
	lv_obj_align(i, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	return i;
}

static lv_obj_t *make_page(nav_screen_t *scr, lv_obj_t **header, const char *title, void (*show_fn)(intptr_t, int32_t)) {
	lv_obj_t *root = nav_make_root();
	*scr = (nav_screen_t){.root = root, .show = show_fn};
	style_bg(root, ROLE_BG);
	*header = nav_header(root, title, true);
	return root;
}

/* "Default" at the end of the row of what the button does at first. */
static lv_obj_t *row_default(lv_obj_t *row) {
	lv_obj_t *l = kit_label(row, type_label, ROLE_TEXT_FAINT, DEFAULT_W - 8);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_RIGHT, 0);
	/* TR: at the end of a row: the action a button has until another is picked for it */
	lv_label_set_text(l, tr("Default"));
	lv_obj_align(l, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	return l;
}

static void make_picker(void) {
	lv_obj_t *root = make_page(&pick.scr, &pick.header, "", pick_show);
	pick.scr.bar_low = true;
	lv_obj_set_y(pick.header, BAR_Y - KIT_STATUS_H);
	static const lv_event_cb_t cbs[PICK_GROUP] = {on_now, on_default, on_nothing};
	for (int i = 0; i < PICK_ROWS; i++) {
		lv_obj_t *r = pick.row[i] = make_row(root, 0, PICK_H, true, i < PICK_GROUP ? cbs[i] : on_group, i - PICK_GROUP);
		pick.text[i] = row_text(r);
		if (i != PICK_NOTHING && i != PICK_ROWS - 1) pick.line[i] = kit_hairline(r, KIT_MARGIN, PICK_H - 1, 480 - 2 * KIT_MARGIN, ROLE_SEP);
		if (i < PICK_GROUP) continue;
		lv_label_set_text(pick.text[i], tr(group_names[i - PICK_GROUP]));
		row_mark(r, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	}
	row_mark(pick.row[PICK_NOW], ICON_CHECK, ROLE_ACCENT);
	style_text(pick.text[PICK_NOTHING], NULL, ROLE_TEXT_DIM);
	row_default(pick.row[PICK_DEFAULT]);
	pick.none_default = row_default(pick.row[PICK_NOTHING]);
	make_rail(&pick.rail, root);
	nav_register(SCR_BUTTON_PICK, &pick.scr);

	root = make_page(&grp.scr, &grp.header, "", grp_show);
	make_mini(&grp.mini, grp.header);
	grp.scr.scroll_y = grp_scroll_y;
	lv_obj_t *col = grp.col = box(root, 0, KIT_TOPBAR_H, 480, 800 - KIT_STATUS_H - KIT_TOPBAR_H, 0);
	kit_bottom_inset(col);
	lv_obj_add_flag(col, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(col, LV_DIR_VER);
	nav_header_track(grp.header, col);
	for (int i = 0; i < GROUP_ROWS; i++) {
		lv_obj_t *r = grp.row[i] = make_row(col, i * ACTION_H, ACTION_H, false, on_action, i);
		grp.text[i] = row_text(r);
		grp.tick[i] = row_mark(r, ICON_CHECK, ROLE_ACCENT);
		grp.caret[i] = row_mark(r, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	}
	nav_register(SCR_BUTTON_GROUP, &grp.scr);
}

void buttons_page_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .save_state = save_state, .restore_state = restore_state,
		.grouped = true, .bar_low = true};
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, tr("Button actions"), true);
	lv_obj_set_y(header, BAR_Y - KIT_STATUS_H);
	s.reset = kit_icon_button(header, ICON_ARROW_COUNTER_CLOCKWISE, 480 - KIT_BAR_TARGET, 0, on_reset, NULL);
	nav_header_set_right(header, KIT_BAR_TARGET);
	make_segments(root, s.seg, gesture_names, KB_GESTURES, on_gesture);
	make_rail(&s.rail, root);
	make_buttons(root, KB_BTN_POWER, 1);
	make_buttons(root, KB_BTN_VOL_UP, 2);
	make_buttons(root, KB_BTN_PLAY, 2);
	nav_register(SCR_BUTTONS, &s.scr);
	make_picker();
	make_things();
}
