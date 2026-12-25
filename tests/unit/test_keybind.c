#include <string.h>

#include "src/app/keybind.h"
#include "tests/unit/test.h"

static const char *no_prefs(const char *key, const char *def) {
	(void)key;
	return def;
}

static const char *some_prefs(const char *key, const char *def) {
	if (strcmp(key, "buttons.play.hold") == 0) return "favourite";
	if (strcmp(key, "buttons.next.double") == 0) return "forward";
	if (strcmp(key, "buttons.volup.press") == 0) return "none";
	if (strcmp(key, "buttons.next.press") == 0) return "launch";
	if (strcmp(key, "buttons.remote.two") == 0) return "back";
	return def;
}

static keybind_map_t defaults(void) {
	keybind_map_t m;
	keybind_load(&m, no_prefs);
	return m;
}

static void test_keybind_prefs(void) {
	keybind_map_t m = defaults();
	CHECK(keybind_sides_default(&m));
	m.act[KB_SLOT_REMOTE(2)] = KB_BACK; /* the remote is apart */
	CHECK(keybind_sides_default(&m));
	m = defaults();
	m.act[KB_SLOT(KB_BTN_POWER, KB_HOLD)] = KB_NOTHING; /* the power button is not */
	CHECK(!keybind_sides_default(&m));
	m = defaults();
	CHECK(m.act[KB_SLOT(KB_BTN_PLAY, KB_PRESS)] == KB_PLAYPAUSE);
	CHECK(m.act[KB_SLOT(KB_BTN_PLAY, KB_HOLD)] == KB_NOTHING);
	CHECK(m.act[KB_SLOT(KB_BTN_NEXT, KB_HOLD)] == KB_PREV); /* the R1 has no previous button */
	CHECK(m.act[KB_SLOT(KB_BTN_NEXT, KB_DOUBLE)] == KB_NOTHING); /* so a press need not wait for a second */
	CHECK(m.act[KB_SLOT(KB_BTN_VOL_DOWN, KB_PRESS)] == KB_VOL_DOWN);
	CHECK(m.act[KB_SLOT_REMOTE(2)] == KB_NEXT);
	CHECK(m.act[KB_SLOT_REMOTE(3)] == KB_PREV);
	for (int b = 0; b < KB_BTN_COUNT; b++) { /* every double press can be set, and none is at first */
		CHECK(keybind_pref(KB_SLOT(b, KB_DOUBLE)) != NULL && m.act[KB_SLOT(b, KB_DOUBLE)] == KB_NOTHING);
	}
	CHECK(m.act[KB_SLOT(KB_BTN_POWER, KB_HOLD)] == KB_POWER_PAGE);
	CHECK(keybind_pref(KB_SLOT(KB_BTN_POWER, KB_PRESS)) == NULL); /* always the screen */
	CHECK(keybind_pref(-1) == NULL && keybind_pref(KB_SLOTS) == NULL);

	keybind_load(&m, some_prefs);
	CHECK(!keybind_sides_default(&m));
	CHECK(m.act[KB_SLOT_REMOTE(2)] == KB_BACK);
	CHECK(m.act[KB_SLOT(KB_BTN_PLAY, KB_HOLD)] == KB_FAVOURITE);
	CHECK(m.act[KB_SLOT(KB_BTN_NEXT, KB_DOUBLE)] == KB_FORWARD);
	CHECK(m.act[KB_SLOT(KB_BTN_VOL_UP, KB_PRESS)] == KB_NOTHING);
	CHECK(m.act[KB_SLOT(KB_BTN_NEXT, KB_PRESS)] == KB_NEXT); /* a name of no action: the default */

	for (int i = 0; i < KB_ACTION_COUNT; i++) CHECK(keybind_parse(0, keybind_name((kb_action_t)i)) == (kb_action_t)i);
}

static void test_keybind_things(void) {
	char pref[KEYBIND_PREF_CAP];
	CHECK(keybind_what_pref(KB_SLOT(KB_BTN_VOL_DOWN, KB_PRESS), pref) && strcmp(pref, "buttons.voldown.press.what") == 0);
	CHECK(keybind_name_pref(KB_SLOT_REMOTE(3), pref) && strcmp(pref, "buttons.remote.three.name") == 0);
	CHECK(!keybind_what_pref(KB_SLOT(KB_BTN_POWER, KB_PRESS), pref));
	kb_kind_t kind;
	kb_do_t what;
	int n = 0;
	for (int a = 0; a < KB_ACTION_COUNT; a++) {
		bool thing = a >= KB_PLAYLIST_PLAY && a <= KB_STATION_PLAY;
		CHECK(keybind_thing((kb_action_t)a, &kind, &what) == thing);
		if (thing) CHECK(keybind_thing_action(kind, what) == (kb_action_t)a);
		n += thing;
	}
	CHECK(n == 13);
	CHECK(keybind_thing_action(KB_KIND_STATION, KB_DO_OPEN) == KB_NOTHING && !keybind_thing(KB_NOTHING, NULL, NULL));
}

static void test_keybind_keys(void) {
	CHECK(keybind_button(KEY_ACT_POWER) == -1 && keybind_button(KEY_ACT_NONE) == -1);
	CHECK(keybind_button(KEY_ACT_PREV) == -1); /* the R1 has no such button */
	CHECK(keybind_button(KEY_ACT_NEXT) == KB_BTN_NEXT);
	CHECK(keybind_key(KB_VOL_UP) == KEY_ACT_VOL_UP);
	CHECK(keybind_key(KB_SHUFFLE) == KEY_ACT_NONE);
}

/* As the buttons come: a press acts as the button goes down, and nothing waits. */
static void test_keybind_plain(void) {
	keybind_map_t m = defaults();
	keybind_t k = {0};
	int slot = KB_SLOT(KB_BTN_PLAY, KB_PRESS);
	CHECK(keybind_press(&k, &m, KB_BTN_PLAY, 1000) == slot);
	CHECK(keybind_held(&k, slot));
	CHECK(keybind_deadline(&k) == UINT64_MAX);
	CHECK(keybind_take(&k, 9000) == -1);
	CHECK(keybind_release(&k, KB_BTN_PLAY, 9000) == -1);
	CHECK(!keybind_held(&k, slot));
	CHECK(!keybind_held(&k, KB_SLOT_REMOTE(1)));
}

static void test_keybind_hold(void) {
	keybind_map_t m = defaults();
	keybind_t k = {0};
	int press = KB_SLOT(KB_BTN_PLAY, KB_PRESS), hold = KB_SLOT(KB_BTN_PLAY, KB_HOLD);
	m.act[hold] = KB_FAVOURITE;
	/* A short press acts as it is let go. */
	CHECK(keybind_press(&k, &m, KB_BTN_PLAY, 1000) == -1);
	CHECK(keybind_deadline(&k) == 1000 + KEYBIND_HOLD_MS);
	CHECK(keybind_release(&k, KB_BTN_PLAY, 1100) == press);
	CHECK(keybind_deadline(&k) == UINT64_MAX);
	/* A long one while it is down, once. */
	CHECK(keybind_press(&k, &m, KB_BTN_PLAY, 2000) == -1);
	CHECK(keybind_take(&k, 2000 + KEYBIND_HOLD_MS - 1) == -1);
	CHECK(keybind_take(&k, 2000 + KEYBIND_HOLD_MS) == hold);
	CHECK(keybind_held(&k, hold));
	CHECK(keybind_take(&k, 9000) == -1);
	CHECK(keybind_release(&k, KB_BTN_PLAY, 9000) == -1);
	/* The release read before the timer. */
	CHECK(keybind_press(&k, &m, KB_BTN_PLAY, 10000) == -1);
	CHECK(keybind_release(&k, KB_BTN_PLAY, 10000 + KEYBIND_HOLD_MS) == hold);
}

static void test_keybind_double(void) {
	keybind_map_t m = defaults();
	keybind_t k = {0};
	int press = KB_SLOT(KB_BTN_PLAY, KB_PRESS), dbl = KB_SLOT(KB_BTN_PLAY, KB_DOUBLE);
	m.act[dbl] = KB_SHUFFLE;
	/* One press: acts once no second can come. */
	CHECK(keybind_press(&k, &m, KB_BTN_PLAY, 1000) == -1);
	CHECK(keybind_release(&k, KB_BTN_PLAY, 1080) == -1);
	CHECK(keybind_deadline(&k) == 1000 + KEYBIND_DOUBLE_MS);
	CHECK(keybind_take(&k, 1000 + KEYBIND_DOUBLE_MS) == press);
	CHECK(!keybind_held(&k, press));
	/* Two: as the second goes down; its release does nothing. */
	CHECK(keybind_press(&k, &m, KB_BTN_PLAY, 2000) == -1);
	CHECK(keybind_release(&k, KB_BTN_PLAY, 2080) == -1);
	CHECK(keybind_press(&k, &m, KB_BTN_PLAY, 2200) == dbl);
	CHECK(keybind_release(&k, KB_BTN_PLAY, 2280) == -1);
	CHECK(keybind_deadline(&k) == UINT64_MAX);
	/* Held with no hold to wait for: the press, while it is down. */
	CHECK(keybind_press(&k, &m, KB_BTN_PLAY, 3000) == -1);
	CHECK(keybind_take(&k, 3000 + KEYBIND_DOUBLE_MS) == press);
	CHECK(keybind_held(&k, press));
	CHECK(keybind_release(&k, KB_BTN_PLAY, 4000) == -1);
}

static void test_keybind_all_three(void) {
	keybind_map_t m = defaults();
	keybind_t k = {0};
	int press = KB_SLOT(KB_BTN_NEXT, KB_PRESS), dbl = KB_SLOT(KB_BTN_NEXT, KB_DOUBLE), hold = KB_SLOT(KB_BTN_NEXT, KB_HOLD);
	m.act[dbl] = KB_BACK;
	m.act[hold] = KB_NIGHT;
	/* Let go between the two times: too late for a second press, too soon for the hold. */
	CHECK(keybind_press(&k, &m, KB_BTN_NEXT, 1000) == -1);
	CHECK(keybind_take(&k, 1000 + KEYBIND_DOUBLE_MS) == -1);
	CHECK(keybind_release(&k, KB_BTN_NEXT, 1000 + KEYBIND_DOUBLE_MS + 20) == press);
	CHECK(keybind_press(&k, &m, KB_BTN_NEXT, 3000) == -1);
	CHECK(keybind_take(&k, 3000 + KEYBIND_HOLD_MS) == hold);
	CHECK(keybind_release(&k, KB_BTN_NEXT, 4000) == -1);
	CHECK(keybind_press(&k, &m, KB_BTN_NEXT, 5000) == -1);
	CHECK(keybind_release(&k, KB_BTN_NEXT, 5050) == -1);
	CHECK(keybind_press(&k, &m, KB_BTN_NEXT, 5150) == dbl);
	CHECK(keybind_take(&k, 9000) == -1); /* the second press held is no hold */
}

static void test_keybind_apart(void) {
	keybind_map_t m = defaults();
	keybind_t k = {0};
	m.act[KB_SLOT(KB_BTN_PLAY, KB_HOLD)] = KB_FAVOURITE;
	CHECK(keybind_press(&k, &m, KB_BTN_PLAY, 1000) == -1);
	CHECK(keybind_press(&k, &m, KB_BTN_VOL_UP, 1100) == KB_SLOT(KB_BTN_VOL_UP, KB_PRESS));
	CHECK(keybind_release(&k, KB_BTN_VOL_UP, 1200) == -1);
	CHECK(keybind_take(&k, 1000 + KEYBIND_HOLD_MS) == KB_SLOT(KB_BTN_PLAY, KB_HOLD));
	/* Forgotten (a suspend): the release does nothing. */
	CHECK(keybind_press(&k, &m, KB_BTN_PLAY, 5000) == -1);
	keybind_reset(&k);
	CHECK(keybind_deadline(&k) == UINT64_MAX);
	CHECK(keybind_release(&k, KB_BTN_PLAY, 5100) == -1);
}

void run_keybind_tests(void) {
	RUN(test_keybind_prefs);
	RUN(test_keybind_things);
	RUN(test_keybind_keys);
	RUN(test_keybind_plain);
	RUN(test_keybind_hold);
	RUN(test_keybind_double);
	RUN(test_keybind_all_three);
	RUN(test_keybind_apart);
}
