#include <stdio.h>
#include <string.h>

#include "src/ui/cptiles.h"
#include "tests/unit/test.h"

static bool is(const cpt_order_t *o, const char *want) {
	char b[256];
	cpt_format(o, b, sizeof b);
	return strcmp(b, want) == 0;
}

static void test_cptiles_roundtrip(void) {
	cpt_order_t o, p;
	cpt_parse("shuffle,repeat,rescan", 6, &o);
	CHECK(o.n == 3 && is(&o, "shuffle,repeat,rescan"));
	char b[256];
	cpt_format(&o, b, sizeof b);
	cpt_parse(b, 6, &p);
	CHECK(p.n == 3 && memcmp(p.ids, o.ids, 3 * sizeof o.ids[0]) == 0);
	for (int i = 0; i < CPT_COUNT; i++) CHECK(cpt_names[i] != NULL);
}

/* Ambient is offered for the person to add: the default six do not change. */
static void test_cptiles_ambient(void) {
	cpt_order_t o;
	cpt_parse("ambient,dark", 6, &o);
	CHECK(o.n == 2 && o.ids[0] == CPT_AMBIENT && is(&o, "ambient,dark"));
	CHECK(strcmp(cpt_names[CPT_AMBIENT], "ambient") == 0);
	CHECK(strcmp(cpt_names[CPT_CHARGELIMIT], "chargelimit") == 0);
	cpt_parse("", 6, &o);
	CHECK(is(&o, "dark,bt,wifi,sleep,eq,night"));
	CHECK(cpt_enable(&o, CPT_AMBIENT, 12) && is(&o, "dark,bt,wifi,sleep,eq,night,ambient"));
}

static void test_cptiles_parse_damaged(void) {
	cpt_order_t o;
	cpt_parse("foo,dark,dark,,bt", 6, &o);
	CHECK(is(&o, "dark,bt"));
	cpt_parse("dark,bt,wifi,sleep,eq,night,shuffle,repeat,locknow,lockon,keys,timeout", 6, &o);
	CHECK(o.n == 6 && is(&o, "dark,bt,wifi,sleep,eq,night"));
	cpt_parse("", 6, &o);
	CHECK(is(&o, "dark,bt,wifi,sleep,eq,night"));
	cpt_parse(NULL, 6, &o);
	CHECK(is(&o, "dark,bt,wifi,sleep,eq,night"));
	cpt_parse("foo,bar", 6, &o);
	CHECK(is(&o, "dark,bt,wifi,sleep,eq,night"));
	cpt_parse("", 4, &o);
	CHECK(is(&o, "dark,bt,wifi,sleep"));
	cpt_parse("darkx,Dark,dar", 6, &o); /* whole ids only, exact case */
	CHECK(is(&o, "dark,bt,wifi,sleep,eq,night"));
}

static void test_cptiles_edit(void) {
	cpt_order_t o;
	cpt_parse("dark,bt,wifi,sleep,eq,night", 6, &o);
	CHECK(!cpt_enable(&o, CPT_SHUFFLE, 6)); /* at the cap */
	CHECK(cpt_enable(&o, CPT_SHUFFLE, 8) && is(&o, "dark,bt,wifi,sleep,eq,night,shuffle"));
	CHECK(!cpt_enable(&o, CPT_SHUFFLE, 8)); /* already on */
	cpt_disable(&o, CPT_BT);
	CHECK(is(&o, "dark,wifi,sleep,eq,night,shuffle"));
	cpt_disable(&o, CPT_BT); /* not on: nothing */
	CHECK(o.n == 6);
	cpt_move(&o, 0, 2);
	CHECK(is(&o, "wifi,sleep,dark,eq,night,shuffle"));
	cpt_move(&o, 5, 1);
	CHECK(is(&o, "wifi,shuffle,sleep,dark,eq,night"));
	cpt_move(&o, 0, 9);
	cpt_move(&o, -1, 2);
	CHECK(is(&o, "wifi,shuffle,sleep,dark,eq,night"));
	cpt_clamp(&o, 4);
	CHECK(is(&o, "wifi,shuffle,sleep,dark"));
	cpt_clamp(&o, 8);
	CHECK(o.n == 4);
}

static void test_cptiles_rows(void) {
	CHECK(cpt_rows_parse("1", NULL) == 1 && cpt_rows_parse("3", "large") == 3);
	CHECK(cpt_rows_parse(NULL, "small") == 3 && cpt_rows_parse(NULL, "large") == 2 && cpt_rows_parse(NULL, NULL) == 2);
	CHECK(cpt_rows_parse("", "small") == 3); /* absent or damaged: the old pref decides */
	CHECK(cpt_rows_parse("0", NULL) == 2 && cpt_rows_parse("7", NULL) == 2 && cpt_rows_parse("x", "small") == 3);
	CHECK(cpt_rows_parse("2x", "small") == 3);
	CHECK(cpt_cap_rows(1) == 4 && cpt_cap_rows(2) == 8 && cpt_cap_rows(3) == 12);
	CHECK(cpt_cap_rows(0) == 4 && cpt_cap_rows(9) == 12);
}

static bool wis(const cpw_order_t *o, const char *want) {
	char b[128]; /* all twelve names: 93 */
	cpw_format(o, b, sizeof b);
	return strcmp(b, want) == 0;
}

/* The full-screen panel's widgets (cpanel.widgets): absent is the default (up next, battery), "none" is none. */
static void test_cpwidgets(void) {
	cpw_order_t o;
	cpw_parse(NULL, &o);
	CHECK(o.n == 2 && o.ids[0] == CPW_UPNEXT && o.ids[1] == CPW_BATTERY);
	CHECK(wis(&o, "upnext,battery"));
	cpw_parse("", &o);
	CHECK(o.n == 2);
	cpw_parse("battery,upnext", &o);
	CHECK(o.n == 2 && o.ids[0] == CPW_BATTERY && o.ids[1] == CPW_UPNEXT);
	/* The now playing widget is gone: an order saved with it keeps the rest. */
	cpw_parse("nowplaying,battery,upnext", &o);
	CHECK(o.n == 2 && wis(&o, "battery,upnext"));
	cpw_parse("nowplaying", &o);
	CHECK(o.n == 0);
	cpw_parse("none", &o);
	CHECK(o.n == 0 && wis(&o, "none"));
	cpw_parse("x,battery,battery", &o);
	CHECK(o.n == 1 && o.ids[0] == CPW_BATTERY && wis(&o, "battery"));
	CHECK(cpw_enable(&o, CPW_UPNEXT) && !cpw_enable(&o, CPW_UPNEXT));
	CHECK(wis(&o, "battery,upnext"));
	cpw_move(&o, 0, 1);
	CHECK(wis(&o, "upnext,battery"));
	cpw_disable(&o, CPW_UPNEXT);
	CHECK(wis(&o, "battery"));
	cpw_disable(&o, CPW_BATTERY);
	cpw_order_t p;
	char b[64];
	cpw_format(&o, b, sizeof b);
	cpw_parse(b, &p);
	CHECK(p.n == 0); /* none round-trips: not the default */
	for (int i = 0; i < CPW_COUNT; i++) CHECK(cpw_names[i] != NULL);
	/* the round-3 widgets: named, off by default, any order */
	CHECK(CPW_COUNT == 12);
	cpw_parse("storage,listening,recent,most,book,sleep,output,favourites,episodes,added,upnext,battery", &o);
	CHECK(o.n == 12 && o.ids[0] == CPW_STORAGE && o.ids[1] == CPW_LISTENING && o.ids[2] == CPW_RECENT
		&& o.ids[3] == CPW_MOST && o.ids[4] == CPW_BOOK && o.ids[5] == CPW_SLEEP && o.ids[6] == CPW_OUTPUT
		&& o.ids[7] == CPW_FAVOURITES && o.ids[8] == CPW_EPISODES && o.ids[9] == CPW_ADDED);
	CHECK(wis(&o, "storage,listening,recent,most,book,sleep,output,favourites,episodes,added,upnext,battery"));
	cpw_parse(NULL, &o);
	CHECK(o.n == 2 && wis(&o, "upnext,battery"));
	CHECK(cpw_enable(&o, CPW_SLEEP) && wis(&o, "upnext,battery,sleep"));
}

void run_cptiles_tests(void) {
	RUN(test_cpwidgets);
	RUN(test_cptiles_roundtrip);
	RUN(test_cptiles_ambient);
	RUN(test_cptiles_parse_damaged);
	RUN(test_cptiles_edit);
	RUN(test_cptiles_rows);
}
